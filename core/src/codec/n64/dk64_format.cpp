// Akao Sequencer — Donkey Kong 64 (Nintendo 64): pointer table, LZB/GZIP containers,
// the two `B1` bank files, and the `AL_FX_CUSTOM` reverb block.
// See `dk64.h` for the measured layouts and laws these parses serve.

#include "akseq/codec/n64/dk64.h"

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

// Song names from dk64_decomp `include/enums.h` (`MUSIC_0_SILENCE .. MUSIC_174_NINTENDO_LOGO`).
constexpr std::array<const char*, 175> kMusicNames{
    "Silence",                            // 0
    "Jungle Japes Starting Area",         // 1
    "Cranky's Lab",                       // 2
    "Jungle Japes Minecart",              // 3
    "Jungle Japes Army Dillo",            // 4
    "Jungle Japes Caves Underground",     // 5
    "Funky's Hut",                        // 6
    "Unused Coin Pickup",                 // 7
    "Bonus Minigames",                    // 8
    "Triangle Trample",                   // 9
    "Guitar Gazump",                      // 10
    "Bongo Blast",                        // 11
    "Trombone Tremor",                    // 12
    "Saxophone Slam",                     // 13
    "Angry Aztec",                        // 14
    "Transformation",                     // 15
    "Mini Monkey",                        // 16
    "Hunky Chunky",                       // 17
    "GB Key Get",                         // 18
    "Angry Aztec Beetle Slide",           // 19
    "Oh Banana",                          // 20
    "Angry Aztec Temple",                 // 21
    "Company Coin Get",                   // 22
    "Banana Coin Get",                    // 23
    "Going Through Vulture Ring",         // 24
    "Angry Aztec Dogadon",                // 25
    "Angry Aztec 5DT",                    // 26
    "Frantic Factory Car Race",           // 27
    "Frantic Factory",                    // 28
    "Snide's HQ",                         // 29
    "Jungle Japes Tunnels",               // 30
    "Candy's Music Shop",                 // 31
    "Minecart Coin Get",                  // 32
    "Melon Slice Get",                    // 33
    "Pause Menu",                         // 34
    "Crystal Coconut Get",                // 35
    "Rambi",                              // 36
    "Angry Aztec Tunnels",                // 37
    "Water Droplets",                     // 38
    "Frantic Factory Mad Jack",           // 39
    "Success",                            // 40
    "Start To Pause Game",                // 41
    "Failure",                            // 42
    "DK Transition Opening",              // 43
    "DK Transition Closing",              // 44
    "Unused High Pitched Japes",          // 45
    "Fairy Tick",                         // 46
    "Melon Slice Drop",                   // 47
    "Angry Aztec Chunky Klaptraps",       // 48
    "Frantic Factory Crusher Room",       // 49
    "Jungle Japes Baboon Blast",          // 50
    "Frantic Factory R&D",                // 51
    "Frantic Factory Production Room",    // 52
    "Troff N Scoff",                      // 53
    "Boss Defeat",                        // 54
    "Angry Aztec Baboon Blast",           // 55
    "Gloomy Galleon Outside",             // 56
    "Boss Unlock",                        // 57
    "Awaiting Entering The Boss",         // 58
    "Generic Twinkly Sounds",             // 59
    "Gloomy Galleon Pufftoss",            // 60
    "Gloomy Galleon Seal Race",           // 61
    "Gloomy Galleon Tunnels",             // 62
    "Gloomy Galleon Lighthouse",          // 63
    "Battle Arena",                       // 64
    "Drop Coins Minecart",                // 65
    "Fairy Nearby",                       // 66
    "Checkpoint",                         // 67
    "Fungi Forest Day",                   // 68
    "Blueprint Get",                      // 69
    "Fungi Forest Night",                 // 70
    "Strong Kong",                        // 71
    "Rocketbarrel Boost",                 // 72
    "Orangstand Sprint",                  // 73
    "Fungi Forest Minecart",              // 74
    "DK Rap",                             // 75
    "Blueprint Drop",                     // 76
    "Gloomy Galleon 2DS",                 // 77
    "Gloomy Galleon 5DS Submarine",       // 78
    "Gloomy Galleon Pearls Chest",        // 79
    "Gloomy Galleon Mermaid Palace",      // 80
    "Fungi Forest Dogadon",               // 81
    "Mad Maze Maul",                      // 82
    "Crystal Caves",                      // 83
    "Crystal Caves Giant Kosha Tantrum",  // 84
    "Nintendo Logo Old",                  // 85
    "Success Races",                      // 86
    "Failure Races Try Again",            // 87
    "Bonus Barrel Introduction",          // 88
    "Stealthy Snoop",                     // 89
    "Minecart Mayhem",                    // 90
    "Gloomy Galleon Mechanical Fish",     // 91
    "Gloomy Galleon Baboon Blast",        // 92
    "Fungi Forest Anthill",               // 93
    "Fungi Forest Barn",                  // 94
    "Fungi Forest Mill",                  // 95
    "Generic Seaside Sounds",             // 96
    "Fungi Forest Spider",                // 97
    "Fungi Forest Mushroom Top Rooms",    // 98
    "Fungi Forest Giant Mushroom",        // 99
    "Boss Introduction",                  // 100
    "Tag Barrel All Of Them",             // 101
    "Crystal Caves Beetle Race",          // 102
    "Crystal Caves Igloos",               // 103
    "Mini Boss",                          // 104
    "Creepy Castle",                      // 105
    "Creepy Castle Minecart",             // 106
    "Baboon Balloon",                     // 107
    "Gorilla Gone",                       // 108
    "DK Isles",                           // 109
    "DK Isles K. Rool's Ship",            // 110
    "DK Isles Banana Fairy Island",       // 111
    "DK Isles K. Lumsy's Prison",         // 112
    "Hideout Helm Blast o Matic On",      // 113
    "Move Get",                           // 114
    "Gun Get",                            // 115
    "Hideout Helm Blast o Matic Off",     // 116
    "Hideout Helm Bonus Barrels",         // 117
    "Crystal Caves Cabins",               // 118
    "Crystal Caves Rotating Room",        // 119
    "Crystal Caves Tile Flipping",        // 120
    "Creepy Castle Tunnels",              // 121
    "Intro Story Medley",                 // 122
    "Training Grounds",                   // 123
    "Enguarde",                           // 124
    "K. Lumsy Celebration",               // 125
    "Creepy Castle Crypt",                // 126
    "Headphones Get",                     // 127
    "Pearl Get",                          // 128
    "Creepy Castle Dungeon w/ Chains",    // 129
    "Angry Aztec Lobby",                  // 130
    "Jungle Japes Lobby",                 // 131
    "Frantic Factory Lobby",              // 132
    "Gloomy Galleon Lobby",               // 133
    "Main Menu",                          // 134
    "Creepy Castle Inner Crypts",         // 135
    "Creepy Castle Ballroom",             // 136
    "Creepy Castle Greenhouse",           // 137
    "K. Rool's Theme",                    // 138
    "Creepy Castle Shed",                 // 139
    "Creepy Castle Wind Tower",           // 140
    "Creepy Castle Tree",                 // 141
    "Creepy Castle Museum",               // 142
    "Baboon Blast Final Star",            // 143
    "Drop Rainbow Coin",                  // 144
    "Rainbow Coin Get",                   // 145
    "Normal Star",                        // 146
    "Bean Get",                           // 147
    "Crystal Caves Army Dillo",           // 148
    "Creepy Castle Kut Out",              // 149
    "Creepy Castle Dungeon w/o Chains",   // 150
    "Banana Medal Get",                   // 151
    "K. Rool's Battle",                   // 152
    "Fungi Forest Lobby",                 // 153
    "Crystal Caves Lobby",                // 154
    "Creepy Castle Lobby",                // 155
    "Hideout Helm Lobby",                 // 156
    "Creepy Castle Trash Can",            // 157
    "End Sequence",                       // 158
    "K. Lumsy Ending",                    // 159
    "Jungle Japes",                       // 160
    "Jungle Japes Cranky's Area",         // 161
    "K. Rool Takeoff",                    // 162
    "Crystal Caves Baboon Blast",         // 163
    "Fungi Forest Baboon Blast",          // 164
    "Creepy Castle Baboon Blast",         // 165
    "DK Isles Snide's Room",              // 166
    "K. Rool's Entrance",                 // 167
    "Monkey Smash",                       // 168
    "Fungi Forest Rabbit Race",           // 169
    "Game Over",                          // 170
    "Wrinkly Kong",                       // 171
    "100th CB Get",                       // 172
    "K. Rool's Defeat",                   // 173
    "Nintendo Logo",                      // 174
};

