// Akao Sequencer — Banjo-Tooie (Nintendo 64): FST asset table, bt_zip, flat bank, variation masks, FX chain.
// See `banjo_tooie.h` for the measured layouts and laws.

#include "akseq/codec/n64/banjo_tooie.h"

#include <algorithm>
#include <cstdint>
#include <iterator>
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

void writeU32(std::vector<std::uint8_t>& out, std::size_t at, std::uint32_t value) noexcept {
  out[at + 0] = static_cast<std::uint8_t>((value >> 24) & 0xFFu);
  out[at + 1] = static_cast<std::uint8_t>((value >> 16) & 0xFFu);
  out[at + 2] = static_cast<std::uint8_t>((value >> 8) & 0xFFu);
  out[at + 3] = static_cast<std::uint8_t>(value & 0xFFu);
}

void appendVlq(std::vector<std::uint8_t>& out, std::uint32_t value) {
  std::uint8_t buf[5]{};
  int count = 0;
  buf[count++] = static_cast<std::uint8_t>(value & 0x7Fu);
  value >>= 7;
  while (value > 0) {
    buf[count++] = static_cast<std::uint8_t>((value & 0x7Fu) | 0x80u);
    value >>= 7;
  }
  for (int i = count - 1; i >= 0; --i) out.push_back(buf[i]);
}

constexpr std::uint32_t kMinAssetCount = 1000u;   // US ROM has 13,927
constexpr std::uint32_t kMaxAssetCount = 60000u;
constexpr std::uint8_t kMusicEntryFlags = 0x19u;

struct NameEntry {
  std::uint32_t relIndex;
  const char* name;
};

constexpr NameEntry kSingleMusicNames[] = {
    {1u, "Collect Note"},
    {2u, "Collect Jinjo"},
    {3u, "Collect Red Feather"},
    {4u, "Collect Blue Egg"},
    {5u, "Collect Jiggy"},
    {6u, "Pick Up Gold Feathers"},
    {7u, "Unused Extra Life"},
    {9u, "Collect Empty Honeycomb"},
    {10u, "Complete Extra Honeycomb"},
    {11u, "Lose a Life"},
    {12u, "Transformation"},
    {13u, "Wonderwing"},
    {15u, "Wrong SFX"},
    {16u, "Success! 2"},
    {17u, "Rescue Entire Jinjo Family"},
    {18u, "Game Over"},
    {20u, "Collect Treble Cleff"},
    {21u, "Unknown"},
    {22u, "Success!"},
    {23u, "Failure..."},
    {24u, "Jiggy Appear"},
    {25u, "Talon Torpedo Fails"},
    {26u, "Mumbo's Skull"},
    {27u, "Unknown 2"},
    {28u, "Mumbo Magic SFX"},
    {29u, "Fade In SFX"},
    {30u, "Fade Out SFX"},
    {31u, "Turbo Talon Trot"},
    {32u, "Long Legs"},
    {36u, "Pause Screen"},
    {46u, "Jiggywiggy Challenge Start"},
    {49u, "Puzzle Pieces Scatter SFX"},
    {51u, "Banjo's House Blues"},
    {52u, "Grunty's Lair"},
    {55u, "Humba Wumba's Wigwam"},
    {56u, "Targitzan"},
    {58u, "Sergeant Jamjars Lesson"},
    {59u, "Lord Woo Fak Fak"},
    {61u, "Mayhem Kickball Snippets"},
    {66u, "Racin' With Mary"},
    {67u, "Mayhem Kickball Finish"},
    {68u, "Cheato"},
    {71u, "Madame Grunty"},
    {72u, "Old King Coal"},
    {73u, "Fun 'n' Games"},
    {74u, "Light Wind SFX"},
    {76u, "Mr. Patch"},
    {77u, "Boggy's Igloo"},
    {78u, "Terry"},
    {79u, "Flying Saucer (Sad)"},
    {80u, "Flying Saucer (Happy)"},
    {83u, "Shootin' With the Fishes"},
    {84u, "Here Comes Trouble..."},
    {85u, "Klungo"},
    {86u, "Chilli Billi and Chilly Willy"},
    {90u, "Sad Jinjo House"},
    {91u, "Happy Jinjo House"},
    {92u, "Jingaling's Throne Room"},
    {93u, "In the Hall of the Zombie King"},
    {94u, "Jiggywiggy's Temple"},
    {95u, "Honey B's Hive"},
    {96u, "Mumbo's Magic"},
    {97u, "Mingy Jongo"},
    {98u, "Bottles' House"},
    {99u, "Weldar"},
    {100u, "Clockwork Kazooie"},
    {101u, "Springy Step Shoes"},
    {102u, "Claw Clamber Boots"},
    {103u, "Game Select"},
    {104u, "Clockwork Kazooie Start"},
    {105u, "Collect Clockwork Kazooie Egg"},
    {106u, "Pick Up Fire Eggs"},
    {107u, "Pick Up Ice Eggs"},
    {108u, "Pick Up Grenade Eggs"},
    {109u, "Switch to Clockwork Kazooie Eggs"},
    {112u, "Switch to Grenade Eggs"},
    {114u, "Collect Cheato Page"},
    {115u, "Success!"},
    {118u, "Cloud Race"},
    {119u, "Magic Jingle"},
    {120u, "Pick Up Mine Eggs"},
    {121u, "Switch to Mine Eggs"},
    {122u, "Hag 1"},
    {123u, "Hag Overture"},
    {124u, "Hag 1 Destroyed"},
    {126u, "Tower of Tragedy"},
    {127u, "Heggy's Egg Shack"},
    {128u, "Collect ! Honeycomb"},
    {129u, "Collect ? Honeycomb"},
    {130u, "Roll the Credits"},
    {131u, "Jiggywiggy Puzzle Challenge"},
    {132u, "Mayhem Kickball (Start and Finish)"},
    {133u, "Ordinance Storage"},
    {134u, "Clinker's Cavern"},
    {135u, "An Evil Plan"},
    {136u, "An Evil Plan (second half)"},
    {137u, "B.O.B. Firing"},
    {138u, "B.O.B. Sucking"},
    {139u, "The Zombie King"},
    {140u, "An Evil Plan Revealed"},
    {141u, "Wind SFX"},
    {142u, "Enter the Heroes"},
    {143u, "B.O.B. Firing 2"},
    {144u, "B.O.B. Blowing"},
    {145u, "King Jingaling Revived"},
    {146u, "Timer Ticking SFX"},
    {147u, "Now for Bottles..."},
    {148u, "Bottles Revived"},
    {149u, "Bottles' Return"},
    {152u, "So Much for the Party..."},
    {153u, "Kickabout"},
    {154u, "Party at Bottles'"},
};

