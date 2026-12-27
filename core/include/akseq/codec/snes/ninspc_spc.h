// Akao Sequencer — the N-SPC (Nintendo SPC700 "NinSnes") `.spc` reader.
//
// The family this file serves is NOT the AKAO SNES drivers the rest of `codec/snes` reads: it is
// Nintendo's earlier sequence format and its derivatives — here the three profiles docs/132
// commits to: Super Mario World's "Earlier" driver, and Quintet's ActRaiser / ActRaiser 2.
//
// THE USER'S ARCHITECTURE RULING (docs/132 section 1): an N-SPC import lands with ITS OWN BYTES.
// `Sequence::driver` is `SourceDriver::NinSnes` and every `Event::opcode` is the stream's own
// status/vcmd byte — the NES landing's contract (docs/40), applied to the SNES's second format
// family. Nothing here converts to FF7 opcodes; the playback bridge (`ninspc_to_akao.h`) and the
// per-game output writers (`ninspc_spc_encode.h`) are the only consumers that reinterpret.
//
// Format authority: VGMTrans `formats/NinSnes/` (zlib), cited per claim in docs/132; every
// detection pattern and structural read in the .cpp was replayed against the 34 ActRaiser 1/2
// fixtures in `ActRaiser1and2/` before it shipped.

#pragma once

#include "akseq/base/error.h"
#include "akseq/codec/akao/akao_seq.h"

#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace akseq::codec::snes {

// The profiles this build reads. Everything else in the NinSnes family (Konami, HAL, TOSE,
// Intelligent Systems, Human, Lemmings, RD1/RD2, Falcom, Quintet's later titles) is refused by
// name — never silently decoded by a near-miss reader.
enum class NinSpcProfile : std::uint8_t {
    Unknown = 0,
    Earlier,       // Super Mario World's generation ("Earlier5Byte" instruments)
    QuintetActR,   // ActRaiser (USA): Standard base + BGM program base
    QuintetActR2,  // ActRaiser 2 (USA): Standard base + $0FE0 program lookup
    // SUPER MARIO ALL-STARS (the cartridge's own N-SPC Standard-base driver). Its dispatch pair is
    // the Standard shape (jump table + the canonical 27-entry length table + canonical layout) but
    // it carries NEITHER Quintet instrument handler, so it is the only Standard-base driver this
    // build can name without a game-specific handler. Measured by nspc-smw, 2026-10-25: driver
    // ARAM $0500-$083F + $0840-$25FF, cursor zp $40, jump pattern ARAM $0A06 -> addrTable $0CD7 /
    // lenTable $0D0D (byte-equal to the Standard set), instruction table ARAM $3D00 (6-byte
    // Standard slots), DSP DIR page $3C. Earlier-dialect content stays Earlier; this value only
    // selects the STANDARD status/vcmd law for the All-Stars driver.
    Smas,
    // SUPER METROID (Nintendo R&D1's N-SPC "RD1" driver). MEASURED on the 36 snapshots in
    // `I:\Music Work\SPC\supermetroid`: the Standard status/vcmd law ($80-$C7 notes, $C8 tie,
    // $C9 rest, $CA-$DF percussion, $E0-$FA the canonical Standard commands) plus FOUR commands the
    // canonical set does not have - $FB (two operand bytes, a skip) and $FC/$FD/$FE (none) - with
    // the driver's own vcmd tables laid out 31 entries apart instead of 27, its own note
    // quantize/volume tables at ARAM $5800/$5808, an equal-tempered pitch table whose note-36
    // multiplier is $0217 (the same word the Standard drum law already uses), a per-track
    // subtranspose on $F4 in 1/256-semitone units, and a `playNote` pitch curve
    // (`Sequence::ninspcNoteCurve`).
    //
    // The tracker (playlist) is located from the engine's OWN song number rather than by walking the
    // cursor backwards, because the driver's song table and its trackers share one ARAM region.
    SuperMetroid,
    // THE LEGEND OF ZELDA: A LINK TO THE PAST (USA). Canonical 27-entry Standard N-SPC ($E0..$FA)
    // with the "Intelli" note quantize/volume tables ($3D96/$3D9E), the $CFFE song table (song 1
    // at $D000, cell $04), 6-byte Standard music instruments at $3D00, and the 9-byte resident SFX
    // instrument loader at $3E00.
    Alttp,
    // KONAMI N-SPC (Super Castlevania IV, TMNT IV: Turtles in Time, Gradius III, Parodius Da!).
    // Standard N-SPC base with Konami's 28-entry ($E0..$FB) vcmd length table, optional base
    // address (`ptnIncSectionPtrGD3`), 20-entry tuning table (`ptnInstrVCmdGD3`), `$E5/$E6`
    // inline repeat loops, `$FB` ADSR/GAIN, and resident SFX pointer table (SCIV `$116B`,
    // TMNT IV `$1100`). See docs/252-konami-snes-driver.md §252.3.
    Konami,
};

