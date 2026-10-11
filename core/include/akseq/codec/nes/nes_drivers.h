// The NES (2A03) import's driver registry — docs/40 Phase 1's first deliverable: "a
// `driver.h`-style constexpr registry per game: tick law, length table, channel count, envelope
// table addresses, pointer-table addresses — constants stored beside their sources, asserted".
//
// =============================================================================
// WHY A TABLE AND NOT THREE HEADERS' WORTH OF COMMENTS
// =============================================================================
//
// The three decoders (`nes_ff1.h`/`nes_ff2.h`/`nes_ff3.h`) each carry the addresses they walk,
// as comments beside the code that uses them, and that is right for a decoder. But the IMPORT path
// reads an iNES ROM: it needs to know, for a given song number, which bank to map, where that
// bank's first byte is in the ROM file, where the track table lives inside it, and which tick law
// turns the decoded durations into seconds. That is one lookup in one place, and getting it from
// three sets of prose comments is how an importer ends up with FF2's bank offset hard-coded in a
// third place.
//
// EVERY FIELD BELOW IS QUOTED FROM THE DOC THAT OWNS IT (the `doc` field), and NONE of it is
// inferred here. Where a number exists in the data as well, `tests/nes_drivers.cpp` cross-checks
// this table against the decoders' own accessors, so the table and the code cannot drift apart
// without a test failure; the addresses themselves are checked against the real NSF/ROM images by
// `scratch/nes/validate_ff*_nsf.py` (the D10 oracle rule: no format claim without an oracle).
//
// THE ONE THING THIS TABLE IS NOT: it is not `config/driver.h`'s `MusicSystemDriver` (the UI's
// list of music systems, with channel budgets and status words). That table says what the product
// offers; this one says where a Famicom engine's data lives in its cartridge. FF1/FF2/FF3's rows
// there carry `aramBytes == 0` and `DriverStatus::Future` precisely because this table's work is
// the import, and the two would be wrong to merge.

#pragma once

#include <cstdint>
#include <string_view>

namespace akseq::codec::nes {

// HOW A GAME'S SEQUENCE TURNS INTO TIME (docs/36 §3, docs/37 §2, docs/38 §2.4).
enum class NesTickLaw : std::uint8_t {
  // One tick is one video frame and the tempo byte only selects a length table: FF1. There is no
  // tempo divider at all, and because the length-table pointer is per channel, two channels can be
  // in different tempos at once.
  FramePerTick = 0,
  // The tempo byte is a BPM and the tick is 2.5/BPM seconds (one whole note = 96 ticks): FF2 and
  // FF3. FF2's operand is a direct BPM; FF3's is a direct BPM whose accumulator ticks at >= 150.
  TempoBpm = 1,
};

// ONE GAME'S ROM LAYOUT, IN THE UNITS AN IMPORTER READS.
struct NesDriverRom {
  std::string_view id;     // "ff1"/"ff2"/"ff3" — the same stable ids config/driver.h uses
  std::string_view title;  // a catalogue key, so the driver list stays translated
  std::string_view doc;    // the document that owns every address below

  // --- voices ---------------------------------------------------------------------------------
  int channelCount;         // 3 for FF1/FF2 (two pulses + triangle), 5 for FF3
  bool hasNoiseChannel;
  bool hasKickChannel;

  // --- where the engine and its data live ------------------------------------------------------
  // The bank the engine itself runs from, and the CPU window it is mapped into. All three games
  // map data at $8000-$BFFF; FF3's *music* banks are separate (see kNesFf3TrackTables).
  std::uint8_t engineBank;
  std::uint16_t windowBase;
  std::uint16_t windowEnd;
  // The ROM file offset of `engineBank`'s first byte: the base every CPU address in the bank turns
  // into a file offset with `romOffset()` below.
  std::uint32_t engineBankRomOffset;

  // --- the tick law ---------------------------------------------------------------------------
  NesTickLaw tickLaw;
  double ticksPerSecond;      // FramePerTick: the frame rate; 0 when the tempo byte drives it
  int defaultTempoBpm;        // the driver's own default (FF3: 150)
  int minTempoBpm;
  int maxTempoBpm;
  bool perChannelTempo;       // FF1 only

  // --- the length table (the durations a `kL` byte's low nibble selects) ------------------------
  std::uint16_t lengthTable;  // CPU address
  int lengthTables;           // FF1 has six (one per tempo code); FF2/FF3 have one
  int lengthCodes;            // 16 entries each