// Sorted by `relIndex` for contiguous span lookup (`banjoTooieVariations`).
// Each mask is the exact 32-bit `ALCSPlayer+0x30` `chanMask` measured from the USF states.
constexpr BanjoTooieVariation kVariations[] = {
    {50u, 0x000063FFu, "Spiral Mountain: Normal"},
    {50u, 0x00001C00u, "Spiral Mountain: Aquatic"},
    {50u, 0x01FE0000u, "Spiral Mountain: Behind the Waterfall"},
    {57u, 0x000073FFu, "Mayahem Temple: Normal"},
    {57u, 0x00000C00u, "Mayahem Temple: Aquatic"},
    {57u, 0x401F0000u, "Mayahem Temple: Outside Mayan Kickball Stadium"},
    {57u, 0x41C00000u, "Mayahem Temple: Inside Mayan Kickball Stadium"},
    {57u, 0xBE200000u, "Mayahem Temple: Targitzan's Temple"},
    {62u, 0x000004FFu, "Glitter Gulch Mine: Normal"},
    {62u, 0x00000300u, "Glitter Gulch Mine: Aquatic"},
    {62u, 0x0000C090u, "Glitter Gulch Mine: Prospector's Hut"},
    {62u, 0x00113800u, "Glitter Gulch Mine: Witchyland Connection in Fuel Storage"},
    {62u, 0x07EF0000u, "Glitter Gulch Mine: Crushing Shed"},
    {62u, 0x07FF0000u, "Glitter Gulch Mine: Gloomy Caverns"},
    {62u, 0x7C610000u, "Glitter Gulch Mine: Waterfall Cavern"},
    {63u, 0x0000003Fu, "Grunty Industries: Normal"},
    {63u, 0x00001FD0u, "Grunty Industries: Inside"},
    {63u, 0x000FE040u, "Grunty Industries: Elevator Shaft"},
    {63u, 0x00F00000u, "Grunty Industries: Aquatic"},
    {64u, 0x000000FFu, "Witchyworld: Normal"},
    {64u, 0x00000E00u, "Witchyworld: Pump Room"},
    {64u, 0x00001F00u, "Witchyworld: Crazy Castle Area"},
    {64u, 0x000060FFu, "Witchyworld: Bigtop"},
    {64u, 0x013F0000u, "Witchyworld: The Inferno"},
    {64u, 0x01FF0000u, "Witchyworld: Outside Inferno Area"},
    {64u, 0x30098050u, "Witchyworld: Dodgem Dome Lobby"},
    {64u, 0xFE080000u, "Witchyworld: Bunker 51"},
    {65u, 0x00000FFFu, "Hailfire Peaks: Normal (Fire)"},
    {65u, 0x0FF90000u, "Hailfire Peaks: Normal (Ice)"},
    {65u, 0x00040000u, "Hailfire Peaks: Aquatic"},
    {65u, 0x0002FE40u, "Hailfire Peaks: Colosseum"},
    {65u, 0xFD920000u, "Hailfire Peaks: Icicle Grotto"},
    {69u, 0x00000CFFu, "Jolly Roger's Lagoon: Normal"},
    {69u, 0x00003000u, "Jolly Roger's Lagoon: Aquatic"},
    {69u, 0x003F0000u, "Jolly Roger's Lagoon: Stores"},
    {75u, 0x000000FEu, "Jolly Roger's Lagoon: Deep Underwater"},
    {75u, 0x00001F00u, "Jolly Roger's Lagoon: Sunken Ship"},
    {75u, 0x03F80000u, "Jolly Roger's Lagoon: Seaweed Sanctum (Normal)"},
    {75u, 0x00060000u, "Jolly Roger's Lagoon: Seaweed Sanctum (Aquatic)"},
    {75u, 0xFE010000u, "Jolly Roger's Lagoon: Inside the Big Fish (Normal)"},
    {75u, 0x00070000u, "Jolly Roger's Lagoon: Inside the Big Fish (Aquatic)"},
    {82u, 0x0000C1FFu, "Terrydactyland: Normal"},
    {82u, 0x00000600u, "Terrydactyland: Aquatic"},
    {82u, 0x0000D000u, "Terrydactyland: Stomping Plains"},
    {82u, 0x007F0000u, "Terrydactyland: Inside Caves"},
    {87u, 0x000007FEu, "Cloud Cuckooland: Normal"},
    {87u, 0x00001800u, "Cloud Cuckooland: Aquatic"},
    {87u, 0x0000E001u, "Cloud Cuckooland: Central Cavern"},
    {87u, 0x003F0000u, "Cloud Cuckooland: Inside the Pot o' Gold"},
    {87u, 0x03C80000u, "Cloud Cuckooland: Inside the Trash Can"},
    {87u, 0x1C080000u, "Cloud Cuckooland: Inside the Cheese Wedge"},
    {88u, 0x0000007Fu, "Isle o' Hags: Normal"},
    {88u, 0x00000080u, "Isle o' Hags: Aquatic"},
    {88u, 0x00001F00u, "Isle o' Hags: Mayahem Temple"},
    {88u, 0x0000E000u, "Isle o' Hags: Glitter Gulch Mine"},
    {88u, 0x00070000u, "Isle o' Hags: Witchyworld"},
    {88u, 0x001C0000u, "Isle o' Hags: Jolly Roger's Lagoon"},
    {88u, 0x00E00000u, "Isle o' Hags: Hailfire Peaks"},
    {88u, 0x03000A00u, "Isle o' Hags: Terrydactyland"},
    {88u, 0x0C040000u, "Isle o' Hags: Cloud Cuckooland"},
    {88u, 0x30800000u, "Isle o' Hags: Grunty Industries"},
    {88u, 0xE0000000u, "Isle o' Hags: Cauldron Keep"},
    {89u, 0x000041FEu, "Jinjo Village: Normal"},
    {89u, 0x00000601u, "Jinjo Village: Bottle's House"},
    {89u, 0x0000B000u, "Jinjo Village: Drained Jingaling's Palace"},
    {89u, 0x0000E060u, "Jinjo Village: Unknown"},
    {117u, 0x000080FEu, "Cauldron Keep: Outside"},
    {117u, 0x00000F00u, "Cauldron Keep: Gun Chamber"},
};