constexpr int kSignatureEntries = 4;
constexpr std::uint32_t kPointerOffsetMask = 0x7FFFFFFFu;
constexpr std::uint32_t kBankRevision = 0x4231u;  // 'B1'
constexpr std::uint32_t kMaxControlBytes = 0x80000u;
constexpr std::uint32_t kMaxSampleBytes = 32u * 1024u * 1024u;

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

[[nodiscard]] std::uint32_t controlExtent(std::span<const std::uint8_t> ctl) noexcept {
  int revision = 0;
  int bankCount = 0;
  if (!readU16(ctl, 0, &revision) || !readI16(ctl, 2, &bankCount)) return 0;
  if (revision != static_cast<int>(kBankRevision) || bankCount < 1 || bankCount > 8) return 0;
  std::uint32_t extent = 4u + 4u * static_cast<std::uint32_t>(bankCount);
  if (extent > ctl.size()) return 0;
  for (int b = 0; b < bankCount; ++b) {
    std::uint32_t bank = 0;
    if (!readU32(ctl, 4ull + 4ull * static_cast<std::uint64_t>(b), &bank)) return 0;
    if (bank < extent || bank + 12u > ctl.size()) return 0;
    int instruments = 0;
    std::int32_t rate = 0;
    if (!readI16(ctl, bank, &instruments) || !readI32(ctl, bank + 4, &rate)) return 0;
    if (instruments < 1 || instruments > 256 || rate < 8000 || rate > 48000) return 0;
    extent = std::max(extent, bank + 12u + 4u * static_cast<std::uint32_t>(instruments));
    if (extent > ctl.size()) return 0;
  }
  return extent;
}

}  // namespace

