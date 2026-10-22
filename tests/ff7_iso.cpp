// FF7 on a PlayStation disc image (docs/124, docs/125): the ISO9660 walk, FF7 identification, AKAO
// discovery, dedupe, title mapping, the playback image assembled from the disc's own SOUND/INSTR tables, and
// the SOUND/EFFECT.ALL sound-effect side.
//
// WHAT THIS PINS (no retail ISO exists in this workspace, so every fixture is synthesised here from the
// gitignored FF7PSF/ set; the fixture data never leaves its own directory and the generated image lives in a
// relative scratch directory that is deleted at exit):
//   * ff7MusicTitles() is EXACTLY the fixture's 90 measured (id, title) pairs: every `FF7PSF/*.minipsf` file's
//     AKAO header at the 0x801d0000 slot gives the id and its `[TAG] title` gives the title. This is the title
//     table the disc scan uses, so a changed table or a changed fixture both fail here.
//   * a synthetic ISO9660 image (PVD at sector 16, terminator, path tables, directory records, extents) built
//     from the fixture's own flattened program identifies as FF7 from SOUND/INSTR.ALL + INSTR.DAT alone, with
//     the volume label and SYSTEM.CNF boot name reported; probe lists no songs.
//   * the scan finds every seeded AKAO sequence through its real carrier: raw module bytes, FF7's 8-byte
//     header + gzip module form, and FF7 LZSS per-file data; validates each by decoding; rejects a
//     structurally valid but undecodable sequence; and dedupes by id exactly once (seeded across files).
//   * every music title comes from xff7MusicTitles() (or is the honest "AKAO id N" label).
//   * DECODE PARITY: decoding a row assembles the SAME 0x1e0000-byte image the FF7 PSF fixture itself plays
//     from (load VMA 0x80010000, INSTR tables at the measured offsets, sequence at 0x1C0000 = VMA 0x801d0000)
//     and `decodeAt` on it produces the same model (same track/note counts, same stable text) as decoding the
//     fixture's flattened program directly.
//   * `play::AkaoBank::find` succeeds on the assembled image and finds the same two collections as it does on
//     the fixture's own flattened image — the bank is the disc's data, read as data.
//   * raw-2352 parity: the same disc in 2352-byte Mode 1 and Mode 2 Form 1 sector form probes, scans and
//     decodes identically; a `.cue` naming the first data track does too.
//   * a non-FF7 ISO is a named refusal, not an empty list; so is an FF7 image whose SOUND files do not agree.
//   * SOUND/EFFECT.ALL: the driver's 1024-slot/two-u16-streams-at-0/streams-at-0x1000 layout is parsed, each
//     sound becomes a kind=SoundEffect row, and the disc's own stream bytes are wrapped in a minimal AKAO
//     header and decoded through the same Ff7DecodedSong path (1 or 2 tracks, the expected notes). A short
//     bank is refused rather than misparsed. A retail EFFECT.ALL has not been seen in this workspace; the docs
//     state exactly which half of that claim a real disc would confirm.
//
// Usage:
//   ff7_iso                       full check (exits 3 without the FF7PSF/ fixture, like the other fixture tests)
//   ff7_iso --iso <path>          diagnostic: probe/scan/decode any image and print the evidence
//
// Exit codes: 0 pass, 1 failure, 3 fixture absent (CTest SKIP — a skipped check is never a passing one).

#include "akseq/codec/akao/akao_seq.h"
#include "akseq/codec/psx/ff7_iso.h"
#include "akseq/play/akao_bank.h"
#include "akseq/psf/psf_file.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#ifndef AKSEQ_FF7PSF_DIR
#error "AKSEQ_FF7PSF_DIR is not defined: build this test through CMake (tests/CMakeLists.txt)"
#endif

namespace fs = std::filesystem;
using akseq::base::Code;
using akseq::base::codeName;
using akseq::codec::akao::Sequence;
namespace psx = akseq::codec::psx;

namespace {

int g_checks = 0;
int g_failures = 0;

void check(bool condition, const std::string& what) {
  ++g_checks;
  if (!condition) {
    ++g_failures;
    std::printf("  FAIL: %s\n", what.c_str());
    std::fflush(stdout);
  }
}

void note(const std::string& text) {
  std::printf("  %s\n", text.c_str());
  std::fflush(stdout);
}

void section(const char* title) {
  std::printf("\n%s\n", title);
  std::fflush(stdout);
}

std::uint16_t le16(std::span<const std::uint8_t> data, std::size_t at) {
  return static_cast<std::uint16_t>(static_cast<std::uint16_t>(data[at]) |
                                    (static_cast<std::uint16_t>(data[at + 1]) << 8));
}

std::uint32_t le32(std::span<const std::uint8_t> data, std::size_t at) {
  return static_cast<std::uint32_t>(data[at]) | (static_cast<std::uint32_t>(data[at + 1]) << 8) |
         (static_cast<std::uint32_t>(data[at + 2]) << 16) |
         (static_cast<std::uint32_t>(data[at + 3]) << 24);
}

bool writeFile(const fs::path& path, std::span<const std::uint8_t> bytes) {
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  if (!out) return false;
  if (!bytes.empty()) {
    out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
  }
  out.flush();
  return out.good();
}

bool writeFile(const fs::path& path, std::string_view text) {
  return writeFile(path, std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(text.data()),
                                                       text.size()));
}

// ===========================================================================
// The fixture set: the psflib's flattened program, and each minipsf's AKAO sequence
// ===========================================================================

constexpr std::uint32_t kSlotVma = 0x801d0000u;
constexpr std::uint32_t kLoadVma = 0x80010000u;
constexpr std::size_t kImageBytes = 0x1e0000u;

struct FixtureSong {
  std::uint16_t id = 0;
  std::string title;
  std::vector<std::uint8_t> blob;  // AKAO header + body, exactly the bytes the game's sequence carries
  std::string name;
};

std::optional<FixtureSong> readMinipsfSong(const fs::path& path, std::string* why) {
  auto psf = akseq::psf::parseFile(path);
  if (!psf.ok()) {
    *why = path.filename().string() + ": " + codeName(psf.error.code) + ": " + psf.error.detail;
    return std::nullopt;
  }
  auto exe = akseq::psf::parseExe(psf.value.exe);
  if (!exe.ok()) {
    *why = path.filename().string() + ": " + codeName(exe.error.code) + ": " + exe.error.detail;
    return std::nullopt;
  }
  if (exe.value.textVma > kSlotVma) {
    *why = path.filename().string() + ": text VMA is above the FF7 song slot";
    return std::nullopt;
  }
  const std::size_t sequenceOffset = static_cast<std::size_t>(kSlotVma - exe.value.textVma);
  if (sequenceOffset + 0x10 > exe.value.text.size()) {
    *why = path.filename().string() + ": no room for the AKAO header at the slot";
    return std::nullopt;
  }
  const std::span<const std::uint8_t> text = exe.value.text;
  if (std::memcmp(text.data() + sequenceOffset, "AKAO", 4) != 0) {
    *why = path.filename().string() + ": no AKAO magic at the slot";
    return std::nullopt;
  }
  const std::size_t length = 0x10u + le16(text, sequenceOffset + 6);
  if (sequenceOffset + length > text.size()) {
    *why = path.filename().string() + ": the AKAO length runs past the program";
    return std::nullopt;
  }
  FixtureSong song;
  song.id = le16(text, sequenceOffset + 4);
  song.title = psf.value.tags.find("title").value_or("");
  song.blob.assign(text.begin() + static_cast<std::ptrdiff_t>(sequenceOffset),
                   text.begin() + static_cast<std::ptrdiff_t>(sequenceOffset + length));
  song.name = path.stem().string();
  return song;
}

struct FixtureProgram {
  std::uint32_t loadVma = 0;
  std::vector<std::uint8_t> image;
};

std::optional<FixtureProgram> fixtureProgram(const fs::path& minipsfPath, std::string* why) {
  auto chain = akseq::psf::loadChain(minipsfPath);
  if (!chain.ok()) {
    *why = "loadChain: " + std::string(codeName(chain.error.code)) + ": " + chain.error.detail;
    return std::nullopt;
  }
  auto flat = akseq::psf::flatten(chain.value);
  if (!flat.ok()) {
    *why = "flatten: " + std::string(codeName(flat.error.code)) + ": " + flat.error.detail;
    return std::nullopt;
  }
  FixtureProgram program;
  program.loadVma = flat.value.loadVma;
  program.image = std::move(flat.value.image);
  return program;
}