[[nodiscard]] bool opensOnBanjoTooieSequence(std::span<const std::uint8_t> bytes) noexcept {
  if (bytes.size() < 12u) return false;
  std::uint32_t division = 0;
  std::uint32_t trackCount = 0;
  if (!readU32(bytes, 0, &division) || !readU32(bytes, 4, &trackCount)) return false;
  if (division == 0 || division > 0x10000u) return false;
  if (trackCount == 0 || trackCount > static_cast<std::uint32_t>(kBanjoTooieMaxTracks)) return false;
  const std::uint32_t headerBytes = 8u + 4u * trackCount;
  if (bytes.size() < headerBytes) return false;
  int active = 0;
  for (std::uint32_t t = 0; t < trackCount; ++t) {
    std::uint32_t offset = 0;
    if (!readU32(bytes, 8ull + 4ull * t, &offset)) return false;
    if (offset == 0) continue;
    if (offset < headerBytes || offset >= bytes.size()) return false;
    ++active;
  }
  return active > 0;
}

struct RawFst {
  std::uint32_t tableOffset = 0;
  std::uint32_t count = 0;
  std::uint32_t dataBase = 0;
  std::uint32_t dataEnd = 0;
  bool plausible = false;
};

[[nodiscard]] RawFst readFst(std::span<const std::uint8_t> rom, std::uint64_t at) noexcept {
  RawFst fst;
  std::uint32_t count = 0;
  std::uint32_t marker = 0;
  if (!readU32(rom, at, &count) || !readU32(rom, at + 4, &marker)) return fst;
  if (count < kMinAssetCount || count > kMaxAssetCount) return fst;
  if (marker != 0xFFFFFFFFu) return fst;
  const std::uint64_t dataBase = at + 8ull + 4ull * count;
  if (dataBase >= rom.size()) return fst;
  std::uint32_t prevWord = 0;
  for (std::uint32_t i = 0; i < count && i < 64u; ++i) {
    std::uint32_t entry = 0;
    if (!readU32(rom, at + 8ull + 4ull * i, &entry)) return fst;
    const std::uint32_t relWords = entry >> 8;
    if (relWords < prevWord) return fst;
    if (dataBase + 4ull * relWords >= rom.size()) return fst;
    prevWord = relWords;
  }
  std::uint32_t lastEntry = 0;
  if (!readU32(rom, at + 8ull + 4ull * (count - 1u), &lastEntry)) return fst;
  const std::uint64_t dataEnd = dataBase + 4ull * (lastEntry >> 8);
  if (dataEnd > rom.size()) return fst;
  fst.tableOffset = static_cast<std::uint32_t>(at);
  fst.count = count;
  fst.dataBase = static_cast<std::uint32_t>(dataBase);
  fst.dataEnd = static_cast<std::uint32_t>(dataEnd);
  fst.plausible = true;
  return fst;
}

}  // namespace