const char* dk64MusicName(std::size_t index) noexcept {
  return index < kMusicNames.size() ? kMusicNames[index] : "";
}

std::size_t dk64MusicNameCount() noexcept { return kMusicNames.size(); }

// =================================================================================================
// BlastCorps LZB & GZIP containers
// =================================================================================================

Result<std::vector<std::uint8_t>> decompressDk64Lzb(std::span<const std::uint8_t> data,
                                                    std::size_t* bytesConsumed,
                                                    std::uint32_t maxOutputBytes) {
  if (bytesConsumed != nullptr) *bytesConsumed = 0;
  if (data.empty()) {
    return fail<std::vector<std::uint8_t>>(Code::TooSmall, "LZB stream is empty");
  }
  if (maxOutputBytes == 0 || maxOutputBytes > kDk64MaxInflatedBytes) {
    return fail<std::vector<std::uint8_t>>(Code::UnsupportedValue,
                                           "LZB output bound is outside 1.." +
                                               std::to_string(kDk64MaxInflatedBytes));
  }

  std::array<std::uint8_t, 0x2000> ring{};
  std::vector<std::uint8_t> out;
  out.reserve(std::min<std::uint32_t>(maxOutputBytes, 262144u));

  std::size_t pos = 0;
  std::uint32_t bitBuffer = 0;
  int bitCount = 0;
  std::uint32_t base = 0;

  const auto readBits = [&](int count, std::uint32_t* value) -> bool {
    while (bitCount < count) {
      if (pos >= data.size()) return false;
      bitBuffer = (bitBuffer << 8) | static_cast<std::uint32_t>(data[pos++]);
      bitCount += 8;
    }
    bitCount -= count;
    *value = (bitBuffer >> bitCount) & ((1u << count) - 1u);
    bitBuffer &= (1u << bitCount) - 1u;
    return true;
  };

  for (;;) {
    std::uint32_t flag = 0;
    if (!readBits(1, &flag)) {
      return fail<std::vector<std::uint8_t>>(Code::Inflate, "LZB: truncated flag bit", pos);
    }
    if (flag != 0u) {
      std::uint32_t literal = 0;
      if (!readBits(8, &literal)) {
        return fail<std::vector<std::uint8_t>>(Code::Inflate, "LZB: truncated literal byte", pos);
      }
      if (out.size() + 1u > maxOutputBytes) {
        return fail<std::vector<std::uint8_t>>(Code::Inflate, "LZB: decompressed output exceeds bound", pos);
      }
      const auto byte = static_cast<std::uint8_t>(literal);
      out.push_back(byte);
      base = (base + 1u) & 0x1FFFu;
      ring[base] = byte;
    } else {
      std::uint32_t offset = 0;
      if (!readBits(13, &offset)) {
        return fail<std::vector<std::uint8_t>>(Code::Inflate, "LZB: truncated ring offset", pos);
      }
      if (offset == 0u) break;
      std::uint32_t lengthBits = 0;
      if (!readBits(3, &lengthBits)) {
        return fail<std::vector<std::uint8_t>>(Code::Inflate, "LZB: truncated match length", pos);
      }
      const std::uint32_t count = lengthBits + 3u;
      if (out.size() + count > maxOutputBytes) {
        return fail<std::vector<std::uint8_t>>(Code::Inflate, "LZB: decompressed output exceeds bound", pos);
      }
      for (std::uint32_t i = 0; i < count; ++i) {
        const std::uint8_t byte = ring[(offset + i) & 0x1FFFu];
        out.push_back(byte);
        base = (base + 1u) & 0x1FFFu;
        ring[base] = byte;
      }
    }
  }

  if ((pos & 1u) != 0u && pos < data.size()) ++pos;
  if (bytesConsumed != nullptr) *bytesConsumed = pos;
  return Result<std::vector<std::uint8_t>>{std::move(out), Error{}};
}