// ===========================================================================
// A synthetic ISO9660 image (2048-byte user sectors), built here on purpose:
// the test must not need an external mastering tool to prove the walk.
// ===========================================================================

constexpr std::size_t kSector = 2048;
constexpr std::size_t kRawSector = 2352;

struct IsoSource {
  std::string path;
  std::vector<std::uint8_t> bytes;
};

const std::uint8_t kFixedDate[7] = {97, 1, 31, 0, 0, 0, 0};  // 1997-01-31 00:00:00, GMT+0

void putLe16(std::vector<std::uint8_t>& out, std::size_t at, std::uint16_t value) {
  out[at + 0] = static_cast<std::uint8_t>(value & 0xFFu);
  out[at + 1] = static_cast<std::uint8_t>((value >> 8) & 0xFFu);
}

void putLe32(std::vector<std::uint8_t>& out, std::size_t at, std::uint32_t value) {
  out[at + 0] = static_cast<std::uint8_t>(value & 0xFFu);
  out[at + 1] = static_cast<std::uint8_t>((value >> 8) & 0xFFu);
  out[at + 2] = static_cast<std::uint8_t>((value >> 16) & 0xFFu);
  out[at + 3] = static_cast<std::uint8_t>((value >> 24) & 0xFFu);
}

void putBe32(std::vector<std::uint8_t>& out, std::size_t at, std::uint32_t value) {
  out[at + 0] = static_cast<std::uint8_t>((value >> 24) & 0xFFu);
  out[at + 1] = static_cast<std::uint8_t>((value >> 16) & 0xFFu);
  out[at + 2] = static_cast<std::uint8_t>((value >> 8) & 0xFFu);
  out[at + 3] = static_cast<std::uint8_t>(value & 0xFFu);
}

std::vector<std::uint8_t> isoDirRecord(std::span<const std::uint8_t> name, std::uint32_t extent,
                                       std::uint32_t size, std::uint8_t flags) {
  std::size_t length = 33 + name.size();
  if (name.size() % 2 == 0) ++length;  // pad to an even record length
  std::vector<std::uint8_t> record(length, 0);
  record[0] = static_cast<std::uint8_t>(length);
  record[1] = 0;
  putLe32(record, 2, extent);
  putBe32(record, 6, extent);
  putLe32(record, 10, size);
  putBe32(record, 14, size);
  std::memcpy(record.data() + 18, kFixedDate, sizeof(kFixedDate));
  record[25] = flags;
  putLe16(record, 28, 1);
  record[30] = 0;
  record[31] = 1;
  record[32] = static_cast<std::uint8_t>(name.size());
  std::memcpy(record.data() + 33, name.data(), name.size());
  return record;
}

struct PathTableEntry {
  std::vector<std::uint8_t> name;
  std::uint32_t extent = 0;
  std::uint16_t parent = 1;
};

std::vector<std::uint8_t> pathTable(const std::vector<PathTableEntry>& entries, bool bigEndian) {
  std::vector<std::uint8_t> out;
  for (const PathTableEntry& entry : entries) {
    out.push_back(static_cast<std::uint8_t>(entry.name.size()));
    out.push_back(0);
    const std::size_t at = out.size();
    out.resize(at + 6, 0);
    if (bigEndian) {
      putBe32(out, at, entry.extent);
      out[at + 4] = static_cast<std::uint8_t>((entry.parent >> 8) & 0xFFu);
      out[at + 5] = static_cast<std::uint8_t>(entry.parent & 0xFFu);
    } else {
      putLe32(out, at, entry.extent);
      putLe16(out, at + 4, entry.parent);
    }
    out.insert(out.end(), entry.name.begin(), entry.name.end());
    if (entry.name.size() % 2 == 1) out.push_back(0);
  }
  return out;
}

std::vector<std::uint8_t> buildIso(const std::vector<IsoSource>& sources) {
  // Path -> bytes.
  std::map<std::string, const std::vector<std::uint8_t>*> files;
  std::set<std::string> directorySet{std::string()};
  for (const IsoSource& source : sources) {
    files[source.path] = &source.bytes;
    std::string parent = source.path;
    for (;;) {
      const std::size_t slash = parent.rfind('/');
      if (slash == std::string::npos) break;
      parent.resize(slash);
      directorySet.insert(parent);
    }
  }
  std::vector<std::string> directories;
  directories.emplace_back();
  for (const std::string& directory : directorySet) {
    if (!directory.empty()) directories.push_back(directory);
  }

  const auto parentOf = [](const std::string& directory) {
    const std::size_t slash = directory.rfind('/');
    return (slash == std::string::npos) ? std::string() : directory.substr(0, slash);
  };
  const auto leafOf = [](const std::string& path) {
    const std::size_t slash = path.rfind('/');
    return (slash == std::string::npos) ? path : path.substr(slash + 1);
  };

  std::map<std::string, std::vector<std::pair<std::string, bool>>> children;  // (leaf, isDirectory)
  for (const std::string& directory : directories) {
    if (directory.empty()) continue;
    children[parentOf(directory)].push_back({leafOf(directory), true});
  }
  for (const auto& file : files) children[parentOf(file.first)].push_back({leafOf(file.first), false});
  for (auto& entry : children) std::sort(entry.second.begin(), entry.second.end());

  // LBA layout: system area 0-15, PVD 16, terminator 17, path tables 18/19, directories, then files.
  std::map<std::string, std::uint32_t> dirLba;
  std::uint32_t next = 20;
  for (const std::string& directory : directories) dirLba[directory] = next++;
  std::map<std::string, std::uint32_t> fileLba;
  for (const auto& file : files) {
    fileLba[file.first] = next;
    next += static_cast<std::uint32_t>((file.second->size() + kSector - 1) / kSector);
  }
  const std::uint32_t totalSectors = next;
  std::vector<std::uint8_t> image(static_cast<std::size_t>(totalSectors) * kSector, 0);

  // Path tables: root, then every directory. This test's tree is one level deep, so each parent is the root.
  std::vector<PathTableEntry> pathEntries;
  pathEntries.push_back(PathTableEntry{{0}, dirLba[std::string()], 1});
  for (std::size_t i = 1; i < directories.size(); ++i) {
    PathTableEntry entry;
    const std::string leaf = leafOf(directories[i]);
    entry.name.assign(leaf.begin(), leaf.end());
    entry.extent = dirLba[directories[i]];
    const std::string parent = parentOf(directories[i]);
    const auto parentIt = std::find(directories.begin(), directories.end(), parent);
    entry.parent = static_cast<std::uint16_t>(
        std::distance(directories.begin(), parentIt) + 1);
    pathEntries.push_back(std::move(entry));
  }
  const std::vector<std::uint8_t> littleTable = pathTable(pathEntries, false);
  const std::vector<std::uint8_t> bigTable = pathTable(pathEntries, true);
  std::memcpy(image.data() + 18 * kSector, littleTable.data(), littleTable.size());
  std::memcpy(image.data() + 19 * kSector, bigTable.data(), bigTable.size());

  // Directory data.
  for (const std::string& directory : directories) {
    const std::uint32_t selfLba = dirLba[directory];
    const std::uint32_t parentLba = dirLba[parentOf(directory)];
    std::vector<std::uint8_t> data;
    const std::vector<std::uint8_t> dot{0};
    const std::vector<std::uint8_t> dotdot{1};
    const auto append = [&data](const std::vector<std::uint8_t>& record) {
      data.insert(data.end(), record.begin(), record.end());
    };
    append(isoDirRecord(dot, selfLba, static_cast<std::uint32_t>(kSector), 0x02));
    append(isoDirRecord(dotdot, parentLba, static_cast<std::uint32_t>(kSector), 0x02));
    const auto found = children.find(directory);
    if (found != children.end()) {
      for (const auto& child : found->second) {
        const std::string full = directory.empty() ? child.first : (directory + "/" + child.first);
        if (child.second) {
          append(isoDirRecord(std::span<const std::uint8_t>(
                                  reinterpret_cast<const std::uint8_t*>(child.first.data()), child.first.size()),
                              dirLba[full], static_cast<std::uint32_t>(kSector), 0x02));
        } else {
          std::string name = child.first;
          name += ";1";  // the version suffix real mastering tools write; the reader strips it
          append(isoDirRecord(std::span<const std::uint8_t>(
                                  reinterpret_cast<const std::uint8_t*>(name.data()), name.size()),
                              fileLba[full], static_cast<std::uint32_t>(files[full]->size()), 0x00));
        }
      }
    }
    if (data.size() > kSector) {
      std::printf("fatal: a synthetic directory record set does not fit one sector\n");
      std::exit(1);
    }
    std::memcpy(image.data() + static_cast<std::size_t>(selfLba) * kSector, data.data(), data.size());
  }

  // File data.
  for (const auto& file : files) {
    std::memcpy(image.data() + static_cast<std::size_t>(fileLba[file.first]) * kSector, file.second->data(),
                file.second->size());
  }

  // Primary volume descriptor.
  std::vector<std::uint8_t> pvd(kSector, 0);
  pvd[0] = 1;
  std::memcpy(pvd.data() + 1, "CD001", 5);
  pvd[6] = 1;
  const auto writePadded = [&pvd](std::size_t at, const std::string& text, std::size_t width) {
    const std::size_t bytes = std::min(text.size(), width);
    std::memcpy(pvd.data() + at, text.data(), bytes);
    std::memset(pvd.data() + at + bytes, ' ', width - bytes);
  };
  writePadded(8, "PLAYSTATION", 32);
  writePadded(40, "FINAL FANTASY VII", 32);
  putLe32(pvd, 80, totalSectors);
  putBe32(pvd, 84, totalSectors);
  putLe16(pvd, 120, 1);
  pvd[122] = 0;
  pvd[123] = 1;
  putLe16(pvd, 124, 1);
  pvd[126] = 0;
  pvd[127] = 1;
  putLe16(pvd, 128, static_cast<std::uint16_t>(kSector));
  pvd[130] = static_cast<std::uint8_t>((kSector >> 8) & 0xFFu);
  pvd[131] = static_cast<std::uint8_t>(kSector & 0xFFu);
  putLe32(pvd, 132, static_cast<std::uint32_t>(littleTable.size()));
  putBe32(pvd, 136, static_cast<std::uint32_t>(littleTable.size()));
  putLe32(pvd, 140, 18);
  putBe32(pvd, 148, 19);
  const std::vector<std::uint8_t> rootRecord = isoDirRecord(std::vector<std::uint8_t>{0}, dirLba[std::string()],
                                                            static_cast<std::uint32_t>(kSector), 0x02);
  std::memcpy(pvd.data() + 156, rootRecord.data(), rootRecord.size());
  writePadded(190, std::string(), 128);
  writePadded(318, std::string(), 128);
  writePadded(446, std::string(), 128);
  writePadded(574, "AKSEQ FF7 ISO TEST", 128);
  writePadded(702, std::string(), 37);
  writePadded(739, std::string(), 37);
  writePadded(776, std::string(), 37);
  const std::string dateText = "1997013100000000";
  std::memcpy(pvd.data() + 813, dateText.data(), dateText.size());
  std::memcpy(pvd.data() + 830, dateText.data(), dateText.size());
  std::memcpy(pvd.data() + 847, dateText.data(), dateText.size());
  std::memcpy(pvd.data() + 864, dateText.data(), dateText.size());
  pvd[881] = 1;
  std::memcpy(image.data() + 16 * kSector, pvd.data(), pvd.size());

  std::vector<std::uint8_t> terminator(kSector, 0);
  terminator[0] = 255;
  std::memcpy(terminator.data() + 1, "CD001", 5);
  terminator[6] = 1;
  std::memcpy(image.data() + 17 * kSector, terminator.data(), terminator.size());
  return image;
}