const char* banjoTooieMusicName(std::uint32_t relIndex) noexcept {
  for (const NameEntry& entry : kSingleMusicNames) {
    if (entry.relIndex == relIndex) return entry.name;
  }
  return "";
}

std::span<const BanjoTooieVariation> banjoTooieVariations(std::uint32_t relIndex) noexcept {
  const std::size_t total = std::size(kVariations);
  std::size_t first = total;
  std::size_t count = 0;
  for (std::size_t i = 0; i < total; ++i) {
    if (kVariations[i].relIndex == relIndex) {
      if (first == total) first = i;
      ++count;
    }
  }
  if (count == 0) return {};
  return std::span<const BanjoTooieVariation>(kVariations + first, count);
}

Result<std::vector<std::uint8_t>> inflateBanjoTooieZip(std::span<const std::uint8_t> chunk) {
  if (chunk.size() < 3u) {
    return fail<std::vector<std::uint8_t>>(Code::TooSmall, "bt_zip chunk is shorter than 3 bytes");
  }
  int blocks16 = 0;
  (void)readU16(chunk, 0, &blocks16);
  if (blocks16 <= 0) {
    return fail<std::vector<std::uint8_t>>(Code::CorruptHeader, "bt_zip declares zero uncompressed blocks");
  }
  const std::uint32_t maxExpected = static_cast<std::uint32_t>(blocks16) * 16u;
  if (maxExpected > kBanjoTooieMaxInflatedBytes) {
    return fail<std::vector<std::uint8_t>>(
        Code::UnsupportedValue,
        "bt_zip declares " + std::to_string(maxExpected) + " bytes, above the " +
            std::to_string(kBanjoTooieMaxInflatedBytes) + "-byte bound");
  }
  std::vector<std::uint8_t> out;
  out.reserve(maxExpected);
  z_stream stream{};
  if (inflateInit2(&stream, -15) != Z_OK) {
    return fail<std::vector<std::uint8_t>>(Code::Inflate, "bt_zip: inflateInit2(-15) failed");
  }
  stream.next_in = const_cast<Bytef*>(reinterpret_cast<const Bytef*>(chunk.data() + 2));
  stream.avail_in = static_cast<uInt>(chunk.size() - 2);
  std::uint8_t buffer[16 * 1024];
  for (;;) {
    stream.next_out = buffer;
    stream.avail_out = sizeof(buffer);
    const int rc = inflate(&stream, Z_NO_FLUSH);
    const std::size_t produced = sizeof(buffer) - stream.avail_out;
    out.insert(out.end(), buffer, buffer + produced);
    if (out.size() > maxExpected) {
      inflateEnd(&stream);
      return fail<std::vector<std::uint8_t>>(
          Code::Inflate,
          "bt_zip decodes past its " + std::to_string(maxExpected) + "-byte block ceiling");
    }
    if (rc == Z_STREAM_END) break;
    if (rc != Z_OK) {
      inflateEnd(&stream);
      return fail<std::vector<std::uint8_t>>(
          Code::Inflate,
          std::string("bt_zip: ") + (stream.msg != nullptr ? stream.msg : "corrupt deflate stream"));
    }
    if (stream.avail_in == 0 && produced == 0) {
      inflateEnd(&stream);
      return fail<std::vector<std::uint8_t>>(Code::Inflate, "bt_zip deflate stream is truncated");
    }
  }
  inflateEnd(&stream);
  if (out.empty()) {
    return fail<std::vector<std::uint8_t>>(Code::Inflate, "bt_zip inflated to 0 bytes");
  }
  return Result<std::vector<std::uint8_t>>{std::move(out), Error{}};
}

