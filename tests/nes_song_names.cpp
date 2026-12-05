// FF3 (NES) SONG NAMES - THE NAME ON A ROW MUST BE THE PIECE THE ROM PLAYS AT THAT NUMBER.
//
// The user, 2026-11-29: "A lot of the song names for FF3 are wrong though. should we instead go by what
// their names are in the rom?" and, 2026-12-05: "was this ever done?"
//
// THE ROM HAS NO NAMES. An iNES image holds, per track number, the address of that track's header and
// nothing else (docs/41 section 0); an ASCII scan of FF3's 512 KB finds no title, and the game asks for
// music by number alone (event command $F8 nn, a song byte in each map's properties, the battle code).
// So a name table is an ASSIGNMENT, and the question is what pins each name to its number.
//
// WHAT WENT WRONG. The FF3 column was copied from the NSF's companion .m3u by LINE NUMBER, on the
// strength of three checks (docs/41 section 3) that were all satisfied by a playlist too. It is a
// playlist: tracks $00-$2A were right and $2B-$40 were two blocks of eleven swapped - 22 of 65 rows
// named a different piece. "Boo (sound effect)" sat on the track whose data is the first part of the
// final-battle theme; "Crystal Room" sat on a single-channel piano piece.
//
// THE KEYED SOURCE is Quantam's sound-format spec (docs/38's [Q]): it lists all 65 tracks as number,
// name, header address and channel addresses. Addresses can be checked against the ROM byte for byte,
// and they are, here - 65 of 65 headers and 65 of 65 channel lists (the spec's one erratum is the BANK
// LABEL on $2B-$36, which docs/38 section 1.1 already settled: those live in bank $36).
//
// WHAT THIS GATE HOLDS, so a re-scrambled table cannot pass again:
//   1. the 65 header addresses (fixture-free constants, the spec's own table) are what the ROM's pointer
//      tables hold at those track numbers - pinned against the image, not against a document;
//   2. THE PRODUCT DECODES THOSE STREAMS: what `decodeNesRomSong` lands for each number has exactly the
//      channels the header names, the kick channel on the four tracks whose headers carry five, and
//      IDENTICAL music on every channel two tracks share;
//   3. the name is the piece the decode can vouch for: a "(sound effect)" row is a few ticks long, a
//      piano piece is one channel, the ending theme is long - and the 23 rows that were wrong are pinned
//      by literal string.
//
//   nes_song_names            the gate
//   nes_song_names --facts    the 65-row evidence table a fix round reads
//
// The ROM is a fixture and is never committed; without it part 1-3 SKIP (exit 3).

#include "akseq/codec/nes/nes_drivers.h"
#include "akseq/codec/nes/nes_rom.h"
#include "akseq/codec/nes/nes_song_names.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <map>
#include <set>
#include <string>
#include <vector>

#ifndef AKSEQ_NES_DIR
#define AKSEQ_NES_DIR "FF123NES"
#endif