  // --- the pitch table ------------------------------------------------------------------------
  std::uint16_t frequencyTable;  // CPU address; 0 when the pitch is computed rather than tabulated
  int frequencyEntries;

  // --- the envelopes --------------------------------------------------------------------------
  std::uint16_t volumeEnvelopeTable;  // FF1's 16 patterns; FF3's 41 indexed envelopes; FF2: 0
  int volumeEnvelopeCount;            // entries (FF1: patterns, each `volumeEnvelopeSize` long)
  int volumeEnvelopeSize;             // bytes per entry (FF1: 32; FF3: 6 — three word pointers)
  std::uint16_t pitchEnvelopeTable;   // FF3's 16; FF1/FF2: 0 (FF2's are address-addressed in data)
  int pitchEnvelopeCount;
  std::uint16_t envelopeSpeedTable;   // FF1's lut_EnvSpeeds; 0 elsewhere
  int envelopeSpeedCount;

  // --- noise (FF3 only) -----------------------------------------------------------------------
  std::uint16_t noiseKeyTable;
  int noiseKeyEntries;

  // --- the track table ------------------------------------------------------------------------
  // FF1: `lut_ScoreData`, whose entries ARE the headers (three words per song). FF2: a table of
  // word pointers to three-word headers. FF3: five tables of word pointers to five-word headers.
  std::uint16_t trackTableAddress;
  int trackTableEntries;   // entries in `trackTableAddress` (FF3: its first segment)
  int trackTableStride;    // bytes per entry (2 for a pointer table, 8 for FF1's inline headers)
  int headerWords;         // words per header (FF1 3, FF2 3, FF3 5)
  bool inlineHeaders;      // true when the table entry IS the header (FF1)
  // WHERE THE HEADER ROWS BEGIN, which is a documented address in every one of the three games and
  // therefore the strongest single check this header can make: the rows follow their table
  // immediately, so this must equal `trackTableAddress + trackTableEntries * trackTableStride`.
  // FF1: $80C0 is the Prelude's own square 1 (docs/36 §2.1). FF2: $9E4B is where docs/37 §1 says
  // the song data starts. FF3: $A032 is the first header row of bank $37 (docs/38 §1.1).
  std::uint16_t firstHeaderRow;
};

// The tick laws' constants, quoted from the hardware pages (docs/35 §2): the NTSC frame rate is
// what makes FF1's "one tick = one frame" a real duration.
inline constexpr double kNesNtscFramesPerSecond = 60.0988;

// FF3's music banks: the five segment tables and the banks they live in (docs/38 §1.1). The engine
// bank and each music bank are addressed separately, which is why the main table cannot describe
// FF3's track tables on its own.
struct NesFf3TrackTable {
  std::uint8_t bank;
  std::uint16_t tableAddress;
  int entries;
  std::uint32_t bankRomOffset;
  std::uint16_t firstHeaderRow;  // tableAddress + entries * 2 (docs/38 §1.1's row addresses)
};

inline constexpr NesFf3TrackTable kNesFf3TrackTables[] = {
    {0x37, 0xA000, 25, 0x6E010, 0xA032},  // tracks $00-$18
    {0x38, 0xA000, 18, 0x70010, 0xA024},  // $19-$2A
    {0x36, 0x8C77, 12, 0x6C010, 0x8C8F},  // $2B-$36 — bank $36, NOT $39: docs/38 §1.1's correction
    {0x39, 0xB3AE, 4, 0x72010, 0xB3B6},   // $37-$3A
    {0x09, 0xB400, 6, 0x12010, 0xB40C},   // $3B-$40
};

inline constexpr int kNesFf3TrackCount = 65;

inline constexpr NesDriverRom kNesDrivers[] = {
    // FINAL FANTASY (1987) — docs/36. Three channels, no noise and no DPCM, six length tables
    // selected by `$F9-$FE`, and the famous per-channel tempo (docs/36 §3).
    {
        "ff1",
        "driver.title.ff1",
        "docs/36",
        3,
        false,
        false,
        0x0D,
        0x8000,
        0xC000,
        0x34010,  // bank $0D's first byte in the 16 KB-PRG ROM (docs/36 §1)
        NesTickLaw::FramePerTick,
        kNesNtscFramesPerSecond,
        0,
        0,
        0,
        true,
        0xB359,  // lut_NoteLengths (docs/36 §3; six tables of sixteen frame counts)
        6,
        16,
        0xB2F9,  // lut_NoteFreqs, 48 entries = four octaves x twelve (docs/36 §2.2)
        48,
        0xB3C9,  // lut_EnvPatterns: sixteen 32-entry volume curves (docs/36 §4)
        16,
        32,
        0,
        0,
        0xB3B9,  // lut_EnvSpeeds: sixteen speeds in 8.3 fixed point (docs/36 §4)
        16,
        0,
        0,
        0x8000,  // lut_ScoreData: three words per song, the headers themselves (docs/36 §2.1)
        24,
        8,
        3,
        true,
        0x80C0,  // the Prelude's own square 1 (docs/36 §2.1) = $8000 + 24 * 8
    },
    // FINAL FANTASY II (1988) — docs/37. Three channels, real BPM tempo, address-addressed
    // envelopes, and five SFX tracks riding in the same table.
    {
        "ff2",
        "driver.title.ff2",
        "docs/37",
        3,
        false,
        false,
        0x0D,
        0x8000,
        0xC000,
        0x34010,
        NesTickLaw::TempoBpm,
        0.0,
        0,     // no default: the tempo byte is written by the data
        2,     // docs/37 §2.4: BPM = 2 * operand, operand 1-180, so the range is 2-360 BPM
        360,
        false,
        0x9CFD,  // the sixteen durations (docs/37 §2; the same bytes as FF3's)
        1,
        16,
        0x9C6D,  // the period table (docs/37 §2)
        72,      // six octaves x twelve ($F0-$F5, C2-B7)
        0,       // FF2's envelopes are addressed from the data, not indexed (docs/37 §3)
        0,       // volumeEnvelopeCount
        0,       // volumeEnvelopeSize
        0,       // pitchEnvelopeTable
        0,       // pitchEnvelopeCount
        0,       // envelopeSpeedTable
        0,       // envelopeSpeedCount
        0,       // noiseKeyTable
        0,       // noiseKeyEntries
        0x9E0D,  // the track-header pointer table (docs/37 §1.1)
        31,
        2,
        3,
        false,
        0x9E4B,  // where docs/37 §1 says the song data starts = $9E0D + 31 * 2
    },
    // FINAL FANTASY III (1990) — docs/38. Five channels including the noise preset pair and the
    // DAC-slam kick, indexed envelopes, two-level loops, and data spread over five banks.
    {
        "ff3",
        "driver.title.ff3",
        "docs/38",
        5,
        true,
        true,
        0x36,
        0x8000,
        0xC000,
        0x6C010,  // bank $36's first byte: file offset = $64010 + $8000 (docs/38 §0)
        NesTickLaw::TempoBpm,
        0.0,
        150,   // docs/38 §2.4: the accumulator's threshold is 150 and the default is 150 BPM
        1,
        255,
        false,
        0x8805,  // the sixteen durations (docs/38 §2.2; identical to FF2's)
        1,
        16,
        0x872D,  // the frequency table, six octaves x twelve (docs/38 §2.2)
        72,
        0x9A7C,  // 41 volume envelopes, each three word pointers (docs/38 §4)
        41,
        6,
        0x9EAB,  // 16 pitch envelopes (docs/38 §4)
        16,
        0,       // FF3 has no envelope-speed table: the speed is inside each envelope
        0,
        0x87BD,  // the noise key table (docs/38 §2.6)
        72,
        0xA000,  // the first of five segments; see kNesFf3TrackTables
        25,
        2,
        5,
        false,
        0xA032,  // bank $37's first header row = $A000 + 25 * 2 (docs/38 §1.1)
    },
};

[[nodiscard]] constexpr int nesDriverCount() noexcept {
  return static_cast<int>(sizeof(kNesDrivers) / sizeof(kNesDrivers[0]));
}

// A driver by its stable id, or nullptr. A null answer is a real state (an id from an older
// settings file) and is never silently turned into a default here.
[[nodiscard]] constexpr const NesDriverRom* nesDriverById(std::string_view id) noexcept {
  for (const NesDriverRom& driver : kNesDrivers) {
    if (driver.id == id) return &driver;
  }
  return nullptr;
}

// The ROM file offset of a CPU address inside a driver's engine bank. The address must be inside
// the bank's window; a caller with a music bank (FF3's $37/$38/$39/$09) uses `bankRomOffset`
// from kNesFf3TrackTables instead.
[[nodiscard]] constexpr std::uint32_t nesRomOffset(const NesDriverRom& driver,
                                                   std::uint16_t cpuAddress) noexcept {
  return driver.engineBankRomOffset + (cpuAddress - driver.windowBase);
}

// ---------------------------------------------------------------------------------------------
// The checks that keep the table honest at compile time, in config/driver.h's style.
// ---------------------------------------------------------------------------------------------
namespace detail {

[[nodiscard]] constexpr bool nesIdsAreUnique() noexcept {
  for (int i = 0; i < nesDriverCount(); ++i) {
    for (int j = i + 1; j < nesDriverCount(); ++j) {
      if (kNesDrivers[i].id == kNesDrivers[j].id) return false;
    }
  }
  return true;
}

[[nodiscard]] constexpr bool nesNamesAreCatalogueKeys() noexcept {
  for (const NesDriverRom& driver : kNesDrivers) {
    if (driver.title.substr(0, 7) != "driver.") return false;
  }
  return true;
}

[[nodiscard]] constexpr bool nesWindowsAreSane() noexcept {
  for (const NesDriverRom& driver : kNesDrivers) {
    if (driver.windowEnd <= driver.windowBase) return false;
    if (driver.channelCount <= 0 || driver.channelCount > 5) return false;
    if (driver.lengthTables <= 0 || driver.lengthCodes != 16) return false;
    if (driver.headerWords != 3 && driver.headerWords != 5) return false;
    if (driver.headerWords != driver.channelCount) return false;
    if (driver.trackTableEntries <= 0 || driver.trackTableStride <= 0) return false;
    // Every address the importer reads must lie inside the bank window, or `nesRomOffset` would
    // silently produce an offset into a different bank.
    if (driver.lengthTable < driver.windowBase || driver.lengthTable >= driver.windowEnd) return false;
    if (driver.trackTableAddress < driver.windowBase ||
        driver.trackTableAddress >= driver.windowEnd) {
      return false;
    }
    for (const std::uint16_t address :
         {driver.frequencyTable, driver.volumeEnvelopeTable, driver.pitchEnvelopeTable,
          driver.envelopeSpeedTable, driver.noiseKeyTable}) {
      if (address == 0) continue;  // "not present in this engine"
      if (address < driver.windowBase || address >= driver.windowEnd) return false;
    }
    // The tick law and its numbers must agree with each other.
    if (driver.tickLaw == NesTickLaw::FramePerTick && driver.ticksPerSecond <= 0.0) return false;
    if (driver.tickLaw == NesTickLaw::TempoBpm && driver.ticksPerSecond != 0.0) return false;
    if (driver.tickLaw == NesTickLaw::TempoBpm &&
        (driver.minTempoBpm <= 0 || driver.maxTempoBpm < driver.minTempoBpm)) {
      return false;
    }
    if (driver.tickLaw == NesTickLaw::TempoBpm && driver.perChannelTempo) return false;
    // A one-entry length table has no tempo codes to select it with.
    if (driver.lengthTables == 1 && driver.tickLaw == NesTickLaw::FramePerTick) return false;
  }
  return true;
}

[[nodiscard]] constexpr bool nesFf3TablesCoverEveryTrack() noexcept {
  int total = 0;
  for (const NesFf3TrackTable& table : kNesFf3TrackTables) {
    total += table.entries;
    if (table.entries <= 0) return false;
    if (table.bankRomOffset == 0) return false;
    // The header rows follow their table, which is what makes the documented row addresses
    // checkable rather than recited.
    if (table.firstHeaderRow != table.tableAddress + table.entries * 2) return false;
  }
  return total == kNesFf3TrackCount;
}

// The same invariant for the three main rows: every one of the three games' documented "song data
// starts here" address is its pointer table plus its own entries.
[[nodiscard]] constexpr bool nesHeaderRowsFollowTheirTables() noexcept {
  for (const NesDriverRom& driver : kNesDrivers) {
    if (driver.firstHeaderRow !=
        driver.trackTableAddress + driver.trackTableEntries * driver.trackTableStride) {
      return false;
    }
  }
  return true;
}

}  // namespace detail

static_assert(detail::nesIdsAreUnique(), "two NES drivers share an id");
static_assert(detail::nesNamesAreCatalogueKeys(), "every driver title must be a catalogue key");
static_assert(detail::nesWindowsAreSane(), "an NES driver row names an address outside its window");
static_assert(detail::nesHeaderRowsFollowTheirTables(),
              "a driver's first header row must be its table plus its entries (docs/36 §2.1, "
              "docs/37 §1, docs/38 §1.1)");
static_assert(detail::nesFf3TablesCoverEveryTrack(),
              "FF3's five track tables must cover all 65 tracks");
static_assert(nesDriverCount() == 3, "the registry is FF1, FF2 and FF3");
static_assert(nesDriverById("ff3") != nullptr, "the ids the import path passes must resolve");

}  // namespace akseq::codec::nes