Result<BanjoTooieAssetTable> locateBanjoTooieAssetTable(std::span<const std::uint8_t> rom) {
  if (rom.size() < 0x1000) {
    return fail<BanjoTooieAssetTable>(Code::TooSmall, "the image is too small to hold an N64 cartridge");
  }
  int candidates = 0;
  std::vector<BanjoTooieAssetTable> hits;
  for (std::uint64_t at = 0x1000; at + 16 <= rom.size(); at += 4) {
    const RawFst fst = readFst(rom, at);
    if (!fst.plausible) continue;
    ++candidates;
    if (kBanjoTooieMusicBaseAssetId + kBanjoTooieMusicSlotCount >= fst.count) {
      --candidates;
      continue;
    }
    int activeMusic = 0;
    std::uint32_t firstOffset = 0;
    std::uint32_t firstSpan = 0;
    bool ordered = true;
    std::uint32_t prevRel = 0;
    for (std::uint32_t i = 0; i < kBanjoTooieMusicSlotCount; ++i) {
      const std::uint32_t id = kBanjoTooieMusicBaseAssetId + i;
      std::uint32_t entry = 0;
      std::uint32_t nextEntry = 0;
      if (!readU32(rom, at + 8ull + 4ull * id, &entry) ||
          !readU32(rom, at + 8ull + 4ull * (id + 1u), &nextEntry)) {
        ordered = false;
        break;
      }
      const std::uint32_t rel = (entry >> 8) * 4u;
      const std::uint32_t nextRel = (nextEntry >> 8) * 4u;
      if (rel < prevRel || nextRel < rel ||
          static_cast<std::uint64_t>(fst.dataBase) + nextRel > rom.size()) {
        ordered = false;
        break;
      }
      prevRel = rel;
      const std::uint8_t flags = static_cast<std::uint8_t>(entry & 0xFFu);
      if (flags == kMusicEntryFlags && nextRel > rel + 2u) {
        if (activeMusic == 0) {
          firstOffset = fst.dataBase + rel;
          firstSpan = nextRel - rel;
        }
        ++activeMusic;
      }
    }
    if (!ordered || activeMusic < 10 || firstSpan < 3u) {
      --candidates;
      continue;
    }
    auto inflated = inflateBanjoTooieZip(rom.subspan(firstOffset, firstSpan));
    if (!inflated.ok() || !opensOnBanjoTooieSequence(inflated.value)) {
      --candidates;
      continue;
    }
    BanjoTooieAssetTable table;
    table.tableOffset = fst.tableOffset;
    table.count = fst.count;
    table.dataBase = fst.dataBase;
    table.dataEnd = fst.dataEnd;
    table.activeMusicSlots = activeMusic;
    table.note = "FST at " + hex(table.tableOffset) + ": " + std::to_string(table.count) + " entries, " +
                 std::to_string(table.activeMusicSlots) + " music tracks from asset " +
                 hex(kBanjoTooieMusicBaseAssetId);
    hits.push_back(std::move(table));
    if (hits.size() > 1) break;
  }
  if (hits.empty()) {
    return fail<BanjoTooieAssetTable>(
        Code::NoSequence,
        "no Banjo-Tooie FST asset table in this image (" + std::to_string(candidates) + " candidate(s))");
  }
  if (hits.size() > 1) {
    return fail<BanjoTooieAssetTable>(
        Code::CorruptHeader,
        "more than one Banjo-Tooie FST asset table passes (" + std::to_string(hits.size()) + ")");
  }
  return Result<BanjoTooieAssetTable>{std::move(hits.front()), Error{}};
}

Result<std::vector<BanjoTooieMusicEntry>> listBanjoTooieMusicEntries(
    std::span<const std::uint8_t> rom, const BanjoTooieAssetTable& table) {
  if (kBanjoTooieMusicBaseAssetId + kBanjoTooieMusicSlotCount >= table.count) {
    return fail<std::vector<BanjoTooieMusicEntry>>(Code::CorruptHeader,
                                                   "FST table is smaller than the Banjo-Tooie music range");
  }
  std::vector<BanjoTooieMusicEntry> entries;
  entries.reserve(145u);
  for (std::uint32_t rel = 0; rel < kBanjoTooieMusicSlotCount; ++rel) {
    const std::uint32_t id = kBanjoTooieMusicBaseAssetId + rel;
    std::uint32_t raw = 0;
    std::uint32_t nextRaw = 0;
    if (!readU32(rom, table.tableOffset + 8ull + 4ull * id, &raw) ||
        !readU32(rom, table.tableOffset + 8ull + 4ull * (id + 1u), &nextRaw)) {
      return fail<std::vector<BanjoTooieMusicEntry>>(Code::TooSmall, "FST music record leaves the image");
    }
    const std::uint8_t flags = static_cast<std::uint8_t>(raw & 0xFFu);
    const std::uint64_t start = static_cast<std::uint64_t>(table.dataBase) + (raw >> 8) * 4ull;
    const std::uint64_t next = static_cast<std::uint64_t>(table.dataBase) + (nextRaw >> 8) * 4ull;
    if (flags != kMusicEntryFlags || next <= start) continue;
    if (next > rom.size() || next - start < 3u) {
      return fail<std::vector<BanjoTooieMusicEntry>>(
          Code::CorruptHeader, "music entry " + hex(id) + " has truncated span in ROM");
    }
    int blocks16 = 0;
    (void)readU16(rom, start, &blocks16);
    BanjoTooieMusicEntry entry;
    entry.assetId = id;
    entry.relIndex = rel;
    entry.romOffset = static_cast<std::uint32_t>(start);
    entry.compressedBytes = static_cast<std::uint32_t>(next - start);
    entry.blocks16 = static_cast<std::uint32_t>(blocks16);
    entry.flags = flags;
    const char* known = banjoTooieMusicName(rel);
    entry.name = (known != nullptr && known[0] != '\0') ? std::string(known)
                                                        : ("Track " + std::to_string(rel));
    entries.push_back(std::move(entry));
  }
  if (entries.empty()) {
    return fail<std::vector<BanjoTooieMusicEntry>>(Code::NoSequence,
                                                   "FST music range contains no active 0x19 tracks");
  }
  return Result<std::vector<BanjoTooieMusicEntry>>{std::move(entries), Error{}};
}