// The same ISO9660 image in a raw 2352-byte track: 12-byte sync, 3-byte MSF, mode byte, then the user data at
// +16 (Mode 1) or after the 8-byte Mode 2 subheader at +24.
std::vector<std::uint8_t> toRaw2352(std::span<const std::uint8_t> iso, std::uint32_t userOffset) {
  const bool mode2 = userOffset == 24;
  const std::size_t sectors = iso.size() / kSector;
  std::vector<std::uint8_t> raw(sectors * kRawSector, 0);
  const auto bcd = [](std::uint32_t value) { return static_cast<std::uint8_t>(((value / 10) << 4) | (value % 10)); };
  for (std::size_t lba = 0; lba < sectors; ++lba) {
    std::uint8_t* sector = raw.data() + lba * kRawSector;
    sector[0] = 0;
    std::memset(sector + 1, 0xFF, 10);
    sector[11] = 0;
    const std::uint32_t absolute = static_cast<std::uint32_t>(lba) + 150;
    sector[12] = bcd(absolute / (60 * 75));
    sector[13] = bcd((absolute / 75) % 60);
    sector[14] = bcd(absolute % 75);
    sector[15] = mode2 ? 2 : 1;
    std::size_t dataAt = 16;
    if (mode2) {
      sector[16] = 0;
      sector[17] = 0;
      sector[18] = 8;
      sector[19] = 0;
      sector[20] = 0;
      sector[21] = 0;
      sector[22] = 8;
      sector[23] = 0;
      dataAt = 24;
    }
    std::memcpy(sector + dataAt, iso.data() + lba * kSector, kSector);
  }
  return raw;
}

// ===========================================================================
// Compressed carriers, written by the test so both scan paths are proved on data the test controls
// ===========================================================================

std::vector<std::uint8_t> gzipStored(std::span<const std::uint8_t> payload) {
  // A valid gzip stream whose deflate body is STORED blocks: zlib's inflate (what the reader uses) accepts it,
  // and no compression library is needed in the test.
  std::vector<std::uint8_t> out = {0x1F, 0x8B, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xFF};
  std::size_t at = 0;
  do {
    const std::size_t chunk = std::min<std::size_t>(payload.size() - at, 65535);
    const bool final = at + chunk >= payload.size();
    out.push_back(final ? 1 : 0);
    const std::uint16_t length = static_cast<std::uint16_t>(chunk);
    const std::uint16_t inverse = static_cast<std::uint16_t>(~length);
    out.push_back(static_cast<std::uint8_t>(length & 0xFFu));
    out.push_back(static_cast<std::uint8_t>((length >> 8) & 0xFFu));
    out.push_back(static_cast<std::uint8_t>(inverse & 0xFFu));
    out.push_back(static_cast<std::uint8_t>((inverse >> 8) & 0xFFu));
    out.insert(out.end(), payload.begin() + static_cast<std::ptrdiff_t>(at),
               payload.begin() + static_cast<std::ptrdiff_t>(at + chunk));
    at += chunk;
  } while (at < payload.size());
  const std::uint32_t crc = akseq::psf::crc32(payload);
  const std::uint32_t size = static_cast<std::uint32_t>(payload.size());
  out.push_back(static_cast<std::uint8_t>(crc & 0xFFu));
  out.push_back(static_cast<std::uint8_t>((crc >> 8) & 0xFFu));
  out.push_back(static_cast<std::uint8_t>((crc >> 16) & 0xFFu));
  out.push_back(static_cast<std::uint8_t>((crc >> 24) & 0xFFu));
  out.push_back(static_cast<std::uint8_t>(size & 0xFFu));
  out.push_back(static_cast<std::uint8_t>((size >> 8) & 0xFFu));
  out.push_back(static_cast<std::uint8_t>((size >> 16) & 0xFFu));
  out.push_back(static_cast<std::uint8_t>((size >> 24) & 0xFFu));
  return out;
}

std::vector<std::uint8_t> lzssAllLiterals(std::span<const std::uint8_t> payload) {
  // FF7 LZSS with every block's control byte = literals: a legal encoder (it expands, which is fine for a
  // test), decoded by the reader's own LZSS path.
  std::vector<std::uint8_t> out;
  const std::uint32_t size = static_cast<std::uint32_t>(payload.size());
  out.push_back(static_cast<std::uint8_t>(size & 0xFFu));
  out.push_back(static_cast<std::uint8_t>((size >> 8) & 0xFFu));
  out.push_back(static_cast<std::uint8_t>((size >> 16) & 0xFFu));
  out.push_back(static_cast<std::uint8_t>((size >> 24) & 0xFFu));
  std::size_t at = 0;
  while (at < payload.size()) {
    const std::size_t count = std::min<std::size_t>(8, payload.size() - at);
    out.push_back(static_cast<std::uint8_t>((1u << count) - 1u));
    out.insert(out.end(), payload.begin() + static_cast<std::ptrdiff_t>(at),
               payload.begin() + static_cast<std::ptrdiff_t>(at + count));
    at += count;
  }
  return out;
}

// ===========================================================================
// SOUND/EFFECT.ALL: the driver's layout around streams the test composes itself
// ===========================================================================

