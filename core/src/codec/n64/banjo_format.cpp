// Akao Sequencer — Banjo-Kazooie (Nintendo 64): the asset table, the bank files and the effects chain.
// See `banjo.h` for the measured layouts and the laws these parses serve.

#include "akseq/codec/n64/banjo.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include <zlib.h>

namespace akseq::codec::n64 {
namespace {

template <class T>
Result<T> fail(Code code, std::string detail, std::uint64_t offset = 0) {
  Result<T> result;
  result.error = Error{code, std::move(detail), offset};
  return result;
}

std::string hex(std::uint64_t value) {
  std::string text = "0x";
  const char* digits = "0123456789ABCDEF";
  bool started = false;
  for (int shift = 60; shift >= 0; shift -= 4) {
    const int digit = static_cast<int>((value >> shift) & 0xF);
    if (digit != 0 || started || shift == 0) {
      text.push_back(digits[digit]);
      started = true;
    }
  }
  return text;
}

[[nodiscard]] bool readU16(std::span<const std::uint8_t> bytes, std::uint64_t at, int* out) noexcept {
  if (at + 2 > bytes.size()) return false;
  const auto* p = bytes.data() + at;
  *out = (static_cast<int>(p[0]) << 8) | static_cast<int>(p[1]);
  return true;
}

[[nodiscard]] bool readI16(std::span<const std::uint8_t> bytes, std::uint64_t at, int* out) noexcept {
  int raw = 0;
  if (!readU16(bytes, at, &raw)) return false;
  *out = raw >= 0x8000 ? raw - 0x10000 : raw;
  return true;
}

[[nodiscard]] bool readU32(std::span<const std::uint8_t> bytes, std::uint64_t at, std::uint32_t* out) noexcept {
  if (at + 4 > bytes.size()) return false;
  const auto* p = bytes.data() + at;
  *out = (static_cast<std::uint32_t>(p[0]) << 24) | (static_cast<std::uint32_t>(p[1]) << 16) |
         (static_cast<std::uint32_t>(p[2]) << 8) | static_cast<std::uint32_t>(p[3]);
  return true;
}

[[nodiscard]] bool readI32(std::span<const std::uint8_t> bytes, std::uint64_t at, std::int32_t* out) noexcept {
  std::uint32_t raw = 0;
  if (!readU32(bytes, at, &raw)) return false;
  *out = static_cast<std::int32_t>(raw);
  return true;
}

// The decomp's `musicTrackInfo` order (`src/core1/code_11AC0.c`): the game's own track ids, one per
// music asset. 175 entries; the songs use ids 0..172 (`COMUSIC_NUM_TRACKS` = 0xAD).
constexpr std::array<const char*, 175> kMusicNames{
    "Blank",
    "Scrap",
    "Jungle 2",
    "Snow 2",
    "Bells",
    "Beach",
    "Swamp",
    "Crab Cave",
    "Title",
    "Notes",
    "Jinjo",
    "Feather",
    "Egg",
    "Jigpiece",
    "Sky",
    "Spooky",
    "Training",
    "Lighthouse",
    "Crab",
    "Shell",
    "Feather Inv",
    "Extra life",
    "Honeycomb",
    "Empty honey piece",
    "Extra honey",
    "Mystery",
    "You lose",
    "Termite nest",
    "Outside whale",
    "Spell",
    "Witch House",
    "In whale",
    "Desert",
    "In spooky",
    "Grave",
    "Church",
    "Sphinx",
    "Invulnerabilty",
    "Collapse",
    "Snake",
    "Sandcastle",
    "Summer",
    "Winter",
    "Right",
    "Wrong",
    "Achieve",
    "Autumn",
    "Default forest",
    "5 Jinjos",
    "Game over",
    "Nintendo",
    "Ship",
    "Shark",
    "Ship inside",
    "100 Notes",
    "Door Open",
    "Organ sequence",
    "Advent",
    "Slalom",
    "Race win",
    "Race lose",
    "Jigsaw magic",
    "Oh dear",
    "Up",
    "Down",
    "Shamen Hut",
    "Jig 10",
    "Carpet",
    "Squirrel",
    "Hornet",
    "Treetop",
    "Turtle Shell",
    "House Summer",
    "House Autumn",
    "Out Buildings",
    "Hornet 2",
    "Cabins",
    "Rain",
    "Jigsaw Open",
    "Jigsaw Close",
    "Witch 1",
    "Witch 2",
    "Witch 3",
    "Witch 4",
    "Witch 5",
    "Mr Vile",
    "Bridge",
    "Turbo Talon Trot",
    "Long legs",
    "Witch 6",
    "Boggy sad",
    "Boggy happy",
    "Quit",
    "Witch 7",
    "Witch 8",
    "Spring",
    "Squirrel attic",
    "Lights",
    "Box",
    "Witch 9",
    "Open up",
    "Puzzle complete",
    "Xmas tree",
    "Puzzle in",
    "Lite tune",
    "Open extra",
    "Ouija",
    "Wozza",
    "Intro",
    "Gnawty",
    "Banjo's Pad",
    "Pause",
    "Cesspit",
    "Quiz",
    "Frog",
    "GameBoy",
    "Lair",
    "Red Extra",
    "Gold Extra",
    "Egg Extra",
    "Note door",
    "Cheaty",
    "Fairy",
    "Skull",
    "Square Grunty",
    "Square Banjo",
    "Square Joker",
    "Square Music",
    "Lab",
    "Fade Up",
    "Puzzle Out",
    "Secret Gobi",
    "Secret Beach",
    "Secret Ice",
    "Secret Spooky",
    "Secret Squirrel",
    "Secret Egg",
    "Jinjup",
    "Turbo Talon Trot short",
    "Fade Down",
    "Big Jinjo",
    "T1000",
    "Credits",
    "T1000x",
    "Big Door",
    "Descent",
    "Wind up",
    "Air",
    "Do jig",
    "Picture",
    "Piece up",
    "Piece down",
    "Spin",
    "BarBQ",
    "Chord1",
    "Chord2",
    "Chord3",
    "Chord4",
    "Chord5",
    "Chord6",
    "Chord7",
    "Chord8",
    "Chord9",
    "Chord10",
    "Shock1",
    "Shock2",
    "Shock3",
    "Shock4",
    "Sad grunt",
    "Podium",
    "Endbit",
    "Rock",
    "Last Bit",
    "Unnamed piece",
    "Unnamed piece",
};

constexpr std::uint32_t kBanjoMinAssetCount = 1000u;    // the US ROM carries 5,575
constexpr std::uint32_t kBanjoMaxAssetCount = 60000u;   // generous: other regions/families stay out
constexpr std::uint32_t kBanjoMaxInflatedBytes = kGoldenEyeMaxInflatedBytes;

// Does `bytes` open on a compact-sequence header (`conker.h`): 68 bytes, a non-zero division, and every
// active track inside the blob? The same signature GoldenEye's table check uses.
[[nodiscard]] bool opensOnCompactSequence(std::span<const std::uint8_t> bytes) noexcept {
  if (bytes.size() < kConkerSequenceHeaderBytes) return false;
  std::uint32_t division = 0;
  if (!readU32(bytes, 64, &division) || division == 0 || division > 0x10000u) return false;
  int active = 0;
  for (int i = 0; i < kConkerMaxTracks; ++i) {
    std::uint32_t offset = 0;
    if (!readU32(bytes, 4ull * static_cast<std::uint64_t>(i), &offset)) return false;
    if (offset == 0) continue;
    if (offset < kConkerSequenceHeaderBytes || offset >= bytes.size()) return false;
    ++active;
  }
  return active > 0;
}

// A `1172` chunk's own stated size (the u32 at +2), or 0 when it is not one.
[[nodiscard]] std::uint32_t stated1172Size(std::span<const std::uint8_t> bytes) noexcept {
  int magic = 0;
  std::uint32_t size = 0;
  if (!readU16(bytes, 0, &magic) || magic != static_cast<int>(kGoldenEye1172Magic)) return 0;
  if (!readU32(bytes, 2, &size)) return 0;
  return size;
}

// THE FAMILY'S OWN `1172` LAYOUT. GoldenEye's chunks are {magic, deflate} - the size comes from its music
// table's column. Banjo-Kazooie's asset payloads are {magic, u32 BE size, deflate} (measured: track 1
// declares 18,457 bytes at +2 and inflates from +6), so the family has its own inflate that reads the
// chunk's own header. Same magic, same raw-deflate body, six-byte header.
Result<std::vector<std::uint8_t>> inflateBanjo1172(std::span<const std::uint8_t> chunk,
                                                   std::uint32_t expectedBytes) {
  if (chunk.size() < 6) {
    return fail<std::vector<std::uint8_t>>(Code::TooSmall,
                                           "1172 chunk is shorter than its 6-byte header");
  }
  int magic = 0;
  std::uint32_t stated = 0;
  (void)readU16(chunk, 0, &magic);
  (void)readU32(chunk, 2, &stated);
  if (magic != static_cast<int>(kGoldenEye1172Magic)) {
    return fail<std::vector<std::uint8_t>>(
        Code::BadSignature,
        "not a 1172 chunk (magic " + hex(static_cast<std::uint32_t>(magic)) + ")", 0);
  }
  if (stated != expectedBytes) {
    return fail<std::vector<std::uint8_t>>(
        Code::CorruptHeader,
        "the 1172 chunk states " + std::to_string(stated) + " bytes but the caller expected " +
            std::to_string(expectedBytes), 0);
  }
  if (expectedBytes == 0) {
    return fail<std::vector<std::uint8_t>>(Code::CorruptHeader, "the 1172 chunk's stated size is zero", 0);
  }
  if (expectedBytes > kBanjoMaxInflatedBytes) {
    return fail<std::vector<std::uint8_t>>(
        Code::UnsupportedValue,
        "the 1172 chunk states " + std::to_string(expectedBytes) + " bytes, above the " +
            std::to_string(kBanjoMaxInflatedBytes) + "-byte bound", 0);
  }
  std::vector<std::uint8_t> out;
  out.reserve(expectedBytes);
  z_stream stream{};
  if (inflateInit2(&stream, -15) != Z_OK) {
    return fail<std::vector<std::uint8_t>>(Code::Inflate, "1172: inflateInit2(-15) failed");
  }
  stream.next_in = const_cast<Bytef*>(reinterpret_cast<const Bytef*>(chunk.data() + 6));
  stream.avail_in = static_cast<uInt>(chunk.size() - 6);
  std::uint8_t buffer[16 * 1024];
  for (;;) {
    stream.next_out = buffer;
    stream.avail_out = sizeof(buffer);
    const int rc = inflate(&stream, Z_NO_FLUSH);
    const std::size_t produced = sizeof(buffer) - stream.avail_out;
    out.insert(out.end(), buffer, buffer + produced);
    if (out.size() > expectedBytes) {
      inflateEnd(&stream);
      return fail<std::vector<std::uint8_t>>(
          Code::Inflate,
          "1172: the stream decodes past its stated " + std::to_string(expectedBytes) + " bytes");
    }
    if (rc == Z_STREAM_END) break;
    if (rc != Z_OK) {
      inflateEnd(&stream);
      return fail<std::vector<std::uint8_t>>(
          Code::Inflate,
          std::string("1172: ") + (stream.msg != nullptr ? stream.msg : "corrupt or truncated deflate stream"));
    }
    if (stream.avail_in == 0 && produced == 0) {
      inflateEnd(&stream);
      return fail<std::vector<std::uint8_t>>(Code::Inflate, "1172: the deflate stream is truncated");
    }
  }
  inflateEnd(&stream);
  if (out.size() != expectedBytes) {
    return fail<std::vector<std::uint8_t>>(
        Code::Inflate,
        "1172: stated " + std::to_string(expectedBytes) + " bytes, decoded " + std::to_string(out.size()));
  }
  return Result<std::vector<std::uint8_t>>{std::move(out), Error{}};
}

// Read a candidate asset table at `at`, or empty when it is not one. The walk the game itself does
// (`assetCache_init`): a count, a 0xffffffff second word, then per-entry {relativeOffset, compFlag, unk6}
// with the payloads after the metas.
struct RawAssetTable {
  std::uint32_t tableOffset = 0;
  std::uint32_t count = 0;
  std::uint32_t dataBase = 0;
  int compressedEntries = 0;
  bool plausible = false;
};

[[nodiscard]] RawAssetTable readAssetTable(std::span<const std::uint8_t> rom, std::uint64_t at) noexcept {
  RawAssetTable table;
  std::uint32_t count = 0;
  std::uint32_t marker = 0;
  if (!readU32(rom, at, &count) || !readU32(rom, at + 4, &marker)) return table;
  if (count < kBanjoMinAssetCount || count > kBanjoMaxAssetCount) return table;
  if (marker != 0xffffffffu) return table;
  const std::uint64_t dataBase = at + 8u + 8ull * count;
  if (dataBase >= rom.size()) return table;
  table.tableOffset = static_cast<std::uint32_t>(at);
  table.count = count;
  table.dataBase = static_cast<std::uint32_t>(dataBase);
  // THE WALK: entries are relative offsets, ordered, inside the image. The FIRST entry starts at 0 (the
  // US ROM's does), and the compressed flag is bit 0. A table whose first entries fail the shape is not one.
  std::uint64_t previous = 0;
  int checked = 0;
  for (std::uint32_t i = 0; i < count && checked < 64; ++i, ++checked) {
    const std::uint64_t record = at + 8ull + 8ull * i;
    std::uint32_t relative = 0;
    int compFlag = 0;
    int unk6 = 0;
    if (!readU32(rom, record, &relative) || !readI16(rom, record + 4, &compFlag) ||
        !readI16(rom, record + 6, &unk6)) {
      return table;
    }
    if (relative < previous) return table;
    previous = relative;
    if (compFlag != 0 && compFlag != 1) return table;
    if (unk6 < 0 || unk6 > 64) return table;
    if (compFlag & 1) ++table.compressedEntries;
  }
  // The compressed flag must dominate (every checked entry of the US ROM's carries bit 0; the few
  // uncompressed ones sit in fixed spots - requiring at least half keeps the signature tight without
  // naming the exact mix).
  if (table.compressedEntries * 2 < checked) return table;
  table.plausible = true;
  return table;
}

// One `B1` candidate at `at`: the extent of its control graph, or 0 when the header is not a bank file's.
// The same walk GoldenEye's locator does (both games carry plain-offset `B1` files).
constexpr std::uint32_t kBankRevision = 0x4231u;  // 'B1'
constexpr std::uint32_t kMaxControlBytes = 0x40000u;
constexpr std::uint32_t kMaxSampleBytes = 32u * 1024u * 1024u;

[[nodiscard]] std::uint32_t controlExtent(std::span<const std::uint8_t> rom, std::uint32_t at) noexcept {
  int revision = 0;
  int bankCount = 0;
  if (!readU16(rom, at, &revision) || !readI16(rom, at + 2, &bankCount)) return 0;
  if (revision != static_cast<int>(kBankRevision) || bankCount < 1 || bankCount > 8) return 0;
  std::uint32_t extent = 4u + 4u * static_cast<std::uint32_t>(bankCount);
  for (int b = 0; b < bankCount; ++b) {
    std::uint32_t bank = 0;
    if (!readU32(rom, at + 4ull + 4ull * static_cast<std::uint64_t>(b), &bank)) return 0;
    if (bank < extent || bank >= kMaxControlBytes) return 0;
    int instruments = 0;
    std::int32_t rate = 0;
    if (!readI16(rom, at + bank, &instruments) || !readI32(rom, at + bank + 4, &rate)) return 0;
    if (instruments < 1 || instruments > 128 || rate < 8000 || rate > 48000) return 0;
    extent = std::max(extent, bank + 12u + 4u * static_cast<std::uint32_t>(instruments));
    for (int i = 0; i < instruments; ++i) {
      std::uint32_t instrument = 0;
      if (!readU32(rom, at + bank + 12ull + 4ull * static_cast<std::uint64_t>(i), &instrument)) return 0;
      if (instrument == 0) continue;  // a null instrument: the engine mutes the channel
      if (instrument + 16 >= kMaxControlBytes) return 0;
      int sounds = 0;
      if (!readI16(rom, at + instrument + 14, &sounds) || sounds < 0 || sounds > 4096) return 0;
      extent = std::max(extent, instrument + 16u + 4u * static_cast<std::uint32_t>(sounds));
    }
  }
  if (static_cast<std::uint64_t>(at) + extent > rom.size()) return 0;
  return extent;
}

}  // namespace

const char* banjoMusicName(std::size_t index) noexcept {
  return index < kMusicNames.size() ? kMusicNames[index] : "";
}

std::size_t banjoMusicNameCount() noexcept { return kMusicNames.size(); }

// =================================================================================================
// The asset table
// =================================================================================================

Result<BanjoAssetTable> locateBanjoAssetTable(std::span<const std::uint8_t> rom) {
  if (rom.size() < 0x1000) {
    return fail<BanjoAssetTable>(Code::TooSmall, "the image is too small to hold an N64 cartridge");
  }
  int candidates = 0;
  std::vector<BanjoAssetTable> hits;
  for (std::uint64_t at = 0x1000; at + 16 <= rom.size(); at += 4) {
    const RawAssetTable raw = readAssetTable(rom, at);
    if (!raw.plausible) continue;
    ++candidates;
    // THE SIGNATURE: the music-track assets (base id .. base id + count - 1) each sit after the metas,
    // open on the `1172` magic with a plausible stated size, and the FIRST one inflates to that size and
    // opens on a compact-sequence header. A candidate that fails here is not Banjo-Kazooie's asset table.
    const std::uint32_t lastId = kBanjoMusicBaseAssetId + kBanjoMusicTrackCount;
    if (lastId >= raw.count) {
      --candidates;
      continue;
    }
    BanjoAssetTable table;
    table.tableOffset = raw.tableOffset;
    table.count = raw.count;
    table.dataBase = raw.dataBase;
    bool ok = true;
    for (std::uint32_t i = 0; i < kBanjoMusicTrackCount && ok; ++i) {
      const std::uint64_t record = at + 8ull + 8ull * (kBanjoMusicBaseAssetId + i);
      std::uint32_t relative = 0;
      int compFlag = 0;
      if (!readU32(rom, record, &relative) || !readI16(rom, record + 4, &compFlag) || !(compFlag & 1)) {
        ok = false;
        break;
      }
      const std::uint64_t start = raw.dataBase + relative;
      if (start + 6 > rom.size()) {
        ok = false;
        break;
      }
      const std::uint32_t stated = stated1172Size(rom.subspan(static_cast<std::size_t>(start)));
      if (stated == 0 || stated > kBanjoMaxInflatedBytes) {
        ok = false;
        break;
      }
      if (i == 0) {
        auto inflated = inflateBanjo1172(rom.subspan(static_cast<std::size_t>(start)), stated);
        if (!inflated.ok() || !opensOnCompactSequence(inflated.value)) ok = false;
      }
    }
    if (!ok) {
      --candidates;
      continue;
    }
    table.note = "asset table at " + hex(at) + ": " + std::to_string(table.count) + " entries, " +
                 std::to_string(kBanjoMusicTrackCount) + " music tracks from asset " +
                 hex(kBanjoMusicBaseAssetId);
    hits.push_back(std::move(table));
    if (hits.size() > 1) break;
  }
  if (hits.empty()) {
    return fail<BanjoAssetTable>(
        Code::NoSequence,
        "no Banjo-Kazooie asset table in this image: " + std::to_string(candidates) +
            " candidate(s) - a table must be {count, 0xffffffff, count x {relativeOffset, compFlag, unk6}} "
            "with its music-track assets carrying `1172` chunks that inflate to compact sequences");
  }
  if (hits.size() > 1) {
    return fail<BanjoAssetTable>(Code::CorruptHeader,
                                 "more than one asset table passes (" + std::to_string(hits.size()) +
                                     "); refusing to pick one");
  }
  return Result<BanjoAssetTable>{std::move(hits.front()), Error{}};
}

Result<BanjoMusicEntry> locateBanjoMusicEntry(std::span<const std::uint8_t> rom, const BanjoAssetTable& table,
                                              std::uint32_t trackId) {
  if (trackId >= kBanjoMusicTrackCount) {
    return fail<BanjoMusicEntry>(Code::UnsupportedValue,
                                 "music track " + std::to_string(trackId) +
                                     " is outside the family's " + std::to_string(kBanjoMusicTrackCount) +
                                     " track ids");
  }
  const std::uint64_t record = static_cast<std::uint64_t>(table.tableOffset) + 8ull +
                               8ull * (kBanjoMusicBaseAssetId + trackId);
  std::uint32_t relative = 0;
  int compFlag = 0;
  if (!readU32(rom, record, &relative) || !readI16(rom, record + 4, &compFlag)) {
    return fail<BanjoMusicEntry>(Code::TooSmall, "the asset table's music records run past the image");
  }
  const std::string listed = banjoMusicName(trackId);
  BanjoMusicEntry entry;
  entry.name = listed.empty() ? "Track " + std::to_string(trackId) : listed;
  if (!(compFlag & 1)) {
    return fail<BanjoMusicEntry>(Code::NoSequence,
                                 "music track " + std::to_string(trackId) + " (" + entry.name +
                                     ") is not a compressed asset");
  }
  const std::uint64_t start = static_cast<std::uint64_t>(table.dataBase) + relative;
  if (start + 6 > rom.size()) {
    return fail<BanjoMusicEntry>(Code::TooSmall, "music track " + std::to_string(trackId) +
                                                     "'s chunk runs past the image");
  }
  const std::uint32_t stated = stated1172Size(rom.subspan(static_cast<std::size_t>(start)));
  if (stated == 0) {
    return fail<BanjoMusicEntry>(Code::BadSignature, "music track " + std::to_string(trackId) +
                                                         " (" + entry.name + ") is not a `1172` chunk");
  }
  // The chunk's END: the next entry's offset, or the image's end for the last one.
  std::uint64_t end = rom.size();
  for (std::uint32_t next = kBanjoMusicBaseAssetId + trackId + 1; next < table.count; ++next) {
    std::uint32_t nextRelative = 0;
    if (readU32(rom, table.tableOffset + 8ull + 8ull * next, &nextRelative)) {
      const std::uint64_t nextStart = static_cast<std::uint64_t>(table.dataBase) + nextRelative;
      if (nextStart > start && nextStart <= rom.size()) {
        end = nextStart;
        break;
      }
    }
  }
  entry.romOffset = static_cast<std::uint32_t>(start);
  entry.compressedBytes = static_cast<std::uint32_t>(end - start);
  entry.inflatedBytes = stated;
  return Result<BanjoMusicEntry>{std::move(entry), Error{}};
}

Result<std::vector<std::uint8_t>> inflateBanjoMusic(std::span<const std::uint8_t> rom,
                                                    const BanjoAssetTable& table, std::uint32_t trackId) {
  auto entry = locateBanjoMusicEntry(rom, table, trackId);
  if (!entry.ok()) {
    return fail<std::vector<std::uint8_t>>(entry.error.code, entry.error.detail, entry.error.offset);
  }
  return inflateBanjo1172(rom.subspan(entry->romOffset, entry->compressedBytes), entry->inflatedBytes);
}

// =================================================================================================
// The bank files
// =================================================================================================

Result<BanjoBanks> locateBanjoBanks(std::span<const std::uint8_t> rom) {
  BanjoBanks banks;
  std::vector<BanjoBank> found;
  for (std::uint64_t at = 0x1000; at + 16 <= rom.size(); ++at) {
    if (rom[static_cast<std::size_t>(at)] != 0x42 || rom[static_cast<std::size_t>(at) + 1] != 0x31) continue;
    const std::uint32_t extent = controlExtent(rom, static_cast<std::uint32_t>(at));
    if (extent == 0) continue;
    ++banks.candidates;
    const std::uint32_t tableStart = (static_cast<std::uint32_t>(at) + extent + 15u) & ~15u;
    if (tableStart >= rom.size()) continue;
    const std::uint64_t tableRoom = std::min<std::uint64_t>(kMaxSampleBytes, rom.size() - tableStart);
    const auto control = rom.subspan(static_cast<std::size_t>(at), extent);
    const auto samples = rom.subspan(tableStart, static_cast<std::size_t>(tableRoom));
    auto parsed = parseConkerBank(control, control, samples, ConkerBankPointers::PlainOffsetsAtBase);
    if (!parsed.ok() || parsed->parseErrors != 0 || parsed->sounds.empty()) continue;
    std::uint64_t furthest = 0;
    for (const ConkerWaveTable& wave : parsed->waves) {
      furthest = std::max<std::uint64_t>(furthest,
                                         static_cast<std::uint64_t>(wave.sampleOffset) +
                                             static_cast<std::uint64_t>(wave.sampleBytes));
    }
    BanjoBank bank;
    bank.controlOffset = static_cast<std::uint32_t>(at);
    bank.controlBytes = extent;
    bank.sampleOffset = tableStart;
    bank.sampleBytes = static_cast<std::uint32_t>((furthest + 15u) & ~15ull);
    bank.instruments = static_cast<int>(parsed->instruments.size());
    bank.sounds = static_cast<int>(parsed->sounds.size());
    bank.sampleRate = parsed->sampleRate;
    found.push_back(bank);
  }
  if (found.empty()) {
    return fail<BanjoBanks>(Code::NoSequence,
                            "no Banjo-Kazooie bank file in this image: " + std::to_string(banks.candidates) +
                                " `B1` candidate(s), none parsing cleanly as a plain-offset ALBankFile");
  }
  // THE MUSIC BANK has the most instruments: the sequences' program changes play through the one bank all
  // six slot players share, and the sound-effect engine's list is one instrument.
  std::stable_sort(found.begin(), found.end(),
                   [](const BanjoBank& a, const BanjoBank& b) { return a.instruments > b.instruments; });
  banks.music = found.front();
  if (found.size() > 1) banks.sfx = found[1];
  banks.note = "music bank at " + hex(banks.music.controlOffset) + " (" + std::to_string(banks.music.instruments) +
               " instrument(s), " + std::to_string(banks.music.sounds) + " sound(s), " +
               std::to_string(banks.music.sampleRate) + " Hz; samples at " + hex(banks.music.sampleOffset) +
               ", " + std::to_string(banks.music.sampleBytes) + " byte(s))";
  if (found.size() > 1) {
    banks.note += "; sound bank at " + hex(banks.sfx.controlOffset) + " (" + std::to_string(banks.sfx.instruments) +
                  " instrument(s), " + std::to_string(banks.sfx.sounds) +
                  " sound(s); the sound-effect engine's own list, carried as set blob pair 1)";
  }
  return Result<BanjoBanks>{std::move(banks), Error{}};
}

// =================================================================================================
// The reverb
// =================================================================================================

ConkerFxParameters banjoFxParameters() {
  // `code_1D00.c`'s `sEffectsChain`, in its own order: sections, length, then per section input, output,
  // feedback, feed-forward, gain, chorus rate, chorus delay, low-pass.
  struct RawSection {
    int input;
    int output;
    int feedback;
    int feedforward;
    int gain;
    int chorusRate;
    int chorusDepth;
    int lowpass;
  };
  constexpr RawSection kSections[6] = {
      {0, 160, 900, -900, 500, 0, 0, 0},
      {160, 320, 900, -900, 500, 0, 0, 0x2500},
      {800, 2560, 13000, -13000, 0xE03, 0, 0, 0x3000},
      {3200, 5600, 13000, -13000, 0xE03, 0, 0, 0x3500},
      {3360, 4800, 0x2000, -0x2000, 0, 0, 0, 0x4000},
      {0, 5920, 11000, -11000, 0, 0x017C, 0xA, 0x4500},
  };
  ConkerFxParameters parameters;
  parameters.bus[0].sectionCount = 6;
  parameters.bus[0].lengthSamples = 0x1900;
  for (const RawSection& raw : kSections) {
    ConkerFxSection section;
    section.inputSamples = raw.input;
    section.outputSamples = raw.output;
    section.feedback = raw.feedback;
    section.feedforward = raw.feedforward;
    section.gain = raw.gain;
    section.chorusRate = raw.chorusRate;
    section.chorusGain = raw.chorusDepth;
    section.lowpassCutoff = raw.lowpass;
    parameters.bus[0].sections.push_back(section);
  }
  parameters.bus[1] = ConkerFxBus{};
  parameters.activeBus = 0;
  parameters.note = "aux-bus parameters: the game's own AL_FX_CUSTOM chain (code_1D00.c sEffectsChain), "
                    "6 section(s) on a 6400-sample line at 22 kHz; bus 1 unused";
  return parameters;
}

// =================================================================================================
// The audio set
// =================================================================================================

Result<N64SetImage> buildBanjoSet(std::span<const std::uint8_t> rom, std::string* detail) {
  auto table = locateBanjoAssetTable(rom);
  if (!table.ok()) {
    Result<N64SetImage> refused;
    refused.error = table.error;
    return refused;
  }
  auto banks = locateBanjoBanks(rom);
  if (!banks.ok()) {
    Result<N64SetImage> refused;
    refused.error = banks.error;
    return refused;
  }
  const BanjoBank& music = banks->music;
  if (static_cast<std::uint64_t>(music.sampleOffset) + music.sampleBytes > rom.size()) {
    Result<N64SetImage> refused;
    refused.error = Error{Code::CorruptHeader,
                          "the music bank's sample table at " + hex(music.sampleOffset) + " leaves the image", 0};
    return refused;
  }
  std::vector<N64SetInput> inputs;
  std::vector<std::vector<std::uint8_t>> sequences;  // owns the inflated payloads the inputs point at
  inputs.reserve(2u + static_cast<std::size_t>(kBanjoMusicTrackCount));
  sequences.reserve(static_cast<std::size_t>(kBanjoMusicTrackCount));
  const auto add = [&inputs](N64BlobKind kind, std::string name, std::span<const std::uint8_t> bytes) {
    N64SetInput input;
    input.kind = kind;
    input.name = std::move(name);
    input.bytes = bytes;
    inputs.push_back(std::move(input));
  };
  add(N64BlobKind::ConkerControl, "soundfont2.ctl (B1 ALBankFile, the music bank)",
      rom.subspan(music.controlOffset, music.controlBytes));
  add(N64BlobKind::SampleBank, "soundfont2.tbl", rom.subspan(music.sampleOffset, music.sampleBytes));
  // THE SOUND-EFFECT ENGINE'S BANK IS PART OF THE SET (`n64_sfx.h`'s banjo pair): `sfxInstruments_init`'s
  // one-instrument `B1` file and its sample table ride as blob pair 1, so the Sound Effects tab enumerates
  // and plays them through the same row/decode path Conker's and GoldenEye's effects use.
  if (banks->sfx.sounds > 0 && banks->sfx.controlBytes > 0) {
    if (static_cast<std::uint64_t>(banks->sfx.sampleOffset) + banks->sfx.sampleBytes > rom.size()) {
      Result<N64SetImage> refused;
      refused.error = Error{Code::CorruptHeader,
                            "the sound bank's sample table at " + hex(banks->sfx.sampleOffset) +
                                " leaves the image",
                            0};
      return refused;
    }
    add(N64BlobKind::ConkerControl, "soundfont1.ctl (B1 ALBankFile, the sound-effect engine's list)",
        rom.subspan(banks->sfx.controlOffset, banks->sfx.controlBytes));
    add(N64BlobKind::SampleBank, "soundfont1.tbl", rom.subspan(banks->sfx.sampleOffset, banks->sfx.sampleBytes));
  }
  for (std::uint32_t trackId = 0; trackId < kBanjoMusicTrackCount; ++trackId) {
    auto inflated = inflateBanjoMusic(rom, *table, trackId);
    if (!inflated.ok()) {
      Result<N64SetImage> refused;
      refused.error = Error{inflated.error.code,
                            "music track " + std::to_string(trackId) + ": " + inflated.error.detail,
                            inflated.error.offset};
      return refused;
    }
    sequences.push_back(std::move(inflated.value));
    add(N64BlobKind::Sequence, banjoMusicName(trackId), sequences.back());
  }
  const std::string note = table->note + "; " + banks->note +
                           "; reverb unit: the game's own 6-section AL_FX_CUSTOM chain on a 6400-sample line "
                           "(code_1D00.c sEffectsChain); six music slots over one 86-instrument bank";
  if (detail != nullptr) *detail = note;
  auto image = buildSetImage(inputs, MmlAbiId::BanjoKazooie, "Banjo-Kazooie (N64)", note);
  if (!image.ok()) return image;
  // The blob NAMES are out-of-band metadata; `buildSetImage` keeps them on the image in ITS canonical
  // order (the same reason GoldenEye's builder never re-assigns them afterwards).
  return image;
}

}  // namespace akseq::codec::n64