Result<std::vector<std::uint8_t>> inflateDk64Gzip(std::span<const std::uint8_t> chunk,
                                                  std::uint32_t maxOutputBytes) {
  if (chunk.size() < 10) {
    return fail<std::vector<std::uint8_t>>(Code::TooSmall, "GZIP chunk is shorter than its 10-byte header");
  }
  if (chunk[0] != 0x1Fu || chunk[1] != 0x8Bu || chunk[2] != 0x08u) {
    return fail<std::vector<std::uint8_t>>(
        Code::BadSignature,
        "not a GZIP deflate chunk (magic " +
            hex((static_cast<std::uint64_t>(chunk[0]) << 16) |
                (static_cast<std::uint64_t>(chunk[1]) << 8) | chunk[2]) +
            ")",
        0);
  }
  if (maxOutputBytes == 0 || maxOutputBytes > kDk64MaxInflatedBytes) {
    return fail<std::vector<std::uint8_t>>(Code::UnsupportedValue,
                                           "GZIP bound is outside 1.." +
                                               std::to_string(kDk64MaxInflatedBytes));
  }

  std::vector<std::uint8_t> out;
  z_stream stream{};
  if (inflateInit2(&stream, 16 + MAX_WBITS) != Z_OK) {
    return fail<std::vector<std::uint8_t>>(Code::Inflate, "GZIP: inflateInit2(16+MAX_WBITS) failed");
  }
  stream.next_in = const_cast<Bytef*>(reinterpret_cast<const Bytef*>(chunk.data()));
  stream.avail_in = static_cast<uInt>(chunk.size());
  std::uint8_t buffer[16 * 1024];
  for (;;) {
    stream.next_out = buffer;
    stream.avail_out = sizeof(buffer);
    const int rc = inflate(&stream, Z_NO_FLUSH);
    const std::size_t produced = sizeof(buffer) - stream.avail_out;
    if (out.size() + produced > maxOutputBytes) {
      inflateEnd(&stream);
      return fail<std::vector<std::uint8_t>>(Code::Inflate, "GZIP: inflated stream exceeds bound");
    }
    out.insert(out.end(), buffer, buffer + produced);
    if (rc == Z_STREAM_END) break;
    if (rc != Z_OK) {
      inflateEnd(&stream);
      return fail<std::vector<std::uint8_t>>(
          Code::Inflate,
          std::string("GZIP: ") + (stream.msg != nullptr ? stream.msg : "corrupt or truncated stream"));
    }
    if (stream.avail_in == 0 && produced == 0) {
      inflateEnd(&stream);
      return fail<std::vector<std::uint8_t>>(Code::Inflate, "GZIP: stream is truncated");
    }
  }
  inflateEnd(&stream);
  return Result<std::vector<std::uint8_t>>{std::move(out), Error{}};
}