constexpr std::uint32_t kEffectAllBytes = 0xC800;
constexpr std::uint32_t kEffectStreamBase = 0x1000;

struct SyntheticEffects {
  std::vector<std::uint8_t> bank;
  std::array<std::size_t, 4> layers{};
  std::array<std::size_t, 4> notes{};  // notes each sound must decode to
};

SyntheticEffects syntheticEffects() {
  // The streams are documented AKAO command bytes composed for this test (load instrument / octave / volume /
  // pan / reverb / notes / 0xA0 finish); none of the retail bank's bytes are copied.
  const std::vector<std::vector<std::uint8_t>> streams = {
      {0xA1, 0x04, 0xA5, 0x04, 0xA8, 0x60, 0xAA, 0x40, 0xC2, 0x50, 0xA0},  // one note
      {0xA1, 0x05, 0xA5, 0x03, 0xA8, 0x50, 0xB1, 0x20, 0x30, 0xA0},      // one note
      {0xA1, 0x06, 0xA5, 0x04, 0xAA, 0x30, 0x40, 0x20, 0xA0},            // two notes
      {0xA1, 0x04, 0xA5, 0x05, 0x50, 0x60, 0x70, 0xA0},                  // three notes
  };
  // sound id -> (layer 0 stream, layer 1 stream or -1 when absent).
  const std::array<std::array<int, 2>, 4> placements = {{{0, 1}, {2, -1}, {3, -1}, {1, -1}}};

  SyntheticEffects effects;
  effects.bank.assign(kEffectAllBytes, 0xFF);  // every table slot starts "absent"
  std::fill(effects.bank.begin() + kEffectStreamBase, effects.bank.end(), std::uint8_t{0});
  std::vector<std::uint32_t> streamAt(streams.size(), 0);
  std::uint32_t bodyAt = 0;
  for (std::size_t i = 0; i < streams.size(); ++i) {
    streamAt[i] = bodyAt;
    std::memcpy(effects.bank.data() + kEffectStreamBase + bodyAt, streams[i].data(), streams[i].size());
    bodyAt += static_cast<std::uint32_t>(streams[i].size());
  }
  const auto offsetOf = [&streamAt](int stream) {
    return stream < 0 ? static_cast<std::uint16_t>(0xFFFF)
                      : static_cast<std::uint16_t>(streamAt[static_cast<std::size_t>(stream)]);
  };
  for (std::size_t id = 0; id < placements.size(); ++id) {
    putLe16(effects.bank, id * 4, offsetOf(placements[id][0]));
    putLe16(effects.bank, id * 4 + 2, offsetOf(placements[id][1]));
    effects.layers[id] = placements[id][1] < 0 ? 1 : 2;
  }
  effects.notes[0] = 1 + 1;  // streams 0 and 1, one note each
  effects.notes[1] = 2;      // stream 2
  effects.notes[2] = 3;      // stream 3
  effects.notes[3] = 1;      // stream 1
  return effects;
}

// Turn one valid sequence into a structurally valid but UNDECODABLE one: the first track's first byte becomes
// 0x9A (the format's undefined opcode). `akaO::findSequences` still accepts it; the scan must reject it.
std::vector<std::uint8_t> corruptSequence(std::span<const std::uint8_t> blob) {
  std::vector<std::uint8_t> corrupted(blob.begin(), blob.end());
  if (corrupted.size() < 0x16) return corrupted;
  const std::uint32_t mask = le32(corrupted, 0x10);
  int track = -1;
  for (int bit = 0; bit < 24; ++bit) {
    if ((mask & (1u << bit)) != 0) {
      track = bit;
      break;
    }
  }
  if (track < 0) return corrupted;
  const std::size_t pointerAt = 0x14 + static_cast<std::size_t>(track) * 2;
  if (pointerAt + 2 > corrupted.size()) return corrupted;
  const std::size_t trackAt = pointerAt + 2 + le16(corrupted, pointerAt);
  if (trackAt < corrupted.size()) corrupted[trackAt] = 0x9A;
  return corrupted;
}

// ===========================================================================
// Synthetic disc construction shared by the checks and the diagnostic mode
// ===========================================================================

std::vector<std::uint8_t> padTo(std::vector<std::uint8_t> bytes, std::size_t padding) {
  bytes.insert(bytes.end(), padding, 0);
  return bytes;
}

std::vector<IsoSource> syntheticDiscSources(const std::vector<FixtureSong>& songs,
                                            const FixtureProgram& fixture, bool withEffects,
                                            bool withInstrDat) {
  std::vector<IsoSource> sources;
  const auto addText = [&sources](std::string path, std::string text) {
    IsoSource source;
    source.path = std::move(path);
    source.bytes.assign(text.begin(), text.end());
    sources.push_back(std::move(source));
  };
  addText("SYSTEM.CNF", "BOOT=cdrom:\\SCUS_941.63;1\r\nTCB=4\r\nEVENT=10\r\nSTACK=801FFFF0\r\n");
  addText("SCUS_941.63", "synthetic FF7 test disc placeholder (not game code)\n");

  const auto addSlice = [&sources, &fixture](std::string path, std::size_t at, std::size_t bytes) {
    IsoSource source;
    source.path = std::move(path);
    source.bytes.assign(fixture.image.begin() + static_cast<std::ptrdiff_t>(at),
                        fixture.image.begin() + static_cast<std::ptrdiff_t>(at + bytes));
    sources.push_back(std::move(source));
  };
  addSlice("SOUND/INSTR.ALL", 0x0E0000, 0x076000);
  if (withInstrDat) addSlice("SOUND/INSTR.DAT", 0x156000, 0x2000);
  addSlice("SOUND/INSTR2.ALL", 0x158000, 0x03E000);
  addSlice("SOUND/INSTR2.DAT", 0x196000, 0x2000);

  if (withEffects) {
    const SyntheticEffects effects = syntheticEffects();
    IsoSource source;
    source.path = "SOUND/EFFECT.ALL";
    source.bytes = effects.bank;
    sources.push_back(std::move(source));
  }

  const auto addBlob = [&sources](std::string path, std::span<const std::uint8_t> blob) {
    IsoSource source;
    source.path = std::move(path);
    source.bytes.assign(blob.begin(), blob.end());
    sources.push_back(std::move(source));
  };

  if (songs.size() >= 6) {
    // Raw module carrier: three sequences back to back, padded between. The first is the Prelude, the other two
    // are the fixtures whose ids the gzip carrier repeats (so dedupe is exercised by a later path as well).
    std::vector<std::uint8_t> fieldModule;
    for (std::size_t i = 0; i < 3; ++i) {
      fieldModule.insert(fieldModule.end(), songs[i].blob.begin(), songs[i].blob.end());
      fieldModule.insert(fieldModule.end(), 64, 0);
    }
    addBlob("FIELD/FLEVEL.DAT", fieldModule);
    // Raw .SND file: the SMD-like one-sequence carrier the game also ships.
    addBlob("MINI/SENSUI.SND", songs[3].blob);
    // The duplicate id: same AKAO id as FIELD/FLEVEL.DAT's first sequence, different file.
    addBlob("MINI/CHOCOBO.BIN", songs[0].blob);
    // FF7's module overlay form: 8-byte header then gzip; repeats songs 1 and 2, which is what dedupe must drop.
    std::vector<std::uint8_t> gzipPayload;
    for (std::size_t i = 1; i < 3; ++i) {
      gzipPayload.insert(gzipPayload.end(), songs[i].blob.begin(), songs[i].blob.end());
      gzipPayload.insert(gzipPayload.end(), 64, 0);
    }
    const std::vector<std::uint8_t> gzipStream = gzipStored(gzipPayload);
    std::vector<std::uint8_t> module(8, 0);
    module.insert(module.end(), gzipStream.begin(), gzipStream.end());
    addBlob("BATTLE/BATTLE.X", module);
    // FF7 LZSS per-file data: the fourth song, found only through the LZSS carrier (padded past the reader's
    // 0x800-byte minimum plausible payload so the carrier is not mistaken for a tiny random header).
    addBlob("FIELD/FLEVEL2.DAT", lzssAllLiterals(padTo(songs[4].blob, 4096)));
    // Structurally valid but undecodable: the scan must count it as invalid and never list it.
    addBlob("FIELD/INVALID.DAT", padTo(corruptSequence(songs[5].blob), 64));
    // A truncated "AKAO" header: not structurally valid, so not even a candidate.
    std::vector<std::uint8_t> truncated = {'A', 'K', 'A', 'O', 0x01, 0x00, 0xFF, 0x7F, 0, 0, 0, 0, 0, 0, 0, 0};
    truncated.resize(24, 0);
    addBlob("FIELD/TRUNCATED.DAT", truncated);
  }
  return sources;
}