Result<std::vector<std::uint8_t>> inflateBanjoTooieMusic(std::span<const std::uint8_t> rom,
                                                         const BanjoTooieMusicEntry& entry) {
  if (static_cast<std::uint64_t>(entry.romOffset) + entry.compressedBytes > rom.size()) {
    return fail<std::vector<std::uint8_t>>(Code::TooSmall, "music chunk leaves the ROM image");
  }
  return inflateBanjoTooieZip(rom.subspan(entry.romOffset, entry.compressedBytes));
}

Result<std::vector<std::uint8_t>> maskBanjoTooieSequence(std::span<const std::uint8_t> sequenceBytes,
                                                         std::uint32_t chanMask) {
  if (sequenceBytes.size() < 12u) {
    return fail<std::vector<std::uint8_t>>(Code::TooSmall, "sequence is shorter than Banjo-Tooie header");
  }
  std::uint32_t division = 0;
  std::uint32_t trackCount = 0;
  (void)readU32(sequenceBytes, 0, &division);
  (void)readU32(sequenceBytes, 4, &trackCount);
  if (division == 0 || trackCount == 0 || trackCount > static_cast<std::uint32_t>(kBanjoTooieMaxTracks) ||
      sequenceBytes.size() < 8ull + 4ull * trackCount) {
    return fail<std::vector<std::uint8_t>>(Code::CorruptHeader, "invalid Banjo-Tooie sequence header");
  }
  std::vector<std::uint8_t> out(sequenceBytes.begin(), sequenceBytes.end());
  int hostSlot = -1;
  int activeAfterMask = 0;
  for (std::uint32_t t = 0; t < trackCount; ++t) {
    std::uint32_t offset = 0;
    (void)readU32(sequenceBytes, 8ull + 4ull * t, &offset);
    if ((chanMask & (1u << t)) == 0u) {
      writeU32(out, 8u + 4u * t, 0u);
      if (hostSlot < 0) hostSlot = static_cast<int>(t);
    } else if (offset != 0) {
      ++activeAfterMask;
    }
  }
  if (activeAfterMask == 0) {
    return fail<std::vector<std::uint8_t>>(Code::NoSequence, "chanMask muted every active track");
  }
  auto maskedDecoded = decodeConkerSequence(out, 100000, ConkerSequenceLayout::BanjoTooie32);
  if (!maskedDecoded.ok()) {
    return fail<std::vector<std::uint8_t>>(maskedDecoded.error.code, maskedDecoded.error.detail,
                                           maskedDecoded.error.offset);
  }
  if (maskedDecoded->tempos > 0 || hostSlot < 0) {
    return Result<std::vector<std::uint8_t>>{std::move(out), Error{}};
  }
  // A muted track (typically track 0) carried the song's FF 51 tempo events.
  // Append a tempo-only track at the end and place its offset in `hostSlot` so active tracks' offsets stay intact.
  auto origDecoded = decodeConkerSequence(sequenceBytes, 100000, ConkerSequenceLayout::BanjoTooie32);
  if (!origDecoded.ok()) {
    return Result<std::vector<std::uint8_t>>{std::move(out), Error{}};
  }
  std::vector<std::pair<std::int32_t, std::int32_t>> tempos;
  for (const ConkerTrack& trk : origDecoded->tracks) {
    for (const ConkerEvent& ev : trk.events) {
      if (ev.kind == ConkerEventKind::Tempo) tempos.emplace_back(ev.tick, ev.tempoMicrosPerQuarter);
    }
    if (!tempos.empty()) break;
  }
  if (!tempos.empty()) {
    std::stable_sort(tempos.begin(), tempos.end(),
                     [](const auto& a, const auto& b) { return a.first < b.first; });
    const std::uint32_t tempoOffset = static_cast<std::uint32_t>(out.size());
    std::int32_t lastTick = 0;
    for (const auto& [tick, uspq] : tempos) {
      const std::uint32_t delta = static_cast<std::uint32_t>(std::max(0, tick - lastTick));
      lastTick = tick;
      appendVlq(out, delta);
      out.push_back(0xFFu);
      out.push_back(0x51u);
      const std::uint32_t v = static_cast<std::uint32_t>(std::max(1, uspq));
      out.push_back(static_cast<std::uint8_t>((v >> 16) & 0xFFu));
      out.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFFu));
      out.push_back(static_cast<std::uint8_t>(v & 0xFFu));
    }
    out.push_back(0x00u);
    out.push_back(0xFFu);
    out.push_back(0x2Fu);
    writeU32(out, 8u + 4u * static_cast<std::size_t>(hostSlot), tempoOffset);
  }
  return Result<std::vector<std::uint8_t>>{std::move(out), Error{}};
}