// =================================================================================================
// The music table (Master Pointer Table -> Table 0)
// =================================================================================================

namespace {

std::vector<Dk64MusicEntry> tryReadTable0(std::span<const std::uint8_t> rom, std::uint32_t pt) {
  std::vector<Dk64MusicEntry> entries;
  if (static_cast<std::uint64_t>(pt) + 32u * 4u > rom.size()) return entries;
  std::uint32_t prev = 0;
  for (int t = 0; t < 27; ++t) {
    std::uint32_t rel = 0;
    if (!readU32(rom, static_cast<std::uint64_t>(pt) + 4ull * static_cast<std::uint64_t>(t), &rel)) {
      return {};
    }
    if (t == 0) {
      if (rel < 0x6Cu || rel > 0x400u || (rel % 4u) != 0u) return {};
    } else if (rel <= prev) {
      return {};
    }
    if (static_cast<std::uint64_t>(pt) + rel >= rom.size()) return {};
    prev = rel;
  }

  std::uint32_t t0Rel = 0;
  (void)readU32(rom, pt, &t0Rel);
  const std::uint32_t t0Abs = pt + t0Rel;
  std::uint32_t rawFirst = 0;
  if (!readU32(rom, t0Abs, &rawFirst)) return entries;
  const std::uint32_t firstRel = rawFirst & kPointerOffsetMask;
  if (firstRel <= t0Rel || ((firstRel - t0Rel) % 4u) != 0u) return entries;
  const std::uint32_t entryCount = (firstRel - t0Rel) / 4u - 1u;
  if (entryCount < 4u || entryCount > 1024u) return entries;
  if (static_cast<std::uint64_t>(t0Abs) + 4ull * (static_cast<std::uint64_t>(entryCount) + 1u) >
      rom.size()) {
    return entries;
  }

  std::uint32_t prevOffset = firstRel;
  std::vector<std::uint32_t> offsets(entryCount + 1u, 0);
  offsets[0] = firstRel;
  for (std::uint32_t i = 1; i <= entryCount; ++i) {
    std::uint32_t raw = 0;
    if (!readU32(rom, static_cast<std::uint64_t>(t0Abs) + 4ull * i, &raw)) return {};
    const std::uint32_t off = raw & kPointerOffsetMask;
    if (off < prevOffset || static_cast<std::uint64_t>(pt) + off > rom.size()) return {};
    offsets[i] = off;
    prevOffset = off;
  }

  entries.reserve(entryCount);
  for (std::uint32_t i = 0; i < entryCount; ++i) {
    Dk64MusicEntry entry;
    entry.tableIndex = i;
    const char* listed = dk64MusicName(i);
    entry.name = (listed != nullptr && listed[0] != '\0') ? std::string(listed)
                                                          : ("Music " + std::to_string(i));
    const std::uint32_t span = offsets[i + 1u] - offsets[i];
    if (span > 0u) {
      const std::uint64_t abs = static_cast<std::uint64_t>(pt) + offsets[i];
      if (abs + span > rom.size()) return {};
      if (span < 10u || rom[static_cast<std::size_t>(abs)] != 0x1Fu ||
          rom[static_cast<std::size_t>(abs) + 1] != 0x8Bu) {
        return {};
      }
      entry.romOffset = static_cast<std::uint32_t>(abs);
      entry.compressedBytes = span;
    }
    entries.push_back(std::move(entry));
  }
  return entries;
}

}  // namespace