[[nodiscard]] const char* ninSpcProfileId(NinSpcProfile profile) noexcept;   // "actraiser" ...
[[nodiscard]] const char* ninSpcProfileName(NinSpcProfile profile) noexcept; // display name

// SUPER METROID'S PER-NOTE PITCH CURVE, in the driver's own 1/256-semitone units (`playNote`, see
// `Sequence::ninspcNoteCurve`). `driverNote` is the driver's note VALUE - the decoded key minus 24 -
// which is what the engine bends: `note += (note - 19) / 128` below 19 (the 16-bit addend is
// $FF00 + 2*(note-19), i.e. -2*(19-note)/256) and `note += (note - 52) / 256` from 52 up.
//
// MEASURED, not read off a comment: the corpus's note values run 0..71 and 43% of its notes sit
// below 19, so the low branch is the one that matters (-14.8 cents at note 0). Shared by the hub
// projection (the native S-DSP path) and the playback bridge (the AKAO-shaped fallback) so the two
// cannot disagree about what the driver plays.
[[nodiscard]] constexpr int ninSpcRd1NoteCurve256(int driverNote) noexcept {
    if (driverNote < 19) return 2 * (driverNote - 19);
    if (driverNote >= 52) return driverNote - 52;
    return 0;
}

// Everything the probe learned about a snapshot's driver. The byte patterns live in the .cpp with
// their VGMTrans citations; this struct is the contract the rest of the build reads.
struct NinSpcProbe {
    bool isNinSpc = false;
    NinSpcProfile profile = NinSpcProfile::Unknown;
    std::string reason;  // why not, when isNinSpc is false

    std::uint8_t cursorZp = 0;            // zero-page section-cursor address ($40 on both games)
    std::uint16_t dirPage = 0;            // DSP $5D << 8: the sample directory page
    std::uint16_t instrTableAram = 0;     // the instrument table the $E0 handler indexes
    std::uint8_t instrSlotBytes = 6;      // 6 (Standard) / 5 (Earlier)
    // QuintetActR: the constant BGM program base, read from the address the handler adds.
    std::uint8_t bgmProgramBase = 0;
    // QuintetActR2: ARAM address of the program lookup table ($0FE0).
    std::uint16_t programLookupAram = 0;
    // THE DRIVER'S OWN VCMD LENGTH TABLE, when the dispatch code names it (Earlier reads it from
    // `ptnReadVcmdLengthSMW`; Standard's is byte-equal to the canonical set, but the address is
    // recorded either way). 0 = use the canonical table for the profile.
    std::uint16_t vcmdLengthTableAram = 0;
    std::uint8_t firstVcmd = 0;
    // THE EARLIER DIALECT'S OWN PERCUSSION RECORD TABLE (2026-10-25 follow-up). SMW's driver
    // percussion path sets the record pointer to a constant compiled into its code
    // (`MOV $14,#lo; MOV $15,#hi` immediately after the `SBC A,#$D0` slot computation — encoded as
    // `8F lo 14 8F hi 15`, the SPC700's imm-first form), then indexes 6-byte records by the slot.
    // Those records are NOT the 5-byte melodic slots: they carry [srca, adsr1, adsr2, gain,
    // pitch-lo, pitch-hi] and their SRCNs are the drum samples. Measured on the Star Road capture:
    // the hardware voice playing slots 1/2 used exactly records 1/2 (SRCN 6, ADSR $0E/$6A/$40 and
    // $8C/$E0/$70). 0 = no such table (use the melodic rows, the old behaviour).
    std::uint16_t percussionRecordAram = 0;
    std::uint8_t percussionRecordBytes = 6;   // 6 on SMW; the records include a 16-bit pitch word
    // The number of valid entries at the DIR page (0 = unknown): the percussion records' SRCNs are
    // validated against it, and the melodic table's size is bounded by the record base.
    std::uint8_t dirEntryCount = 0;