struct GeneratedDisc {
  fs::path isoPath;
  fs::path rawMode2Path;
  fs::path rawMode1Path;
  fs::path cuePath;
  std::vector<FixtureSong> seededSongs;
};

std::optional<GeneratedDisc> generateDisc(const fs::path& scratchDir, const std::vector<FixtureSong>& songs,
                                          const FixtureProgram& fixture, std::string* why) {
  if (songs.size() < 6) {
    *why = "the fixture set did not provide enough songs";
    return std::nullopt;
  }
  std::error_code error;
  fs::create_directories(scratchDir, error);
  if (error) {
    *why = "cannot create " + scratchDir.string() + ": " + error.message();
    return std::nullopt;
  }
  GeneratedDisc disc;
  disc.seededSongs.assign(songs.begin(), songs.begin() + 6);

  const std::vector<IsoSource> sources = syntheticDiscSources(songs, fixture, true, true);
  note("  disc: " + std::to_string(sources.size()) + " files collected; building the ISO9660 image");
  const std::vector<std::uint8_t> iso = buildIso(sources);
  note("  disc: ISO9660 image is " + std::to_string(iso.size()) + " bytes");
  disc.isoPath = scratchDir / "ff7-synthetic.iso";
  if (!writeFile(disc.isoPath, iso)) {
    *why = "cannot write " + disc.isoPath.string();
    return std::nullopt;
  }
  note("  disc: writing raw Mode 2 form");
  const std::vector<std::uint8_t> rawMode2 = toRaw2352(iso, 24);
  disc.rawMode2Path = scratchDir / "ff7-synthetic-mode2.bin";
  if (!writeFile(disc.rawMode2Path, rawMode2)) {
    *why = "cannot write " + disc.rawMode2Path.string();
    return std::nullopt;
  }
  note("  disc: writing raw Mode 1 form");
  const std::vector<std::uint8_t> rawMode1 = toRaw2352(iso, 16);
  disc.rawMode1Path = scratchDir / "ff7-synthetic-mode1.bin";
  if (!writeFile(disc.rawMode1Path, rawMode1)) {
    *why = "cannot write " + disc.rawMode1Path.string();
    return std::nullopt;
  }
  disc.cuePath = scratchDir / "ff7-synthetic.cue";
  const std::string cue = "FILE \"" + disc.rawMode2Path.filename().string() +
                          "\" BINARY\n  TRACK 01 MODE2/2352\n    INDEX 01 00:00:00\n";
  if (!writeFile(disc.cuePath, cue)) {
    *why = "cannot write " + disc.cuePath.string();
    return std::nullopt;
  }
  return disc;
}

// ===========================================================================
// The checks
// ===========================================================================

std::vector<std::uint16_t> musicIds(const psx::Ff7DiscScan& scan) {
  std::vector<std::uint16_t> ids;
  for (const psx::Ff7DiscSong& song : scan.songs) {
    if (song.row.kind == akseq::collection::SongKind::Music) ids.push_back(song.akaoId);
  }
  return ids;
}

std::optional<std::size_t> rowForId(const psx::Ff7DiscScan& scan, std::uint16_t id) {
  for (std::size_t i = 0; i < scan.songs.size(); ++i) {
    if (scan.songs[i].akaoId == id && scan.songs[i].row.kind == akseq::collection::SongKind::Music) return i;
  }
  return std::nullopt;
}

std::optional<std::size_t> rowForEffect(const psx::Ff7DiscScan& scan, std::uint16_t id) {
  for (std::size_t i = 0; i < scan.songs.size(); ++i) {
    if (scan.songs[i].akaoId == id && scan.songs[i].row.kind == akseq::collection::SongKind::SoundEffect) {
      return i;
    }
  }
  return std::nullopt;
}

void checkTitleTable(const std::vector<FixtureSong>& songs) {
  section("ff7MusicTitles(): the 90 measured (id, title) pairs, pinned against the fixture");
  const std::span<const psx::Ff7MusicTitle> table = psx::ff7MusicTitles();
  check(table.size() == 90, "the table has 90 entries (has " + std::to_string(table.size()) + ")");
  bool idsIncreasing = true;
  std::set<std::uint16_t> ids;
  std::set<std::string> titles;
  for (std::size_t i = 0; i < table.size(); ++i) {
    if (!ids.insert(table[i].id).second) idsIncreasing = false;
    titles.insert(table[i].title);
    if (i > 0 && table[i - 1].id >= table[i].id) idsIncreasing = false;
  }
  check(idsIncreasing, "the table's ids are unique and strictly increasing");
  check(titles.size() == table.size(), "the table's titles are unique");
  check(songs.size() == 90, "the fixture set carries 90 minipsf songs (has " + std::to_string(songs.size()) + ")");

  std::size_t matched = 0;
  std::string firstMismatch;
  for (const FixtureSong& song : songs) {
    const auto found = std::find_if(table.begin(), table.end(),
                                    [&song](const psx::Ff7MusicTitle& row) { return row.id == song.id; });
    if (found != table.end() && song.title == found->title) {
      ++matched;
    } else if (firstMismatch.empty()) {
      firstMismatch = song.name + " id " + std::to_string(song.id) + " title \"" + song.title + "\"";
    }
  }
  check(matched == songs.size(),
        "every fixture song's id/title matches the table (matched " + std::to_string(matched) + "/" +
            std::to_string(songs.size()) + (firstMismatch.empty() ? "" : "; first mismatch: " + firstMismatch) + ")");
}

void checkIdentification(const GeneratedDisc& disc, const FixtureProgram& fixture) {
  section("probe: ISO9660 walk and FF7 identification from the disc's own SOUND files");
  auto probe = psx::probeFf7Disc(disc.isoPath);
  check(probe.ok(), std::string("probe succeeds (") + (probe.ok() ? "ok" : codeName(probe.error.code)) + ")");
  if (!probe.ok()) {
    note("probe error: " + probe.error.detail);
    return;
  }
  const psx::Ff7DiscScan& scan = probe.value;
  check(scan.isFf7, "probe identifies the image as FF7");
  check(scan.format == psx::DiscImageFormat::Iso9660, "probe reports the 2048-byte ISO9660 format");
  check(scan.volumeLabel == "FINAL FANTASY VII", "probe reads the volume label (\"" + scan.volumeLabel + "\")");
  check(scan.bootExecutable == "SCUS_941.63", "probe reads SYSTEM.CNF's BOOT target (\"" + scan.bootExecutable + "\")");
  check(scan.hasSoundDirectory, "probe reports the SOUND directory");
  check(scan.detail.find("FF7") != std::string::npos, "probe detail names FF7");
  check(scan.songs.empty(), "probe does not scan for sequences (no rows before the full scan)");
  check(scan.instrAll.size() == 0x76000, "INSTR.ALL is read from the disc (0x76000 bytes)");
  check(scan.instrDat.size() == 0x2000, "INSTR.DAT is read from the disc (0x2000 bytes)");
  check(scan.instr2All.size() == 0x3E000, "INSTR2.ALL is read from the disc (0x3E000 bytes)");
  check(scan.instr2Dat.size() == 0x2000, "INSTR2.DAT is read from the disc (0x2000 bytes)");
  check(scan.hasEffectAll && scan.effectAll.size() == kEffectAllBytes,
        "EFFECT.ALL is read from the disc (0xC800 bytes)");
  check(scan.instrAll == std::vector<std::uint8_t>(fixture.image.begin() + 0x0E0000,
                                                   fixture.image.begin() + 0x156000),
        "INSTR.ALL's bytes are the fixture image's own sample collection");
  check(scan.files.size() == 14, "the ISO9660 walk found all 14 seeded files (found " +
                                     std::to_string(scan.files.size()) + ")");
  note("probe detail: " + scan.detail);
}