Result<Dk64MusicTable> locateDk64MusicTable(std::span<const std::uint8_t> rom) {
  if (rom.size() < 0x1000) {
    return fail<Dk64MusicTable>(Code::TooSmall, "the image is too small to hold an N64 cartridge");
  }
  int candidates = 0;
  std::vector<Dk64MusicTable> hits;
  for (std::uint64_t pt = 0x1000; pt + 0x200 <= rom.size(); pt += 4) {
    // Cheap pre-filter: word 0 is 0x0000006C..0x00000400 (usually 0x100) and word 1 > word 0.
    if (rom[static_cast<std::size_t>(pt)] != 0 || rom[static_cast<std::size_t>(pt) + 1] != 0) continue;
    const std::uint32_t w0 = (static_cast<std::uint32_t>(rom[static_cast<std::size_t>(pt) + 2]) << 8) |
                             rom[static_cast<std::size_t>(pt) + 3];
    if (w0 < 0x6Cu || w0 > 0x400u || (w0 & 3u) != 0u) continue;

    std::vector<Dk64MusicEntry> entries = tryReadTable0(rom, static_cast<std::uint32_t>(pt));
    if (entries.empty()) continue;
    ++candidates;

    int checked = 0;
    bool ok = true;
    for (const Dk64MusicEntry& entry : entries) {
      if (entry.compressedBytes == 0) continue;
      auto inflated = inflateDk64Gzip(rom.subspan(entry.romOffset, entry.compressedBytes));
      if (!inflated.ok() || !opensOnCompactSequence(inflated.value)) {
        ok = false;
        break;
      }
      if (++checked >= kSignatureEntries) break;
    }
    if (!ok || checked == 0) {
      --candidates;
      continue;
    }

    Dk64MusicTable table;
    table.pointerTableOffset = static_cast<std::uint32_t>(pt);
    std::uint32_t t0Rel = 0;
    (void)readU32(rom, pt, &t0Rel);
    table.tableOffset = static_cast<std::uint32_t>(pt) + t0Rel;
    int sequences = 0;
    for (const Dk64MusicEntry& entry : entries) {
      if (entry.compressedBytes != 0) ++sequences;
    }
    table.sequences = sequences;
    table.entries = std::move(entries);
    table.note = "master pointer table at " + hex(pt) + ", music table 0 at " + hex(table.tableOffset) +
                 ": " + std::to_string(table.entries.size()) + " entry(s), " +
                 std::to_string(sequences) + " with data";
    hits.push_back(std::move(table));
    if (hits.size() > 1) break;
  }

  if (hits.empty()) {
    return fail<Dk64MusicTable>(
        Code::NoSequence,
        "no Donkey Kong 64 pointer table in this image (" + std::to_string(candidates) + " candidate(s))");
  }
  if (hits.size() > 1) {
    return fail<Dk64MusicTable>(Code::CorruptHeader,
                                "more than one DK64 pointer table passes (" + std::to_string(hits.size()) +
                                    "); refusing to pick one");
  }
  return Result<Dk64MusicTable>{std::move(hits.front()), Error{}};
}

Result<std::vector<std::uint8_t>> inflateDk64Music(std::span<const std::uint8_t> rom,
                                                   const Dk64MusicTable& table, std::size_t index) {
  if (index >= table.entries.size()) {
    return fail<std::vector<std::uint8_t>>(Code::UnsupportedValue,
                                           "music entry " + std::to_string(index) + " is outside the table's " +
                                               std::to_string(table.entries.size()) + " entry(ies)");
  }
  const Dk64MusicEntry& entry = table.entries[index];
  if (entry.compressedBytes == 0) {
    return fail<std::vector<std::uint8_t>>(Code::NoSequence,
                                           "music entry " + std::to_string(index) + " (" + entry.name +
                                               ") is an empty slot");
  }
  if (static_cast<std::uint64_t>(entry.romOffset) + entry.compressedBytes > rom.size()) {
    return fail<std::vector<std::uint8_t>>(Code::CorruptHeader, "music entry leaves the ROM image");
  }
  return inflateDk64Gzip(rom.subspan(entry.romOffset, entry.compressedBytes));
}

// =================================================================================================
// The bank files (LZB-compressed `B1` ALBankFiles)
// =================================================================================================