namespace {

namespace akao = akseq::codec::akao;
namespace nes = akseq::codec::nes;

int g_checks = 0;
int g_failures = 0;

void check(bool condition, const std::string& message) {
  ++g_checks;
  if (!condition) {
    ++g_failures;
    std::printf("  FAIL: %s\n", message.c_str());
  }
}

void checkEq(long long actual, long long expected, const std::string& message) {
  ++g_checks;
  if (actual != expected) {
    ++g_failures;
    std::printf("  FAIL: %s (actual %lld, expected %lld)\n", message.c_str(), actual, expected);
  }
}

void checkStr(const std::string& actual, const std::string& expected, const std::string& message) {
  ++g_checks;
  if (actual != expected) {
    ++g_failures;
    std::printf("  FAIL: %s (actual \"%s\", expected \"%s\")\n", message.c_str(), actual.c_str(),
                expected.c_str());
  }
}

// THE SPEC'S OWN TABLE (Quantam, "Final Fantasy III (NES) Sound Format" v1.0, "Combined Track and
// Channel Addresses"): for each track number $00-$40, the header address and the channel addresses its
// header holds (0 = that channel is absent, $FFFF in the ROM).
struct TrackAddresses {
  std::uint16_t header;
  std::array<std::uint16_t, 5> channel;
};
constexpr std::uint16_t kFf3Addresses[65][6] = {
    {0xA032, 0xA03C, 0xA05F, 0xA067, 0, 0},      // 00 Resting at the Inn
    {0xA07C, 0xA086, 0xA1CA, 0, 0, 0},           // 01 The Prelude
    {0xA1D2, 0xA1DC, 0xA324, 0xA401, 0, 0},      // 02 Crystal Cave
    {0xA444, 0xA44E, 0xA4A6, 0xA4AE, 0, 0},      // 03 Elia, the Maiden of Water
    {0xA56A, 0xA574, 0xA641, 0, 0, 0},           // 04 Lute of Noah
    {0xA685, 0xA68F, 0xA700, 0xA774, 0, 0},      // 05 Return of the Warrior
    {0xA7F6, 0xA800, 0xA861, 0xA8BF, 0, 0},      // 06 Town of Water
    {0xA97C, 0xA986, 0xA9D6, 0xAA1F, 0xAA5F, 0xAA6E},  // 07 Fanfare
    {0xAA81, 0xAA8B, 0xAB3D, 0xAB81, 0, 0},      // 08 Chocobos!
    {0xABEF, 0xABF9, 0xAC7E, 0xACD8, 0, 0},      // 09 Good Ol' Fellows
    {0xAD36, 0xAD40, 0xADA4, 0xAE40, 0, 0},      // 0A Go Above the Clouds!
    {0xAEB9, 0xAEC3, 0xAF5A, 0xAFD6, 0, 0},      // 0B Cute Little Tozas
    {0xB042, 0xB04C, 0xB0BA, 0xB114, 0, 0},      // 0C Jinn, the Fire
    {0xB16C, 0xB176, 0xB1FA, 0xB25B, 0, 0},      // 0D Living Forest
    {0xB2B8, 0xB2C2, 0xB2E9, 0xB30E, 0, 0},      // 0E Hazardous Short Music 3
    {0xB323, 0xB32D, 0xB370, 0xB403, 0, 0},      // 0F Beneath the Horizon
    {0xB452, 0xB45C, 0xB4B2, 0xB502, 0, 0},      // 10 Time Remains
    {0xB58B, 0xB595, 0xB608, 0xB66A, 0, 0},      // 11 Vegies of Geasal
    {0xB6A8, 0xB6B2, 0xB77D, 0xB879, 0, 0},      // 12 In the Covert Town
    {0xB92A, 0xB934, 0xB9B2, 0xBA35, 0, 0},      // 13 The Requiem
    {0xBA6D, 0xBA77, 0xBB0C, 0xBBAD, 0, 0},      // 14 Opening Theme
    {0xBC54, 0xBC5E, 0xBCB5, 0xBD60, 0, 0},      // 15 Deep Under the Water
    {0xBE23, 0xBE2D, 0xBE9F, 0xBECD, 0, 0},      // 16 Shrine of Nept
    {0xBF3D, 0xBF47, 0xBF63, 0xBF74, 0, 0},      // 17 Item Get
    {0xBF81, 0xBF8B, 0xBFB8, 0xBFDC, 0, 0},      // 18 Garuda Defeat
    {0xA024, 0xA02E, 0xA090, 0xA0E5, 0, 0},      // 19 Big Chocobo!
    {0xA125, 0xA12F, 0xA175, 0xA1AB, 0, 0},      // 1A Swift Twist
    {0xA1D2, 0xA1DC, 0xA23A, 0xA268, 0, 0},      // 1B Good Morning!
    {0xA2A7, 0xA2B1, 0xA2ED, 0xA31E, 0, 0},      // 1C Dancer's Dance
    {0xA332, 0xA33C, 0xA37C, 0xA3E3, 0, 0},      // 1D The Dungeon
    {0xA46F, 0xA479, 0xA4F9, 0xA63D, 0, 0},      // 1E Eternal Wind
    {0xA748, 0xA752, 0xA7CD, 0xA827, 0, 0},      // 1F My Home Town
    {0xA92B, 0xA935, 0xA9BF, 0xAAE1, 0xABA6, 0xAC38},  // 20 Battle
    {0xAC7F, 0xAC89, 0xACDE, 0xAD5B, 0, 0},      // 21 The Way to the Top
    {0xAD97, 0xADA1, 0xAE05, 0xAE5D, 0, 0},      // 22 Sailing Enterprise
    {0xAF00, 0xAF0A, 0xAF8B, 0xB02E, 0, 0},      // 23 The Invincible
    {0xB0A5, 0xB0AF, 0xB163, 0xB201, 0, 0},      // 24 Tower of Owen
    {0xB236, 0xB240, 0xB2B4, 0xB364, 0, 0},      // 25 The Crystal Tower
    {0xB40B, 0xB415, 0xB4C9, 0xB542, 0, 0},      // 26 Let Me Know the Truth
    {0xB585, 0xB58F, 0xB5E6, 0xB675, 0, 0},      // 27 Forbidden Land
    {0xB717, 0xB721, 0xB851, 0xB927, 0xB9BA, 0xBA66},  // 28 This is the Last Battle 3
    {0xBA9A, 0xBAA4, 0xBB02, 0xBC22, 0, 0},      // 29 The Dark Crystals
    {0xBCC0, 0xBCCA, 0xBD8B, 0xBE98, 0xBF61, 0xBFB7},  // 2A Boss Battle
    {0x8C8F, 0x8C99, 0x8CB5, 0x8CC9, 0, 0},      // 2B Parting with a Companion
    {0x8CD2, 0x8CDC, 0x8CF6, 0x8D13, 0, 0},      // 2C Added Companion
    {0x8D1A, 0x8D24, 0x8D57, 0x8D84, 0, 0},      // 2D Hazardous Short Music 2
    {0x8DA2, 0x8DAC, 0x8E21, 0x8ED4, 0, 0},      // 2E Salonia
    {0x8F76, 0x8F80, 0x8FE6, 0x9043, 0, 0},      // 2F The Boundless Ocean
    {0x9128, 0x9132, 0x913B, 0, 0x9140, 0},      // 30 Fall SFX (square 1, square 2, NOISE: no triangle)
    {0x9148, 0x9152, 0x916B, 0x9182, 0x918C, 0},  // 31 Danger SFX
    {0x919C, 0x91A6, 0x91B4, 0, 0x91B9, 0},      // 32 Shattering SFX (square 1, square 2, NOISE)
    {0x91C3, 0x91CD, 0x91DA, 0x91E5, 0x91F0, 0},  // 33 Applause SFX
    {0x9201, 0x920B, 0x9215, 0, 0, 0},           // 34 Boo SFX
    {0x9220, 0x922A, 0x922C, 0, 0x923D, 0},      // 35 Bahamut Flies SFX (square 1, square 2, NOISE)
    {0x924A, 0x9254, 0x92BD, 0, 0, 0},           // 36 Crystal Room
    {0xB3B6, 0xB3C0, 0xB4C8, 0xB6F9, 0, 0},      // 37 The Everlasting World 2
    {0xB876, 0xB880, 0xB913, 0xB9D8, 0, 0},      // 38 Castle of Hain
    {0xBA82, 0, 0xBA8C, 0xBAA4, 0, 0},           // 39 Chocobo Forest (no square 1)
    {0xBABF, 0xBAC9, 0xBAE9, 0, 0, 0},           // 3A Let's Play the Piano Again!
    {0xB40C, 0xB416, 0xB57D, 0xB991, 0xBB7A, 0},  // 3B The Everlasting World 3
    {0xBCC7, 0xBCD1, 0xBD58, 0, 0, 0},           // 3C The Everlasting World 1
    {0xBE7F, 0xBE89, 0xBEB4, 0xBF00, 0, 0},      // 3D Hazardous Short Music 1
    {0xBF14, 0xBF1E, 0xBF69, 0xBF71, 0, 0},      // 3E This is the Last Battle 1
    {0xBFA5, 0xBFAF, 0xBF69, 0xBF71, 0, 0},      // 3F This is the Last Battle 2 (shares 3E's sq2/tri)
    {0xBFB4, 0xBFBE, 0, 0, 0, 0},                // 40 Let's Play the Piano! (square 1 only)
};

// THE NAMES THE 23 RE-KEYED ROWS MUST CARRY. Literal strings on purpose: they do not come from the
// table under test. $00-$29 were never wrong and are not repeated here; docs/41 section 3 has them.
struct NamePin {
  int track;
  const char* name;
};
constexpr NamePin kNamePins[] = {
    {42, "Battle 2 (Boss Battle)"},
    {43, "Parting with a Companion"},
    {44, "Added Companion"},
    {45, "Hazardous Short Music 2"},
    {46, "Salonia (Megalopolis of Salonia)"},
    {47, "The Boundless Ocean"},
    {48, "Fall (sound effect)"},
    {49, "Danger (sound effect)"},
    {50, "Shattering (sound effect)"},
    {51, "Applause (sound effect)"},
    {52, "Boo (sound effect)"},
    {53, "Bahamut Flies About (sound effect)"},
    {54, "Crystal Room"},
    {55, "The Everlasting World (Ending Theme) -2-"},
    {56, "Castle of Hain"},
    {57, "Chocobo Forest"},
    {58, "Let's Play the Piano Again! (Piano Practice 2)"},
    {59, "The Everlasting World (Ending Theme) -3-"},
    {60, "The Everlasting World (Ending Theme) -1-"},
    {61, "Hazardous Short Music 1"},
    {62, "This is the Last Battle (Last Battle) -1-"},
    {63, "This is the Last Battle (Last Battle) -2-"},
    {64, "Let's Play the Piano! (Piano Practice 1)"},
};

bool readFile(const std::string& path, std::vector<std::uint8_t>& out) {
  std::ifstream file(path, std::ios::binary);
  if (!file) return false;
  out.assign(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
  return !out.empty();
}

std::span<const std::uint8_t> bankImage(std::span<const std::uint8_t> rom, std::uint32_t at) {
  if (at >= rom.size()) return {};
  return rom.subspan(at, std::min<std::size_t>(rom.size() - at, 0x4000));
}

std::uint16_t readWord(std::span<const std::uint8_t> bank, std::size_t offset) {
  if (offset + 1 >= bank.size()) return 0xFFFF;
  return static_cast<std::uint16_t>(bank[offset] | (bank[offset + 1] << 8));
}

// THE ROM'S OWN WORDS for one track: its bank, its header address out of the five segment tables, and
// the five channel words that header holds ($FFFF recorded as 0, the way the table above is written;
// a $FFFF stays in ITS slot, which is how "no triangle, a noise channel" is told from "a triangle").
// This is the same walk `decodeNesRomSong` opens with (nes_rom.cpp), kept beside the decode checks
// below so the two are read against each other.
//
// The bank travels with the row. Two of the five segments map their 8 KB bank at $A000, so one
// address there is a different stream in each: tracks $02 and $1B both hold $A1DC for square 1 and
// are not the same music. A stream is shared only when bank AND address are.
struct RomRow {
  int bank = 0;
  TrackAddresses addresses;
};

bool romTrack(std::span<const std::uint8_t> rom, int song, RomRow& out) {
  int remaining = song;
  const nes::NesFf3TrackTable* segment = nullptr;
  for (const nes::NesFf3TrackTable& table : nes::kNesFf3TrackTables) {
    if (remaining < table.entries) {
      segment = &table;
      break;
    }
    remaining -= table.entries;
  }
  if (segment == nullptr) return false;
  const auto bank = bankImage(rom, segment->bankRomOffset);
  if (bank.size() < 0x2000) return false;
  const std::uint16_t header = readWord(bank, (segment->tableAddress & 0x1FFF) +
                                                 static_cast<std::size_t>(remaining) * 2);
  if (header == 0xFFFF) return false;
  out = RomRow{segment->bank, TrackAddresses{header, {0, 0, 0, 0, 0}}};
  for (int channel = 0; channel < 5; ++channel) {
    const std::uint16_t word =
        readWord(bank, (header & 0x1FFF) + static_cast<std::size_t>(channel) * 2);
    out.addresses.channel[static_cast<std::size_t>(channel)] = word == 0xFFFF ? 0 : word;
  }
  return true;
}

// THE PIECE A DECODE PLAYS ON ONE CHANNEL: its notes as (tick, key) pairs. Two tracks that share a
// channel STREAM must produce the same list, whatever their number.
using ChannelNotes = std::vector<std::pair<std::int32_t, int>>;
ChannelNotes notesOf(const akao::Track& track) {
  ChannelNotes notes;
  for (const akao::Event& e : track.events) {
    if (e.category == akao::Category::Note) notes.emplace_back(e.tick, e.key);
  }
  return notes;
}

bool hasSuffix(const std::string& name, const char* suffix) {
  const std::size_t at = name.rfind(suffix);
  return at != std::string::npos && at + std::strlen(suffix) == name.size();
}

// ONE ROW OF THE EVIDENCE TABLE.
struct Facts {
  bool decoded = false;
  int present = 0;              // channels the decode landed events on
  bool kick = false;            // a non-empty percussion track
  std::int32_t endTick = 0;     // the longest channel, in master ticks (one NES tick is two)
  int notes = 0;
  int tempoEvents = 0;          // `$E0` writes: the stings carry none and run at the driver's 150
  int bpm = 150;                // the first tempo in force, in BPM
};

Facts factsOf(const nes::NesRomSong& song) {
  Facts f;
  f.decoded = song.ok;
  if (!song.ok) return f;
  for (const akao::Track& track : song.sequence.tracks) {
    if (track.events.empty()) continue;
    ++f.present;
    f.kick = f.kick || track.voiceKind == akao::VoiceKind::Percussion;
    f.endTick = std::max(f.endTick, track.endTick);
    for (const akao::Event& e : track.events) {
      if (e.category == akao::Category::Note) ++f.notes;
      // A NES tempo event carries the operand AKAO wants (`bpm / 0.0046512`, nes_to_akao.cpp).
      if (e.category == akao::Category::Tempo && e.operand > 0) {
        ++f.tempoEvents;
        if (f.tempoEvents == 1) f.bpm = static_cast<int>(std::lround(e.operand * 0.0046512));
      }
    }
  }
  return f;
}

// MEASURED THRESHOLDS, not chosen ones (nes_song_names --facts, 2026-12-05). The six rows named as
// sound effects run 232..1104 master ticks and set no tempo of their own; the shortest of the three
// ending-theme parts is 5184. The old table put "(sound effect)" on a 24,768-tick piece and the
// ending theme on a 306-tick one, so both lines below fail on it by a wide margin.
constexpr std::int32_t kStingMaxTicks = 1200;
constexpr std::int32_t kEndingMinTicks = 4000;

// =============================================================================================
// 1. THE ADDRESSES: the spec's table against the ROM's own words
// =============================================================================================
int gateAddresses(std::span<const std::uint8_t> rom, std::vector<RomRow>& rows) {
  std::printf(" addresses: the spec's 65 headers and channel lists against the ROM's words\n");
  rows.assign(65, RomRow{});
  int headers = 0;
  int channels = 0;
  for (int song = 0; song < 65; ++song) {
    TrackAddresses& got = rows[static_cast<std::size_t>(song)].addresses;
    if (!romTrack(rom, song, rows[static_cast<std::size_t>(song)])) {
      check(false, "track " + std::to_string(song) + " has no header in the ROM");
      continue;
    }
    const auto& want = kFf3Addresses[static_cast<std::size_t>(song)];
    if (got.header == want[0]) ++headers;
    else std::printf("      track %02X: header %04X in the ROM, %04X pinned\n", song, got.header, want[0]);
    if (got.channel == std::array<std::uint16_t, 5>{want[1], want[2], want[3], want[4], want[5]}) {
      ++channels;
    } else {
      std::printf("      track %02X: channels %04X %04X %04X %04X %04X in the ROM\n", song, got.channel[0],
                  got.channel[1], got.channel[2], got.channel[3], got.channel[4]);
    }
  }
  checkEq(headers, 65, "every pinned header address is the ROM's pointer-table word at that number");
  checkEq(channels, 65, "every pinned channel list is what that header holds in the ROM");
  return g_failures;
}

// =============================================================================================
// 2. THE PRODUCT DECODES THOSE STREAMS
// =============================================================================================
int gateDecode(std::span<const std::uint8_t> rom, const std::vector<RomRow>& rows, std::vector<Facts>& facts) {
  std::printf(" decode: what the app lands for each number is what the header names\n");
  facts.assign(65, Facts{});
  std::vector<std::array<ChannelNotes, 5>> notes(65);
  int channelMatches = 0;
  for (int song = 0; song < 65; ++song) {
    const nes::NesRomSong decoded = nes::decodeNesRomSong(rom, song);
    facts[static_cast<std::size_t>(song)] = factsOf(decoded);
    if (!decoded.ok) {
      check(false, "track " + std::to_string(song) + " decodes: " + decoded.error);
      continue;
    }
    // The header counts the channels whose word is not $FFFF (row layout: header, then the five).
    int named = 0;
    for (int channel = 0; channel < 5; ++channel) {
      named += kFf3Addresses[static_cast<std::size_t>(song)][static_cast<std::size_t>(channel) + 1] != 0;
    }
    const Facts& f = facts[static_cast<std::size_t>(song)];
    if (f.present == named) ++channelMatches;
    else std::printf("      track %02X: the header names %d channel(s), the decode landed %d\n", song,
                     named, f.present);
    for (std::size_t t = 0; t < decoded.sequence.tracks.size() && t < 5; ++t) {
      notes[static_cast<std::size_t>(song)][t] = notesOf(decoded.sequence.tracks[t]);
    }
  }
  checkEq(channelMatches, 65, "every track decodes exactly the channels its header names");

  // THE KICK CHANNEL IS THE DRIVER'S OWN MARKER of the battle and fanfare pieces (docs/38 section 2.1)
  // - four headers carry five channels, and only those four land a percussion track.
  std::vector<int> withKick;
  for (int song = 0; song < 65; ++song) {
    if (facts[static_cast<std::size_t>(song)].kick) withKick.push_back(song);
  }
  check(withKick == std::vector<int>({7, 32, 40, 42}),
        "the kick channel lands on exactly tracks 7, 32, 40 and 42 (Fanfare, Battle 1, Last Battle 3, "
        "Battle 2)");
  checkStr(nes::nesSongName(nes::NesGame::Ff3, 7), "Fanfare (Victory Fanfare)",
           "track 7 carries a drum and is the Fanfare");
  checkStr(nes::nesSongName(nes::NesGame::Ff3, 32), "Battle 1", "track 32 carries a drum and is Battle 1");
  checkStr(nes::nesSongName(nes::NesGame::Ff3, 40), "This is the Last Battle (Last Battle) -3-",
           "track 40 carries a drum and is the third Last Battle part");
  checkStr(nes::nesSongName(nes::NesGame::Ff3, 42), "Battle 2 (Boss Battle)",
           "track 42 carries a drum and is Battle 2 (the boss theme)");

  // A SHARED STREAM IS THE SAME MUSIC. For every pair of tracks and every channel whose ROM word is the
  // same non-zero address in the SAME bank, the decode's notes are equal - the law "shared channel
  // data" rests on, checked over the whole table rather than on the pair that was misnamed.
  int sharedPairs = 0;
  int sharedEqual = 0;
  for (int a = 0; a < 65; ++a) {
    for (int b = a + 1; b < 65; ++b) {
      if (rows[static_cast<std::size_t>(a)].bank != rows[static_cast<std::size_t>(b)].bank) continue;
      for (int channel = 0; channel < 5; ++channel) {
        const std::uint16_t wa = rows[static_cast<std::size_t>(a)].addresses.channel[static_cast<std::size_t>(channel)];
        const std::uint16_t wb = rows[static_cast<std::size_t>(b)].addresses.channel[static_cast<std::size_t>(channel)];
        if (wa == 0 || wa != wb) continue;
        ++sharedPairs;
        std::printf("      shared stream: tracks %02X and %02X, channel %d, bank %02X:%04X\n", a, b, channel,
                    rows[static_cast<std::size_t>(a)].bank, wa);
        if (notes[static_cast<std::size_t>(a)][static_cast<std::size_t>(channel)] ==
            notes[static_cast<std::size_t>(b)][static_cast<std::size_t>(channel)]) {
          ++sharedEqual;
        }
      }
    }
  }
  check(sharedPairs > 0, "the table contains tracks that share a channel stream");
  checkEq(sharedEqual, sharedPairs, "every shared stream decodes to the same notes under both numbers");
  checkStr(nes::nesSongName(nes::NesGame::Ff3, 62), "This is the Last Battle (Last Battle) -1-",
           "track 62 shares its square 2 and triangle with track 63 and is the first Last Battle part");
  checkStr(nes::nesSongName(nes::NesGame::Ff3, 63), "This is the Last Battle (Last Battle) -2-",
           "track 63 is the second Last Battle part");
  return g_failures;
}

int gateNames(const std::vector<Facts>& facts) {
  std::printf(" names: the piece the decode can vouch for, and the 23 rows that were wrong\n");
  for (const NamePin& pin : kNamePins) {
    const char* got = nes::nesSongName(nes::NesGame::Ff3, pin.track);
    check(got != nullptr && std::string(got) == pin.name,
          "track " + std::to_string(pin.track) + " is \"" + pin.name + "\", got \"" +
              (got != nullptr ? got : "(null)") + "\"");
  }
  if (facts.size() != 65) return g_failures;
  for (int song = 0; song < 65; ++song) {
    const Facts& f = facts[static_cast<std::size_t>(song)];
    if (!f.decoded) continue;
    const std::string name(nes::nesSongName(nes::NesGame::Ff3, song));
    // A SOUND-EFFECT ROW IS A STING: a few dozen NES ticks at the driver's own tempo, never a theme.
    if (hasSuffix(name, "(sound effect)")) {
      check(f.tempoEvents == 0 && f.endTick <= kStingMaxTicks,
            "the sound-effect row " + std::to_string(song) + " is a sting (" +
                std::to_string(f.endTick) + " master ticks, " + std::to_string(f.tempoEvents) +
                " tempo write(s))");
    }
    // THE ENDING THEME IS LONG, whichever of its three parts and banks a row names.
    if (name.find("The Everlasting World") == 0) {
      check(f.endTick >= kEndingMinTicks, "the ending-theme part at " + std::to_string(song) +
                                             " is long (" + std::to_string(f.endTick) + " master ticks)");
    }
  }
  // THE PIANO PIECE IS ONE CHANNEL, and the forest has no square 1 (its header says so, and so does
  // the decode): two rows a scrambled table put somewhere else entirely.
  checkEq(facts[64].present, 1, "track 64 is the one-channel piano piece (Let's Play the Piano!)");
  checkEq(facts[57].present, 2, "track 57 has no square 1 (Chocobo Forest)");
  return g_failures;
}

void printFacts(const std::vector<Facts>& facts) {
  std::printf(" FF3 track  name                                             hdr   ch kick  endTick  notes  bpm  $E0\n");
  for (int song = 0; song < 65; ++song) {
    const auto& a = kFf3Addresses[static_cast<std::size_t>(song)];
    const Facts& f = facts[static_cast<std::size_t>(song)];
    std::printf("     $%02X   %-48s %04X  %d   %c   %7d  %5d  %3d  %3d\n", song,
                nes::nesSongName(nes::NesGame::Ff3, song), a[0], f.present, f.kick ? 'Y' : '-',
                f.endTick, f.notes, f.bpm, f.tempoEvents);
  }
}

}  // namespace

int main(int argc, char** argv) {
  std::printf("nes_song_names: the name on an FF3 row is the piece the ROM plays at that number\n");

  // THE TABLE ITSELF, WITH NO ROM: sixty-five distinct rows, and the numbered series each complete.
  std::printf(" table\n");
  std::set<std::string> distinct;
  int nonEmpty = 0;
  for (int song = 0; song < 65; ++song) {
    const char* name = nes::nesSongName(nes::NesGame::Ff3, song);
    if (name != nullptr && name[0] != '\0') {
      ++nonEmpty;
      distinct.insert(name);
    }
  }
  checkEq(nonEmpty, 65, "all sixty-five FF3 tracks have a name");
  checkEq(static_cast<int>(distinct.size()), 65, "no two tracks carry the same name");
  const auto countSuffix = [&](const std::string& stem, const char* suffix) {
    int n = 0;
    for (int song = 0; song < 65; ++song) {
      const std::string name(nes::nesSongName(nes::NesGame::Ff3, song));
      n += name.find(stem) == 0 && hasSuffix(name, suffix);
    }
    return n;
  };
  checkEq(countSuffix("Hazardous Short Music", " 1"), 1, "Hazardous Short Music 1 appears once");
  checkEq(countSuffix("Hazardous Short Music", " 2"), 1, "Hazardous Short Music 2 appears once");
  checkEq(countSuffix("Hazardous Short Music", " 3"), 1, "Hazardous Short Music 3 appears once");
  checkEq(countSuffix("This is the Last Battle", "-1-"), 1, "Last Battle part 1 appears once");
  checkEq(countSuffix("This is the Last Battle", "-2-"), 1, "Last Battle part 2 appears once");
  checkEq(countSuffix("This is the Last Battle", "-3-"), 1, "Last Battle part 3 appears once");
  checkEq(countSuffix("The Everlasting World", "-1-"), 1, "ending theme part 1 appears once");
  checkEq(countSuffix("The Everlasting World", "-2-"), 1, "ending theme part 2 appears once");
  checkEq(countSuffix("The Everlasting World", "-3-"), 1, "ending theme part 3 appears once");

  std::vector<std::uint8_t> rom;
  if (!readFile(std::string(AKSEQ_NES_DIR) + "/Final Fantasy III (Japan).nes", rom)) {
    std::printf("  no FF3 image under %s: the address, decode and name checks SKIP\n", AKSEQ_NES_DIR);
    std::printf("  %d checks, %d failure(s)\n", g_checks, g_failures);
    return g_failures == 0 ? 3 : 1;
  }

  std::vector<Facts> facts;
  if (argc >= 2 && std::strcmp(argv[1], "--facts") == 0) {
    for (int song = 0; song < 65; ++song) {
      facts.push_back(factsOf(nes::decodeNesRomSong(rom, song)));
    }
    printFacts(facts);
    return 0;
  }

  std::vector<RomRow> rows;
  gateAddresses(rom, rows);
  gateDecode(rom, rows, facts);
  gateNames(facts);
  std::printf("  %d checks, %d failure(s)\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