    // ---- THE ENGINE'S OWN "WHICH SONG" FACT (Super Metroid) ----------------------------------------
    //
    // `loadNewMusicTrack` writes the song number into its `cpuIo0_write` zero-page cell and sets the
    // tracker pointer to `[$songTableAram + song * 2]`. That pair is the engine's own answer to
    // "where does this song's tracker start", and it is the only answer that survives the driver's
    // data layout: the song table and the trackers share one ARAM region, so a cursor walked
    // backwards steps into the table and reads a table entry as if it were a section.
    // MEASURED on `09 Wrecked Ship.spc`: the real tracker starts at $582C while the table entries
    // at $5828-$582A each pass the eight-pointer section test, so the backward walk built a
    // playlist out of the table and the decode then walked section headers as track data until it
    // hit a `$FF`. With the song number every one of the 35 snapshots that has a song playing
    // resolves to a tracker that contains the live cursor as one of its entries.
    //
    // 0 = this profile has no such table, and the locator keeps the cursor walk.
    std::uint8_t songNumberZp = 0;
    std::uint16_t songTableAram = 0;
    // THE ENGINE'S INITIAL TEMPO, as the `$E7` operand its initialisation writes (`$20` on Super
    // Metroid: `mov !musicTempo+1,#$20`, i.e. 62.5 music ticks a second). Two of the 36 snapshots
    // carry no `$E7` at all, so the document needs this as its head tempo or it would play at the
    // transport's default rate. 0 = not measured / not applicable.
    std::uint8_t initialTempoOperand = 0;
    // True when `volumeTable`/`durRateTable` were read from the addresses the driver's own dispatch
    // code names, rather than from the canonical set for the profile. Super Metroid's are the
    // "Intelli" values (0x19, 0x32, 0x4C, 0x65 ... against Standard's 0x19, 0x33, 0x4C, 0x66 ...).
    bool noteTablesFromAram = false;
    // Zero-page percussion base VALUE (the snapshot's live $5F), and the SFX-path base ($39).
    std::uint8_t percussionBaseZp = 0x5F;
    std::uint8_t percussionBase = 0;
    std::uint8_t sfxPercussionBase = 0;
    // THE PROFILE'S PERCUSSION STATUS RANGE ($CA-$DF Standard, $D0-$D9 Earlier): the single base
    // every consumer (bridge, bank, writer) must share. Hardcoding the Standard byte in one of
    // them is how Super Mario World's drums died silently — the bridge resolved slots 6..15
    // against a 10-slot table.
    std::uint8_t percussionStatusMin = 0xCA;
    std::uint8_t percussionStatusMax = 0xDF;

    // The note tables, read from the addresses the dispatch code names, with the canonical
    // Standard/Earlier contents as fallback (docs/132 §2.3).
    std::array<std::uint8_t, 16> volumeTable{};
    std::array<std::uint8_t, 8> durRateTable{};
    std::array<std::uint8_t, 21> panTable{};

    // Konami N-SPC extensions (docs/252 §252.3).
    std::uint16_t konamiBaseAddress = 0;      // added to playlist/section/track pointers when != 0
    std::uint16_t konamiTuningTableAram = 0;  // coarse bytes, followed by `konamiTuningTableSize` fine bytes
    std::uint8_t konamiTuningTableSize = 0;
    std::uint16_t konamiSfxTableAram = 0;     // resident u16 LE SFX pointer table (0 = none)
};

// Probe a snapshot's ARAM (exactly 0x10000 bytes). Pure: the same ARAM always answers the same.
[[nodiscard]] NinSpcProbe probeNinSpcSpc(std::span<const std::uint8_t> aram);

// The song locator's answer: the playing song, as the snapshot's playlist cursor frames it
// (docs/132 §2.2 — the cursor may sit mid-playlist or on the loop jump; the locator walks
// backward to the playlist start with strict entry validation, then forward).
struct NinSpcPlaylist {
    std::uint16_t startAram = 0;   // the playlist's first entry
    std::uint16_t cursorAram = 0;  // where the snapshot's cursor pointed
    struct Item {
        std::uint16_t entryAram = 0;  // the playlist word's own address
        std::uint16_t sectionAram = 0;  // for a section pointer; 0 for a jump
        std::uint16_t jumpCount = 0;    // for a jump: the count operand
        std::uint16_t jumpDest = 0;     // for a jump: the destination playlist address
        std::int32_t startTick = 0;     // when this item begins on the model's timeline
    };
    std::vector<Item> items;
    // The entry the playlist jump resumes from, as an index into `items`
    // (0xFFFFFFFF = the song ends; there is no loop).
    std::uint32_t loopToIndex = 0xFFFFFFFF;
    // True when the locator found the cursor inside this playlist (the sanity check).
    bool containsCursor = false;
    // True when the playlist came from the structural song-list scan rather than the snapshot's
    // cursor (a cursor-$0 capture: no song was playing). The decode names this in diagnostics.
    bool usedSongListFallback = false;
};

// Locate the playing song from a probed snapshot. Returns nullopt with `reason` set when the
// cursor walks nowhere — a refusal, never a guess.
[[nodiscard]] bool locateNinSpcPlaylist(std::span<const std::uint8_t> aram, const NinSpcProbe& probe,
                                        NinSpcPlaylist* out, std::string* reason = nullptr);