Result<Dk64Banks> locateDk64Banks(std::span<const std::uint8_t> rom) {
  Dk64Banks banks;
  std::vector<Dk64Bank> found;
  // Every LZB stream encoding 'B' (0x42), '1' (0x31), 0x00 starts with bits:
  //   1 01000010  1 00110001  1 00000000 ...  => bytes A1 4C 60 (10100001 01001100 01100000).
  for (std::uint64_t at = 0x1000; at + 16 <= rom.size(); at += 2) {
    if (rom[static_cast<std::size_t>(at)] != 0xA1u ||
        rom[static_cast<std::size_t>(at) + 1] != 0x4Cu ||
        rom[static_cast<std::size_t>(at) + 2] != 0x60u) {
      continue;
    }
    const std::size_t maxCompRoom = static_cast<std::size_t>(
        std::min<std::uint64_t>(kMaxControlBytes, rom.size() - at));
    std::size_t consumed = 0;
    auto decompressed = decompressDk64Lzb(rom.subspan(static_cast<std::size_t>(at), maxCompRoom),
                                          &consumed, kMaxControlBytes);
    if (!decompressed.ok() || consumed == 0) continue;
    if (controlExtent(decompressed.value) == 0) continue;
    ++banks.candidates;

    const std::uint64_t tableStart = (at + consumed + 15ull) & ~15ull;
    if (tableStart >= rom.size()) continue;
    const std::uint64_t tableRoom = std::min<std::uint64_t>(kMaxSampleBytes, rom.size() - tableStart);
    const std::span<const std::uint8_t> control(decompressed.value);
    const auto samples = rom.subspan(static_cast<std::size_t>(tableStart),
                                     static_cast<std::size_t>(tableRoom));
    auto parsed = parseConkerBank(control, control, samples, ConkerBankPointers::PlainOffsetsDirect);
    if (!parsed.ok() || parsed->parseErrors != 0 || parsed->sounds.empty()) continue;

    std::uint64_t furthest = 0;
    for (const ConkerWaveTable& wave : parsed->waves) {
      furthest = std::max<std::uint64_t>(furthest,
                                         static_cast<std::uint64_t>(wave.sampleOffset) +
                                             static_cast<std::uint64_t>(wave.sampleBytes));
    }
    Dk64Bank bank;
    bank.controlOffset = static_cast<std::uint32_t>(at);
    bank.compressedControlBytes = static_cast<std::uint32_t>(consumed);
    bank.controlBytes = static_cast<std::uint32_t>(decompressed->size());
    bank.sampleOffset = static_cast<std::uint32_t>(tableStart);
    bank.sampleBytes = static_cast<std::uint32_t>((furthest + 15ull) & ~15ull);
    bank.instruments = static_cast<int>(parsed->instruments.size());
    bank.sounds = static_cast<int>(parsed->sounds.size());
    bank.sampleRate = parsed->sampleRate;
    bank.ctlBytes = std::move(decompressed.value);
    found.push_back(std::move(bank));
  }

  if (found.empty()) {
    return fail<Dk64Banks>(Code::NoSequence,
                           "no Donkey Kong 64 bank file in this image (" +
                               std::to_string(banks.candidates) + " LZB `B1` candidate(s))");
  }

  std::stable_sort(found.begin(), found.end(),
                   [](const Dk64Bank& a, const Dk64Bank& b) { return a.instruments > b.instruments; });
  banks.music = std::move(found.front());
  if (found.size() > 1) banks.sfx = std::move(found[1]);

  banks.note = "music bank LZB at " + hex(banks.music.controlOffset) + " (" +
               std::to_string(banks.music.compressedControlBytes) + " -> " +
               std::to_string(banks.music.controlBytes) + " B, " +
               std::to_string(banks.music.instruments) + " instrument(s), " +
               std::to_string(banks.music.sounds) + " sound(s), " +
               std::to_string(banks.music.sampleRate) + " Hz; samples at " +
               hex(banks.music.sampleOffset) + ", " + std::to_string(banks.music.sampleBytes) + " B)";
  if (banks.sfx.sounds > 0) {
    banks.note += "; sound bank LZB at " + hex(banks.sfx.controlOffset) + " (" +
                  std::to_string(banks.sfx.instruments) + " instrument(s), " +
                  std::to_string(banks.sfx.sounds) + " sound(s), samples at " +
                  hex(banks.sfx.sampleOffset) + ", " + std::to_string(banks.sfx.sampleBytes) + " B)";
  }
  return Result<Dk64Banks>{std::move(banks), Error{}};
}

// =================================================================================================
// The reverb (`D_global_asm_807452D0`)
// =================================================================================================