void checkScan(const GeneratedDisc& disc, const FixtureProgram& fixture) {
  // The fixture program is the decode-parity reference the caller uses; this section only scans the disc.
  (void)fixture;
  section("scan: discovery through raw, gzip and LZSS carriers, validation, dedupe and titles");
  auto scanResult = psx::scanFf7Disc(disc.isoPath);
  check(scanResult.ok(), "scan succeeds");
  if (!scanResult.ok()) {
    note("scan error: " + scanResult.error.detail);
    return;
  }
  const psx::Ff7DiscScan& scan = scanResult.value;
  check(scan.filesScanned == 14, "every seeded file was scanned (scanned " + std::to_string(scan.filesScanned) + ")");
  check(scan.filesDecompressed == 2, "the gzip module and the LZSS file were decompressed (count " +
                                         std::to_string(scan.filesDecompressed) + ")");
  check(scan.akaoSequencesFound == 8, "8 decodable sequences found before dedupe (found " +
                                          std::to_string(scan.akaoSequencesFound) + ")");
  check(scan.invalidSequences == 1, "the undecodable sequence is rejected and counted (count " +
                                        std::to_string(scan.invalidSequences) + ")");
  check(scan.duplicateSequences == 3, "3 duplicate ids are dropped (dropped " +
                                          std::to_string(scan.duplicateSequences) + ")");

  const std::vector<std::uint16_t> ids = musicIds(scan);
  const std::vector<std::uint16_t> expected = {2, 3, 7, 10, 96};
  check(ids == expected, "exactly one music row per seeded id, sorted by id (" + std::to_string(ids.size()) +
                             " rows)");
  for (const psx::Ff7DiscSong& song : scan.songs) {
    if (song.row.kind != akseq::collection::SongKind::Music) continue;
    const char* title = nullptr;
    for (const psx::Ff7MusicTitle& row : psx::ff7MusicTitles()) {
      if (row.id == song.akaoId) title = row.title;
    }
    check(title != nullptr && song.row.title == title,
          "id " + std::to_string(song.akaoId) + " maps to the table's title (\"" + song.row.title + "\")");
    check(song.row.sourceIndex >= 0 && static_cast<std::size_t>(song.row.sourceIndex) < scan.songs.size() &&
              scan.songs[static_cast<std::size_t>(song.row.sourceIndex)].akaoId == song.akaoId,
          "row.sourceIndex indexes this row in scan.songs");
    check(song.row.verified, "music row is marked verified (its decode was the validation)");
    check(song.row.length > 0x10, "music row reports its sequence length");
    check(song.row.address > 0, "music row reports a disc-image address");
  }

  // The carriers the rows came from: raw, gzip and LZSS must each be represented.
  std::set<psx::Ff7SequenceSource> sources;
  for (const psx::Ff7DiscSong& song : scan.songs) sources.insert(song.source);
  check(sources.count(psx::Ff7SequenceSource::AkaoDirect) == 1, "a sequence was found in a raw carrier");
  check(sources.count(psx::Ff7SequenceSource::AkaoGzip) == 1, "a sequence was found in a gzip carrier");
  check(sources.count(psx::Ff7SequenceSource::AkaoLzss) == 1, "a sequence was found in an LZSS carrier");
  check(sources.count(psx::Ff7SequenceSource::EffectStream) == 1, "the sound-effect rows carry their own source");

  // Sound-effect rows: the driver's table, the two-layer shape and the per-row expected note counts.
  const SyntheticEffects effects = syntheticEffects();
  std::size_t effectRows = 0;
  for (const psx::Ff7DiscSong& song : scan.songs) {
    if (song.row.kind != akseq::collection::SongKind::SoundEffect) continue;
    ++effectRows;
  }
  check(effectRows == 4, "4 sound-effect rows from the synthetic 0xC800 bank (rows " +
                             std::to_string(effectRows) + ")");
  check(scan.soundEffectsInFile == 4, "the bank reports its 4 occupied sound ids");
  check(scan.soundEffectsUndecodable == 0, "every effect stream wraps into a decodable sequence");
  for (std::uint16_t id = 0; id < 4; ++id) {
    const auto index = rowForEffect(scan, id);
    check(index.has_value(), "sound effect " + std::to_string(id) + " has a row");
    if (!index.has_value()) continue;
    const psx::Ff7DiscSong& song = scan.songs[*index];
    check(song.row.title == "Sound Effect " + std::to_string(id), "effect " + std::to_string(id) +
                                                                      " has its stable title (" + song.row.title +
                                                                      ")");
    check(song.source == psx::Ff7SequenceSource::EffectStream, "effect row records the EFFECT.ALL source");
    check(song.layerFileOffsets.size() == effects.layers[id], "effect " + std::to_string(id) + " reports " +
                                                                  std::to_string(effects.layers[id]) +
                                                                  " stream(s)");
    check(song.row.verified, "effect " + std::to_string(id) + " is marked verified (the wrapper decoded)");
  }
  note("scan detail: " + scan.detail);
}

void checkDecodeParity(const GeneratedDisc& disc, const FixtureProgram& fixture) {
  section("decode: the disc-assembled playback image and parity with the FF7 PSF fixture's own program");
  auto scanResult = psx::scanFf7Disc(disc.isoPath);
  if (!scanResult.ok()) {
    check(false, "scan for the decode checks succeeds");
    return;
  }
  const psx::Ff7DiscScan& scan = scanResult.value;
  const auto prelude = rowForId(scan, 96);
  check(prelude.has_value(), "the Prelude (id 96) is one of the scanned rows");
  if (!prelude.has_value()) return;

  auto decoded = psx::decodeFf7DiscSong(disc.isoPath, scan, *prelude);
  check(decoded.ok(), std::string("decoding the Prelude row succeeds (") +
                          (decoded.ok() ? "ok" : codeName(decoded.error.code)) + ")");
  if (!decoded.ok()) {
    note("decode error: " + decoded.error.detail);
    return;
  }
  const psx::Ff7DecodedSong& song = decoded.value;
  check(song.program.image.size() == kImageBytes,
        "the assembled image is the fixture's 0x1e0000 bytes (" + std::to_string(song.program.image.size()) + ")");
  check(song.program.loadVma == kLoadVma, "the assembled image's load VMA is 0x80010000");
  check(song.sequence.vma == kSlotVma, "the decoded sequence's VMA is 0x801d0000 (the PSF slot)");
  check(song.sequence.offset == 0x1C0000u, "the decoded sequence's image offset is 0x1C0000 (measured)");

  // The INSTR tables in the image are the disc's own bytes, at the measured offsets.
  bool tablesMatch = true;
  const std::array<std::pair<std::size_t, std::size_t>, 4> spans = {
      std::pair<std::size_t, std::size_t>{0x0E0000, 0x156000},
      {0x156000, 0x158000},
      {0x158000, 0x196000},
      {0x196000, 0x198000}};
  for (const auto& span : spans) {
    if (!std::equal(fixture.image.begin() + static_cast<std::ptrdiff_t>(span.first),
                    fixture.image.begin() + static_cast<std::ptrdiff_t>(span.second),
                    song.program.image.begin() + static_cast<std::ptrdiff_t>(span.first))) {
      tablesMatch = false;
    }
  }
  check(tablesMatch, "the four INSTR tables sit at the measured offsets and equal the fixture image's");

  // The sequence region is the disc's own sequence.
  const auto sequenceLength =
      static_cast<std::size_t>(0x10u + le16(song.program.image, 0x1C0000 + 6));
  check(sequenceLength <= 0x8000, "the sequence fits the 0x8000-byte PSF overlay window");
  check(std::equal(song.program.image.begin() + 0x1C0000,
                   song.program.image.begin() + static_cast<std::ptrdiff_t>(0x1C0000 + sequenceLength),
                   fixture.image.begin() + 0x1C0000),
        "the sequence's bytes in the assembled image are the fixture program's own overlay bytes");

  // PARITY: decode the fixture's flattened program directly and compare the model.
  auto direct = akseq::codec::akao::decodeAt(fixture.image, fixture.loadVma, 0x1C0000);
  check(direct.ok(), "the fixture's flattened program decodes directly");
  if (direct.ok()) {
    check(song.sequence.tracks.size() == direct.value.tracks.size(),
          "same track count as the fixture's direct decode (" + std::to_string(song.sequence.tracks.size()) +
              " vs " + std::to_string(direct.value.tracks.size()) + ")");
    check(song.sequence.noteCount == direct.value.noteCount,
          "same note count as the fixture's direct decode (" + std::to_string(song.sequence.noteCount) + " vs " +
              std::to_string(direct.value.noteCount) + ")");
    check(song.sequence.id == direct.value.id, "same AKAO id as the fixture's direct decode");
    check(akseq::codec::akao::toText(song.sequence, false) == akseq::codec::akao::toText(direct.value, false),
          "the stable per-track text is identical to the fixture's direct decode");
  }
  check(song.sequence.id == 96, "the decoded id is the Prelude's (96)");
  check(song.sequence.tracks.size() == 13, "the Prelude has 13 tracks");
  check(song.sequence.noteCount > 0, "the Prelude decodes notes");

  // THE BANK: play::AkaoBank::find succeeds on the assembled image and reads the disc's tables.
  const auto bank = akseq::play::AkaoBank::find(song.program.image);
  check(bank.has_value(), "play::AkaoBank::find succeeds on the assembled playback image");
  const auto fixtureBank = akseq::play::AkaoBank::find(fixture.image);
  check(fixtureBank.has_value(), "play::AkaoBank::find succeeds on the fixture's own flattened image");
  if (bank.has_value() && fixtureBank.has_value()) {
    check(bank->collections.size() == fixtureBank->collections.size(),
          "same bank collection count as the fixture (" + std::to_string(bank->collections.size()) + " vs " +
              std::to_string(fixtureBank->collections.size()) + ")");
    check(bank->collections.size() == 2, "the FF7 bank holds two collections (INSTR and INSTR2 / OWA choir)");
    check(bank->collections.front().articulations.size() ==
              fixtureBank->collections.front().articulations.size(),
          "same primary articulation count as the fixture (" +
              std::to_string(bank->collections.front().articulations.size()) + ")");
    check(bank->collections.front().sampleSize == fixtureBank->collections.front().sampleSize,
          "same primary sample-section size as the fixture");
  }

  // The undecodable seed must never have become a row (checked in scan), and an out-of-range index is refused.
  auto badIndex = psx::decodeFf7DiscSong(disc.isoPath, scan, scan.songs.size());
  check(!badIndex.ok() && badIndex.error.code == Code::NoSequence, "an out-of-range song index is refused");

  // SOUND EFFECTS through the same path: the two-layer stream shape and the expected notes.
  const SyntheticEffects effects = syntheticEffects();
  for (std::uint16_t id = 0; id < 4; ++id) {
    const auto index = rowForEffect(scan, id);
    if (!index.has_value()) continue;
    auto effect = psx::decodeFf7DiscSong(disc.isoPath, scan, *index);
    check(effect.ok(), "sound effect " + std::to_string(id) + " decodes through Ff7DecodedSong");
    if (!effect.ok()) {
      note("effect decode error: " + effect.error.detail);
      continue;
    }
    check(effect.value.sequence.tracks.size() == effects.layers[id], "effect " + std::to_string(id) +
                                                                         " decodes to " +
                                                                         std::to_string(effects.layers[id]) +
                                                                         " track(s)");
    check(effect.value.sequence.noteCount == effects.notes[id], "effect " + std::to_string(id) + " decodes to " +
                                                                   std::to_string(effects.notes[id]) + " note(s)");
    check(effect.value.program.image.size() == kImageBytes,
          "effect " + std::to_string(id) + " carries the same assembled playback image");
    const auto effectBank = akseq::play::AkaoBank::find(effect.value.program.image);
    check(effectBank.has_value(), "play::AkaoBank::find succeeds for effect " + std::to_string(id));
  }
  note("decode detail: " + song.detail);
}

