// PlayStation disc stream detection (codec/psx/disc_streams.h, 2026-11-15, docs/201).
//
// THREE PARTS:
//   1. a fixture-free synthetic ISO9660 image carrying one stream of every family -- an AKAO V1_0
//      sequence inside a file, an AKAO V3.x block OUTSIDE every file extent (the Chrono Cross shape), a
//      TOSE SNTp overlay, and a complete Sony SEQ+VAB pack -- so the scanner, its gap walk and its family
//      classification are proven without any disc in the tree;
//   2. the FF7 LZSS carrier regression, also fixture-free: a disc that identifies as FF7 whose music sits
//      in `u32 size + LZSS stream + trailing data` (the retail `FIELD/*.DAT` shape). The old
//      90%-consumed rule rejected exactly this shape and cost the retail disc 75 of its 87 songs;
//   3. fixture-backed measurements of the three retail discs (`FF7PSF/disc`, `CCPSX`, `CTPSX/iso`), each
//      skipped when the file is absent: FF7 must list its full soundtrack, Chrono Cross must report its
//      AKAO V3 streams instead of being refused, and Chrono Trigger must keep its SNTp overlays.
#include "akseq/codec/psx/disc_image.h"
#include "akseq/codec/psx/disc_streams.h"
#include "akseq/codec/psx/ff7_iso.h"
#include "akseq/codec/psx/sntp_iso.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace fs = std::filesystem;