Result<BanjoTooieBank> locateBanjoTooieBank(std::span<const std::uint8_t> rom,
                                            const BanjoTooieAssetTable& table) {
  const std::uint64_t scanStart = (static_cast<std::uint64_t>(table.dataEnd) + 3ull) & ~3ull;
  const std::uint64_t scanEnd = std::min<std::uint64_t>(rom.size(), scanStart + 0x400ull);
  for (std::uint64_t at = scanStart; at + 8 <= scanEnd; at += 4) {
    int instCount = 0;
    int pad = 0;
    std::int32_t sampleRate = 0;
    if (!readU16(rom, at, &instCount) || !readU16(rom, at + 2, &pad) ||
        !readI32(rom, at + 4, &sampleRate)) {
      continue;
    }
    if (instCount <= 0 || instCount > 512 || pad != 0) continue;
    if (sampleRate < 8000 || sampleRate > 48000) continue;
    const std::uint64_t instEnd = 8ull + static_cast<std::uint64_t>(instCount) * 18ull;
    const std::uint64_t soundsStart = (instEnd + 3ull) & ~3ull;
    if (at + soundsStart > rom.size()) continue;
    std::uint32_t totalSounds = 0;
    bool validInsts = true;
    for (int i = 0; i < instCount; ++i) {
      int scnt = 0;
      int sidx = 0;
      if (!readU16(rom, at + 8ull + 18ull * i + 14ull, &scnt) ||
          !readU16(rom, at + 8ull + 18ull * i + 16ull, &sidx)) {
        validInsts = false;
        break;
      }
      totalSounds = std::max(totalSounds, static_cast<std::uint32_t>(sidx + scnt));
    }
    if (!validInsts || totalSounds == 0) continue;
    const std::uint64_t controlBytes = soundsStart + static_cast<std::uint64_t>(totalSounds) * 216ull;
    const std::uint64_t sampleStart = (at + controlBytes + 15ull) & ~15ull;
    if (sampleStart >= rom.size()) continue;
    const auto control = rom.subspan(static_cast<std::size_t>(at), static_cast<std::size_t>(controlBytes));
    const auto samples = rom.subspan(static_cast<std::size_t>(sampleStart));
    auto parsed = parseConkerBank(control, control, samples, ConkerBankPointers::BanjoTooieFlat);
    if (!parsed.ok() || parsed->parseErrors != 0 || parsed->sounds.empty()) continue;
    std::uint64_t furthest = 0;
    for (const ConkerWaveTable& wave : parsed->waves) {
      furthest = std::max<std::uint64_t>(furthest,
                                         static_cast<std::uint64_t>(wave.sampleOffset) +
                                             static_cast<std::uint64_t>(wave.sampleBytes));
    }
    const std::uint64_t sampleBytes = (furthest + 15ull) & ~15ull;
    if (sampleStart + sampleBytes > rom.size()) continue;

    BanjoTooieBank bank;
    bank.controlOffset = static_cast<std::uint32_t>(at);
    bank.controlBytes = static_cast<std::uint32_t>(controlBytes);
    bank.sampleOffset = static_cast<std::uint32_t>(sampleStart);
    bank.sampleBytes = static_cast<std::uint32_t>(sampleBytes);
    bank.instruments = static_cast<int>(parsed->instruments.size());
    bank.sounds = static_cast<int>(parsed->sounds.size());
    bank.sfxSounds = !parsed->instruments.empty() ? static_cast<int>(parsed->instruments.front().sounds.size()) : 0;
    bank.sampleRate = parsed->sampleRate;
    bank.note = "flat bank at " + hex(bank.controlOffset) + " (" + std::to_string(bank.instruments) +
                " instrument(s), " + std::to_string(bank.sounds) + " sound(s), " +
                std::to_string(bank.sfxSounds) + " SFX, " + std::to_string(bank.sampleRate) +
                " Hz; samples at " + hex(bank.sampleOffset) + ", " +
                std::to_string(bank.sampleBytes) + " byte(s))";
    return Result<BanjoTooieBank>{std::move(bank), Error{}};
  }
  return fail<BanjoTooieBank>(Code::NoSequence,
                              "no Banjo-Tooie flat sound bank found after FST data end at " + hex(table.dataEnd));
}