void checkOtherDiscForms(const GeneratedDisc& disc) {
  section("raw 2352 (Mode 2 Form 1 and Mode 1) and .cue parity");
  auto isoScan = psx::scanFf7Disc(disc.isoPath);
  check(isoScan.ok(), "the 2048-byte image scans (reference for parity)");
  if (!isoScan.ok()) return;

  // The decode-parity reference text from the 2048-byte form.
  std::string referenceText;
  if (const auto prelude = rowForId(isoScan.value, 96); prelude.has_value()) {
    auto decoded = psx::decodeFf7DiscSong(disc.isoPath, isoScan.value, *prelude);
    if (decoded.ok()) referenceText = akseq::codec::akao::toText(decoded.value.sequence, false);
  }
  check(!referenceText.empty(), "the 2048-byte form's Prelude decode is available as the parity reference");

  for (const fs::path* path : {&disc.rawMode2Path, &disc.rawMode1Path}) {
    const std::string label = path->filename().string();
    auto probe = psx::probeFf7Disc(*path);
    check(probe.ok() && probe.value.format == psx::DiscImageFormat::Raw2352,
          label + " probes as a raw-2352 FF7 disc");
    auto scan = psx::scanFf7Disc(*path);
    check(scan.ok(), label + " scans");
    if (!scan.ok()) continue;
    check(musicIds(scan.value) == musicIds(isoScan.value), label + " finds the same music ids in the same order");
    check(scan.value.songs.size() == isoScan.value.songs.size(), label + " finds the same row count");
    check(scan.value.soundEffectsInFile == isoScan.value.soundEffectsInFile,
          label + " parses the same number of sound effects");
    const auto prelude = rowForId(scan.value, 96);
    if (prelude.has_value()) {
      auto decoded = psx::decodeFf7DiscSong(*path, scan.value, *prelude);
      check(decoded.ok(), label + ": the Prelude decodes");
      if (decoded.ok()) {
        check(akseq::codec::akao::toText(decoded.value.sequence, false) == referenceText,
              label + ": the decoded model is identical to the 2048-byte form's");
      }
    }
  }

  auto cueProbe = psx::probeFf7Disc(disc.cuePath);
  check(cueProbe.ok() && cueProbe.value.isFf7, "a .cue naming the first data track probes as FF7");
  check(cueProbe.ok() && cueProbe.value.format == psx::DiscImageFormat::Raw2352,
        "a .cue resolves the raw-2352 data track's sector layout");
  auto cueScan = psx::scanFf7Disc(disc.cuePath);
  check(cueScan.ok(), "a .cue scans");
  if (cueScan.ok()) check(musicIds(cueScan.value) == musicIds(isoScan.value), "a .cue scans the same music ids");
}

void checkRefusals(const fs::path& scratchDir, const FixtureProgram& fixture, const std::vector<FixtureSong>& songs) {
  section("named refusals: a non-FF7 ISO, a half-FF7 ISO, and a file that is not an image");

  // A perfectly valid ISO9660 image that is not FF7.
  std::vector<IsoSource> other;
  {
    IsoSource source;
    source.path = "README.TXT";
    const std::string text = "not a game disc\n";
    source.bytes.assign(text.begin(), text.end());
    other.push_back(std::move(source));
  }
  {
    IsoSource source;
    source.path = "SOUND/NOTES.TXT";
    const std::string text = "no INSTR tables here\n";
    source.bytes.assign(text.begin(), text.end());
    other.push_back(std::move(source));
  }
  const fs::path otherPath = scratchDir / "not-ff7.iso";
  check(writeFile(otherPath, buildIso(other)), "the non-FF7 synthetic image is written");
  auto otherProbe = psx::probeFf7Disc(otherPath);
  check(!otherProbe.ok() && otherProbe.error.code == Code::BadSignature,
        "a non-FF7 ISO is a structured BadSignature refusal");
  if (!otherProbe.ok()) {
    check(otherProbe.error.detail.find("not an FF7 disc") != std::string::npos,
          "the refusal names the reason (" + otherProbe.error.detail.substr(0, 90) + ")");
    check(otherProbe.error.detail.find("INSTR.ALL") != std::string::npos,
          "the refusal names the missing SOUND/INSTR.ALL evidence");
  }
  auto otherScan = psx::scanFf7Disc(otherPath);
  check(!otherScan.ok() && otherScan.error.code == Code::BadSignature,
        "scanning a non-FF7 ISO is a structured refusal");

  // A disc with INSTR.ALL but no INSTR.DAT: still a refusal, and it names the missing half.
  if (!songs.empty()) {
    const fs::path halfPath = scratchDir / "half-ff7.iso";
    check(writeFile(halfPath, buildIso(syntheticDiscSources(songs, fixture, false, false))),
          "the half-FF7 synthetic image is written");
    auto halfProbe = psx::probeFf7Disc(halfPath);
    check(!halfProbe.ok() && halfProbe.error.code == Code::BadSignature,
          "an FF7 image without SOUND/INSTR.DAT is refused");
    if (!halfProbe.ok()) {
      check(halfProbe.error.detail.find("INSTR.DAT") != std::string::npos,
            "the half-FF7 refusal names SOUND/INSTR.DAT");
    }
  }

  // A file that is not an ISO9660 image at all.
  const fs::path junkPath = scratchDir / "not-a-disc.bin";
  std::vector<std::uint8_t> junk(100 * 1024, 0x5A);
  check(writeFile(junkPath, junk), "the junk file is written");
  auto junkProbe = psx::probeFf7Disc(junkPath);
  check(!junkProbe.ok() && junkProbe.error.code == Code::BadSignature,
        "a file with no ISO9660 volume descriptor is a structured refusal");
  if (!junkProbe.ok()) {
    check(junkProbe.error.detail.find("not an ISO9660") != std::string::npos,
          "the junk refusal names the missing volume descriptor");
  }
  auto missing = psx::probeFf7Disc(scratchDir / "does-not-exist.iso");
  check(!missing.ok() && missing.error.code == Code::Io, "an absent file is a structured Io refusal");
}