// One decoded snapshot. The sequence is the landed source-byte model (docs/132 §4); the maps
// answer "what does this program number sound" for the bank builder, the bridge and the UI.
//
// Two document-level facts the decode (not the bridge) owns, because the UI reads the DOCUMENT:
//   * `sequence.snesEcho` is the echo the SONG hears: the snapshot's captured DSP registers with
//     the stream's own echo commands ($F5/$F6/$F7/$F8 Standard, $EF-$F2 Earlier) applied in
//     order, exactly the law the playback bridge re-applies to its own copy (idempotent);
//   * `sequence.markers` carries the playlist loop, when the song's playlist jump loops back
//     inside the playlist: "Loop Start" at the resumed item's tick and "Loop End" at the song end.
//     Markers are not events, so the source-byte contract is untouched (docs/132 §4).
struct NinSpcSong {
    akao::Sequence sequence;

    // LOGICAL N-SPC PROGRAM -> the bank articulation index that sounds it (-1 = none). The bank
    // builder appends rows in the same order, so `programMap[p]` is stable across both.
    std::vector<std::int32_t> programMap;
    // Percussion slot -> the same table's drum row (bank program `kPercussionProgramBase + slot`).
    std::vector<std::int32_t> slotToArticulation;
    // RAW INSTRUMENT BYTE -> logical program, the profile's resolver (docs/132 §2.4) baked at
    // decode time: -1 is a lookup HOLE (ActRaiser 2's `$FF` entries — the driver keys nothing).
    // The bridge and the reports read this instead of re-deriving the law, so the three consumers
    // cannot disagree about what a byte names.
    std::array<std::int16_t, 256> logicalForByte{};

    NinSpcProbe probe;
    NinSpcPlaylist playlist;

    // Per-slot SRCN + tuning, for the writer and the reports (raw table facts).
    struct InstrSlot {
        std::uint8_t srcn = 0;
        std::uint8_t adsr1 = 0;
        std::uint8_t adsr2 = 0;
        std::uint8_t gain = 0;
        std::uint16_t pitchScale = 0;  // the 16-bit multiplier (Earlier: high byte signed << 8)
        bool used = false;
        bool hole = false;  // QuintetActR2 lookup said $FF: the driver keys nothing here
        // Konami N-SPC tuning table override (docs/252 §252.3, VGMTrans NinSnesInstr.cpp:462).
        bool hasKonamiTuning = false;
        std::int8_t konamiCoarse = 0;
        std::uint8_t konamiFine = 0;
    };
    std::vector<InstrSlot> instruments;  // indexed by LOGICAL program, 0x80 entries max

    // THE EARLIER DIALECT'S PERCUSSION RECORDS, in slot order (2026-10-25 follow-up). SMW's driver
    // indexes a 6-byte record table by the slot (`$D0 - $D0` ...), and those records — not the
    // 5-byte melodic rows — are the drums. When this vector is non-empty the bank builder maps a
    // drum slot to the record's SRCN/ADSR/pitch instead of the melodic logical row, which is what
    // puts the hi-hat on its own sample instead of the glockenspiel.
    struct PercussionRecord {
        std::uint8_t srcn = 0;
        std::uint8_t adsr1 = 0;
        std::uint8_t adsr2 = 0;
        std::uint8_t gain = 0;
        std::uint16_t pitchWord = 0;  // the record's 16-bit pitch (fine/tuning, not a note)
        bool valid = false;
    };
    std::vector<PercussionRecord> percussionRecords;

    // The source snapshot's own bytes (the export's byte-preservation source).
    std::vector<std::uint8_t> spcBytes;

    // Every approximation, named (the diagnostics channel the other families use).
    std::vector<std::string> diagnostics;
};

struct NinSpcDecodeOptions {
    // The maximum pattern-loop unroll budget, in events, before the walker refuses a track.
    std::size_t maxTrackEvents = 200000;
};

// Decode the playing song out of an `.spc` snapshot (the full file bytes, header included).
// Fails with a named reason when the probe refuses, the song cannot be located, or a track
// desyncs — a desync is the detector, exactly as the AKAO decoder's contract states.
[[nodiscard]] base::Result<NinSpcSong> decodeNinSpcSpc(std::span<const std::uint8_t> spc,
                                                       const NinSpcDecodeOptions& options = {});

// Resident sound-effect table scanning & synthetic snapshot building for Konami N-SPC
// (Super Castlevania IV `$116B`, TMNT IV `$1100`; docs/252 §252.3).
struct NinSpcKonamiSfx {
    int index = 0;
    std::uint16_t headerAram = 0;
    int trackCount = 0;
};

[[nodiscard]] std::vector<NinSpcKonamiSfx> scanNinSpcKonamiSfx(
    std::span<const std::uint8_t> aram, const NinSpcProbe& probe);

[[nodiscard]] base::Result<std::vector<std::uint8_t>> buildNinSpcKonamiSfxSpc(
    std::span<const std::uint8_t> baseSpc, std::uint16_t sfxHeaderAram);

}  // namespace akseq::codec::snes