namespace {

int g_checks = 0;
int g_failures = 0;

void check(bool condition, const std::string& what) {
  ++g_checks;
  if (condition) {
    std::printf("PASS %s\n", what.c_str());
  } else {
    ++g_failures;
    std::printf("FAIL %s\n", what.c_str());
  }
}

void say(const std::string& text) { std::printf("\n%s\n", text.c_str()); }

// ---------------------------------------------------------------------------------------------------
// Little-endian writers
// ---------------------------------------------------------------------------------------------------

void putLe16(std::vector<std::uint8_t>& bytes, std::size_t at, std::uint16_t value) {
  bytes[at] = static_cast<std::uint8_t>(value & 0xFF);
  bytes[at + 1] = static_cast<std::uint8_t>(value >> 8);
}

void putLe32(std::vector<std::uint8_t>& bytes, std::size_t at, std::uint32_t value) {
  for (int i = 0; i < 4; ++i) {
    bytes[at + static_cast<std::size_t>(i)] =
        static_cast<std::uint8_t>((value >> (8 * i)) & 0xFF);
  }
}

void putBe16(std::vector<std::uint8_t>& bytes, std::size_t at, std::uint16_t value) {
  bytes[at] = static_cast<std::uint8_t>(value >> 8);
  bytes[at + 1] = static_cast<std::uint8_t>(value & 0xFF);
}

void putBe24(std::vector<std::uint8_t>& bytes, std::size_t at, std::uint32_t value) {
  bytes[at] = static_cast<std::uint8_t>((value >> 16) & 0xFF);
  bytes[at + 1] = static_cast<std::uint8_t>((value >> 8) & 0xFF);
  bytes[at + 2] = static_cast<std::uint8_t>(value & 0xFF);
}

void putBe32(std::vector<std::uint8_t>& bytes, std::size_t at, std::uint32_t value) {
  for (int i = 0; i < 4; ++i) {
    bytes[at + static_cast<std::size_t>(i)] =
        static_cast<std::uint8_t>((value >> (24 - 8 * i)) & 0xFF);
  }
}

void putMagic(std::vector<std::uint8_t>& bytes, std::size_t at, const char* magic) {
  std::memcpy(bytes.data() + at, magic, 4);
}

// ---------------------------------------------------------------------------------------------------
// A minimal ISO9660 image: PVD at LBA 16, the root directory at LBA 17, one sector per subdirectory,
// an optional gap sector (bytes outside every file extent) and the files after it. The walker in
// disc_image.cpp reads exactly this (primary volume descriptor, root record, directory records); path
// tables are not consulted, so none are written.
// ---------------------------------------------------------------------------------------------------

struct IsoSource {
  std::string name;  // "BGM.BIN" or "SOUND/INSTR.ALL"; upper case, 8.3
  std::vector<std::uint8_t> bytes;
};

std::size_t isoDirectoryRecord(std::vector<std::uint8_t>& out, std::size_t at, std::uint32_t extent,
                               std::uint32_t size, std::uint8_t flags, const std::string& name) {
  const std::size_t nameBytes = name.size();
  std::size_t recordBytes = 33 + nameBytes;
  if (recordBytes % 2 != 0) ++recordBytes;
  std::memset(out.data() + at, 0, recordBytes);
  out[at + 0] = static_cast<std::uint8_t>(recordBytes);
  out[at + 1] = 0;  // extended attribute length
  putLe32(out, at + 2, extent);
  putLe32(out, at + 10, size);
  out[at + 25] = flags;
  putLe16(out, at + 28, 1);  // volume sequence number
  out[at + 32] = static_cast<std::uint8_t>(nameBytes);
  std::memcpy(out.data() + at + 33, name.data(), nameBytes);
  return recordBytes;
}

std::string isoFileName(const std::string& path) {
  std::string name = path;
  const std::size_t slash = name.find_last_of('/');
  if (slash != std::string::npos) name = name.substr(slash + 1);
  return name + ";1";
}

std::vector<std::uint8_t> buildIso(const std::string& label, const std::vector<IsoSource>& files,
                                   const std::vector<std::uint8_t>& gapBytes) {
  constexpr std::uint32_t kSector = 2048;
  // Group the files by directory ("" is the root; one level of subdirectory is enough for a PSX disc
  // and for SOUND/INSTR.*).
  std::vector<std::pair<std::string, std::vector<std::size_t>>> groups;  // dir -> file indices
  const auto groupFor = [&](const std::string& dir) -> std::vector<std::size_t>& {
    for (auto& [name, indices] : groups) {
      if (name == dir) return indices;
    }
    groups.emplace_back(dir, std::vector<std::size_t>{});
    return groups.back().second;
  };
  for (std::size_t i = 0; i < files.size(); ++i) {
    const std::string& path = files[i].name;
    const std::size_t slash = path.find_last_of('/');
    groupFor(slash == std::string::npos ? std::string() : path.substr(0, slash)).push_back(i);
  }
  std::vector<std::pair<std::string, std::vector<std::size_t>>> dirs;  // subdirectories only
  for (auto& group : groups) {
    if (!group.first.empty()) dirs.push_back(group);
  }

  // Sector assignment: 16 PVD, 17 root, one sector per subdirectory, the gap, then the files.
  std::map<std::string, std::uint32_t> dirSector;
  std::uint32_t next = 18;
  for (const auto& [name, indices] : dirs) {
    (void)indices;
    dirSector[name] = next++;
  }
  std::vector<std::uint32_t> extents(files.size(), next);
  for (std::size_t i = 0; i < files.size(); ++i) {
    extents[i] = next;
    next += static_cast<std::uint32_t>((files[i].bytes.size() + kSector - 1) / kSector);
  }
  std::uint32_t gapSector = 0;
  if (!gapBytes.empty()) {
    gapSector = next;
    next += static_cast<std::uint32_t>((gapBytes.size() + kSector - 1) / kSector);
  }
  const std::uint32_t totalSectors = std::max<std::uint32_t>(next, 24);
  std::vector<std::uint8_t> image(static_cast<std::size_t>(totalSectors) * kSector, 0);

  // Primary volume descriptor.
  const std::size_t pvd = 16u * kSector;
  image[pvd + 0] = 1;
  std::memcpy(image.data() + pvd + 1, "CD001", 5);
  image[pvd + 6] = 1;
  const std::string paddedLabel = (label + std::string(32, ' ')).substr(0, 32);
  std::memcpy(image.data() + pvd + 40, paddedLabel.data(), 32);
  putLe32(image, pvd + 80, totalSectors);
  putLe16(image, pvd + 120, 1);
  putLe16(image, pvd + 124, 1);
  putLe16(image, pvd + 128, 2048);
  putLe32(image, pvd + 132, kSector);
  isoDirectoryRecord(image, pvd + 156, 17, kSector, 0x02, std::string(1, '\0'));
  image[pvd + 881] = 1;

  const auto writeDirectory = [&](std::vector<std::uint8_t>& sectorBytes, std::uint32_t selfExtent,
                                  const std::string& dir) {
    std::size_t at = 0;
    at += isoDirectoryRecord(sectorBytes, at, selfExtent, kSector, 0x02, std::string(1, '\0'));
    at += isoDirectoryRecord(sectorBytes, at, 17, kSector, 0x02, std::string(1, '\1'));
    if (dir.empty()) {
      for (const auto& [name, indices] : dirs) {
        (void)indices;
        at += isoDirectoryRecord(sectorBytes, at, dirSector[name], kSector, 0x02, name);
      }
    }
    for (const auto& [groupName, indices] : groups) {
      if (groupName != dir) continue;
      for (const std::size_t index : indices) {
        at += isoDirectoryRecord(sectorBytes, at, extents[index],
                                 static_cast<std::uint32_t>(files[index].bytes.size()), 0x00,
                                 isoFileName(files[index].name));
      }
    }
  };

  std::vector<std::uint8_t> root(kSector, 0);
  writeDirectory(root, 17, std::string());
  std::copy(root.begin(), root.end(), image.begin() + 17 * kSector);
  for (const auto& [name, indices] : dirs) {
    (void)indices;
    std::vector<std::uint8_t> sectorBytes(kSector, 0);
    writeDirectory(sectorBytes, dirSector[name], name);
    std::copy(sectorBytes.begin(), sectorBytes.end(),
              image.begin() + static_cast<std::ptrdiff_t>(dirSector[name]) * kSector);
  }
  for (std::size_t i = 0; i < files.size(); ++i) {
    std::copy(files[i].bytes.begin(), files[i].bytes.end(),
              image.begin() + static_cast<std::ptrdiff_t>(extents[i]) * kSector);
  }
  if (!gapBytes.empty()) {
    std::copy(gapBytes.begin(), gapBytes.end(),
              image.begin() + static_cast<std::ptrdiff_t>(gapSector) * kSector);
  }
  return image;
}

// ---------------------------------------------------------------------------------------------------
// Synthetic streams
// ---------------------------------------------------------------------------------------------------

// A VERSION_1_0 sequence: header, one relative pointer per track, then the track bytes (the layout in
// docs/02 2.16 and tests/akao_encode.cpp). Track bytes `A5 04 00 A0` are octave 4, note 0, End.
std::vector<std::uint8_t> buildAkaoV1(std::uint16_t id, std::vector<std::uint8_t> track) {
  const std::uint32_t dataStart = 0x14 + 2;  // one track: the pointer table is one entry
  std::vector<std::uint8_t> image(dataStart, 0);
  putMagic(image, 0, "AKAO");
  putLe16(image, 4, id);
  putLe16(image, 8, 0);     // reverb
  putLe32(image, 0x10, 1u);  // one track
  putLe16(image, 0x14, 0);   // track 0's data starts at 0x16
  image.insert(image.end(), track.begin(), track.end());
  putLe16(image, 6, static_cast<std::uint16_t>(image.size() - 0x10));
  return image;
}

// A VERSION_3_x block: `AKAO`, a block size that covers the header + instr table, a non-empty track mask
// at +0x20 and an `instrRel` at +0x30 that lands inside the block (the FF9 / Chrono Cross shape).
std::vector<std::uint8_t> buildAkaoV3(std::uint16_t id) {
  std::vector<std::uint8_t> block(0x120, 0);
  putMagic(block, 0, "AKAO");
  putLe16(block, 4, id);
  putLe16(block, 6, static_cast<std::uint16_t>(block.size() - 4));  // end = start + 4 + size
  putLe16(block, 8, 4);
  putLe32(block, 0x20, 0x00000003u);
  putLe32(block, 0x30, 0x10u);
  return block;
}

// A TOSE SNTp overlay: descriptor {u32 2, u32 0x0C, u32 seq_off} + `SNTp` bank + a 0x22 sequence header,
// the predicate in sntp_iso.cpp:82-107.
std::vector<std::uint8_t> buildSntpOverlay() {
  constexpr std::size_t kSeqOffset = 0x40;
  std::vector<std::uint8_t> overlay(kSeqOffset + 0x40, 0);
  putLe32(overlay, 0, 2);
  putLe32(overlay, 4, 0x0C);
  putLe32(overlay, 8, static_cast<std::uint32_t>(kSeqOffset));
  putMagic(overlay, 12, "SNTp");
  putLe32(overlay, 16, 0x100);   // bank size
  putLe16(overlay, 20, 1);       // one record
  putLe16(overlay, 22, 0x0108);  // volume 1, table length 8
  putLe16(overlay, 0x2C, 0);     // the sample table's entry 0
  overlay[kSeqOffset + 0] = 0x22;
  overlay[kSeqOffset + 1] = 0x30;  // 48 ppqn
  overlay[kSeqOffset + 2] = 0x08;  // tempo
  overlay[kSeqOffset + 3] = 1;     // one track
  overlay[kSeqOffset + 8] = 0xA0;  // finish channel
  return overlay;
}

// A complete Sony VAB (tables AND sample bodies) whose `total_size` lands on its `pQES`, i.e. the FF1
// Origins shape that is self-contained (tests/ps1seq_import.cpp builds the same one).
void buildVabHeader(std::vector<std::uint8_t>& bytes, std::size_t vab, std::uint32_t totalSize,
                    std::uint16_t programs, std::uint16_t tones, std::uint16_t vags) {
  putMagic(bytes, vab, "pBAV");
  putLe32(bytes, vab + 4, 7);
  putLe32(bytes, vab + 8, 0);
  putLe32(bytes, vab + 0x0C, totalSize);
  putLe16(bytes, vab + 0x10, 0xEEEE);
  putLe16(bytes, vab + 0x12, programs);
  putLe16(bytes, vab + 0x14, tones);
  putLe16(bytes, vab + 0x16, vags);
  bytes[vab + 0x18] = 100;
  bytes[vab + 0x19] = 64;
  putLe32(bytes, vab + 0x1C, 0xFFFFFFFF);
}

std::vector<std::uint8_t> buildSonyFf1Pack() {
  constexpr std::size_t kVab = 0x10;
  constexpr std::size_t kTables = 0x20 + 0x800 + 512 + 512;  // ps = 1: 0x1020
  constexpr std::size_t kSampleBytes = 32;
  constexpr std::size_t kTotal = kTables + kSampleBytes;  // 0x1040
  const std::size_t seq = kVab + kTotal;
  const std::vector<std::uint8_t> events = {
      0x00, 0x90, 0x3C, 0x64,        // note on
      0x83, 0x60, 0x90, 0x3C, 0x00,  // note off at tick 480
      0x00, 0xFF, 0x2F,              // end of sequence
  };
  std::vector<std::uint8_t> pack(seq + 0x0F + events.size(), 0);
  buildVabHeader(pack, kVab, static_cast<std::uint32_t>(kTotal), 1, 1, 1);
  pack[kVab + 0x20 + 0] = 1;    // one tone
  pack[kVab + 0x20 + 1] = 100;  // mvol
  pack[kVab + 0x20 + 4] = 64;   // mpan
  const std::size_t tone = kVab + 0x820;
  pack[tone + 1] = 4;    // mode: reverb
  pack[tone + 2] = 127;  // vol
  pack[tone + 3] = 40;   // pan
  pack[tone + 4] = 62;   // center
  pack[tone + 7] = 127;  // key high
  pack[tone + 12] = 2;   // pbmin
  pack[tone + 13] = 12;  // pbmax
  putLe16(pack, tone + 16, 0x80FF);
  putLe16(pack, tone + 18, 0x5FC7);
  putLe16(pack, tone + 22, 1);  // VAG 1
  putLe16(pack, kVab + 0x820 + 512 + 2, 4);
  pack[kVab + 0x820 + 512 + 512 + 1] = 0x01;  // END, one shot
  putMagic(pack, seq, "pQES");
  putBe32(pack, seq + 4, 1);
  putBe16(pack, seq + 8, 480);
  putBe24(pack, seq + 0x0A, 500000);
  pack[seq + 0x0D] = 1;
  pack[seq + 0x0E] = 4;
  std::copy(events.begin(), events.end(), pack.begin() + static_cast<std::ptrdiff_t>(seq + 0x0F));
  return pack;
}

// A file carrier shaped like a retail FF7 `FIELD/*.DAT`: `u32 uncompressed size`, an all-literal LZSS
// stream, then data that is NOT part of the stream. The old 90%-consumed rule rejected this exact
// shape; the content rule in `decompressedPayload` accepts it because the payload holds an AKAO header.
std::vector<std::uint8_t> buildLzssCarrier(const std::vector<std::uint8_t>& payload,
                                           std::size_t trailerBytes) {
  std::vector<std::uint8_t> out(4, 0);
  for (std::size_t at = 0; at < payload.size();) {
    std::uint8_t control = 0;
    const std::size_t chunk = std::min<std::size_t>(8, payload.size() - at);
    for (std::size_t i = 0; i < chunk; ++i) control |= static_cast<std::uint8_t>(1u << i);
    out.push_back(control);
    out.insert(out.end(), payload.begin() + static_cast<std::ptrdiff_t>(at),
               payload.begin() + static_cast<std::ptrdiff_t>(at + chunk));
    at += chunk;
  }
  putLe32(out, 0, static_cast<std::uint32_t>(payload.size()));
  for (std::size_t i = 0; i < trailerBytes; ++i) {
    out.push_back(static_cast<std::uint8_t>((i * 167u + 13u) & 0xFFu));
  }
  return out;
}

// The four SOUND files an FF7 disc identification needs, in the shape ff7_iso.cpp:199-239 validates:
// INSTR.ALL is a collection header (SPU destination 0x1010, 0x2000 sample bytes) plus its body, and
// INSTR.DAT's first 64-byte articulation starts at the same SPU address.
struct Ff7SoundFiles {
  std::vector<std::uint8_t> instrAll;
  std::vector<std::uint8_t> instrDat;
};

Ff7SoundFiles buildFf7SoundFiles() {
  Ff7SoundFiles files;
  files.instrAll.assign(0x10 + 0x2000, 0);
  putLe32(files.instrAll, 0, 0x1010);
  putLe32(files.instrAll, 4, 0x2000);
  files.instrDat.assign(93u * 0x40u, 0);
  putLe32(files.instrDat, 0, 0x1010);  // first articulation's SPU start
  putLe32(files.instrDat, 4, 0x1010);  // loop
  return files;
}

bool writeFile(const fs::path& path, const std::vector<std::uint8_t>& bytes) {
  std::ofstream out(path, std::ios::binary);
  if (!out) return false;
  out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
  return static_cast<bool>(out);
}

// ---------------------------------------------------------------------------------------------------
// 1. The synthetic disc
// ---------------------------------------------------------------------------------------------------

void checkSyntheticDisc(const fs::path& scratch) {
  say("[synthetic] every family is found, in files and outside them");

  const std::vector<std::uint8_t> akaoV1InFile = buildAkaoV1(42, {0xA5, 0x04, 0x00, 0xA0});
  const std::vector<std::uint8_t> akaoV3InGap = buildAkaoV3(7);
  std::vector<IsoSource> files;
  files.push_back({"BGM.BIN", akaoV1InFile});
  files.push_back({"SNTP.BIN", buildSntpOverlay()});
  files.push_back({"PACK.BIN", buildSonyFf1Pack()});
  const std::vector<std::uint8_t> image = buildIso("STREAMTEST", files, akaoV3InGap);
  check(!image.empty(), "the synthetic ISO is built");
  const fs::path isoPath = scratch / "streams.iso";
  check(writeFile(isoPath, image),
        "the synthetic ISO is written (" + std::to_string(image.size()) + " B)");

  auto scanned = akseq::codec::psx::scanDiscStreams(isoPath);
  if (!scanned.ok()) {
    check(false, "the synthetic disc scans: " + std::string(akseq::base::codeName(scanned.error.code)) +
                     ": " + scanned.error.detail);
    return;
  }
  const auto& scan = scanned.value;
  std::printf("detail: %s\n", scan.detail.c_str());
  check(scan.volumeLabel == "STREAMTEST", "the volume label is read (" + scan.volumeLabel + ")");
  check(scan.fileCount == 3, "three ISO9660 files are walked (" + std::to_string(scan.fileCount) + ")");
  check(scan.akaoV1Count >= 1,
        "an AKAO V1_0 stream is found in a file (" + std::to_string(scan.akaoV1Count) + ")");
  check(scan.akaoV3Count == 1, "an AKAO V3.x stream is found OUTSIDE every file extent (" +
                                   std::to_string(scan.akaoV3Count) + ")");
  check(scan.sntpCount == 1, "an SNTp overlay is found (" + std::to_string(scan.sntpCount) + ")");
  check(scan.sonyCount == 1, "a Sony SEQ+VAB pack is found (" + std::to_string(scan.sonyCount) + ")");

  const akseq::codec::psx::DiscStream* v1 = nullptr;
  const akseq::codec::psx::DiscStream* v3 = nullptr;
  const akseq::codec::psx::DiscStream* sony = nullptr;
  const akseq::codec::psx::DiscStream* sntp = nullptr;
  for (const auto& stream : scan.streams) {
    if (stream.family == akseq::codec::psx::DiscStreamFamily::AkaoV1) v1 = &stream;
    if (stream.family == akseq::codec::psx::DiscStreamFamily::AkaoV3) v3 = &stream;
    if (stream.family == akseq::codec::psx::DiscStreamFamily::SonySeqVab) sony = &stream;
    if (stream.family == akseq::codec::psx::DiscStreamFamily::ToseSntp) sntp = &stream;
  }
  check(v1 != nullptr && v1->id == 42 && v1->carrier == "BGM.BIN",
        "the V1_0 stream carries its header id and its ISO carrier");
  check(v3 != nullptr && v3->carrier.empty(),
        "the V3.x stream is reported outside the tree (empty carrier)");
  check(sony != nullptr && sony->playable,
        "the Sony FF1-shape pack is reported playable (its samples are inside the pack)");
  check(sntp != nullptr && sntp->carrier == "SNTP.BIN", "the SNTp overlay carries its ISO carrier");
}

// ---------------------------------------------------------------------------------------------------
// 2. The FF7 LZSS carrier regression (fixture-free: the SOUND files are synthesised)
// ---------------------------------------------------------------------------------------------------

void checkLzssTrailerCarrier(const fs::path& scratch) {
  say("[lzss] a carrier with data after its stream is decompressed (the retail FF7 .DAT shape)");

  const std::vector<std::uint8_t> sequence = buildAkaoV1(9, {0xA5, 0x04, 0x00, 0xA0});
  // `decompressLzssPayload` rejects a declared size below 0x800, so the carrier's payload is padded the
  // way a real `.DAT` section is: the sequence first, then zeros.
  std::vector<std::uint8_t> payload = sequence;
  payload.resize(0x800, 0);
  const std::vector<std::uint8_t> carrier = buildLzssCarrier(payload, /*trailerBytes=*/2048);
  const Ff7SoundFiles sound = buildFf7SoundFiles();
  std::vector<IsoSource> files;
  files.push_back({"SOUND/INSTR.ALL", sound.instrAll});
  files.push_back({"SOUND/INSTR.DAT", sound.instrDat});
  files.push_back({"FIELD.DAT", carrier});
  const std::vector<std::uint8_t> image = buildIso("LZSSTEST", files, {});
  const fs::path isoPath = scratch / "lzss-trailer.iso";
  check(writeFile(isoPath, image), "the LZSS-trailer ISO is written");

  auto probe = akseq::codec::psx::probeFf7Disc(isoPath);
  check(probe.ok(), probe.ok() ? "the synthetic disc identifies as FF7"
                               : "the synthetic disc identifies as FF7 (" +
                                     std::string(akseq::base::codeName(probe.error.code)) + ": " +
                                     probe.error.detail + ")");
  auto scan = akseq::codec::psx::scanFf7Disc(isoPath);
  if (!scan.ok()) {
    check(false, "the FF7 scan runs: " + std::string(akseq::base::codeName(scan.error.code)) + ": " +
                     scan.error.detail);
    return;
  }
  std::size_t music = 0;
  for (const auto& song : scan.value.songs) {
    if (song.row.kind != akseq::collection::SongKind::SoundEffect) ++music;
  }
  std::printf("walked %zu files, %zu decompressed, %zu sequences; %zu music\n", scan.value.filesScanned,
              scan.value.filesDecompressed, scan.value.akaoSequencesFound, music);
  check(scan.value.filesDecompressed >= 1,
        "the LZSS carrier was decompressed (filesDecompressed " +
            std::to_string(scan.value.filesDecompressed) + ")");
  check(music == 1, "its sequence is listed (music rows " + std::to_string(music) + ")");
  check(!scan.value.songs.empty() && scan.value.songs[0].source ==
                                         akseq::codec::psx::Ff7SequenceSource::AkaoLzss,
        "the row's source is the LZSS carrier");
  check(scan.value.invalidSequences == 0, "nothing was rejected as invalid (" +
                                              std::to_string(scan.value.invalidSequences) + ")");
}

// ---------------------------------------------------------------------------------------------------
// 3. The retail discs
// ---------------------------------------------------------------------------------------------------

void checkFf7Retail(const fs::path& discPath) {
  say("[retail] FF7 Japan Disc 1: the full soundtrack is listed again");
  auto scan = akseq::codec::psx::scanFf7Disc(discPath);
  if (!scan.ok()) {
    check(false, "the FF7 disc scans: " + std::string(akseq::base::codeName(scan.error.code)) + ": " +
                     scan.error.detail);
    return;
  }
  std::size_t music = 0;
  std::size_t effects = 0;
  for (const auto& song : scan.value.songs) {
    if (song.row.kind == akseq::collection::SongKind::SoundEffect) {
      ++effects;
    } else {
      ++music;
    }
  }
  std::printf("walked %zu files, %zu decompressed carriers, %zu sequences, %zu invalid; %zu music, %zu effects\n",
              scan.value.filesScanned, scan.value.filesDecompressed, scan.value.akaoSequencesFound,
              scan.value.invalidSequences, music, effects);
  // MEASURED 2026-11-15: 12 music rows with the old 90%-consumed rule, 87 with the content rule (the
  // PSF title table has 90 entries). The bar is the order of magnitude: a regression lists 12.
  check(music >= 80, "the retail disc lists its full soundtrack (" + std::to_string(music) + " music rows)");
  check(scan.value.invalidSequences == 0, "no structurally valid sequence failed to decode (" +
                                              std::to_string(scan.value.invalidSequences) + ")");
  check(effects >= 700, "the sound-effect catalogue is unchanged (" + std::to_string(effects) + " rows)");
}

void checkChronoCrossRetail(const fs::path& discPath) {
  say("[retail] Chrono Cross USA Disc 1: AKAO V3 streams are detected instead of refused");
  auto probe = akseq::codec::psx::probeFf7Disc(discPath);
  check(!probe.ok(), "the FF7 probe still refuses the disc by name (as the router expects)");
  auto scanned = akseq::codec::psx::scanDiscStreams(discPath);
  if (!scanned.ok()) {
    check(false, "the Chrono Cross disc scans: " +
                     std::string(akseq::base::codeName(scanned.error.code)) + ": " + scanned.error.detail);
    return;
  }
  const auto& scan = scanned.value;
  std::printf("detail: %s\n", scan.detail.c_str());
  check(scan.fileCount == 2, "its ISO9660 tree holds two files (" + std::to_string(scan.fileCount) + ")");
  check(scan.akaoV3Count >= 50, "the disc's AKAO V3.x streams are found outside the tree (" +
                                    std::to_string(scan.akaoV3Count) + ")");
  check(scan.rawBytes > 0, "the raw-space walk read the image's user data (" +
                               std::to_string(scan.rawBytes) + " B)");
  bool hasV3Row = false;
  for (const auto& stream : scan.streams) {
    hasV3Row = hasV3Row ||
               (stream.family == akseq::codec::psx::DiscStreamFamily::AkaoV3 && stream.id != 0);
  }
  check(hasV3Row, "at least one V3.x row carries its header id");
}

void checkChronoTriggerRetail(const fs::path& discPath) {
  say("[retail] Chrono Trigger Japan: the SNTp family is unchanged");
  auto scanned = akseq::codec::psx::scanDiscStreams(discPath);
  if (!scanned.ok()) {
    check(false, "the Chrono Trigger disc scans: " +
                     std::string(akseq::base::codeName(scanned.error.code)) + ": " + scanned.error.detail);
    return;
  }
  std::printf("detail: %s\n", scanned.value.detail.c_str());
  check(scanned.value.sntpCount >= 100,
        "the SNTp overlays are found (" + std::to_string(scanned.value.sntpCount) + ")");
  auto full = akseq::codec::psx::scanSntpDisc(discPath);
  check(full.ok() && !full.value.songs.empty(),
        "the SNTp scanner still lists its catalogue (" +
            std::to_string(full.ok() ? full.value.songs.size() : 0) + " songs)");
}

}  // namespace