// ===========================================================================
// Diagnostic mode: probe/scan/decode any image and print the evidence
// ===========================================================================

int diagnoseIso(const fs::path& path) {
  std::printf("FF7 disc diagnostic: %s\n\n", path.string().c_str());
  auto probe = psx::probeFf7Disc(path);
  if (!probe.ok()) {
    std::printf("probe FAILED: %s: %s\n", codeName(probe.error.code), probe.error.detail.c_str());
    return 1;
  }
  const psx::Ff7DiscScan& probed = probe.value;
  std::printf("probe: isFf7=%s format=%s bytes=%llu volume=\"%s\" boot=\"%s\" files=%zu\n", probed.isFf7 ? "yes" : "no",
              probed.format == psx::DiscImageFormat::Iso9660 ? "iso9660(2048)" : "raw2352", probed.imageBytes,
              probed.volumeLabel.c_str(), probed.bootExecutable.c_str(), probed.files.size());
  std::printf("probe detail: %s\n\n", probed.detail.c_str());

  auto scan = psx::scanFf7Disc(path);
  if (!scan.ok()) {
    std::printf("scan FAILED: %s: %s\n", codeName(scan.error.code), scan.error.detail.c_str());
    return 1;
  }
  const psx::Ff7DiscScan& result = scan.value;
  std::printf("scan: %zu rows (%zu music, %zu sound effects); sequences=%zu duplicates=%zu invalid=%zu "
              "files=%zu decompressed=%zu skipped=%zu\n",
              result.songs.size(),
              result.songs.size() - static_cast<std::size_t>(std::count_if(
                                        result.songs.begin(), result.songs.end(),
                                        [](const psx::Ff7DiscSong& song) {
                                          return song.row.kind == akseq::collection::SongKind::SoundEffect;
                                        })),
              static_cast<std::size_t>(std::count_if(result.songs.begin(), result.songs.end(),
                                                     [](const psx::Ff7DiscSong& song) {
                                                       return song.row.kind ==
                                                              akseq::collection::SongKind::SoundEffect;
                                                     })),
              result.akaoSequencesFound, result.duplicateSequences, result.invalidSequences, result.filesScanned,
              result.filesDecompressed, result.filesSkipped);
  std::printf("scan detail: %s\n\n", result.detail.c_str());

  int failures = 0;
  for (std::size_t i = 0; i < result.songs.size(); ++i) {
    const psx::Ff7DiscSong& song = result.songs[i];
    std::printf("  [%2zu] %-12s id %-3u verified=%s title=\"%s\" file=%s\n", i,
                akseq::collection::songKindId(song.row.kind), song.akaoId,
                song.row.verified ? "yes" : "no", song.row.title.c_str(),
                song.fileIndex < result.files.size() ? result.files[song.fileIndex].path.c_str() : "?");
    auto decoded = psx::decodeFf7DiscSong(path, result, i);
    if (!decoded.ok()) {
      ++failures;
      std::printf("       DECODE FAILED: %s: %s\n", codeName(decoded.error.code), decoded.error.detail.c_str());
      continue;
    }
    const auto bank = akseq::play::AkaoBank::find(decoded.value.program.image);
    std::printf("       decode: %zu tracks, %zu notes, image=%zu bytes, bank=%s (%zu collections)\n",
                decoded.value.sequence.tracks.size(), decoded.value.sequence.noteCount,
                decoded.value.program.image.size(),
                bank.has_value() ? "found" : "MISSING", bank.has_value() ? bank->collections.size() : 0);
    std::printf("       %s\n", decoded.value.detail.c_str());
  }
  std::printf("\n%s\n", failures == 0 ? "diagnostic: every row decoded" : "diagnostic: some rows did not decode");
  return failures == 0 ? 0 : 1;
}

}  // namespace

int main(int argc, char** argv) {
  std::setvbuf(stdout, nullptr, _IONBF, 0);  // a crash must leave the evidence printed, not buffered away
  for (int i = 1; i < argc; ++i) {
    if (std::string(argv[i]) == "--iso" && i + 1 < argc) {
      return diagnoseIso(fs::path(argv[i + 1]));
    }
  }

  std::printf("FF7 disc image: ISO9660 walk, identification, music + sound effects from FF7PSF/\n");
  const fs::path fixtureDir(AKSEQ_FF7PSF_DIR);
  std::error_code error;
  if (!fs::is_directory(fixtureDir, error) ||
      !fs::is_regular_file(fixtureDir / "Final Fantasy 7.psflib", error)) {
    std::printf(
        "ff7_iso: SKIPPED - the gitignored FF7PSF/ fixture set is absent (%s).\n"
        "ff7_iso: the checks build a synthetic FF7 disc from the fixture's psflib and *.minipsf programs.\n",
        fixtureDir.string().c_str());
    return 3;
  }

  // The fixture: all 90 (id, title, sequence) pairs, and the psflib's flattened program.
  std::vector<FixtureSong> songs;
  std::string why;
  std::vector<fs::path> minipsfPaths;
  for (const fs::directory_entry& entry : fs::directory_iterator(fixtureDir)) {
    if (entry.is_regular_file() && entry.path().extension() == ".minipsf") minipsfPaths.push_back(entry.path());
  }
  std::sort(minipsfPaths.begin(), minipsfPaths.end());
  note("fixture: " + std::to_string(minipsfPaths.size()) + " minipsf files under " + fixtureDir.string());
  for (const fs::path& path : minipsfPaths) {
    auto song = readMinipsfSong(path, &why);
    if (!song.has_value()) {
      std::printf("fatal: %s\n", why.c_str());
      return 1;
    }
    songs.push_back(std::move(*song));
  }
  note("fixture: " + std::to_string(songs.size()) + " songs read");
  auto fixture = fixtureProgram(fixtureDir / "101 The Prelude.minipsf", &why);
  if (!fixture.has_value()) {
    std::printf("fatal: the psflib program could not be flattened: %s\n", why.c_str());
    return 1;
  }
  note("fixture: the Prelude's flattened program is " + std::to_string(fixture->image.size()) + " bytes");
  check(fixture->image.size() == kImageBytes, "the fixture psflib flattens to the measured 0x1e0000-byte image");
  check(fixture->loadVma == kLoadVma, "the fixture psflib's flattened load VMA is 0x80010000");

  const fs::path scratchDir = argc > 1 ? fs::path(argv[1]) : fs::path("ff7-iso-scratch");
  const bool scratchExisted = fs::exists(scratchDir);
  note("building the synthetic disc in " + scratchDir.string());
  auto disc = generateDisc(scratchDir, songs, *fixture, &why);
  if (!disc.has_value()) {
    std::printf("fatal: the synthetic disc could not be built: %s\n", why.c_str());
    return 1;
  }
  note("synthetic disc written");

  checkTitleTable(songs);
  checkIdentification(*disc, *fixture);
  checkScan(*disc, *fixture);
  checkDecodeParity(*disc, *fixture);
  checkOtherDiscForms(*disc);
  checkRefusals(scratchDir, *fixture, songs);

  // Leave no scratch fixtures behind. Only delete the directory when THIS run created it: if the caller passed
  // a directory that already existed, it may hold their own files, so only the files this test writes go.
  std::error_code cleanupError;
  if (!scratchExisted) {
    fs::remove_all(scratchDir, cleanupError);
  } else {
    for (const char* name : {"ff7-synthetic.iso", "ff7-synthetic-mode2.bin", "ff7-synthetic-mode1.bin",
                             "ff7-synthetic.cue", "not-ff7.iso", "half-ff7.iso", "not-a-disc.bin"}) {
      fs::remove(scratchDir / name, cleanupError);
    }
  }

  std::printf("\n%d checks, %d failure%s\n", g_checks, g_failures, g_failures == 1 ? "" : "s");
  if (g_failures == 0) {
    std::printf("ff7_iso: PASS\n");
    return 0;
  }
  std::printf("ff7_iso: FAIL\n");
  return 1;
}