ConkerFxParameters dk64FxParameters() {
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
      {192, 392, 9830, -9830, 11140, 0, 0, 0},
      {880, 2816, 16384, -16384, 4587, 0, 0, 0},
      {1056, 2112, 8192, -8192, 0, 0, 0, 0},
      {3528, 6168, 16384, -16384, 4587, 0, 0, 0},
      {3704, 5288, 8192, -8192, 0, 0, 0, 0},
      {5288, 5952, 8192, -8192, 0, 0, 0, 0},
      {0, 6520, 13000, -13000, 0, 380, 10, 0},
  };
  ConkerFxParameters parameters;
  parameters.bus[0].sectionCount = 8;
  parameters.bus[0].lengthSamples = 8816;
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
  parameters.note = "aux-bus parameters: DK64 AL_FX_CUSTOM block (D_global_asm_807452D0), 8 section(s) on an "
                    "8816-sample line at 22050 Hz; bus 1 unused";
  return parameters;
}

// =================================================================================================
// The audio set
// =================================================================================================

Result<N64SetImage> buildDk64Set(std::span<const std::uint8_t> rom, std::string* detail, MmlAbiId abiHint) {
  auto table = locateDk64MusicTable(rom);
  if (!table.ok()) {
    Result<N64SetImage> refused;
    refused.error = table.error;
    return refused;
  }
  auto banks = locateDk64Banks(rom);
  if (!banks.ok()) {
    Result<N64SetImage> refused;
    refused.error = banks.error;
    return refused;
  }

  const Dk64Bank& music = banks->music;
  if (static_cast<std::uint64_t>(music.sampleOffset) + music.sampleBytes > rom.size()) {
    Result<N64SetImage> refused;
    refused.error = Error{Code::CorruptHeader,
                          "the music bank's sample table at " + hex(music.sampleOffset) + " leaves the image",
                          0};
    return refused;
  }

  std::vector<N64SetInput> inputs;
  std::vector<std::vector<std::uint8_t>> sequences;
  inputs.reserve(4u + static_cast<std::size_t>(table->sequences));
  sequences.reserve(static_cast<std::size_t>(table->sequences));

  const auto add = [&inputs](N64BlobKind kind, std::string name, std::span<const std::uint8_t> bytes) {
    N64SetInput input;
    input.kind = kind;
    input.name = std::move(name);
    input.bytes = bytes;
    inputs.push_back(std::move(input));
  };

  add(N64BlobKind::ConkerControl, "instruments.ctl (B1 ALBankFile)", music.ctlBytes);
  add(N64BlobKind::SampleBank, "instruments.tbl", rom.subspan(music.sampleOffset, music.sampleBytes));

  if (banks->sfx.sounds > 0 && !banks->sfx.ctlBytes.empty()) {
    if (static_cast<std::uint64_t>(banks->sfx.sampleOffset) + banks->sfx.sampleBytes > rom.size()) {
      Result<N64SetImage> refused;
      refused.error = Error{Code::CorruptHeader,
                            "the sound bank's sample table at " + hex(banks->sfx.sampleOffset) +
                                " leaves the image",
                            0};
      return refused;
    }
    add(N64BlobKind::ConkerControl, "sfx.ctl (B1 ALBankFile, the effect engine's list)",
        banks->sfx.ctlBytes);
    add(N64BlobKind::SampleBank, "sfx.tbl", rom.subspan(banks->sfx.sampleOffset, banks->sfx.sampleBytes));
  }

  for (std::size_t i = 0; i < table->entries.size(); ++i) {
    const Dk64MusicEntry& entry = table->entries[i];
    if (entry.compressedBytes == 0) continue;
    auto inflated = inflateDk64Music(rom, *table, i);
    if (!inflated.ok()) {
      Result<N64SetImage> refused;
      refused.error = Error{inflated.error.code,
                            "DK64 music entry " + std::to_string(i) + " (" + entry.name + "): " +
                                inflated.error.detail,
                            inflated.error.offset};
      return refused;
    }
    sequences.push_back(std::move(inflated.value));
    add(N64BlobKind::Sequence, entry.name, sequences.back());
  }

  std::string report = "layout=dk64\nsource=rom\n";
  report += table->note + "\n" + banks->note + "\n" + dk64FxParameters().note + "\n";

  Result<N64SetImage> built = buildSetImage(inputs, abiHint, "Donkey Kong 64", report);
  if (!built.ok()) return built;
  if (detail != nullptr) *detail = std::move(report);
  return built;
}

}  // namespace akseq::codec::n64