int main(int argc, char** argv) {
  const fs::path scratch = argc > 1 ? fs::path(argv[1]) : fs::path("psx-disc-streams-scratch");
  std::error_code error;
  fs::create_directories(scratch, error);

  checkSyntheticDisc(scratch);
  checkLzssTrailerCarrier(scratch);

#ifdef AKSEQ_FF7_DISC_DIR
  {
    const fs::path discPath(AKSEQ_FF7_DISC_DIR "/Final Fantasy VII (Japan) (Disc 1).bin");
    if (fs::exists(discPath)) {
      checkFf7Retail(discPath);
    } else {
      say("[retail] SKIP: FF7PSF/disc/Final Fantasy VII (Japan) (Disc 1).bin is absent");
    }
  }
#endif
#ifdef AKSEQ_CCPSX_DIR
  {
    const fs::path discPath(AKSEQ_CCPSX_DIR "/Chrono Cross (USA) (Disc 1).bin");
    if (fs::exists(discPath)) {
      checkChronoCrossRetail(discPath);
    } else {
      say("[retail] SKIP: CCPSX/Chrono Cross (USA) (Disc 1).bin is absent");
    }
  }
#endif
#ifdef AKSEQ_CTPSX_ISO_DIR
  {
    const fs::path discPath(AKSEQ_CTPSX_ISO_DIR "/Chrono Trigger (Japan).bin");
    if (fs::exists(discPath)) {
      checkChronoTriggerRetail(discPath);
    } else {
      say("[retail] SKIP: CTPSX/iso/Chrono Trigger (Japan).bin is absent");
    }
  }
#endif

  std::printf("\n%d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