ConkerFxParameters banjoTooieFxParameters() {
  // `core1` `sEffectsChain` at `0x8003CA44` (decompressed `0x1E54574`):
  // 8 sections on a 0x1A40 (6,720-sample) delay line at 22,050 Hz.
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
  constexpr RawSection kSections[8] = {
      {0, 192, 9830, -9830, 0, 0, 0, 0},
      {192, 392, 9830, -9830, 0x2B84, 0, 0, 0},
      {880, 2816, 16384, -16384, 0x11EB, 0, 0, 0},
      {1056, 2112, 8192, -8192, 0, 0, 0, 0},
      {3528, 6168, 16384, -16384, 0x11EB, 0, 0, 0},
      {3704, 5288, 8192, -8192, 0, 0, 0, 0},
      {5288, 5952, 8192, -8192, 0, 0, 0, 0},
      {0, 6520, 13000, -13000, 0, 0x017C, 0xA, 0},
  };
  ConkerFxParameters parameters;
  parameters.bus[0].sectionCount = 8;
  parameters.bus[0].lengthSamples = 0x1A40;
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
  parameters.note = "aux-bus parameters: Banjo-Tooie AL_FX_CUSTOM chain (0x8003CA44), "
                    "8 section(s) on a 6720-sample line at 22050 Hz; bus 1 unused";
  return parameters;
}

Result<N64SetImage> buildBanjoTooieSet(std::span<const std::uint8_t> rom, std::string* detail) {
  auto table = locateBanjoTooieAssetTable(rom);
  if (!table.ok()) {
    Result<N64SetImage> refused;
    refused.error = table.error;
    return refused;
  }
  auto bank = locateBanjoTooieBank(rom, *table);
  if (!bank.ok()) {
    Result<N64SetImage> refused;
    refused.error = bank.error;
    return refused;
  }
  auto musicEntries = listBanjoTooieMusicEntries(rom, *table);
  if (!musicEntries.ok()) {
    Result<N64SetImage> refused;
    refused.error = musicEntries.error;
    return refused;
  }

  std::vector<N64SetInput> inputs;
  std::vector<std::vector<std::uint8_t>> sequences;
  inputs.reserve(2u + musicEntries->size() + std::size(kVariations));
  sequences.reserve(musicEntries->size() + std::size(kVariations));

  const auto add = [&inputs](N64BlobKind kind, std::string name, std::span<const std::uint8_t> bytes) {
    N64SetInput input;
    input.kind = kind;
    input.name = std::move(name);
    input.bytes = bytes;
    inputs.push_back(std::move(input));
  };

  add(N64BlobKind::ConkerControl, "banjo2.ctl (flat sound bank)",
      rom.subspan(bank->controlOffset, bank->controlBytes));
  add(N64BlobKind::SampleBank, "banjo2.tbl (VADPCM store)",
      rom.subspan(bank->sampleOffset, bank->sampleBytes));

  for (const BanjoTooieMusicEntry& entry : *musicEntries) {
    auto inflated = inflateBanjoTooieMusic(rom, entry);
    if (!inflated.ok()) {
      Result<N64SetImage> refused;
      refused.error = Error{inflated.error.code,
                            "music track " + std::to_string(entry.relIndex) + " (" + hex(entry.assetId) +
                                "): " + inflated.error.detail,
                            inflated.error.offset};
      return refused;
    }
    const auto vars = banjoTooieVariations(entry.relIndex);
    if (!vars.empty()) {
      for (const BanjoTooieVariation& var : vars) {
        auto masked = maskBanjoTooieSequence(*inflated, var.chanMask);
        if (!masked.ok()) {
          Result<N64SetImage> refused;
          refused.error = Error{masked.error.code,
                                std::string("variation '") + var.name + "': " + masked.error.detail,
                                masked.error.offset};
          return refused;
        }
        sequences.push_back(std::move(*masked));
        add(N64BlobKind::Sequence, var.name, sequences.back());
      }
    } else {
      sequences.push_back(std::move(*inflated));
      add(N64BlobKind::Sequence, entry.name, sequences.back());
    }
  }

  const std::string note = table->note + "; " + bank->note + "; " + std::to_string(sequences.size()) +
                           " playable sequence(s) (with area variations); reverb unit: 8-section "
                           "AL_FX_CUSTOM chain on a 6720-sample line at 22050 Hz";
  if (detail != nullptr) *detail = note;
  return buildSetImage(inputs, MmlAbiId::BanjoTooie, "Banjo-Tooie (N64)", note);
}

}  // namespace akseq::codec::n64

