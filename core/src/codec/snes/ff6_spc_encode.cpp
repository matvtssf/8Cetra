// Akao Sequencer - the V4 (AKAO SNES V4 / Chrono Trigger V4-CT) .spc snapshot probe/reader, and the SPC
// output encoder.
//
// =============================================================================================
// WHAT THIS FILE OWNS
// =============================================================================================
//
//   * `probeFf6SpcAram` / `decodeFf6AramSongToFf7` / `decodeFf6SpcToFf7` - the READ side of a snapshot:
//     find the V4 driver in ARAM (FF6's layout, or Chrono Trigger's rearranged copy - the variant is part
//     of the probe), find the loaded song's 36-byte V4 header, and decode its tracks to
//     the FF7-shaped `akao::Sequence`. The header `ff6_spc_encode.h` records the design (and why the
//     decode reuses the ROM walk instead of forking it).
//   * `exportFf6Spc` - the WRITE side (declared in `snes_spc.h`): validate the base as a V4 snapshot of
//     EITHER variant, copy it wholesale, and replace the song's own bytes plus the pointers/DSP
//     registers/start PC the song owns. The base's own driver is the driver the file runs, so a CT base
//     is written with the V4-CT reload routine (see the song-start block below) - which is what removed
//     the old "No CT .spc writer" refusal in docs/94 section 7.
//
// =============================================================================================
// THE READER'S ANCHORS, ALL MEASURED RATHER THAN ASSUMED
// =============================================================================================
//
// On a real FF6 snapshot (`FF6SNES/316 The Prelude.spc`), re-measured while this file was written:
//
//     ARAM $1C00..$1C23 == the ROM's 36-byte V4 header  (0 of 36 mismatches)
//     ARAM $1C24..        == the ROM's track region      (0 of 100 mismatches at 0x085CC6)
//     the note ladder occurs at ARAM $17D1 and NOWHERE else in the 64 KiB (one hit)
//     ARAM $0ACD is `e8 24 8d 1c` -- the sequence-init routine's ARAM base immediate (docs/49 section 3)
//
// and the V4 header's first field `D` is the TRACK REGION's window-relative address, not the header's
// (docs/49 section 3's correction), which is why the synthetic image below is laid out as
// `header, then region` and why its "window" is derived rather than set to 0.
#include "akseq/codec/snes/ff6_spc_encode.h"

#include "akseq/chip/snes_noise.h"  // S-DSP NCK <-> PSX noise clock
#include "akseq/chip/psx_reverb.h"
#include "akseq/chip/snes_echo.h"  // the one snapshot-DSP echo reader, shared with the FF4/FF5 importers
#include "akseq/codec/snes/akao_snes_v1.h"  // kBpmPerPeriod: the model tempo <-> BPM law (the CT pan inverse)
#include "akseq/codec/snes/akao_snes_v3_convert.h"  // the docs/46 ADSR tables, inverted here
#include "akseq/codec/snes/akao_snes_v4_rom.h"
// docs/175 WP-J: a CT `.spc` can be an EFFECT capture -- the module that reads that state and decodes the
// snapshot's own resident effect (the branch this file's `decodeFf6SpcToFf7` runs before the music walk).
#include "akseq/codec/snes/ct_snapshot_capture.h"
#include "akseq/codec/snes/ff6_rom_songs_generated.h"
#include "akseq/codec/snes/reverb_to_echo.h"  // PS1 reverb -> FF6's hardcoded echo (docs/87 section 4)
#include "akseq/play/lfo_forms.h"  // the model's LFO shape table: its LOOP LENGTH is part of the rate law

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

namespace akseq::codec::snes {
namespace {

// --- the SPC700 address space, and the V4 driver's own anchors ---------------------------------

constexpr std::uint32_t kAramBytes = 0x10000;  // 64 KiB, the SPC700's whole address space
constexpr std::uint32_t kV4HeaderBytes = 0x24; // the 36-byte V4 header (docs/49 section 14.5ad)

// WHERE THE FF6 DRIVER PUTS THE LOADED SONG. These are FF6's own numbers, not choices: the
// sequence-init routine at ARAM `$0AC3` ends in the literal pair `mov a,#$24 / mov y,#$1c` (ARAM
// `$0ACD`/`$0ACF`), and it relocates every track pointer to that base. The probe READS that immediate
// and reports the base it found rather than trusting this constant; the constant is what FF6's own
// driver carries, and a driver whose immediate disagrees is not FF6's and is refused by name.
constexpr std::uint32_t kSongInitRoutineAram = 0x0AC3;
constexpr std::uint32_t kSongInitImmediateAram = 0x0ACD;
constexpr std::array<std::uint8_t, 4> kSongInitImmediate{0xE8, 0x24, 0x8D, 0x1C};  // a=#$24, y=#$1c

// The two-byte inter-song gap the ROM has after a song's track region (docs/49 section 14.5ad:
// "0x24 + span + 2"). A snapshot carries those bytes too; they are the first two bytes the WRITER may
// reuse when a rewritten stream is longer than the base's, and the capacity scan below skips them
// before looking for data that is NOT the song's.
constexpr std::uint32_t kInterSongGapBytes = 2;

std::uint16_t readU16(std::span<const std::uint8_t> bytes, std::size_t at) noexcept {
  return static_cast<std::uint16_t>(bytes[at] | (static_cast<std::uint16_t>(bytes[at + 1]) << 8));
}

void writeU16(std::span<std::uint8_t> bytes, std::size_t at, std::uint16_t value) noexcept {
  bytes[at] = static_cast<std::uint8_t>(value & 0xFF);
  bytes[at + 1] = static_cast<std::uint8_t>(value >> 8);
}

bool bytesEqual(std::span<const std::uint8_t> bytes, std::size_t at,
                std::span<const std::uint8_t> needle) noexcept {
  if (at + needle.size() > bytes.size()) return false;
  return std::equal(needle.begin(), needle.end(), bytes.begin() + static_cast<std::ptrdiff_t>(at));
}

template <class T>
base::Result<T> failed(base::Code code, std::string detail) {
  base::Result<T> r;
  r.error.code = code;
  r.error.detail = std::move(detail);
  return r;
}

std::string hex16(std::uint32_t value) {
  char buf[16];
  std::snprintf(buf, sizeof buf, "%04X", static_cast<unsigned>(value));
  return std::string(buf);
}

// =====================================================================================================
// THE SONG START: THE DRIVER'S OWN SONG-RELOAD ROUTINE, LOCATED BY ITS OWN BYTES
// =====================================================================================================
//
// THE DEFECT THIS FIXES (the FF6 half of the user's scenario-1 report; the FF4 half is the block comment
// in `ff4_spc_encode.cpp`, the FF5 half in `ff5_spc_encode.cpp`). A `.spc` restores ARAM, the DSP
// registers and the SPC700's PC/stack, and then the driver resumes whatever the captured program counter
// was doing. The supplied FF6 base snapshot was captured MID-SONG: its PC (`$0291`, 135 of the 166 FF6
// snapshots in this tree) is the closing `DBNZ` of the register-refresh loop, so the driver carries on
// from the BASE song's runtime track cursors (`dp $02 + 2t`), its active mask (`dp $52`) and its
// per-track state. Replacing the song bytes without resetting that state makes each track read from a
// mid-command offset of a different song's stream - FF7 999 Unused's converted export measured 3 of 8
// track pointers still on the base song's values (Mesen table in the round record).
//
// THE FIX IS THE DRIVER'S OWN CODE, NOT A NEW ROUTINE. FF6's command receiver (`$09E1`, called by the
// main loop at `$0272`) dispatches the start-song commands to handlers `$0A1E`/`$0A26` (the two pointer
// sets of the V4 header); the handler body reaches ARAM `$0A3F`, which is the song-RELOAD half of the
// driver's own start path (`scratch/ff6/C_driver.md` section 2.3, and the disassembly of the base
// snapshot; the sequence-init routine `$0AC3` follows it). The body does exactly what a start needs:
//
//   $0A3F  clears the fade counters `dp $83/$84`, the echo-shadow copy flags `$86/$85` and `$D9/$DD`
//   $0A48  / $0A4C  compare the requested and current song ids (`dp $C6` vs `dp $C7`): different -> reload
//   $0A92  clear the active mask `dp $52`, the NON/PMON shadows (`$53,$55,$57`), the gate bits and the
//          tempo/fade accumulators, and set the driver's per-song defaults (`$46 = 1`, `$47 = $FF`,
//          `$51 = $FF`)
//   $0AB6  copy the sixteen header bytes at `$1C03 + dp $C4` down into `dp $02..$11` (`dp $C4 = $10`
//          selects the header's FIRST eight pointer words at `$1C04`, `$20` selects the second set at
//          `$1C14`; the writer makes both sets identical, so either is the exported song)
//   $0AC3  `dp $00/$01 = $1C24 - header.D` (the ARAM relocation delta), `dp $98 = header.E`
//   $0AE2  per track: a pointer equal to E is NULL; otherwise set that voice's bit in the active mask
//          (`OR $52,$8F`), relocate the pointer (`ADDW YA,$00`) and call `$0B12` to clear the track's
//          loop level, vibrato/tremolo/pan-LFO state, tuning and duration (`MOV $25+X,#1`).
//   $0B05  `MOV SP,#$FF / MOV A,$FD / JMP $0272`  reset the stack and enter the main loop.
//
// So the only container field this writer changes for the start is the SPC700 PC: the reload routine does
// not `RET` to a captured continuation (it resets `SP` and jumps to the main loop), so - unlike FF4 -
// there is no stack-continuation requirement. SP, the other captured registers and the stack are the
// base's.
//
// WHY `$0A3F` AND NOT THE COMMAND HANDLER AT `$0A1E`: the handler's first half (`$0A29-$0A3C`) keys
// every voice off and writes zero to the DSP's EON/EFB/EVOL registers - session housekeeping for a command
// arriving while music plays, and it would overwrite the S-DSP echo block this writer just wrote from the
// song's own model. Entering at the reload half keeps the file's own DSP registers and still performs the
// full state reset that makes the exported song start at tick 0 (measured in Mesen after the fix).
//
// THE ROUTINE CANNOT BE ENTERED BLIND. The two byte blocks below are the reload body's opening and the
// sequence-init routine that follows it; `$0AC3 - $0A3F = 0x84`. The finder requires BOTH at that exact
// distance, so a snapshot that is not this driver is named instead of redirected.
//
// TWO VARIANTS, TWO START PATHS. Chrono Trigger's driver is a REARRANGED copy of FF6's (docs/94 section 2):
// its static tables are byte-identical for the ladder and pitch table, only the command-length table
// differs, and the START PATH is the same code shape moved to different dp cells and ARAM addresses. Its
// reload body is at ARAM `$0C08` in CTSNES/102 (found by its own bytes below) and the sequence-init routine
// follows at EXACTLY the same `+$84`, with the same immediate shape but for `$2024` instead of `$1C24`:
//
//   FF6  $0A3F  E8 00 FD DA 83 B2 86 72 85 DA D9 C4 DD 69 C7 C6
//        $0AC3  E5 00 1C C4 00 E5 01 1C C4 01 E8 24 8D 1C 9A 00
//   CT   $0C08  E8 00 FD C4 86 B2 88 DA D2 C4 D1 69 BC BB D0 46
//        $0C8C  E5 00 20 C4 00 E5 01 20 C4 01 E8 24 8D 20 9A 00
//
// MEASURED over the 92 CT snapshots in `CTSNES/`: 92/92 carry exactly ONE such pair at exactly $84, the
// pair ends `MOV X,#$FF / MOV SP,X / MOV A,dp $FD / JMP` (the same no-caller-needed shape as FF6's), the
// FF6 pattern occurs in NONE of them and the CT pattern in none of the 85 FF6 snapshots. The older CT
// export refusal (docs/94 section 7: "a CT snapshot fails that probe by name") was this finder only
// knowing FF6's constants; the CT base's own driver is what the export writes, so its own start path is
// the correct one to enter.
constexpr std::uint16_t kFf6SongLoadOffset = 0x0AC3u - 0x0A3Fu;  // 0x84
constexpr std::array<std::uint8_t, 16> kFf6SongStartPattern = {
    0xE8, 0x00, 0xFD, 0xDA, 0x83, 0xB2, 0x86, 0x72, 0x85, 0xDA, 0xD9, 0xC4, 0xDD, 0x69, 0xC7, 0xC6};
constexpr std::array<std::uint8_t, 16> kFf6SongLoadPattern = {
    0xE5, 0x00, 0x1C, 0xC4, 0x00, 0xE5, 0x01, 0x1C, 0xC4, 0x01, 0xE8, 0x24, 0x8D, 0x1C, 0x9A, 0x00};
constexpr std::array<std::uint8_t, 16> kCtSongStartPattern = {
    0xE8, 0x00, 0xFD, 0xC4, 0x86, 0xB2, 0x88, 0xDA, 0xD2, 0xC4, 0xD1, 0x69, 0xBC, 0xBB, 0xD0, 0x46};
constexpr std::array<std::uint8_t, 16> kCtSongLoadPattern = {
    0xE5, 0x00, 0x20, 0xC4, 0x00, 0xE5, 0x01, 0x20, 0xC4, 0x01, 0xE8, 0x24, 0x8D, 0x20, 0x9A, 0x00};

// RADICAL DREAMERS' V4 (BSGAME) START PATH, MEASURED ON ALL 24 `RDSNES/*.spc` SNAPSHOTS.
//
// The RD driver's song-load routine is at ARAM **$0DE2** and its CALLER/entry is at **$0D4C** (`CALL
// $0DE2`), 0x96 bytes above it. The loader body clears the driver's per-song state (dp $53 mask/fades,
// $54/$56/$58/$22/$23/$24/$5A/$5C/$60/$7C/$7B/$D9), sets dp $47=1/$48=$FF, copies the sixteen header
// bytes at `$2403 + dp $C2` into `dp $02..$11`, computes `dp $00/$01 = $2424 - D`, writes E to `dp $9C`,
// then relocates each present pointer and calls `$0D78` to clear that track's state -- the exact shape of
// FF6's `$0A3F -> $0AC3` reload half. The start tail after the CALL sets the volume/pan cells and ends
// `MOV X,#$FF / MOV SP,X / MOV A,$FD / JMP $02A5`, i.e. it resets SP and enters the main loop itself, so
// - like FF6's and CT's - redirecting the container's PC at the entry needs no captured caller.
//
// The two 16-byte blocks below are the entry and the loader body opening; `$0DE2 - $0D4C = 0x96` is
// asserted by the finder, so a revision that moves either is REFUSED by name rather than redirected into
// whatever happens to sit nearby.
constexpr std::uint16_t kBsGameSongLoadOffset = 0x0DE2u - 0x0D4Cu;  // 0x96
constexpr std::array<std::uint8_t, 16> kBsGameSongStartPattern = {
    0x3F, 0xE2, 0x0D, 0x13, 0x89, 0x15, 0x33, 0x89, 0x0B, 0xCD, 0x82, 0x3F, 0xA8, 0x15, 0x8F, 0x00};
constexpr std::array<std::uint8_t, 17> kBsGameSongLoadPattern = {
    0xE8, 0x00, 0xFD, 0xC4, 0x53, 0xDA, 0x86, 0xC4, 0x54, 0xC4, 0x56, 0xC4,
    0x58, 0xC4, 0x22, 0xC4, 0x23};

struct Ff6SongStart {
  std::uint16_t entry = 0;   // ARAM $0A3F (FF6) / $0C08 (CT): the song-reload body
  std::uint16_t loader = 0;  // ARAM $0AC3 (FF6) / $0C8C (CT): the sequence-init routine it falls into
};

[[nodiscard]] base::Result<Ff6SongStart> findV4SongStartLoader(std::span<const std::uint8_t> aram,
                                                              Ff6Variant variant) {
  const bool ct = variant == Ff6Variant::ChronoTrigger;
  const bool bsg = variant == Ff6Variant::BsGame;
  const std::span<const std::uint8_t> startPattern =
      bsg ? std::span<const std::uint8_t>(kBsGameSongStartPattern)
          : (ct ? std::span<const std::uint8_t>(kCtSongStartPattern)
                : std::span<const std::uint8_t>(kFf6SongStartPattern));
  const std::span<const std::uint8_t> loadPattern =
      bsg ? std::span<const std::uint8_t>(kBsGameSongLoadPattern)
          : (ct ? std::span<const std::uint8_t>(kCtSongLoadPattern)
                : std::span<const std::uint8_t>(kFf6SongLoadPattern));
  const std::size_t loadOffset = bsg ? kBsGameSongLoadOffset : kFf6SongLoadOffset;
  // 0x1A00 is above FF6's whole driver image ($0200 + $17F0) and above CT's ($0200 + the 16-bit image
  // these snapshots carry); a start path below the driver is impossible, and one beyond this is a match
  // inside sample data, which is not accepted as a routine. BSGAME's start pair is at $0D4C/$0DE2, well
  // inside the same bound (its own static tables run to $203B+14 but those are read by the PROBE, not
  // searched for here).
  for (std::size_t at = 0x0200; at + loadOffset + loadPattern.size() <= 0x1A00; ++at) {
    if (!std::equal(startPattern.begin(), startPattern.end(), aram.begin() + at)) continue;
    const std::size_t load = at + loadOffset;
    if (std::equal(loadPattern.begin(), loadPattern.end(), aram.begin() + load)) {
      return {Ff6SongStart{static_cast<std::uint16_t>(at), static_cast<std::uint16_t>(load)}, {}};
    }
  }
  const std::string which = ff6VariantName(variant);
  const std::string expectedBlocks =
      bsg ? "expected the BSGAME block `3f e2 0d 13 89 15 33 89 0b cd 82 3f a8 15 8f 00` at ARAM $0D4C and "
            "`e8 00 fd c4 53 ... c4 22 c4 23` 0x96 bytes later at $0DE2"
          : (ct ? "expected the CT block `e8 00 fd c4 86 b2 88 da d2 c4 d1 69 bc bb d0 46` at ARAM $0C08 "
                  "and `e5 00 20 ... e8 24 8d 20 9a 00` at $0C8C"
                : "expected the FF6 block `e8 00 fd da 83 b2 86 72 85 da d9 c4 dd 69 c7 c6` at ARAM $0A3F "
                  "and `e5 00 1c ... e8 24 8d 1c 9a 00` at $0AC3");
  return failed<Ff6SongStart>(
      base::Code::UnsupportedVersion,
      "the base snapshot does not carry the " + which +
          " driver's song-reload routine (the block that clears the driver's state and copies the "
          "header's eight pointers into dp $02..$11, followed at a fixed distance by the sequence-init "
          "routine; " +
          expectedBlocks +
          "). A `.spc` resumes the APU at its stored PC, which in a captured snapshot is mid-song, so "
          "without this block the export cannot make the driver start the exported song and this writer "
          "will not guess.");
}

// THE ZERO-PAGE FLAGS THE RELOAD ROUTINE READS, MADE DETERMINISTIC. Two pieces of the base song's state
// would otherwise decide whether (and from where) the export loads:
//   * the POINTER-SET offset inside the uploaded 0x24-byte V4 header: `$10` selects the first set
//     (`$1C04..$1C13`) and `$20` the second (`$1C14..$1C23`) in FF6, at dp `$C4`; Chrono Trigger's
//     rearranged driver keeps the same value in dp `$B9` and reads its header at `$2004`/`$2014`. This
//     writer mirrors both sets, so a base carrying either is fine; any other value is set to `$10` and
//     reported.
//   * the requested/current song-id pair, which the reload half only acts on when they DIFFER: FF6 compares
//     dp `$C7` with `$C6`; CT compares dp `$BC` with `$BB`. An equal pair is split (they are only compared)
//     so the export always starts from its own header. This is the same class of guard the FF5 writer
//     applies to `dp $EB/$EC`.
struct Ff6StartStatePatch {
  bool patched = false;
  std::string detail;
};

[[nodiscard]] Ff6StartStatePatch forceV4StartPath(SpcSnapshot& out, Ff6Variant variant) {
  Ff6StartStatePatch patch;
  const bool ct = variant == Ff6Variant::ChronoTrigger;
  const bool bsg = variant == Ff6Variant::BsGame;
  // THE POINTER-SET CELL AND THE SONG-ID PAIR ARE THE DRIVER'S OWN ZERO-PAGE CELLS:
  //   FF6    dp $C4 = pointer-set offset, dp $C6/$C7 = requested/current song id
  //   CT     dp $B9,                   dp $BB/$BC
  //   BSGAME dp $C2 (the loader's copy loop reads `$2403 + dp $C2`), dp $C4/$C5 (the body compares them)
  // All three reload bodies only ACT when the song-id pair DIFFERS, and only copy the header pointer set
  // the offset names; forcing both makes "reload this file's header" deterministic instead of "warm
  // restart whatever the base was playing".
  const std::uint16_t pointerSetDp = bsg ? 0xC2u : (ct ? 0xB9u : 0xC4u);
  const std::uint16_t songIdSourceDp = bsg ? 0xC4u : (ct ? 0xBBu : 0xC6u);
  const std::uint16_t songIdComparedDp = bsg ? 0xC5u : (ct ? 0xBCu : 0xC7u);
  const auto append = [&patch](const std::string& item) {
    if (!patch.detail.empty()) patch.detail += "; ";
    patch.detail += item;
    patch.patched = true;
  };
  const std::uint8_t pointerSet = out.readAram(pointerSetDp);
  if (pointerSet != 0x10 && pointerSet != 0x20) {
    out.writeAram(pointerSetDp, 0x10);
    append("dp $" + hex16(pointerSetDp) + " (V4 header pointer-set offset) was $" + hex16(pointerSet) +
           ", not $10/$20; it was set to $10 (the first pointer set, which this writer mirrors)");
  }
  const std::uint8_t current = out.readAram(songIdSourceDp);
  const std::uint8_t requested = out.readAram(songIdComparedDp);
  if (current == requested) {
    const std::uint8_t different = static_cast<std::uint8_t>(requested ^ 0x01u);
    out.writeAram(songIdSourceDp, different);
    append("dp $" + hex16(songIdSourceDp) + " (song id) was set to $" + hex16(different) +
           " because it equalled dp $" + hex16(songIdComparedDp) + " ($" + hex16(requested) +
           "), which would take the driver's warm-restart path instead of the reload");
  }
  if (bsg) {
    // THE S-DSP KEY REGISTERS ARE NOT THE BASE'S TO KEEP FOR BSGAME. A `.spc` restores the whole 128-byte
    // DSP block, and every RD capture carries a NONZERO KON (measured: $19, $C0, $48, $04, $10, ... across
    // the 24 snapshots) because the dumper caught notes sounding. Without clearing it the exported file
    // would key the BASE song's notes at power-on before the driver's own first KON. So: KON (reg $4C) = 0,
    // KOFF (reg $5C) = $FF (explicit all-voice key-off). FLG $6C and every other register stay the base's
    // / the writer's echo path, exactly as before.
    out.setDsp(0x4C, 0x00);
    out.setDsp(0x5C, 0xFF);
    append("the base's S-DSP key state was cleared (KON $4C = $00, KOFF $5C = $FF): every RD capture's "
           "KON is nonzero, and an exported file that kept it would key the base song's notes before the "
           "driver's own first KON");
  }
  return patch;
}

// THE DRIVER'S THREE STATIC TABLES, checked against the documented values. A ladder that is present
// but whose command-length/pitch tables are NOT at the addresses the ladder implies is not a driver
// this build knows how to read: the ladder's position fixes the driver's base, and every table's
// address is `base + (aram - $0200)` (docs/49 section 2.1). The checks together are what makes
// "I found the ladder" into "I found THIS driver".
//
// THE OFFSETS DEPEND ON THE VARIANT. FF6's driver keeps its pitch/command tables at +$158F/+$16F9 from
// the image base; Chrono Trigger's rearranged copy keeps them at +$1B6D/+$13CC (measured, docs/94). So
// the same ladder can belong to either, and what decides is which layout's documented CONTENT is where
// that layout says it should be.
bool driverTablesMatch(std::span<const std::uint8_t> aram, std::uint32_t base, Ff6Variant variant,
                       std::string* reason) {
  const auto commandLengths = ff6DocumentedCommandLengthsForVariant(variant);
  const auto pitchTable = ff6DocumentedPitchTable();
  // THE OFFSETS ARE THE VARIANT'S, through the one dispatch in akako_snes_v4.h: FF6 +$16F9/+$158F,
  // CT +$13CC/+$1B6D, BSGAME +$1664/+$1DF5. The ladder's own position is what produced `base` in the
  // caller, so it is not re-checked here.
  const std::uint32_t ladderInDriver = ff6NoteLadderInDriver(variant);
  const std::uint32_t commandInDriver = ff6CommandLengthsInDriver(variant);
  const std::uint32_t pitchInDriver = ff6PitchTableInDriver(variant);
  const std::uint32_t imageBytes = ff6DriverImageBytes(variant);
  if (base + imageBytes > aram.size()) {
    if (reason != nullptr) *reason = "the ladder is too near the end of ARAM to be the driver image";
    return false;
  }
  const std::uint32_t commandAt = base + commandInDriver;
  if (!bytesEqual(aram, commandAt, commandLengths)) {
    if (reason != nullptr) {
      *reason = "the V4 note ladder is at ARAM $" + hex16(base + ladderInDriver) +
                ", but the " + std::string(ff6VariantName(variant)) +
                " command-length table is not at $" + hex16(commandAt) +
                " -- this is not the " + std::string(ff6VariantName(variant)) + " driver";
    }
    return false;
  }
  const std::uint32_t pitchAt = base + pitchInDriver;
  std::array<std::uint8_t, 24> pitchBytes{};
  for (std::size_t i = 0; i < pitchTable.size(); ++i) {
    writeU16(pitchBytes, 2 * i, pitchTable[i]);
  }
  if (!bytesEqual(aram, pitchAt, pitchBytes)) {
    if (reason != nullptr) {
      *reason = "the V4 note ladder is at ARAM $" + hex16(base + ladderInDriver) +
                ", but the " + std::string(ff6VariantName(variant)) +
                " pitch table is not at $" + hex16(pitchAt) +
                " -- this is not the " + std::string(ff6VariantName(variant)) + " driver";
    }
    return false;
  }
  return true;
}

// CHRONO TRIGGER'S SEQUENCE-INIT IMMEDIATE, found by its own bytes. The driver's upload routine sets
// the song base to `#$24`/`#$YY`; MEASURED over all 92 CT `.spc` rips in this tree the immediate is
// `e8 24 8d 20 9a 00 da 00` at ARAM $0C96 (91 files) or $0C99 (one file whose driver tables sit $18
// lower), so the pattern is searched rather than assumed at an address. `0x20` is the YY the corpus
// carries; the reader takes the byte it finds and validates the header at that page, so a revision
// that relocates the song is located rather than refused -- and one that carries a different immediate
// shape fails the header predicate instead of being decoded from guessed bytes.
constexpr std::array<std::uint8_t, 3> kCtSongInitPrefix{0xE8, 0x24, 0x8D};
constexpr std::uint8_t kCtSongInitFollow0 = 0x9A;
constexpr std::uint8_t kCtSongInitFollow1 = 0x00;
constexpr std::uint8_t kCtSongRegionLow = 0x24;  // the immediate's `#$24` is the track region's low byte

// CHRONO TRIGGER'S INSTRUMENT LOADER, which names the per-slot tuning table. The driver copies each
// slot's two-byte tuning word and two-byte ADSR pair out of ARAM into its per-voice cells. CT's loader is
// at ARAM $1AD2 in 91 rips and $1ABA in one; FF6's is at $1505 and puts its word/ADSR pages at $1A00/
// $1A80 (the table `ff6_tuning_generated.h` was generated from). THE TWO SHAPES SHARE THE READ OFFSETS
// that matter here -- only the destination immediates differ -- so one finder serves both variants:
//
//   1c fd          asl a / mov y,a          (slot -> table index*2)
//   f6 00 XX       mov a,$XX00+y            (the TUNING table page)
//   d5 .. YY       mov $YY..+x,a
//   f6 01 XX       mov a,$XX01+y
//   d5 .. YY       mov $YY..+x,a
//   f6 80 ZZ       mov a,$ZZ80+y            (the ADSR table page)
//   d5 .. WW       mov $WW..+x,a
//   f6 81 ZZ       mov a,$ZZ81+y
//   d5 .. WW       mov $WW..+x,a
//
// so the tuning table is `readU16(at+3)` and the ADSR table `readU16(at+15)` in both variants.
constexpr std::array<std::uint8_t, 4> kCtInstrLoaderPrefix{0x1C, 0xFD, 0xF6, 0x00};

struct CtInstrTables {
  std::uint16_t tuning = 0;
  std::uint16_t adsr = 0;
};

[[nodiscard]] CtInstrTables findV4InstrumentTables(std::span<const std::uint8_t> aram) noexcept {
  CtInstrTables tables;
  if (aram.size() < 24) return tables;
  for (std::size_t at = 0; at + 24 <= aram.size(); ++at) {
    if (!bytesEqual(aram, at, kCtInstrLoaderPrefix)) continue;
    // The COMMON shape: the two ASL/mov pairs and the two `mov a,page+y` pairs. The destination bytes and
    // the final continuation differ between the variants and are deliberately not tested.
    if (aram[at + 5] != 0xD5 || aram[at + 8] != 0xF6 || aram[at + 9] != 0x01 ||
        aram[at + 11] != 0xD5 || aram[at + 14] != 0xF6 || aram[at + 15] != 0x80 ||
        aram[at + 20] != 0xF6 || aram[at + 21] != 0x81) {
      continue;
    }
    tables.tuning = readU16(aram, at + 3);
    tables.adsr = readU16(aram, at + 15);
    return tables;
  }
  return tables;
}

// THE COMMON V4 SONG PREDICATE, shared by both variants. The 36-byte header is D (the track region's
// address), E (the end address), the eight track pointers and the second pointer set. Two stated
// deviations from the ROM census's rule:
//   * `span >= 0x10` is the census's scanning bound, not the format's. Here the driver identity has
//     already been proven, so a legitimately tiny song must not be refused; the bound is one byte.
//   * a pointer equal to E is NULL and is how an unused track is encoded (docs/49 section 11).
bool validateV4Song(std::span<const std::uint8_t> aram, std::uint16_t headerAram,
                    std::uint16_t regionAram, Ff6AramProbe& probe, std::string* reason) {
  const std::uint32_t header = headerAram;
  if (header + kV4HeaderBytes > aram.size()) {
    if (reason != nullptr) *reason = "the song header at ARAM $" + hex16(header) + " runs past the end of ARAM";
    return false;
  }
  probe.trackRegionAddr = readU16(aram, header);
  probe.endAddr = readU16(aram, header + 2);
  probe.span = static_cast<std::uint16_t>(
      (static_cast<std::uint32_t>(probe.endAddr) - probe.trackRegionAddr) & 0xFFFFu);
  if (probe.span < 1) {
    if (reason != nullptr) {
      *reason = "the song header at ARAM $" + hex16(header) + " describes an empty track region (D = $" +
                hex16(probe.trackRegionAddr) + ", E = $" + hex16(probe.endAddr) + ")";
    }
    return false;
  }
  if (static_cast<std::uint32_t>(regionAram) + probe.span > kAramBytes) {
    if (reason != nullptr) {
      *reason = "the song's track region (ARAM $" + hex16(regionAram) + " + " +
                std::to_string(probe.span) + " bytes) runs past the end of ARAM";
    }
    return false;
  }
  const std::uint32_t imageBytes =
      probe.variant == Ff6Variant::ChronoTrigger ? kCtDriverImageBytes : kFf6DriverImageBytes;
  if (regionAram < static_cast<std::uint32_t>(probe.driverAramBase) + imageBytes) {
    if (reason != nullptr) *reason = "the song's track region overlaps the driver image";
    return false;
  }
  probe.tracksPresent = 0;
  for (int t = 0; t < kFf6TrackCount; ++t) {
    const std::size_t at = header + 4 + 2 * static_cast<std::size_t>(t);
    probe.trackPointers[static_cast<std::size_t>(t)] = readU16(aram, at);
    probe.altPointers[static_cast<std::size_t>(t)] =
        readU16(aram, header + 20 + 2 * static_cast<std::size_t>(t));
    const std::uint32_t pointer = probe.trackPointers[static_cast<std::size_t>(t)];
    if (pointer == probe.endAddr) continue;  // NULL, not invalid (docs/49 section 11)
    if (((pointer - probe.trackRegionAddr) & 0xFFFFu) >= probe.span) {
      if (reason != nullptr) {
        *reason = "track " + std::to_string(t) + "'s pointer ($" + hex16(pointer) +
                  ") is outside the song's own region (D = $" + hex16(probe.trackRegionAddr) +
                  ", E = $" + hex16(probe.endAddr) + ")";
      }
      return false;
    }
    ++probe.tracksPresent;
  }
  if (probe.tracksPresent == 0) {
    if (reason != nullptr) *reason = "every track pointer in the V4 header is NULL";
    return false;
  }
  probe.headerAram = headerAram;
  probe.trackRegionAram = regionAram;
  return true;
}

}  // namespace

// --- the probe ---------------------------------------------------------------------------------

Ff6AramProbe probeFf6SpcAram(std::span<const std::uint8_t> aram) {
  Ff6AramProbe probe;
  if (aram.size() < kAramBytes) {
    probe.reason = "a .spc's ARAM is 65536 bytes; this image has " + std::to_string(aram.size());
    return probe;
  }

  // 1. THE DRIVER'S OWN FINGERPRINT, searched over the whole 64 KiB. This is the same fourteen-byte
  //    non-monotone ladder `findFf6DriverRomBase` searches for in a cartridge, and docs/49 section 2.1
  //    measured that it occurs exactly once in the FF6 image and nowhere in FF4's or FF5's. In a
  //    snapshot it occurs exactly once -- at ARAM $17D1 for FF6, $1DB3 for Chrono Trigger (91 of the 92
  //    rips; one has it at $1D9B).
  const auto ladder = ff6DocumentedNoteLengths();
  const auto found = std::search(aram.begin(), aram.end(), ladder.begin(), ladder.end());
  if (found == aram.end()) {
    probe.reason = "the AKAO SNES V4 driver's note ladder is not in this snapshot's ARAM";
    return probe;
  }
  const std::size_t ladderAt = static_cast<std::size_t>(found - aram.begin());
  probe.driverAramBase = static_cast<std::uint16_t>(ladderAt);

  // 2. WHICH V4 DRIVER: the FF6 layout first (so every existing FF6 snapshot keeps its identity and
  //    every existing test keeps its behaviour), then Chrono Trigger's rearranged copy, then BSGAME's.
  //    The ladder's position fixes a CANDIDATE base for each layout; what decides is whether that
  //    layout's documented command-length and pitch tables are where the layout says they are (content
  //    match, not position alone), so a foreign driver cannot be accepted by arithmetic.
  std::string ff6Reason;
  std::string ctReason;
  std::string bsgReason;
  const auto tryLayout = [&](Ff6Variant candidate, std::string* reason) -> bool {
    const std::uint32_t inDriver = ff6NoteLadderInDriver(candidate);
    if (ladderAt < inDriver) {
      *reason = std::string("the ladder is too low in ARAM to be the ") + ff6VariantName(candidate) +
                " driver image at $0200";
      return false;
    }
    const std::uint32_t base = static_cast<std::uint32_t>(ladderAt - inDriver);
    if (!driverTablesMatch(aram, base, candidate, reason)) return false;
    probe.variant = candidate;
    probe.driverAramBase = static_cast<std::uint16_t>(base);
    return true;
  };
  if (!tryLayout(Ff6Variant::FinalFantasy6, &ff6Reason) &&
      !tryLayout(Ff6Variant::ChronoTrigger, &ctReason) &&
      !tryLayout(Ff6Variant::BsGame, &bsgReason)) {
    probe.reason = "the V4 note ladder is at ARAM $" + hex16(static_cast<std::uint32_t>(ladderAt)) +
                   ", but no known V4 driver layout matches: FF6: " + ff6Reason +
                   "; Chrono Trigger: " + ctReason + "; BSGAME: " + bsgReason;
    return probe;
  }

  // WHERE THIS DRIVER'S STATIC TABLES ACTUALLY ARE, reported as facts (see `Ff6AramProbe`). The content
  // was already matched by `driverTablesMatch`; these are the addresses the match happened at.
  probe.noteLadderAram = static_cast<std::uint16_t>(
      probe.driverAramBase + ff6NoteLadderInDriver(probe.variant));
  probe.commandLengthTableAram = static_cast<std::uint16_t>(
      probe.driverAramBase + ff6CommandLengthsInDriver(probe.variant));
  probe.pitchTableAram = static_cast<std::uint16_t>(
      probe.driverAramBase + ff6PitchTableInDriver(probe.variant));
  if (ff6CommandAddressesInDriver(probe.variant) != 0) {
    probe.commandAddressTableAram = static_cast<std::uint16_t>(
        probe.driverAramBase + ff6CommandAddressesInDriver(probe.variant));
  }

  // 3. THE SONG'S ARAM BASE, read from the driver's own sequence-init immediate. FF6's driver says
  //    `#$24`/`#$1c` at a FIXED address (ARAM $0ACD). CT's and BSGAME's say `#$24`/`#$YY` and their
  //    corpora put the routine at different addresses, so the immediate is SEARCHED for by its own bytes
  //    (`e8 24 8d YY 9a 00`): $2024/$2000 for CT (92/92 rips), $2424/$2400 for BSGAME (24/24 snapshots,
  //    ARAM $0E1E). Taking the byte the driver carries rather than a constant is what lets a revision
  //    that relocates its song be located instead of refused.
  //
  // AND THE PER-SLOT TUNING TABLE, from the same driver's instrument loader (FF6: $1A00, CT: $1F00,
  // BSGAME: $2300). The bank builder uses it to give each slot its pitch instead of the bank's default
  // unity key.
  //
  // THE SAME LOADER NAMES THE PER-PROGRAM ENVELOPE PAGE (its third/fourth `mov a,page+y` pair reads
  // `$XX80`/`$XX81` -- FF6 `$1A80`, CT `$1F80`, BSGAME `$2380`). That page is what gives a Chrono Trigger
  // or BSGAME note its cartridge envelope: nothing in this tree read it before, so every CT note kept the
  // bank's neutral `$FF/$E0` (sustain rate 0 = hold for ever). Recorded here and used by
  // `decodeFf6AramSongToFf7`.
  {
    const CtInstrTables tables = findV4InstrumentTables(aram);
    probe.tuningTableAram = tables.tuning;
    probe.adsrTableAram = tables.adsr;
  }
  if (probe.variant == Ff6Variant::FinalFantasy6) {
    if (kSongInitImmediateAram + kSongInitImmediate.size() > aram.size() ||
        !bytesEqual(aram, kSongInitImmediateAram, kSongInitImmediate)) {
      probe.reason = "the V4 driver is present at ARAM $" + hex16(probe.driverAramBase) +
                     ", but its sequence-init routine does not set the song base to $1C24 (ARAM $0ACD "
                     "is not `e8 24 8d 1c`), so this snapshot's song location is unknown";
      return probe;
    }
    probe.trackRegionAram = static_cast<std::uint16_t>(0x1C24);
    probe.headerAram = static_cast<std::uint16_t>(probe.trackRegionAram - kV4HeaderBytes);
  } else {
    // CT and BSGAME share the immediate's SHAPE (`e8 24 8d YY 9a 00`, YY the region's high byte) but not
    // its YY; both are located by a search, then validated through the common header predicate.
    const std::string immediateText =
        probe.variant == Ff6Variant::BsGame ? "e8 24 8d 24 9a 00" : "e8 24 8d 20 9a 00";
    bool located = false;
    std::string lastReason;
    for (std::size_t at = 0; at + 8 <= aram.size(); ++at) {
      if (!bytesEqual(aram, at, kCtSongInitPrefix)) continue;
      if (aram[at + 4] != kCtSongInitFollow0 || aram[at + 5] != kCtSongInitFollow1) continue;
      const std::uint16_t region = static_cast<std::uint16_t>(
          (static_cast<std::uint16_t>(aram[at + 3]) << 8) | kCtSongRegionLow);
      if (region < kV4HeaderBytes + 0x100) continue;  // a song does not live in the low ARAM
      const std::uint16_t header = static_cast<std::uint16_t>(region - kV4HeaderBytes);
      if (validateV4Song(aram, header, region, probe, &lastReason)) {
        located = true;
        break;
      }
    }
    if (!located) {
      probe.reason = std::string("the ") + ff6VariantName(probe.variant) +
                     " driver is present at ARAM $" + hex16(probe.driverAramBase) +
                     ", but no sequence-init immediate (`" + immediateText +
                     "`) leads to a valid V4 song header";
      if (!lastReason.empty()) probe.reason += ": " + lastReason;
      return probe;
    }
  }

  // 4. THE SONG HEADER, through the predicate every variant shares. The FF6 branch has not validated it
  //    yet; the CT/BSGAME branches have, but validating twice is harmless and keeps one exit path.
  if (probe.tracksPresent == 0) {
    std::string reason;
    if (!validateV4Song(aram, probe.headerAram, probe.trackRegionAram, probe, &reason)) {
      probe.reason = std::move(reason);
      return probe;
    }
  }

  // 5. THE REPORT. The table addresses are named because a probe is how a caller LEARNS where this
  //    image's driver keeps them (the RD ROM route and the writer both read this), and the tuning/ADSR
  //    pages are named for the import bank's benefit.
  probe.isFf6 = true;
  probe.reason = std::string("the ") + ff6VariantName(probe.variant) + " driver is at ARAM $" +
                 hex16(probe.driverAramBase) + " (ladder $" + hex16(probe.noteLadderAram) +
                 ", vcmd lengths $" + hex16(probe.commandLengthTableAram) + ", pitch $" +
                 hex16(probe.pitchTableAram);
  if (probe.commandAddressTableAram != 0) {
    probe.reason += ", vcmd handlers $" + hex16(probe.commandAddressTableAram);
  }
  if (probe.tuningTableAram != 0) probe.reason += ", tuning $" + hex16(probe.tuningTableAram);
  if (probe.adsrTableAram != 0) probe.reason += ", ADSR $" + hex16(probe.adsrTableAram);
  probe.reason += "); the song header at $" + hex16(probe.headerAram) + " names " +
                  std::to_string(probe.tracksPresent) + " track(s), D = $" +
                  hex16(probe.trackRegionAddr) + ", span " + std::to_string(probe.span);
  return probe;
}

// --- the reader --------------------------------------------------------------------------------

std::uint16_t ff6SpcSongRegionCapacity(const SpcSnapshot& snapshot,
                                       const Ff6AramProbe& probe) noexcept {
  if (!probe.isFf6) return 0;
  const std::span<const std::uint8_t> aram = snapshot.aram();
  const std::uint32_t regionStart = probe.trackRegionAram;

  // BSGAME'S CAPACITY CANNOT USE THE FF6 FILL-SCAN. The FF6 rule ("the region ends where the `$FF`
  // fill run stops") silently depends on the ROM's inter-song layout; RD's captures are `.spc` rips whose
  // next data after the song is the sample directory and then the uploaded samples, and for the SMALL-song
  // captures the fill scan even stops on a pointer ladder ($3300), under-reporting the capacity (song 15's
  // base: FF6 rule 3937 bytes vs the real 6876). The RD rule is the SAME FACT the driver itself uses: the
  // S-DSP's directory (DSP register `$5D` = the page) says where every sample starts, so the first used
  // sample's start is the first byte after the song the driver will not read for it. MEASURED 24/24:
  // DIR page $2200, first used start $3F00 => capacity $3F00-$2424 = 6876 bytes; the largest RD song span
  // is 3935, well inside it.
  if (probe.variant == Ff6Variant::BsGame) {
    const std::span<const std::uint8_t> dsp = snapshot.dsp();
    std::uint32_t limit = kAramBytes;
    bool found = false;
    if (dsp.size() >= 0x5E) {
      const std::uint32_t dirPage = static_cast<std::uint32_t>(dsp[0x5D]) << 8;
      for (std::uint32_t slot = 0; slot < 64; ++slot) {
        const std::uint32_t entry = dirPage + 4 * slot;
        if (entry + 4 > kAramBytes) break;
        const std::uint16_t start = readU16(aram, entry);
        if (start == 0 || start == 0xFFFF) continue;         // unused slot
        if (start <= regionStart) continue;                  // not after this song
        if (!found || start < limit) {
          limit = start;
          found = true;
        }
      }
    }
    // If no used sample start exists the region may use everything after the header (the driver reads
    // nothing there) -- NOT 0, which a caller would read as "no room" and refuse a legitimate export.
    const std::uint32_t capacity =
        found ? limit - regionStart : kAramBytes - regionStart;
    return static_cast<std::uint16_t>(capacity);
  }

  std::uint32_t originalEnd = regionStart + probe.span;
  if (originalEnd > kAramBytes) originalEnd = kAramBytes;
  // The ROM's two-byte inter-song gap is the song's, not the driver's or the samples'; it is included
  // in the capacity because the driver reads nothing there (its region ends at E), and the first byte
  // that is NOT `$FF` after it is where the snapshot's sample/data region begins.
  std::uint32_t scan = std::min<std::uint32_t>(originalEnd + kInterSongGapBytes,
                                               static_cast<std::uint32_t>(aram.size()));
  while (scan < aram.size() && aram[scan] == 0xFF) ++scan;
  if (scan <= regionStart) return 0;
  return static_cast<std::uint16_t>(scan - regionStart);
}

// --- the decoder-level reader ------------------------------------------------------------------

namespace {

// THE SHARED PROBE-AND-DECODE BODY, after the probe has established the driver and the song.
//
// THE SYNTHETIC IMAGE THE ROM DECODER WALKS. Its layout must satisfy `buildFf6AramImage`'s conditions:
// the header sits 0x24 bytes BEFORE the region it describes, and `window + D` equals the region's
// offset. `window` is the one unknown - in a cartridge it is the 64 KiB bank base - so it is DERIVED
// from where the header has to sit: `headerLocal + 0x24 - D`, which is non-negative by construction
// because `headerLocal = max(0, D - 0x24)`.
//
// THE VARIANT IS THE PROBE'S, NEVER THE OPTIONS'. The caller of the public entries cannot hand the
// decoder a variant that disagrees with the bytes: an image is decoded as the driver its own tables
// prove it holds. That is the same rule the converter path has always relied on.
base::Result<Ff6Song> decodeFf6AramSongFromProbe(std::span<const std::uint8_t> aram,
                                                 const Ff6AramProbe& probe,
                                                 const Ff6DecodeOptions& options) {
  const std::uint32_t d = probe.trackRegionAddr;
  const std::uint32_t headerLocal = d >= kV4HeaderBytes ? d - kV4HeaderBytes : 0;
  const std::uint32_t regionLocal = headerLocal + kV4HeaderBytes;
  if (regionLocal < d) {
    // Impossible by construction, but a reader must not rely on arithmetic it has not checked.
    return failed<Ff6Song>(base::Code::CorruptHeader,
                           "the ARAM song header cannot be placed in the decoder's ROM-shaped "
                           "view (D = $" +
                               hex16(d) + ")");
  }
  const std::uint32_t imageBytes = regionLocal + probe.span;
  std::vector<std::uint8_t> image(imageBytes, 0);
  std::memcpy(image.data() + headerLocal, aram.data() + probe.headerAram, kV4HeaderBytes);
  std::memcpy(image.data() + regionLocal, aram.data() + probe.trackRegionAram, probe.span);

  Ff6RomSong song;
  song.title = "";
  song.romHeader = headerLocal;
  song.romTrackRegion = regionLocal;
  song.window = regionLocal - d;  // derived: the synthetic image's "window base"
  song.trackRegionAddr = probe.trackRegionAddr;
  song.endAddr = probe.endAddr;
  song.span = probe.span;
  song.trackCount = static_cast<std::uint8_t>(probe.tracksPresent);
  song.index12IsTie = 1;

  Ff6DecodeOptions effective = options;
  // THE VARIANT THE PROBE ESTABLISHED: FF6's table, CT's rearranged table + four CT meanings, or
  // BSGAME's table + seven BSGAME meanings + its `$E8` one-shot duration.
  effective.variant = probe.variant;
  return decodeFf6RomSong(image, song, effective, kFf6DriverBaseUnknown);
}

}  // namespace

base::Result<Ff6Song> decodeFf6AramSong(std::span<const std::uint8_t> aram,
                                        const Ff6DecodeOptions& options) {
  const Ff6AramProbe probe = probeFf6SpcAram(aram);
  if (!probe.isFf6) {
    return failed<Ff6Song>(
        base::Code::BadSignature,
        "not an AKAO SNES V4 snapshot this build can read (FF6, Chrono Trigger or BSGAME): " +
            probe.reason);
  }
  return decodeFf6AramSongFromProbe(aram, probe, options);
}

base::Result<Ff6Song> decodeFf6SpcSong(const SpcSnapshot& snapshot,
                                       const Ff6DecodeOptions& options) {
  return decodeFf6AramSong(snapshot.aram(), options);
}

// --- the converter's reader ---------------------------------------------------------------------

base::Result<akao::Sequence> decodeFf6AramSongToFf7(std::span<const std::uint8_t> aram,
                                                    const Ff6ConvertOptions& options) {
  const Ff6AramProbe probe = probeFf6SpcAram(aram);
  if (!probe.isFf6) {
    return failed<akao::Sequence>(
        base::Code::BadSignature,
        "not an AKAO SNES V4 snapshot this build can read (FF6, Chrono Trigger or BSGAME): " +
            probe.reason);
  }

  // CHRONO TRIGGER'S PER-PROGRAM ENVELOPE TABLE, FROM THIS SNAPSHOT'S OWN ARAM. The driver's instrument
  // loader names the page (`Ff6AramProbe::adsrTableAram`: ARAM `$1F80` for CT) and the pairs sit at
  // `page + 2*program`; without them a CT `$DC` emits no envelope at all and every note keeps the bank's
  // neutral `$FF/$E0` -- sustain rate 0, "hold for ever" (docs/46 section 2.2). Supplied here rather than
  // baked into the converter because a `.spc` IS the oracle for its own song: the table is runtime state
  // the cartridge does not carry in a directly readable form (measured: the per-song pairs are not in the
  // ROM verbatim). An FF6 snapshot keeps its own per-song path through `songOrdinal`.
  Ff6ConvertOptions effective = options;
  std::size_t ctSlotEnvelopes = 0;
  if (probe.variant == Ff6Variant::ChronoTrigger && effective.songOrdinal < 0) {
    ctSlotEnvelopes = ff6FillCtSlotEnvelopesFromAram(aram, probe.adsrTableAram, effective);
  }

  // CHRONO TRIGGER'S PER-PROGRAM PITCH TUNING WORDS, from the same snapshot's ARAM `$1F00` page. The
  // driver's instrument loader copies the word at `page + 2*program` into `$F380+X`/`$F381+X`, and its
  // pitch-target routine (`$06BD`) uses those two bytes as the scale on a note's pitch-table entry. They are
  // RUNTIME state (measured: the ROM at the same offset holds unrelated bytes, and Lavos' program 33 word
  // is `$003C` = 60, the scale the live capture shows), so the snapshot is the only honest source. Without
  // them the driver's `$C8` targets cannot be computed and the converter keeps the semitone-ratio model.
  if (probe.variant == Ff6Variant::ChronoTrigger && probe.tuningTableAram != 0 &&
      probe.tuningTableAram + 2 * kFf6CtSlotCount <= kAramBytes) {
    for (std::size_t program = 0; program < kFf6CtSlotCount; ++program) {
      effective.ctProgramTuning[program] = static_cast<std::uint16_t>(
          aram[probe.tuningTableAram + 2 * program] |
          (aram[probe.tuningTableAram + 2 * program + 1] << 8));
    }
    effective.haveCtProgramTuning = true;
  }

  // ---- AND FINAL FANTASY VI'S PER-PROGRAM TUNING WORDS, from this snapshot's ARAM `$1A00` page ---------
  //
  // THE CONVERTER NEEDS THE PAGE, NOT A UNITY ASSUMPTION, because FF6's `$DB Tuning` is register-
  // proportional: the cents it produces depend on the program's own tuning word (see
  // `ff6TuningCentsForWord`). MEASURED on FF6SNES/206 Spinach Rag: program 32's word is $60B0 and tracks
  // 4-7's `$DB 2` is +19.53 cents of real detune -- the two doubled piano lines' chorus. The superseded
  // unity model called the same command +0.05 cents, rounded it to zero FF7 units and DROPPED it.
  //
  // THE SNAPSHOT IS THE ONLY SOURCE: the ROM does not contain these bytes (the whole page occurs ZERO
  // times in the 3 MiB image -- docs/49 section 14.5am), the APU builds it at run time, and this route
  // already holds the captured ARAM. The page is one 16-bit word per program; the driver's instrument
  // loader copies the word of the `$DC` operand into `$F740+x`/`$F741+x` (handler at ARAM `$1502`).
  // Programs the song never loaded read `$FFFF`, the driver's own sentinel, which the law reads as unity.
  //
  // The page address comes from the driver's loader (`Ff6AramProbe::tuningTableAram`, $1A00 here), never
  // from a constant, so a relocated driver is read where its own code says the page is.
  std::size_t ff6TuningWords = 0;
  if (probe.variant == Ff6Variant::FinalFantasy6 && probe.tuningTableAram != 0 &&
      static_cast<std::size_t>(probe.tuningTableAram) + 2 * kFf6CtSlotCount <= kAramBytes) {
    for (std::size_t program = 0; program < kFf6CtSlotCount; ++program) {
      effective.ff6ProgramTuning[program] = static_cast<std::uint16_t>(
          aram[probe.tuningTableAram + 2 * program] |
          (aram[probe.tuningTableAram + 2 * program + 1] << 8));
      if (effective.ff6ProgramTuning[program] != 0xFFFFu) ++ff6TuningWords;
    }
    effective.haveFf6ProgramTuning = true;
  }

  // BSGAME'S PER-SLOT ENVELOPE PAGE, from the address the RD driver's own instrument loader names
  // (measured: ARAM $2380 in all 24 `RDSNES/*.spc`, loader at $1D33's immediate `mov a,$23xx+y`). It is a
  // DIFFERENT PAGE with different provenance from CT's `$1F80`, so it fills its own converter field
  // (`bsGameSlotEnvelopes`); reusing CT's would be a silent change to CT semantics. The filler rules are
  // shared with CT's helper (ff6CtSlotEnvelopePresent), so "00/00, FF/FF and the C2/1F pointer filler are
  // not envelopes" cannot drift between the two. Without this every RD note keeps the bank's neutral
  // `$FF/$E0` -- instant attack, sustain rate 0 = hold for ever (docs/46 section 2.2).
  std::size_t bsgSlotEnvelopes = 0;
  if (probe.variant == Ff6Variant::BsGame && effective.songOrdinal < 0 && probe.adsrTableAram != 0) {
    bsgSlotEnvelopes = ff6FillBsGameSlotEnvelopesFromAram(aram, probe.adsrTableAram, effective);
  }

  // THE SYNTHETIC IMAGE AND THE WALK, one body shared with the decoder-level entries
  // (`decodeFf6AramSong` / `decodeFf6SpcSong`), so the converter route and the model route cannot walk
  // with different tables or a different variant.
  Ff6DecodeOptions decodeOptions;
  decodeOptions.cpuJumpBranch = options.cpuJumpBranch;
  // CT 102'S GAME EXIT INTO THE BRIDGE AND ENDING (docs/175 WP-H): a CT `.spc` import decodes the coda the
  // song's own `$FA` exit lands on, after the loop body, and keeps the game's loop end as the loop range.
  // The decoder only takes it where an exit lands exactly on the byte after that track's `$F6` back-edge
  // (measured on this song); every other CT/FF6/BSGAME decode is unchanged.
  decodeOptions.ctContinuation = probe.variant == Ff6Variant::ChronoTrigger;
  decodeOptions.ff6Continuation =
      (probe.variant == Ff6Variant::FinalFantasy6 && options.cpuJumpBranch == 0);
  // THE VOICE'S INITIAL SRCN: 0 for every existing caller (music is byte-identical); 2 for the CT
  // sound-effect decode, which reads the driver's SFX start. See Ff6ConvertOptions::initialProgram.
  decodeOptions.initialProgram = options.initialProgram;
  auto decoded = decodeFf6AramSongFromProbe(aram, probe, decodeOptions);
  if (!decoded.ok()) {
    return failed<akao::Sequence>(decoded.error.code, decoded.error.detail);
  }
  auto converted = convertFf6SongToFf7(decoded.value, effective);
  if (!converted.ok()) {
    return failed<akao::Sequence>(converted.error.code, converted.error.detail);
  }
  // CT'S `$C8` SLIDE TARGETS, computed with the driver's own routine instead of a semitone ratio (see
  // `ff6AnnotateCtDriverPitchSlides` and docs/94 section 6C2). Done AFTER conversion because the walk needs
  // the model's absolute note keys (the note the slide bends and the note's program, which selects the
  // tuning word); done HERE because only this entry point has the snapshot's ARAM, i.e. the tuning table the
  // driver itself read. On Voice of Lavos track 1 this puts 5056/64256/50432 in the table -- the measured
  // note-on base, first-slide target and second-slide target.
  std::size_t ctPitchSlides = 0;
  if (probe.variant == Ff6Variant::ChronoTrigger && effective.haveCtProgramTuning) {
    ctPitchSlides = ff6AnnotateCtDriverPitchSlides(converted.value, effective);
  }
  converted.value.diagnostics.push_back(
      std::string("decoded from a .spc snapshot's ARAM: the ") + ff6VariantName(probe.variant) +
      " driver at $" + hex16(probe.driverAramBase) + " (ladder $" +
      hex16(probe.noteLadderAram) + ", vcmd lengths $" + hex16(probe.commandLengthTableAram) +
      ", pitch $" + hex16(probe.pitchTableAram) + "), the song header at $" +
      hex16(probe.headerAram) + " and the track region at $" + hex16(probe.trackRegionAram) +
      " (the driver's own sequence-init immediate), " + std::to_string(probe.tracksPresent) +
      " track(s), span " + std::to_string(probe.span) +
      " byte(s); the driver's static tables were checked against the documented copies before the "
      "decode ran");
  if (probe.variant == Ff6Variant::ChronoTrigger) {
    converted.value.diagnostics.push_back(
        "CT envelope table: ARAM $" + hex16(probe.adsrTableAram) + " (the page the driver's instrument "
        "loader names), " + std::to_string(ctSlotEnvelopes) +
        " program slot(s) with a real (ADSR1, ADSR2) pair; each $DC/$E1 for such a program now emits the "
        "cartridge's own envelope through the docs/46 tables, and a slot holding 00/00, FF/FF or the "
        "C2/1F pointer filler emits nothing (the bank's envelope stands)");
    if (effective.haveCtProgramTuning) {
      converted.value.diagnostics.push_back(
          "CT program pitch tuning: ARAM $" + hex16(probe.tuningTableAram) +
              " (the page the driver's instrument loader names), 64 word(s) supplied to the converter; the "
              "$C8 slide targets are computed with the driver's own routine (docs/94 6C2) for " +
              std::to_string(ctPitchSlides) + " slide(s)");
    } else {
      converted.value.diagnostics.push_back(
          "CT program pitch tuning: the snapshot's tuning page was not located, so $C8 slide targets keep "
          "the converter's semitone-ratio model");
    }
  }
  if (probe.variant == Ff6Variant::FinalFantasy6) {
    converted.value.diagnostics.push_back(
        "FF6 program pitch tuning: ARAM $" + hex16(probe.tuningTableAram) +
        " (the page the driver's instrument loader names), " + std::to_string(ff6TuningWords) +
        " non-unity word(s) of " + std::to_string(kFf6CtSlotCount) +
        " supplied to the converter; each `$DB Tuning` is converted through the driver's own "
        "register-proportional law 1200*log2((256+signed8(tuningLow+operand))/(256+signed8(tuningLow))) "
        "quantised to FF7's `0xD8` (a signed byte spanning one octave, 9.375 cents per unit) -- e.g. "
        "`$DB 2` on the piano row $60B0 is +19.56 cents on the cartridge and +18.75 cents here, which is "
        "the doubled voices' chorus");
  }
  if (probe.variant == Ff6Variant::BsGame) {
    // THE BSGAME-SPECIFIC FACTS, named in the report so a listener's question ("why is this note shaped
    // like that / why does the reverb sound different") has a written answer:
    //  * the per-slot envelope page is the RD driver's own $2380 page (its instrument loader names it), and
    //    the converter now applies it per `$DC` slot;
    //  * the per-slot tuning page at $2300 is reported for the import bank, and the `$C8` driver
    //    pitch-target annotation stays CT-only (a second tuning-look-up path is out of this round's scope);
    //  * `$F7`/`$F8` are echo feedback / FIR-index asks the FF7 target cannot carry (no feedback command),
    //    so the values are named approximations, never mapped onto an unrelated cue.
    Ff6Song& model = decoded.value;
    converted.value.diagnostics.push_back(
        "BSGAME envelope table: ARAM $" + hex16(probe.adsrTableAram) +
        " (the page the RD driver's instrument loader names), " + std::to_string(bsgSlotEnvelopes) +
        " program slot(s) with a real (ADSR1, ADSR2) pair; each $DC/$E1 for such a program emits the "
        "cartridge's own envelope through the docs/46 tables, and a slot holding 00/00, FF/FF or the C2/1F "
        "pointer filler emits nothing (the bank's envelope stands)");
    converted.value.diagnostics.push_back(
        "BSGAME echo commands seen: $F7 EchoFeedback " +
        std::to_string(static_cast<int>(model.lastEchoFeedback < 0 ? 0 : 1)) +
        " song-final value " +
        (model.lastEchoFeedback < 0 ? std::string("(none)")
                                    : "$" + hex16(static_cast<std::uint32_t>(model.lastEchoFeedback))) +
        ", $F8 EchoFir " + (model.lastEchoFir < 0 ? std::string("(none)")
                                                   : "$" + hex16(static_cast<std::uint32_t>(model.lastEchoFir))) +
        "; the FF7 target has no echo feedback command and the FIR table is not located, so these are "
        "named approximations");
  }
  return converted;
}

base::Result<akao::Sequence> decodeFf6SpcToFf7(const SpcSnapshot& snapshot,
                                               const Ff6ConvertOptions& options) {
  // WHAT THIS CAPTURE ACTUALLY IS, BEFORE ANY SONG BYTES ARE READ (docs/175 WP-J, the app wiring). A
  // `.spc` is a live APU, not only a song: `999 Ozzie Scream` was captured while the driver played
  // resident EFFECT $BD (the ORACLE's whole render is DSP voice 8 only) and had silenced the music
  // voices, so the music sequence region the file also contains is STALE state. The measured rule
  // lives in the module (`readCtSnapshotCapture`: the resident effect bank validates, a live effect
  // cursor lies inside one of a row's streams, the music voices are idle and silenced); this branch
  // is only the wiring that makes the open/preview/convert-check path -- which all call this function
  // -- use it. Before this, the same file played the stale castle theme the user reported, and the
  // ct_snes section W pin measured exactly that (6 tracks of castle theme vs the effect's 2).
  if (const base::Result<CtSnapshotCapture> capture = readCtSnapshotCapture(snapshot);
      capture.ok() && capture.value.effectCapture) {
    return decodeCtSnapshotSoundEffect(snapshot, capture.value.effectId);
  }
  auto converted = decodeFf6AramSongToFf7(snapshot.aram(), options);
  if (!converted.ok()) return converted;
  // THE SONG'S OWN S-DSP ECHO REGISTERS, from the 128-byte block this container has and the bare-ARAM
  // entry point does not. This is the EXACT provenance the exporter trusts (its source does not begin
  // "FF6 converter:"), so exporting a snapshot-imported song writes that song's measured echo rather
  // than the ROM path's corpus defaults. The shared reader in `chip/snes_echo.h` is the one place the
  // register addresses live, so this cannot disagree with the FF4/FF5 importers.
  const Ff6AramProbe probe = probeFf6SpcAram(snapshot.aram());
  converted.value.snesEcho = chip::snesEchoStateFromDsp(
      snapshot.dsp(), probe.variant == Ff6Variant::ChronoTrigger
                          ? "Chrono Trigger snapshot DSP registers (docs/94)"
                          : "FF6 snapshot DSP registers (docs/50 sections 9.2-9.3)");
  return converted;
}

// --- the encoder -------------------------------------------------------------------------------
//
// THE INVERSE OF THE IMPORTER, IN ONE PLACE. `akao_snes_v4_convert.cpp` turns a V4 stream into the
// FF7-shaped model and counts every loss; this turns the model back. The pairs, each established from
// the driver's own bytes rather than from the opcode names (docs/49 section 4, docs/77 section 5.6):
//
//   model (FF7)                        V4 command
//   Note / Tie / Rest (deltaTime)      $00-$A7 / $A8-$B5 / $B6-$C3 -- ONE byte per sounding span
//   0xA5/A6/A7 Octave                  NOT emitted: the model's note keys are ABSOLUTE, and $D6 is
//                                      derived from them (the octave events were the importer's
//                                      notation, not the source's commands)
//   0xC0/C1 Transpose                  $D9 / $DA (the note's pitch index is made relative to it)
//   0xA1 ProgramChange                 $DC (model program -> sample slot through `options.programMap`)
//   0xA8 Expression -> $C4             0xA9 ExpressionFade -> $C5
//   0xAA Pan -> $C6                    0xAB PanFade -> $C7            0xA4 PitchSlide -> $C8
//   0xB4/B5 Vibrato + depth -> $C9     (delay, DEPTH, RATE -- the driver's operand roles, measured in
//                                      docs/49 section 14.3 and docs/50 section 2.1)
//   0xB6 -> $CA                        0xB8/B9 Tremolo + depth -> $CB   0xBA -> $CC
//   0xAD/0xAE/0xAF/0xB0/0xB1 Adsr      $DD / $DE / $DF / $E0 through the docs/46 tables INVERTED;
//                                      0xB3 ResetAdsr -> $E1
//   0xD8 Tuning -> $DB                 (inverse of the driver's register-addend law)
//   0xA3 Volume (master) -> $F4        0xEA ReverbDepth -> $F2 EchoVolume (see the note below)
//   0xC2/C3 Reverb on/off -> $D4/$D5   (per-voice EON routing, Rule E-1)
//   0xC6/C7 PitchMod -> $D2/$D3        0xC4/C5 Noise -> $D0/$D1       0xAC NoiseClock -> $CF
//   0xCC/CD Slur -> $E4/$E5 (REAL in V4, docs/55)   0xD0/D1 Legato -> $E6/$E7
//   0xE8 Tempo -> $F0                  0xE9 TempoFade -> $F1 (the period inverted through the same law)
//   0xC8/0xC9 counted loop -> $E2/$E3  (V4's `$E2 n` plays the body n+1 times, so a model loop's pass
//                                      count becomes the operand minus one)
//   0xC8/0xCA infinite loop -> $F6      (the back-edge is FF6's own loop; the operand is the model
//                                      event the loop returns to, resolved after layout)
//   0xF0/0xF1 loop branch/break -> $F5 (count + resolved destination)
//   0xEE Jump -> $F6                   0xA0 End / end of the event list -> $EB
//
// WHAT IS NOT EMITTED, each counted in the result's diagnostics:
//   * $FC CpuControlledJump -- NEVER (docs/51: its destination is a bit the GAME CPU writes into
//     dp $DD; emitting one would invent a decision the file does not contain). The model's
//     `0xEF CpuConditionalJump` is dropped for the same reason.
//   * the PlayStation-side commands the S-DSP has no counterpart for: release rate (FF6's release is
//     the hardware's fixed exponential fall), envelope shape modes (the hardware's phases are the
//     shape), FX depth fades, overlay/alternate voices, and drum mode (docs/49 section 10A: FF6 has no
//     drum table; the program IS the sample).
//   * 0xEA ReverbDepth is AMBIGUOUS in the model: it is what BOTH an FF6 `$F2 EchoVolume` site and the
//     importer's PSX reverb-depth prologue become. The prologue is the tick-0 0xEA at the head of track
//     0 and is dropped as the PSX artifact it is; every other site is inverted back to `$F2`. A
//     PS1-SOURCE model (no `snesEcho` state) has no prologue, so its tick-0 0xEA is the song's own
//     reverb depth and is written as `$F2` like every other site (the user's 2026-10-18 reverb-to-echo
//     request; docs/87 section 4).
//
// THE MODEL'S ADDRESSES ARE ONLY USED FOR BRANCH TARGETS. `Event::target` is an offset the FF7 decoder
// computes, and the layout below maps it to the V4 byte the same model event becomes -- which is why the
// layout is three passes (translate to items, lay them out, patch the destinations). The FF6 import path
// never needs it: its loops are `$C8`/`$CA` and carry no destination.

namespace {

using codec::akao::Event;
using codec::akao::Sequence;
using codec::akao::Track;

// The ladder's longest entry; no single V4 note byte can carry more ticks.
constexpr int kFf6MaxLadderTicks = 192;
constexpr std::uint8_t kV4EndOpcode = 0xEB;
// WHICH END BYTE THE TARGET'S OWN CORPUS USES. FF6 and CT end tracks with `$EB` (zero operands in both
// variants' length tables), so that stays their byte. BSGAME's `$EB` carries ONE operand in its length
// table and the RD corpus NEVER emits it: measured over the 24 `RDSNES` snapshots, the only track terminator
// is **`$EC`** (32 sites; `$EB/$ED/$EE/$EF/$FF` occur ZERO times). The writer emits what the driver's own
// data shows, so a BSGAME track ends with `$EC` -- a zero-operand, V4-map END whose width the BSGAME table
// agrees with. (The decoder accepts `$EB..$EF` and `$FF` for every variant, so either reading round-trips;
// the corpus is what picks the byte.)
[[nodiscard]] constexpr std::uint8_t v4EndOpcodeFor(Ff6Variant variant) noexcept {
  return variant == Ff6Variant::BsGame ? 0xEC : kV4EndOpcode;
}
// CHRONO TRIGGER'S AND BSGAME'S PERCUSSION SWITCHES (`$FB` on, `$FC` off). FF6 gives these opcodes different
// meanings (`$FB` IgnoreMasterVolume, `$FC` CpuControlledJump), so they are emitted for the CT and BSGAME
// variants only -- the drivers' command-length tables differ exactly here (V4-CT docs/94 §2.2; V4-BSGAME
// docs/137, where the table's $F7-$FD row is the BSGAME one).
constexpr std::uint8_t kV4PercussionOn = 0xFB;
constexpr std::uint8_t kV4PercussionOff = 0xFC;

// THE LADDER THE ENCODER QUANTISES INTO, read from `ff6DocumentedConvertNoteLengths()` -- the same
// fourteen values in the same INDEX order the importer splits from. Using the importer's exposure
// rather than a second copy is what keeps "split" and "merge" the exact inverse of each other.
bool ladderIndexForTicks(int ticks, int* index) noexcept {
  const auto ladder = ff6DocumentedConvertNoteLengths();
  for (std::size_t i = 0; i < ladder.size(); ++i) {
    if (ladder[i] == ticks) {
      if (index != nullptr) *index = static_cast<int>(i);
      return true;
    }
  }
  return false;
}

int nearestLadderIndex(int ticks) noexcept {
  const auto ladder = ff6DocumentedConvertNoteLengths();
  int best = 0;
  int bestDiff = 0x7FFFFFFF;
  for (std::size_t i = 0; i < ladder.size(); ++i) {
    const int diff = std::abs(static_cast<int>(ladder[i]) - ticks);
    if (diff < bestDiff) {
      bestDiff = diff;
      best = static_cast<int>(i);
    }
  }
  return best;
}

// IS THIS TICKS COUNT ONE OF FF7'S ELEVEN LENGTHS? The importer can emit a single event only for those;
// an FF6 length FF7 lacks (64, 72, 36) is always split in two, and that is what makes the split exactly
// invertible below.
bool isFf7Length(int ticks) noexcept {
  const auto table = codec::akao::deltaTimeTable();
  for (const std::uint16_t value : table) {
    if (static_cast<int>(value) == ticks) return true;
  }
  return false;
}

// An FF6 ladder value FF7's table cannot hold: the only lengths `ff6SplitNoteLength` splits into two
// events, and therefore the only totals the encoder may merge two model events back into.
bool isFf6SplitLength(int ticks) noexcept {
  int index = 0;
  return ladderIndexForTicks(ticks, &index) && !isFf7Length(ticks);
}

// THE IMPORTER'S PER-SLOT ENVELOPE BLOCK, RECOGNISED SO IT CAN BE LEFT OUT. For every `$DC` the FF6
// converter also emits the cartridge's per-program envelope from its generated slot table as the exact
// eight-event run 0xAD,0xAE,0xAF,0xB1,0xB2,0xB7,0xBB,0xBF at the same tick. Three of those opcodes
// (0xB2 release rate, 0xB7/0xBB/0xBF modes) are NOTHING the V4 driver's own commands ever produce, so
// an eight-event run in that exact order immediately after a ProgramChange cannot be a source sequence;
// it is the importer's oracle data. The snapshot ALREADY carries that envelope source -- ARAM `$1A80`,
// which the driver loads at key-on (docs/49 section 14.5af) -- and the base IS the same song's capture,
// so re-emitting the block would overwrite the song's own envelopes with an oracle copy and cost eight
// bytes per program change (measured: it was what made 64 of 71 FF6 songs overflow their own snapshot).
bool isSlotEnvelopeBlock(const std::vector<Event>& events, std::size_t at) noexcept {
  static constexpr std::array<std::uint8_t, 8> kBlock{0xAD, 0xAE, 0xAF, 0xB1,
                                                      0xB2, 0xB7, 0xBB, 0xBF};
  if (at == 0 || at + kBlock.size() > events.size()) return false;
  if (events[at - 1].opcode != 0xA1 || events[at - 1].tick != events[at].tick) return false;
  for (std::size_t k = 0; k < kBlock.size(); ++k) {
    if (events[at + k].opcode != kBlock[k] || events[at + k].tick != events[at].tick) return false;
  }
  return true;
}

// --- the counted-loop recompression -----------------------------------------------------------
//
// THE IMPORTER UNROLLS FF6'S `$E2`/`$E3` COUNTED LOOPS: its walk replays the body `count + 1` times, so
// the FF7-shaped model holds that many copies of every note and command, and the loop's existence
// survives only as track metadata. A writer that emits the unrolled copies literally produces a stream
// many times the source's size -- MEASURED over the 71 corpus songs whose snapshot exists: 51 of the 59
// region refusals had a counted loop, and e.g. `201 Terra` needed 3,584 bytes against its own 1,552.
//
// SO THE REPEATS ARE FOUND AND WRITTEN BACK AS `$E2` COUNT / `$E3`, which is the exact inverse: the
// re-import unrolls the body the same number of times and returns the same events. A run of k identical
// consecutive copies of a block becomes `$E2 (k - 1)` + the block once + `$E3`.
//
// WHAT "IDENTICAL" MEANS, and why it is safe: every event's opcode, operands, category and written
// duration must match, and every event after the block's first must sit at the same tick offset from its
// predecessor. The block's first event is compared WITHOUT its gap from the previous event, because the
// gap before a loop body is not part of the body. A false positive -- two genuinely different passes of
// an ostinato that happen to be byte-identical -- is harmless: the music and the re-imported model are
// the same either way.
//
// The search is a rolling-hash O(n x period) scan (period is bounded by `kMaxRepeatPeriod`), not a
// substring search over bytes: the events are already the model and a match is on whole events.
constexpr std::size_t kMaxRepeatPeriod = 1024;
// Below this many events saved the `$E2`/`$E3` pair (2 bytes) is not worth the reinterpretation.
constexpr long long kMinRepeatSaving = 3;

struct RepeatGroup {
  std::size_t length = 0;   // events in the body
  std::size_t repeats = 0;  // copies the model holds
};

std::uint64_t mixHash(std::uint64_t hash, std::uint64_t value) noexcept {
  return hash * 1099511628211ull + value + 0x9E3779B97F4A7C15ull;
}

std::uint64_t eventFeature(const Event& event) noexcept {
  std::uint64_t hash = 1469598103934665603ull;
  hash = mixHash(hash, event.opcode);
  hash = mixHash(hash, event.operandBytes);
  for (std::size_t k = 0; k < event.operandBytes && k < event.raw.size(); ++k) {
    hash = mixHash(hash, event.raw[k]);
  }
  hash = mixHash(hash, static_cast<std::uint64_t>(event.category));
  hash = mixHash(hash, static_cast<std::uint64_t>(event.deltaTime + 1000));
  // THE ABSOLUTE KEY IS PART OF THE IDENTITY, and leaving it out was a real defect caught by the round
  // trip: two passes whose note BYTES are identical but whose OCTAVE register differs (the same opcodes
  // sounding an octave apart) hashed equal, so the passes were "recompressed" into one counted loop and
  // the octave difference was lost -- measured as notes 24 keys flat on every replay. The opcode carries
  // the pitch CLASS; only `key` carries the octave, so it has to be in the hash.
  hash = mixHash(hash, static_cast<std::uint64_t>(event.key + 1000));
  return hash;
}

class RollHash {
 public:
  explicit RollHash(const std::vector<std::uint64_t>& values) : prefix_(values.size() + 1, 0) {
    powers_.resize(values.size() + 1, 1);
    for (std::size_t i = 0; i < values.size(); ++i) {
      prefix_[i + 1] = prefix_[i] * 1099511628211ull + values[i];
      powers_[i + 1] = powers_[i] * 1099511628211ull;
    }
  }
  // Hash of values[from, to).
  [[nodiscard]] std::uint64_t range(std::size_t from, std::size_t to) const noexcept {
    return prefix_[to] - prefix_[from] * powers_[to - from];
  }

 private:
  std::vector<std::uint64_t> prefix_;
  std::vector<std::uint64_t> powers_;
};

std::vector<RepeatGroup> findRepeatGroups(const std::vector<Event>& events,
                                          const std::set<std::uint32_t>& branchTargets) {
  const std::size_t count = events.size();
  std::vector<RepeatGroup> groups(count);
  if (count < kMinRepeatSaving) return groups;
  // THE FIRST INDEX OF EVERY MODEL OFFSET, in walk order: that is exactly which occurrence a label
  // would record (`labels.emplace` keeps the first), so it is also what decides whether a compressed
  // pass would HIDE a branch destination. A group may not swallow the first occurrence of any target.
  std::unordered_map<std::uint32_t, std::size_t> firstIndex;
  firstIndex.reserve(count * 2);
  std::vector<std::uint64_t> features(count);
  std::vector<std::uint64_t> gaps(count);
  for (std::size_t i = 0; i < count; ++i) {
    firstIndex.emplace(events[i].offset, i);
    features[i] = eventFeature(events[i]);
    gaps[i] = i == 0 ? 0
                     : static_cast<std::uint64_t>(static_cast<std::int64_t>(events[i].tick) -
                                                  static_cast<std::int64_t>(events[i - 1].tick));
  }
  const RollHash featureHash(features);
  const RollHash gapHash(gaps);

  const auto blocksEqual = [&](std::size_t a, std::size_t b, std::size_t length) {
    if (length == 0 || a + length > count || b + length > count) return false;
    if (features[a] != features[b]) return false;  // the block's first event has no gap
    if (length == 1) return true;
    return featureHash.range(a + 1, a + length) == featureHash.range(b + 1, b + length) &&
           gapHash.range(a + 1, a + length) == gapHash.range(b + 1, b + length);
  };
  // A body must not contain control flow or song structure: replaying those inside a counted loop is
  // not what the unrolled model said (and `$E2`/`$E3`/`$F6`/end markers are never part of a pass).
  // SLUR/LEGATO STATE IS EXCLUDED TOO, for a driver reason rather than a bookkeeping one: `$E5`/`$E7`
  // are no-ops on the cartridge (docs/49 section 8.2), only a REST clears those flags, so a body that
  // changes them cannot start every pass from the same state. A body with no slur/legato events leaves
  // the flags exactly where the first pass found them.
  const auto bodyIsSafe = [&](std::size_t start, std::size_t length) {
    for (std::size_t j = start; j < start + length; ++j) {
      const std::uint8_t opcode = events[j].opcode;
      const auto category = events[j].category;
      if (opcode == 0xA0 || opcode == 0xC8 || opcode == 0xC9 || opcode == 0xCA ||
          opcode == 0xEE || opcode == 0xEF || opcode == 0xF0 || opcode == 0xF1 ||
          opcode == 0xCC || opcode == 0xCD || opcode == 0xD0 || opcode == 0xD1) {
        return false;
      }
      if (category == codec::akao::Category::Meter || category == codec::akao::Category::End ||
          category == codec::akao::Category::Loop || category == codec::akao::Category::Jump) {
        return false;
      }
    }
    return true;
  };

  // A GROUP MAY NOT SWALLOW A BRANCH DESTINATION. The FF7-shaped model's own loop is an unconditional
  // `0xEE Jump` whose `target` is a byte offset into the sequence; when the encoder re-compresses a run
  // of identical events into `$E2`/`$E3` it writes the run ONCE and skips the other copies, so an event
  // targeted inside a skipped copy would have no emitted byte to point at. MEASURED on every looped FF7
  // song exported to FF6: "101 The Prelude" track 2 jumps back to the 17th of eighteen identical lead-in
  // rests, the rest run was "repeat-compressed", and the export refused the whole song with
  // "a branch destination (model event offset 396) does not correspond to an encoded event". The fix is
  // not to resolve the destination somewhere approximate -- that would land the loop on the wrong tick --
  // but to leave that run uncompressed, which costs the few bytes the run repeats and keeps the
  // destination exact.
  const auto groupHidesTarget = [&](std::size_t start, std::size_t end) {
    if (branchTargets.empty()) return false;
    for (const std::uint32_t target : branchTargets) {
      const auto found = firstIndex.find(target);
      if (found == firstIndex.end()) continue;
      if (found->second >= start + 1 && found->second < end) return true;
    }
    return false;
  };

  std::size_t i = 0;
  while (i + 1 < count) {
    const std::size_t maxLength = std::min<std::size_t>(kMaxRepeatPeriod, (count - i) / 2);
    std::size_t bestLength = 0;
    std::size_t bestRepeats = 0;
    long long bestSaving = 0;
    for (std::size_t length = 1; length <= maxLength; ++length) {
      if (!blocksEqual(i, i + length, length)) continue;
      std::size_t repeats = 2;
      while (i + (repeats + 1) * length <= count && blocksEqual(i, i + repeats * length, length)) {
        ++repeats;
      }
      const long long saving =
          static_cast<long long>(repeats - 1) * static_cast<long long>(length);
      if (saving > bestSaving && !groupHidesTarget(i, i + length * repeats) &&
          bodyIsSafe(i, length)) {
        bestSaving = saving;
        bestLength = length;
        bestRepeats = repeats;
      }
    }
    if (bestRepeats >= 2 && bestSaving >= kMinRepeatSaving) {
      groups[i] = RepeatGroup{bestLength, bestRepeats};
      i += bestLength * bestRepeats;
    } else {
      ++i;
    }
  }
  return groups;
}

template <typename Table>
int nearestTableIndex(const Table& table, int value) noexcept {
  int best = 0;
  int bestDiff = 0x7FFFFFFF;
  for (std::size_t i = 0; i < table.size(); ++i) {
    const int diff = std::abs(static_cast<int>(table[i]) - value);
    if (diff < bestDiff) {
      bestDiff = diff;
      best = static_cast<int>(i);
    }
  }
  return best;
}

// THE INVERSE OF `ff6PeriodForTempoOperand`, searched rather than algebraically inverted: the shipped
// forward function rounds, so the exact inverse of the FUNCTION is the operand whose period is
// nearest the model's. 255 candidates, evaluated once per tempo site.
//
// THE VARIANT IS PART OF THE LAW. Chrono Trigger's driver applies its own `+20/256` operand scale and its
// timer target is `$2A` (FF6's `$27`), so a CT song's period means a different operand than an FF6 song's.
// Searching with FF6's forward function wrote a CT song 200 ticks of period flat on the first round trip
// (measured on `104 Peaceful Days`: 18796 -> 18596), which is the exact defect this parameter fixes.
int tempoOperandForPeriod(std::uint16_t period, Ff6Variant variant) noexcept {
  int best = 1;
  int bestDiff = 0x7FFFFFFF;
  for (int operand = 1; operand <= 255; ++operand) {
    const int candidate = static_cast<int>(ff6PeriodForTempoOperand(operand, variant));
    const int diff = std::abs(candidate - static_cast<int>(period));
    if (diff < bestDiff) {
      bestDiff = diff;
      best = operand;
    }
  }
  return best;
}

std::uint8_t encodeAdsrAttack(int model) noexcept {
  return static_cast<std::uint8_t>(nearestTableIndex(kFf5AttackRateToFf7, model));
}
std::uint8_t encodeAdsrDecay(int model) noexcept {
  return static_cast<std::uint8_t>(nearestTableIndex(kFf5DecayRateToFf7, model));
}
std::uint8_t encodeAdsrSustainRate(int model) noexcept {
  return static_cast<std::uint8_t>(nearestTableIndex(kFf5SustainRateToFf7, model));
}
// The importer's law is `PS1_SL = SNES_SL * 2 + 1` (docs/46 section 5.2), so this inverts it and
// CLAMPS: a model value outside the odd 1..15 grid is a quantisation, and every caller counts it in
// the result's diagnostics through the class name.
std::uint8_t encodeAdsrSustainLevel(int model) noexcept {
  const int level = static_cast<int>(std::lround((static_cast<double>(model) - 1.0) / 2.0));
  return static_cast<std::uint8_t>(std::clamp(level, 0, 7));
}

// THE TUNING OPERAND, inverted from `ff6TuningCentsAtUnity`: FF6 adds `n/65536` of the pitch register,
// so the model's 1/16-semitone units become `65536 * (2^(cents/1200) - 1)`. FF6's operand is written
// as the LOW byte of a zero-extended 16-bit cell, so a NEGATIVE model value cannot be expressed and is
// clamped to 0 (counted by the caller).
std::uint8_t encodeTuning(int modelUnits) noexcept {
  const double cents = static_cast<double>(modelUnits) * kFf7TuningCentsPerUnit;
  const double ratio = std::pow(2.0, cents / 1200.0) - 1.0;
  long operand = std::lround(65536.0 * ratio);
  if (operand < 0) operand = 0;
  if (operand > 255) operand = 255;
  return static_cast<std::uint8_t>(operand);
}

// --- THE LFO INVERSE: the MEASURED FF6 law, not the model that preceded it ----------------------
//
// The direct cartridge measurement (docs/82 section 3, 2026-10-19) recast FF6's `$C9`/`$CB` operands:
//
//   raw[1]            = the FREQUENCY knob:  f = kFf6LfoHalfClockHz / raw[1]  (tempo-independent);
//   raw[2] & $3F      = the AMPLITUDE knob:  p-p = ff6LfoAmplitudeCentsPp(raw2) cents (pitch-relative);
//   raw[0]            = the delay, in music ticks.
//
// A model event is (delay, rate code, shape) plus a paired depth. FF7's rate law is loop-aware -
// f = kFf7LfoHzAtRate1 * 39 / (rateCode * loopEntriesOfTheShape) - so the shape's OWN loop is read from
// the player's table here. THE PREVIOUS INVERSE inverted a different law (an increment-based one that
// measurement refuted) and a different depth anchor; with the corrected importer it would have emitted
// the wrong frequency by a large factor, which is why the import and export halves landed together.
struct V4LfoOperands {
  std::uint8_t delay = 0;
  std::uint8_t frequency = 1;  // raw[1]: f = kFf6LfoHalfClockHz / this
  std::uint8_t amplitude = 0;  // raw[2] & $3F: p-p from ff6LfoAmplitudeCentsPp
};

// Sentinel for "the model carried no paired depth event" (0xB5/0xB9). Valid model depths are 0..127.
constexpr int kNoModelDepth = 255;

// `on` is the model's Vibrato/Tremolo event (0xB4/0xB8): {delay, rate code, form}. `modelDepth` comes
// from the paired 0xB5/0xB9 event, or kNoModelDepth when absent - which FF7's player renders as no
// modulation, so the exported amplitude operand is the driver's own zero.
V4LfoOperands lfoOperandsFor(const Event& on, int modelDepth) noexcept {
  V4LfoOperands out;
  // The importer's delay conversion is `lround(delay / 36.8664 * 36.8664)` -- the identity in the
  // shared tick domain (measured: 24/48/96 delay -> 26/51/103 frames at 56.1 ticks/s), so the operand
  // travels back unchanged (Rule V-3 in reverse).
  out.delay = on.raw[0];
  int rateCode = on.raw[1] == 0 ? 1 : static_cast<int>(on.raw[1]);
  if (rateCode > 255) rateCode = 255;
  // The model shape's own loop length, from the player's table. Aliases (0x0D/0x0F -> 9, 0x0E -> 8)
  // resolve through lfoForm; an index this build does not carry falls back to shape 6's 39 entries.
  const unsigned shapeIndex = on.raw[2] & 0x0Fu;
  const akseq::play::LfoForm* shape = akseq::play::lfoForm(shapeIndex);
  const int loopEntries = (shape != nullptr && shape->count > 3)
                              ? static_cast<int>(shape->count - 3 - shape->loopStart)
                              : 39;
  const double loop = loopEntries > 0 ? static_cast<double>(loopEntries) : 39.0;
  const double targetHz = kFf7LfoHzAtRate1 * 39.0 / (static_cast<double>(rateCode) * loop);
  // THE MEASURED FREQUENCY LAW, INVERTED. The operand is a byte and the driver's own sweep lives in
  // 1..64, so the clamp is the operand's width, not a musical choice.
  long frequency = std::lround(kFf6LfoHalfClockHz / targetHz);
  frequency = std::clamp(frequency, 1L, 255L);
  out.frequency = static_cast<std::uint8_t>(frequency);
  // THE MEASURED AMPLITUDE LAW, INVERTED through the player's own depth law.
  if (modelDepth != kNoModelDepth) {
    out.amplitude = static_cast<std::uint8_t>(ff6LfoAmplitudeForDepth(modelDepth) & 0x3F);
  }
  return out;
}

// --- the translated stream ---------------------------------------------------------------------

// One emitted V4 item: a byte plus its operands, and (for the few commands that carry one) the model
// event whose stream position becomes that command's destination.
struct EmitItem {
  std::array<std::uint8_t, 4> bytes{};
  std::uint8_t length = 0;
  bool hasDestination = false;
  std::uint32_t destinationModelOffset = 0;
  std::uint8_t destinationAt = 0;
};

struct TrackEncoding {
  std::vector<EmitItem> items;
  // model event byte offset -> local byte offset. EVERY model event gets a label, including the ones
  // that emit no bytes (a LoopStart's marker, a dropped command), so a branch that targets one still
  // resolves to the place the replaced stream reaches.
  std::map<std::uint32_t, std::uint32_t> labels;
  int notes = 0;
  int dropped = 0;
  int derivedOctaveEvents = 0;
  // WHAT LOOP/JUMP MACHINERY WAS WRITTEN, so the export report can say how an FF7-shaped source's loops
  // were carried into V4 (the user's FF7->FF6 conversion request needs that named, not silent).
  int countedLoopsWritten = 0;   // `$E2` count + `$E3`
  int backEdgesWritten = 0;      // `$F6` from a `0xC8..0xCA` pair (FF6's own loop)
  // PAN-SLIDE STEPS BAKED FROM A MODEL PAN LFO. FF6 has no pan-LFO command, so the gesture is expanded
  // into the target driver's own `$C7 PanFade` at the model's event ticks (the user's 2026-10-20 ruling:
  // "Panbrello must be baked with pan slides that FF4/5/6snes use if those are the output drivers"). Each
  // step is 3 bytes; the count is reported so the memory cost is explicit.
  int panSlideSteps = 0;
  int jumpsWritten = 0;          // `$F6` from a model `0xEE Jump` (FF7's loop)
  int loopBreaksWritten = 0;     // `$F5` from `0xF0`/`0xF1`
  // CHRONO TRIGGER'S PERCUSSION: `$FB` sections written and drum notes inside them. The kit itself is the
  // base snapshot's `$F120` table (same-game export copies it byte for byte); these counts are what the
  // report names so a silent kit cannot hide.
  int percussionSections = 0;
  int drumNotes = 0;
};

// Every counted loss is a class name and a count, so the report can name what was given up rather than
// only how much (docs/84 section 3).
using DropTally = std::map<std::string, int>;

// The one degradation path: a branch destination the emitted stream has no byte for. It is named once
// so every caller reports the same class, and it is a LAST RESORT -- the layout resolves destinations
// through the model first (see `layoutSong`), and this only covers a target that names no walked event
// at all (e.g. an offset inside an instruction, or one only present in a skipped copy).
constexpr const char* kDegradedBranchText =
    "an unrepresentable branch destination (the model target names no emitted event): the branch was "
    "dropped and the track falls through, so the loop it carried is not written";

TrackEncoding encodeTrack(const Track& track, int trackIndex, const SpcExportOptions& options,
                          Ff6Variant variant, double ctTickHz, std::uint8_t baseRoutingMask,
                          bool dropHeadReverbDepth,
                          const std::set<std::uint32_t>* degradedBranchTargets, DropTally& drops) {
  TrackEncoding out;
  const std::vector<Event>& events = track.events;
  std::vector<char> consumed(events.size(), 0);
  const bool ctVariant = variant == Ff6Variant::ChronoTrigger;
  // BSGAME HAS THE SAME PERCUSSION PAIR AS CT (`$FB` PercussionOn / `$FC` PercussionOff, VGMTrans' BSGAME
  // minor-version map), so the measured CT re-keying path below is REUSED rather than a second one written:
  // a drum-program change opens the driver's percussion mode, the note byte's pitch index names the kit
  // entry, and `$FC` restores the melodic program. What differs is only the END byte (`$EC` for BSGAME).
  const bool bsgVariant = variant == Ff6Variant::BsGame;
  const bool percussionVariant = ctVariant || bsgVariant;
  // THE CT PAN LFO's PENDING HALF-DEPTH. The model expresses the effect as `0xBD depth` then `0xBC
  // rate/shape`; the driver's command carries BOTH operands at once (`$CD speed target`), so the depth is
  // held from the `0xBD` and written with the `0xBC`. `ctTickHz` is the model's tick rate at the head
  // tempo (one driver pan tick IS one sequencer tick, docs/94 section 6H), needed to invert the rate.
  int ctPanDepth = 0;
  // CHRONO TRIGGER'S PERCUSSION MODE. The model does not carry `$FB`/`$FC` opcodes: the CT converter
  // re-keys a drum hit as ProgramChange `64 + drumIndex` / note key `60 + drumIndex` (docs/94 §6B), which is
  // a BANK row number, not an S-DSP SRCN slot. Writing that operand as `$DC` would make the driver select
  // the resident slot `index` at a melodic key -- the "blipping" the user reported. The inverse is the
  // driver's own `$FB`/`$FC` pair: a drum-program change OPENS percussion mode, the following note's pitch
  // index is the kit index, and the driver applies the `$F120` entry's sample, key and pan itself.
  bool percussionActive = false;

  auto drop = [&](std::string what) {
    ++drops[std::move(what)];
    ++out.dropped;
  };
  const auto branchIsDegraded = [&](std::uint32_t target) {
    return degradedBranchTargets != nullptr && degradedBranchTargets->count(target) != 0;
  };

  // PAIR THE LOOPS FIRST: an FF6-style infinite loop (`0xC8` .. `0xCA`) emits NO opener byte -- the
  // `$F6` back-edge at the closer is the loop -- while a counted one (`0xC8` .. `0xC9`) emits `$E2` /
  // `$E3`. Which shape a pair is decides what the opener emits, so the pairing is done before the
  // translation walk.
  std::vector<int> closer(events.size(), -1);
  std::vector<int> opener(events.size(), -1);
  std::vector<int> loopDepthAt(events.size(), 0);
  {
    std::vector<std::size_t> stack;
    for (std::size_t i = 0; i < events.size(); ++i) {
      if (events[i].opcode == 0xC8) {
        stack.push_back(i);
        loopDepthAt[i] = static_cast<int>(stack.size());
      } else if (events[i].opcode == 0xC9 || events[i].opcode == 0xCA) {
        if (stack.empty()) continue;
        const std::size_t opened = stack.back();
        stack.pop_back();
        closer[opened] = static_cast<int>(i);
        opener[i] = static_cast<int>(opened);
      }
    }
  }
  std::vector<char> loopDropped(events.size(), 0);

  // THE BRANCH TARGETS THIS TRACK NAMES, collected before the repeat groups are found: a group must not
  // skip past an event one of them points at (see findRepeatGroups).
  std::set<std::uint32_t> branchTargets;
  for (const Event& event : events) {
    if (event.opcode == 0xEE || event.opcode == 0xEF || event.opcode == 0xF0 ||
        event.opcode == 0xF1) {
      branchTargets.insert(event.target);
    }
  }

  // THE IMPORTER'S UNROLLED COUNTED LOOPS, re-compressed to `$E2`/`$E3` below (see findRepeatGroups).
  const std::vector<RepeatGroup> repeatGroups = findRepeatGroups(events, branchTargets);
  std::size_t loopBodyEnd = 0;   // one past the first copy of the body
  std::size_t loopGroupEnd = 0;  // one past the last copy
  bool loopOpen = false;

  std::uint32_t localBytes = 0;
  bool ended = false;
  int octave = -1;  // invalid: the first note of a track always writes $D6
  int transpose = 0;
  // The base snapshot's EON is the routing in force when the driver starts this track; a `$D4`/`$D5`
  // that asks for the state it is already in is a no-op and is not written (a few bytes per song, which
  // matters because most snapshots' free space is only the two-byte inter-song gap). Track `t` owns
  // voice bit `t` in the export's EON composition, which is the same mapping the echo report uses.
  bool echoOn = ((baseRoutingMask >> trackIndex) & 1u) != 0;
  // The expression level last WRITTEN in this track. The importer emits a `0xA8` anchor before a volume
  // fade to say where the fade starts; when that value is the level already in force, writing it again
  // is a driver no-op, so it is skipped (the fade starts from the same place either way).
  int lastExpression = -1;
  // ---- THE PAN-LFO BAKE'S STATE (FF6 target only, see the 0xBC case) --------------------------------
  bool panLfoActive = false;
  int panLfoDepth = 0;
  double panLfoRateHz = 0.0;
  int panLfoBase = 64;            // the track's pan when the LFO armed: the oscillation's centre
  int lastPanBaked = 64;          // the pan the stream has last reached (0xAA/0xAB state)
  std::int32_t panLfoStartTick = 0;
  std::int32_t panLfoLastStepTick = 0;
  // Track 0's head carries the importer's PSX reverb-depth prologue; see the 0xEA case. `dropHeadReverbDepth`
  // is false for a PS1-SOURCE model (no S-DSP state of its own), where a tick-0 0xEA is the song's own
  // reverb depth and MUST be written as FF6's `$F2 EchoVolume` rather than dropped as the importer's
  // artifact (the user's 2026-10-18 reverb-to-echo request; docs/87 section 4).
  bool reverbDepthAtHead = dropHeadReverbDepth && trackIndex == 0;

  auto emit = [&](std::initializer_list<std::uint8_t> data) {
    EmitItem item;
    item.length = static_cast<std::uint8_t>(data.size());
    std::size_t at = 0;
    for (std::uint8_t value : data) {
      if (at < item.bytes.size()) item.bytes[at] = value;
      ++at;
    }
    localBytes += item.length;
    out.items.push_back(item);
  };
  auto emitDestination = [&](std::initializer_list<std::uint8_t> data, std::uint32_t target) {
    emit(data);
    EmitItem& item = out.items.back();
    item.hasDestination = true;
    item.destinationModelOffset = target;
    item.destinationAt = static_cast<std::uint8_t>(item.length - 2);  // the u16 before the last byte
  };

  // ---- BAKE THE MODEL'S PAN LFO INTO `$C7 PanFade` STEPS (FF6 target; the user's 2026-10-20 ruling) ---
  //
  // FF6's sequence language has no pan-LFO command, and a sequence cannot write a pan register between
  // notes -- a command only takes effect when the previous note's length expires. So the only faithful
  // expansion for an unmodified FF6 driver is a CHAIN of its own pan-slide command at the model's own
  // event ticks: `$C7 length pan`, with the pan sampled from the LFO's triangle at each tick and the
  // length spanning the gap since the previous step. That is a few bytes per step (3), never one event
  // per emulated frame, and the model's LFO shape (rate + half-depth around the track's pan) is preserved
  // as the sequence language allows. CT and FF7 have a real pan LFO, so nothing is baked for them.
  std::int32_t trackEndTick = 0;
  for (const Event& event : events) trackEndTick = std::max(trackEndTick, event.tick);
  const auto bakePanUpTo = [&](std::int32_t tick, bool forceFinal = false) {
    if (!panLfoActive || tick <= panLfoLastStepTick || panLfoDepth <= 0) return;
    const double tickHz = ctTickHz > 0.0 ? ctTickHz : 96.0;
    if (panLfoRateHz <= 0.0) return;
    const double periodTicks = tickHz / panLfoRateHz;
    if (periodTicks <= 0.0) return;
    // THE STRIDE: EIGHT STEPS PER LFO CYCLE is the shape's own coarseness limit here (an FF6 pan slide is
    // a straight line to a target, so eight segments trace a triangle with the corners rounded), never
    // shorter than 6 ticks, and then WIDENED if needed so one LFO cannot cost more than kMaxPanSlideSteps
    // steps -- 360 bytes -- in a song region that may only have a few hundred free bytes. The user's
    // ruling asks for "a few bytes per step, not one event per emulated frame", and for the byte cost to be
    // counted and reported: both numbers come from this rule and the report line prints the total.
    constexpr int kMaxPanSlideSteps = 120;
    int stride = std::clamp(static_cast<int>(std::lround(periodTicks / 8.0)), 6, 128);
    const std::int32_t spanToEnd = trackEndTick - panLfoStartTick;
    if (spanToEnd > 0) {
      const int minStride = (spanToEnd + kMaxPanSlideSteps - 1) / kMaxPanSlideSteps;
      if (minStride > stride) stride = minStride;
    }
    if (!forceFinal && tick - panLfoLastStepTick < stride) return;
    const double elapsed = static_cast<double>(tick - panLfoStartTick);
    double phase = std::fmod(elapsed / periodTicks, 1.0);
    if (phase < 0.0) phase += 1.0;
    const double tri = phase < 0.25 ? phase * 4.0
                       : phase < 0.75 ? 2.0 - phase * 4.0
                                      : phase * 4.0 - 4.0;
    const int target = std::clamp(
        static_cast<int>(std::lround(static_cast<double>(panLfoBase) +
                                     static_cast<double>(panLfoDepth) * tri)),
        0, 127);
    int span = tick - panLfoLastStepTick;
    while (span > 0) {
      const int step = std::min(span, 255);
      emit({0xC7, static_cast<std::uint8_t>(step), static_cast<std::uint8_t>(target)});
      ++out.panSlideSteps;
      span -= step;
    }
    panLfoLastStepTick = tick;
    lastPanBaked = target;
  };

  // A TICK-0 TEMPO GOES FIRST. The importer decides whether to add a synthetic head tempo by testing
  // whether track 0's FIRST V4 event is a `$F0` at tick 0; a writer that puts another tick-0 command in
  // front of it makes the re-import add a second tempo event the model never had. Moving the tick-0
  // `$F0` to the front changes no execution semantics -- every tick-0 command runs before the first
  // tick -- and it keeps the round trip an equality.
  if (trackIndex == 0) {
    for (std::size_t j = 0; j < events.size(); ++j) {
      if (events[j].opcode == 0xE8 && events[j].tick == 0) {
        const std::uint16_t period =
            static_cast<std::uint16_t>(events[j].raw[0] | (events[j].raw[1] << 8));
        emit({0xF0, static_cast<std::uint8_t>(tempoOperandForPeriod(period, variant))});
        // The label is recorded at the hoisted position because that is where the event now lives;
        // `emplace` in the walk below cannot overwrite it.
        out.labels.emplace(events[j].offset, 0);
        consumed[j] = 1;
        break;
      }
    }
  }

  for (std::size_t i = 0; i < events.size() && !ended; ++i) {
    // THE COUNTED-LOOP BRACKET AROUND THE FIRST COPY. The body's first copy is translated normally;
    // every later copy is skipped, because the re-import replays the body from the `$E2` count.
    if (loopOpen) {
      if (i == loopGroupEnd) {
        emit({0xE3});
        loopOpen = false;
      } else if (i >= loopBodyEnd) {
        continue;  // a duplicated pass
      }
    }
    const Event& e = events[i];
    out.labels.emplace(e.offset, localBytes);
    // THE BAKED PAN CHAIN ADVANCES TO THIS EVENT'S TICK before the event's own command is written, so the
    // pan slide that has been running closes exactly where the next command takes over (the FF6 target
    // only; the CT/FF7 paths have a real pan LFO and never arm this state).
    bakePanUpTo(e.tick);
    if (consumed[i]) continue;

    if (repeatGroups[i].repeats >= 2) {
      const std::size_t modelRepeats = repeatGroups[i].repeats;
      if (modelRepeats - 1 > 255) {
        drop("a counted loop with more than 256 passes was clamped to the V4 operand's range");
      }
      const std::uint8_t count = static_cast<std::uint8_t>(std::min<std::size_t>(modelRepeats - 1, 255));
      emit({0xE2, count});
      // NORMALISE THE STICKY NOTE STATE AT THE BODY'S HEAD, so every replay starts where the first pass
      // did. The encoder derives `$D6`/`$D7`/`$D8` from the ABSOLUTE note keys, and a relative octave
      // step replayed from a different starting octave would put the whole second pass an octave or two
      // out -- which the round trip caught (216 notes 24 keys flat). An absolute `$D6` at the head makes
      // the body's relative steps deterministic; an absolute `$D9` does the same for a body that
      // carries transpose commands. Bodies without those events need neither byte.
      bool bodyHasNotes = false;
      bool bodyHasTranspose = false;
      for (std::size_t j = i; j < i + repeatGroups[i].length; ++j) {
        if (events[j].category == codec::akao::Category::Note) bodyHasNotes = true;
        if (events[j].opcode == 0xC0 || events[j].opcode == 0xC1) bodyHasTranspose = true;
      }
      if (bodyHasNotes && octave >= 0) {
        emit({0xD6, static_cast<std::uint8_t>(octave)});
      }
      if (bodyHasTranspose) {
        emit({0xD9, static_cast<std::uint8_t>(transpose & 0xFF)});
      }
      loopOpen = true;
      loopBodyEnd = i + repeatGroups[i].length;
      loopGroupEnd = i + repeatGroups[i].length * modelRepeats;
    }

    // ---- a note, a tie or a rest -------------------------------------------------------------
    if (e.category == codec::akao::Category::Note ||
        e.category == codec::akao::Category::Tie ||
        e.category == codec::akao::Category::Rest) {
      // ONE V4 BYTE PER SOURCE NOTE, EVEN WHEN THE IMPORTER SPLIT IT IN TWO.
      //
      // `ff6SplitNoteLength` turns one FF6 note byte into one or two model events, because FF7's length
      // table lacks FF6's 64, 72 and 36 ticks: 64 becomes 48+16, 72 becomes 48+24, 36 becomes 32+4. An
      // encoder that wrote each model event as its own V4 byte would turn ONE source byte into TWO and
      // was measured to overflow the snapshot of 64 of the 71 corpus songs whose snapshot exists (the
      // export region is only the old span plus a two-byte gap). So the pair is merged back, but ONLY
      // when the pair is exactly `ff6SplitNoteLength`'s decomposition of an FF6-only length -- which is
      // what makes the merge the exact inverse: the re-import splits the recovered byte the same way and
      // returns the same two model events. A note + tie that are two SOURCE bytes (e.g. 96 + 96) sums to
      // an FF7 length and is left as two bytes, because merging it would change the model the gate reads
      // back.
      int ticks = e.deltaTime > 0 ? e.deltaTime : 1;
      int lengthIndex = 0;
      bool merged = false;
      if (i + 1 < events.size() && consumed[i + 1] == 0 && e.deltaTime > 0) {
        const Event& next = events[i + 1];
        const bool compatible = e.category == codec::akao::Category::Note
                                    ? next.category == codec::akao::Category::Tie
                                    : next.category == e.category;
        const int candidate = ticks + next.deltaTime;
        if (compatible && next.tick == e.tick + ticks && next.deltaTime > 0 &&
            candidate <= kFf6MaxLadderTicks && isFf6SplitLength(candidate)) {
          const Ff6LengthSplit split = ff6SplitNoteLength(candidate);
          if (split.parts == 2 && split.ticks[0] == ticks && split.ticks[1] == next.deltaTime) {
            ladderIndexForTicks(candidate, &lengthIndex);
            consumed[i + 1] = 1;
            ticks = candidate;
            merged = true;
          }
        }
      }
      if (!merged && !ladderIndexForTicks(ticks, &lengthIndex)) {
        // BSGAME'S `$E8` IS THE EXACT INVERSE OF THE DECODER'S ONE-SHOT DURATION. The RD corpus's
        // `$E8 OnetimeDuration` notes carry lengths that are NOT on the 14-value ladder (measured: `$E8`
        // appears at 363 sites, and e.g. song 01 track 1 has notes of 5 and 7 ticks). The decoder applies
        // such a length to the next note byte; if the writer quantised it to the nearest ladder entry the
        // re-decode would return 6/8, and EVERY later note on that track would drift by the difference
        // (measured: +2 ticks at the end of song 01). So on BsGame a non-ladder length is written as
        // `$E8 <ticks>` followed by any note byte (nearest ladder index), which re-decodes to exactly the
        // source duration. FF6/CT keep the historical quantise-and-count path, byte-identical.
        if (bsgVariant && ticks >= 1 && ticks <= 255) {
          emit({0xE8, static_cast<std::uint8_t>(ticks)});
          lengthIndex = nearestLadderIndex(ticks);
        } else {
          lengthIndex = nearestLadderIndex(ticks);
          drop("a note/rest/tie duration the FF6 ladder cannot express was quantised to the nearest "
               "ladder value");
        }
      }

      if (e.category == codec::akao::Category::Rest) {
        emit({static_cast<std::uint8_t>(0xB6 + lengthIndex)});
      } else if (e.category == codec::akao::Category::Tie) {
        emit({static_cast<std::uint8_t>(0xA8 + lengthIndex)});
      } else {
        // THE PITCH INDEX IS RELATIVE TO THE ACTIVE TRANSPOSE, because the model's key ALREADY has it
        // applied (the importer emitted the note opcode from the transposed key AND the 0xC0 command).
        // Encoding the key absolute while also re-emitting the transpose would apply it twice.
        // A DRUM NOTE IS THE EXCEPTION: CT's and BSGAME's percussion dispatcher ignores the track transpose,
        // so the model's own `60 + drumIndex` key is already the value the driver indexes the kit with.
        int effectiveKey = percussionActive ? e.key : e.key - transpose;
        if (effectiveKey < 0) {
          drop("a note key below the bottom of the key range (after transpose) was clamped to octave 0");
          effectiveKey = 0;
        }
        if (effectiveKey > 191) {
          drop("a note key above FF7's 191 ceiling was clamped");
          effectiveKey = 191;
        }
        const int noteOctave = effectiveKey / 12;
        const int noteIndex = effectiveKey % 12;
        if (noteOctave != octave) {
          // THE CHEAPEST FORM OF THE SAME STATE. `$D7`/`$D8` step the octave by one and take NO operand;
          // `$D6` sets it absolutely and costs a byte more. The source stream is full of `$D7`/`$D8` (316
          // The Prelude: 197 + 199 of them against 17 absolute sets), and writing an absolute set for
          // every step was what made the encoder's stream 239 bytes longer than the song it came from --
          // enough that most snapshots (whose free space is the two-byte inter-song gap) refused it.
          if (octave >= 0 && noteOctave == octave + 1) {
            emit({0xD7});
          } else if (octave >= 0 && noteOctave == octave - 1) {
            emit({0xD8});
          } else {
            emit({0xD6, static_cast<std::uint8_t>(noteOctave)});
          }
          octave = noteOctave;
        }
        const std::uint8_t opcode =
            static_cast<std::uint8_t>(noteIndex * kFf6NoteDivisor + lengthIndex);
        // The class is checked against the driver's own boundaries rather than assumed from the
        // arithmetic: `ff6ClassifyNoteOpcode` is the one place the `$00/$A8/$B6` split lives.
        if (ff6ClassifyNoteOpcode(opcode) != Ff6NoteClass::Note) {
          drop("an emitted note byte did not classify as a note (internal inconsistency)");
        }
        emit({opcode});
        ++out.notes;
        if (percussionActive) ++out.drumNotes;
      }
      continue;
    }

    // ---- the track's end, and the meter the V4 driver does not have --------------------------
    if (e.opcode == 0xA0) {
      emit({v4EndOpcodeFor(variant)});
      ended = true;
      continue;
    }
    if (e.category == codec::akao::Category::Meter) {
      drop("a meter event (0xFD/0xFE): the V4 driver has no time-signature command and the music is "
           "unchanged");
      continue;
    }

    switch (e.opcode) {
      case 0xA1: {  // ProgramChange: the operand IS the sample slot (FF6 writes it straight into SRCN)
        const int rawProgram = e.raw[0];
        // THE KIT PROGRAM IS NOT A SAMPLE SLOT, AND BOTH PERCUSSION VARIANTS SHARE THE FIX. The CT/BSGAME
        // converter re-keys each percussion note to `program = 64 + drumIndex` (a BANK row) so playback can
        // give each drum its sample, key and pan; the DRIVER's operand byte, however, is a 6-bit SRCN slot,
        // so writing 64+index would select a resident sample at a melodic key. The driver's own percussion
        // mode is the inverse: `$FB` opens it (the note's pitch index then names the kit-table entry), `$FC`
        // closes it. The kit table is the base snapshot's, copied byte for byte, so this writes the driver
        // data the song already has.
        if (percussionVariant && rawProgram >= kFf6CtPercussionProgramBase &&
            rawProgram < kFf6CtPercussionProgramBase + 12) {
          if (!percussionActive) {
            emit({kV4PercussionOn});
            percussionActive = true;
            ++out.percussionSections;
          }
          break;
        }
        // A MELODIC PROGRAM LEAVES PERCUSSION MODE FIRST, so the driver stops treating notes as drum indices
        // before the new sample slot is in force.
        if (percussionActive) {
          emit({kV4PercussionOff});
          percussionActive = false;
        }
        int program = rawProgram;
        const auto mapped = options.programMap.find(program);
        if (mapped != options.programMap.end()) {
          program = mapped->second;
        } else if (!options.programMap.empty()) {
          // An EMPTY map is the documented identity case (`snes_spc.h`); a non-empty one that does not
          // name this program is a conversion the caller has not mapped, and saying so matters because
          // the operand is a sample index, not a program number in some other space.
          drop("a program change with no programMap entry: the model's program number was kept as the "
               "FF6 sample slot");
        }
        program = std::clamp(program, 0, 255);
        emit({0xDC, static_cast<std::uint8_t>(program)});
        break;
      }
      case 0xA2:  // NextNoteLength
        drop("NextNoteLength (0xA2): FF6's notes carry their own length and $E8 is its own command");
        break;
      case 0xA3:  // master Volume: the driver stores it verbatim in a chip-global cell
        // BSGAME HAS NO MASTER-VOLUME COMMAND. Its `$F4` is VolumeAlt -- a PER-TRACK multiplicative volume
        // cell, not the chip-global master volume FF6's `$F4` is. The BSGAME converter emits the product of
        // the `$C4` cell and the `$F4` cell as a model 0xA8 Expression (rd-ff7's measured mapping), so a
        // model 0xA3 has no BSGAME command to become; writing `$F4` here would turn a per-track duck into a
        // chip-wide volume change AND multiply the alt cell a second time. Dropped WITH A NAMED TALLY: the
        // exact `$C4`/`$F4` pair is not invertible from the product (two independently-changing cells), so
        // the writer re-emits the product through `$C4` and this class of the source cannot be recovered.
        if (bsgVariant) {
          drop("BSGAME has no master-volume command: $F4 is VolumeAlt (a per-track multiplicative cell), "
               "and the converter carries both volume cells as one 0xA8 product -- the per-cell split is "
               "not invertible, so a model master-volume event is dropped rather than written as $F4");
          break;
        }
        emit({0xF4, static_cast<std::uint8_t>(std::clamp(e.raw[0] * 2, 0, 255))});
        break;
      case 0xA4:  // PitchSlide (length, signed semitones)
        emit({0xC8, e.raw[0], e.raw[1]});
        break;
      case 0xA5: case 0xA6: case 0xA7:
        // OCTAVE EVENTS ARE DERIVED, NOT COMMANDS: the importer wrote them from the ABSOLUTE note key
        // (`ensureOctave`), so re-emitting them would fight the $D6 the note path computes.
        ++out.derivedOctaveEvents;
        break;
      case 0xA8: {  // Expression -> $C4 Volume
        const int value = static_cast<int>(e.raw[0] & 0x7F);
        if (value != lastExpression) {
          emit({0xC4, static_cast<std::uint8_t>(value)});
          lastExpression = value;
        }
        break;
      }
      case 0xA9:  // ExpressionFade -> $C5 VolumeFade (length, target)
        emit({0xC5, e.raw[0], static_cast<std::uint8_t>(e.raw[1] & 0x7F)});
        lastExpression = -1;  // the level is wherever the fade leaves it
        break;
      case 0xAA:  // Pan
        emit({0xC6, static_cast<std::uint8_t>(e.raw[0] & 0x7F)});
        lastPanBaked = static_cast<int>(e.raw[0] & 0x7F);
        if (panLfoActive) panLfoBase = lastPanBaked;
        break;
      case 0xAB:  // PanFade
        emit({0xC7, e.raw[0], static_cast<std::uint8_t>(e.raw[1] & 0x7F)});
        lastPanBaked = static_cast<int>(e.raw[1] & 0x7F);
        break;
      case 0xAC: {  // NoiseClock -> FF6's $CF, an S-DSP NCK
        // TWO ENCODINGS, ONE OPERAND (see `akseq/chip/snes_noise.h`): a converted SNES model sets bit 7 and
        // carries the S-DSP's own NCK, which is exactly what `$CF` takes, so the round trip is byte-exact.
        // A PlayStation-sourced model carries the PSX clock instead, and this writer has to invert it or the
        // mask would write a meaningless low-five-bit value as an NCK.
        const std::uint8_t raw = e.raw[0];
        const std::uint8_t nck = (raw & 0x80u) != 0 ? static_cast<std::uint8_t>(raw & 0x1Fu)
                                                    : akseq::chip::snesNckForPsxNoiseClock(raw);
        emit({0xCF, nck});
        break;
      }
      case 0xAD: {  // AdsrAttackRate (4-bit source field) -- OR the importer's per-slot block
        if (isSlotEnvelopeBlock(events, i)) {
          // The eight events are the converter's oracle envelope, not the song's own command stream;
          // the base snapshot's per-program table is the driver's real envelope source and is copied
          // byte for byte (FF6: ARAM `$1A80`; CT: ARAM `$1F80`, docs/94 §2.5). Skipping the block keeps
          // the export inside the snapshot's own region AND keeps the song's measured envelopes.
          for (std::size_t k = 0; k < 8; ++k) consumed[i + k] = 1;
          ++out.dropped;  // the class is counted once; the other seven are part of the same block
          ++drops[std::string("the importer's per-slot envelope block (0xAD/0xAE/0xAF/0xB1/0xB2/0xB7/0xBB/"
                              "0xBF after a ProgramChange): the snapshot's own ARAM ") +
                  (bsgVariant ? "$2380 (BSGAME per-program)"
                              : (ctVariant ? "$1F80 (CT per-program)" : "$1A80 (FF6 per-slot)")) +
                  " envelope table is the driver's real source and is copied with the base"];
          break;
        }
        emit({0xDD, encodeAdsrAttack(e.raw[0])});
        break;
      }
      case 0xAE:  // AdsrDecayRate (3-bit source field)
        emit({0xDE, encodeAdsrDecay(e.raw[0])});
        break;
      case 0xAF:  // AdsrSustainLevel (3-bit source field)
        emit({0xDF, encodeAdsrSustainLevel(e.raw[0])});
        break;
      case 0xB0:  // AdsrDecaySustain (two fields): split into the two one-field V4 commands
        emit({0xDE, encodeAdsrDecay(e.raw[0])});
        emit({0xE0, encodeAdsrSustainRate(e.raw[1])});
        break;
      case 0xB1:  // AdsrSustainRate (5-bit source field)
        emit({0xE0, encodeAdsrSustainRate(e.raw[0])});
        break;
      case 0xB2:  // AdsrReleaseRate
        drop("AdsrReleaseRate (0xB2): the S-DSP's release is one fixed exponential fall and V4 has no "
             "release operand");
        break;
      case 0xB3:  // ResetAdsr -> the driver's own default reload
        emit({0xE1});
        break;
      case 0xB4: {  // Vibrato on: the paired depth event follows it at the same tick
        int modelDepth = 255;
        if (i + 1 < events.size() && events[i + 1].opcode == 0xB5 &&
            events[i + 1].tick == e.tick && consumed[i + 1] == 0) {
          modelDepth = events[i + 1].raw[0];
          consumed[i + 1] = 1;
        }
        const V4LfoOperands lfo = lfoOperandsFor(e, modelDepth);
        emit({0xC9, lfo.delay, lfo.frequency, lfo.amplitude});
        break;
      }
      case 0xB5:  // a depth with no vibrato to attach to
        drop("VibratoDepth (0xB5) with no Vibrato to attach to");
        break;
      case 0xB6:
        emit({0xCA});
        break;
      case 0xB7: case 0xBB: case 0xBF:
        // ENVELOPE SHAPE MODES. The S-DSP's ADSR phases have the shape the hardware gives them; there
        // is no register to write, so nothing is lost.
        break;
      case 0xB8: {  // Tremolo on: the same paired-depth shape as the vibrato
        int modelDepth = 255;
        if (i + 1 < events.size() && events[i + 1].opcode == 0xB9 &&
            events[i + 1].tick == e.tick && consumed[i + 1] == 0) {
          modelDepth = events[i + 1].raw[0];
          consumed[i + 1] = 1;
        }
        const V4LfoOperands lfo = lfoOperandsFor(e, modelDepth);
        emit({0xCB, lfo.delay, lfo.frequency, lfo.amplitude});
        break;
      }
      case 0xB9:
        drop("TremoloDepth (0xB9) with no Tremolo to attach to");
        break;
      case 0xBA:
        emit({0xCC});
        break;
      case 0xBD:  // PanLfoDepth: the CT driver's `$CD` carries the depth with its rate, so hold it; for
                  // the FF6 target it is the half-depth of the `$C7 PanFade` chain baked at 0xBC.
        panLfoDepth = static_cast<int>(e.raw[0] & 0x7F);
        if (ctVariant) ctPanDepth = panLfoDepth;
        break;
      case 0xBC: {  // PanLfo(rate, form)
        // THE RATE CODE -> Hz IS THE MODEL'S OWN LAW (the FF7 form loop lengths are part of it), and both
        // branches need it: the CT branch inverts it to the driver's countdown, the FF6 branch uses it to
        // step the baked pan chain.
        const int form = e.operandBytes >= 2 ? static_cast<int>(e.raw[1]) : kFf6LfoShapeTriangle;
        const int rateCode = static_cast<int>(e.raw[0]);
        int loopEntries = kFf6LfoShapeTriangleLoop;
        if (form == kFf6LfoShapeSine || form == kFf6LfoShapeSineRamp) {
          loopEntries = kFf6LfoShapeSineLoop;
        } else if (form == kFf6LfoShapeSquare || form == kFf6LfoShapeSquareRamp) {
          loopEntries = 2;
        }
        const double rateHz = (kFf7LfoHzAtRate1 * 39.0) /
                              (static_cast<double>(std::max(rateCode, 1)) *
                               static_cast<double>(loopEntries));
        if (!ctVariant) {
          // FF6 TARGET: arm the bake (docs/94 section 6J and the user's pan ruling). The gesture is
          // expanded into `$C7 PanFade` steps at the model's event ticks, centred on the track's pan.
          panLfoRateHz = rateHz;
          panLfoBase = lastPanBaked;
          panLfoStartTick = e.tick;
          panLfoLastStepTick = e.tick;
          panLfoActive = panLfoDepth > 0;
          break;
        }
        // THE INVERSE OF THE MEASURED LAW (docs/94 section 6H): the driver's half period is `countdown`
        // sequencer ticks and the tick is one model tick, so `countdown = round(tickHz / (2 * f))` with `f`
        // the frequency the rate code means on its form's loop length. `speed = countdown` because the
        // handler computes `countdown = (speed+1) & $FE` and `countdown` is even by construction;
        // `target = depth` because the handler's half-depth is `target & $7F` (bit 7 clear) and the
        // source's mirror bit is only an encoding of the same half-depth.
        int countdown = ctTickHz > 0.0
                            ? static_cast<int>(std::lround(ctTickHz / (2.0 * rateHz)))
                            : 24;
        countdown = std::clamp(countdown, 2, 254);
        countdown &= ~1;  // the handler's reload is even: countdown = (speed+1) & $FE
        if (countdown < 2) countdown = 2;
        emit({0xCD, static_cast<std::uint8_t>(countdown),
              static_cast<std::uint8_t>(ctPanDepth & 0x7F)});
        break;
      }
      case 0xBE:  // PanLfoOff
        if (ctVariant) {
          emit({0xCE});
          break;
        }
        // FF6 TARGET: finish the baked chain at this tick, then return the pan to the track's own centre
        // over one tick -- the model's Player stops the LFO here and the pan snaps back to the base pan,
        // so a final slide to it is the sequence language's exact equivalent.
        bakePanUpTo(e.tick, /*forceFinal=*/true);
        if (panLfoActive && lastPanBaked != panLfoBase) {
          emit({0xC7, 1, static_cast<std::uint8_t>(panLfoBase)});
          ++out.panSlideSteps;
          lastPanBaked = panLfoBase;
        }
        panLfoActive = false;
        break;
      case 0xC0:  // Transpose absolute
        emit({0xD9, e.raw[0]});
        transpose = static_cast<int>(static_cast<std::int8_t>(e.raw[0]));
        break;
      case 0xC1:  // Transpose relative
        emit({0xDA, e.raw[0]});
        transpose += static_cast<int>(static_cast<std::int8_t>(e.raw[0]));
        break;
      case 0xC2:  // ReverbOn: this track's EON send bit
        if (!echoOn) {
          echoOn = true;
          emit({0xD4});
        }
        break;
      case 0xC3:  // ReverbOff
        if (echoOn) {
          echoOn = false;
          emit({0xD5});
        }
        break;
      case 0xC4:
        emit({0xD0});
        break;
      case 0xC5:
        emit({0xD1});
        break;
      case 0xC6:
        emit({0xD2});
        break;
      case 0xC7:
        emit({0xD3});
        break;
      case 0xC8: {  // LoopStart
        if (closer[i] < 0) {
          drop("a LoopStart with no matching LoopUntil/LoopAgain was dropped");
          break;
        }
        if (loopDepthAt[i] > kFf6LoopLevelMax) {
          loopDropped[i] = 1;
          drop("a loop nested deeper than the four levels the V4 driver supports was dropped");
          break;
        }
        const Event& close = events[static_cast<std::size_t>(closer[i])];
        if (close.opcode == 0xC9) {
          const int modelCount = close.raw[0] == 0 ? 256 : static_cast<int>(close.raw[0]);
          const int v4Count = std::clamp(modelCount - 1, 0, 255);
          if (modelCount - 1 > 255) {
            drop("a counted loop longer than the V4 count operand can express was clamped");
          }
          emit({0xE2, static_cast<std::uint8_t>(v4Count)});
          ++out.countedLoopsWritten;
        }
        // A LoopAgain closer emits nothing here: the $F6 back-edge at the closer is the loop.
        break;
      }
      case 0xC9: {  // LoopUntil
        if (opener[i] < 0) {
          drop("a LoopUntil with no LoopStart was dropped");
          break;
        }
        if (loopDropped[static_cast<std::size_t>(opener[i])] != 0) break;
        emit({0xE3});
        break;
      }
      case 0xCA: {  // LoopAgain: the song's loop, FF6's $F6 back-edge
        if (opener[i] < 0) {
          drop("a LoopAgain with no LoopStart was dropped");
          break;
        }
        if (loopDropped[static_cast<std::size_t>(opener[i])] != 0) break;
        // A CONTINUATION MODEL IS WRITTEN AS A LINEAR PASS (docs/175 WP-H). A CT song decoded with
        // `Ff6DecodeOptions::ctContinuation` carries the game's ending AFTER its loop close: the in-stream
        // `0xCA` is the game's loop end and the events after it are the coda. V4 has no "auto-continue":
        // a `$F6` back-edge is taken for ever, so writing one would make every byte after it unreachable
        // and the exported .spc would carry only the loop body (MEASURED: `ct_spc_export` re-decoded 124 of
        // track 0's 257 note-like bytes). The LoopStart emitted nothing for a LoopAgain closer, so omitting
        // the back-edge here writes the body ONCE and lets the coda follow -- the whole composition plays
        // straight through, which is exactly what the Markers tab's default policy does in the app. The
        // exported file has no loop point: a standalone .spc cannot express a GAME-CPU exit.
        if (i + 1 < events.size()) {
          drop("a CT continuation loop was written as a LINEAR pass: its $F6 back-edge was omitted so the "
               "exported file plays the whole composition (body once, then the decoded ending); a "
               "standalone .spc cannot express the game-CPU exit that starts the ending");
          break;
        }
        const std::uint32_t target = events[static_cast<std::size_t>(opener[i])].offset;
        if (branchIsDegraded(target)) {
          drop(kDegradedBranchText);
          ended = true;  // the loop is not written: the track falls through and stops
          break;
        }
        emitDestination({0xF6, 0, 0}, target);
        ++out.backEdgesWritten;
        ended = true;  // the driver keeps taking the back-edge: the bytes after it are unreachable
        break;
      }
      case 0xCB:
        drop("ResetVoiceEffects (0xCB): the V4 driver has no such command");
        break;
      case 0xCC:  // SlurOn -- REAL in V4 (docs/55), unlike FF4
        emit({0xE4});
        break;
      case 0xCD:  // SlurOff: a four-byte `ret` stub in the driver, but the composer writes it where a
                  // figure ENDS and the importer honours it there (docs/49 section 14.3), so it is
                  // re-emitted at the same place rather than invented or dropped.
        emit({0xE5});
        break;
      case 0xCE: case 0xCF:
        drop("NoiseOnDelay/NoiseDelayToggle: FF6 has no delayed noise variant");
        break;
      case 0xD0:
        emit({0xE6});
        break;
      case 0xD1:
        emit({0xE7});
        break;
      case 0xD2: case 0xD3:
        drop("PitchModOnDelay/PitchModDelayToggle: FF6 has no delayed pitch-modulation variant");
        break;
      case 0xD4: case 0xD5:
        drop("PitchSideChain: the S-DSP has no pitch-to-volume side chain");
        break;
      case 0xD6: case 0xD7:
        drop("PitchToVolume: the S-DSP has no pitch-to-volume side chain");
        break;
      case 0xD8:  // Tuning
        emit({0xDB, encodeTuning(static_cast<int>(static_cast<std::int8_t>(e.raw[0])))});
        break;
      case 0xD9:  // TuningRel: V4's $DB is an absolute addend, so a relative one has no honest operand
        drop("TuningRel (0xD9): FF6's $DB is an absolute register addend");
        break;
      case 0xDA: case 0xDB:
        drop("PortamentoOn/Off: FF6's portamento is the $C8 per-note ramp");
        break;
      case 0xDC:
        drop("FixedDuration (0xDC): no V4 command");
        break;
      case 0xDD: case 0xDE: case 0xDF:
        drop("a depth fade (0xDD-0xDF): no V4 command");
        break;
      case 0xE0: case 0xE1: case 0xE2: case 0xE3: case 0xE4: case 0xE5: case 0xE6: case 0xE7:
        drop("an FF7 opcode with no established V4 meaning (0xE0-0xE7)");
        break;
      case 0xE8: {  // Tempo
        const std::uint16_t period = static_cast<std::uint16_t>(e.raw[0] | (e.raw[1] << 8));
        emit({0xF0, static_cast<std::uint8_t>(tempoOperandForPeriod(period, variant))});
        break;
      }
      case 0xE9: {  // TempoFade (length, period)
        const std::uint16_t period = static_cast<std::uint16_t>(e.raw[1] | (e.raw[2] << 8));
        emit({0xF1, e.raw[0], static_cast<std::uint8_t>(tempoOperandForPeriod(period, variant))});
        break;
      }
      case 0xEA: {  // ReverbDepth: PSX reverb depth AND FF6's $F2 echo volume both become this
        // THE IMPORTER'S OWN PROLOGUE IS THE PSX ARTIFACT, AND IT IS THE FIRST 0xEA AT TRACK 0 TICK 0
        // (the meter pair precedes it, so "first event" would miss it). A later 0xEA -- the one an FF6
        // `$F2 EchoVolume` becomes -- is inverted back to `$F2` below. A PS1-SOURCE model has no such
        // prologue (`dropHeadReverbDepth` is false), so its tick-0 0xEA is the song's own reverb depth
        // and is written as `$F2` like any other: that is where a PS1 -> FF6 export carries the
        // converted wet level into the stream (docs/87 section 4).
        if (reverbDepthAtHead && e.tick == 0) {
          reverbDepthAtHead = false;
          drop("the PSX reverb-depth prologue (0xEA at track 0 tick 0): the S-DSP's echo state is the "
               "snapshot's own and is not derived from a PS1 preset");
          break;
        }
        reverbDepthAtHead = false;
        const std::uint16_t depth = static_cast<std::uint16_t>(e.raw[0] | (e.raw[1] << 8));
        // THE INVERSE OF THE CONVERTER'S `operand * 10240 / 127` (`akao_snes_v4_convert.cpp` case 0xF2),
        // ROUNDED. The old truncating division lost one EVOL step on most operands (FF6 `$F2` operand 50
        // -> depth 4031 -> 4031 * 127 / 10240 = 49), and it disagreed with the converted static EVOL that
        // `reverbToEcho` computes with the same rounding (docs/87 section 4).
        const long scaled = std::lround(static_cast<double>(depth) * 127.0 /
                                        static_cast<double>(chip::kPsxReverbDepthFullWet));
        const unsigned volume = static_cast<unsigned>(std::clamp(scaled, 0L, 127L));
        // FF6'S DRIVER HALVES THE OPERAND (EVOL = operand >> 1, 2026-11-09, measured: `$F2` 50 runs EVOL 25), and
        // the importer now reads FF6's that way, so FF6's exported operand is 2 x EVOL. Chrono Trigger and Radical
        // Dreamers keep the 1:1 reading on both sides (the same census found no halving there).
        const unsigned operand = variant == Ff6Variant::FinalFantasy6 ? volume * 2u : volume;
        emit({0xF2, static_cast<std::uint8_t>(std::min(operand, 255u))});
        break;
      }
      case 0xEB:
        drop("ReverbDepthFade (0xEB): FF6's $F7/$F8 ramp the echo feedback/FIR, not the depth");
        break;
      case 0xEC: case 0xED:
        drop("DrumOn/DrumOff: FF6 has no drum mode (docs/49 section 10A: the program IS the sample)");
        break;
      case 0xEE:  // Jump -> the same Goto command FF6 uses, destination resolved after layout
        if (branchIsDegraded(e.target)) {
          drop(kDegradedBranchText);
          break;
        }
        emitDestination({0xF6, 0, 0}, e.target);
        ++out.jumpsWritten;
        break;
      case 0xEF:  // CpuConditionalJump
        drop("CpuConditionalJump (0xEF): $FC is NEVER emitted -- its destination is a bit the game CPU "
             "writes, not the file (docs/51)");
        break;
      case 0xF0: case 0xF1: {  // LoopBranch / LoopBreak -> $F5 (count, u16 destination)
        if (branchIsDegraded(e.target)) {
          drop(kDegradedBranchText);
          break;
        }
        const int count = e.raw[0] == 0 ? 255 : static_cast<int>(e.raw[0]);
        if (e.raw[0] == 0) drop("a loop branch/break with count 0 (256 passes) was clamped to 255");
        emitDestination({0xF5, static_cast<std::uint8_t>(count), 0, 0}, e.target);
        ++out.loopBreaksWritten;
        break;
      }
      case 0xF2:
        drop("ProgramChangeNoAttack (0xF2): the V4 driver has no attack-suppressed program change");
        break;
      case 0xF3:
        drop("opcode 0xF3: VGMTrans leaves it unimplemented");
        break;
      case 0xF4: case 0xF5: case 0xF6: case 0xF7: case 0xF8: case 0xF9:
        drop("an overlay/alternate-voice command (0xF4-0xF9): the V4 driver has no such feature");
        break;
      case 0xFA: case 0xFB: case 0xFC: case 0xFF:
        drop("an FF7 opcode VGMTrans leaves unimplemented (0xFA-0xFC, 0xFF)");
        break;
      case 0xFD: case 0xFE:
        drop("a meter event: the V4 driver has no time-signature command");
        break;
      default:
        drop("an unhandled model event");
        break;
    }
  }

  // The LFO ran to the end of the track: close the pan chain where the stream stops.
  bakePanUpTo(trackEndTick);

  // A group that ends the event list still needs its closer before the track's end.
  if (loopOpen) {
    emit({0xE3});
    loopOpen = false;
  }

  if (!ended) {
    // A TRACK THE MODEL DOES NOT SAY WHERE TO STOP GETS THE FORMAT'S OWN END. A stream that ran off
    // its last byte would be read as the next track's first command -- the class of defect docs/49
    // section 14.5t records for the import side.
    emit({v4EndOpcodeFor(variant)});
  }
  return out;
}

// --- the layout -------------------------------------------------------------------------------

struct EncodedSong {
  std::vector<TrackEncoding> tracks;
  std::vector<std::uint32_t> trackBase;
  std::uint32_t span = 0;
  // A MODEL JUMP WHOSE DESTINATION LEAVES ITS OWN TRACK, redirected to the track's own start: the only
  // in-track back-edge FF6 can express (see the patching loop in `layoutSong`). Counted so the export
  // report names the conversion instead of leaving it to be discovered by ear.
  std::uint32_t crossTrackJumpsRedirected = 0;
};

// THE LAYOUT: translate, RESOLVE, place, then patch the destinations that name a model event. The
// displacement arithmetic is the driver's own: every pointer in a V4 song is `D + offset` in the 16-bit
// space the sequence-init routine relocates (`apu = (value - D) + ARAM base`, docs/49 section 3), so a
// destination and a track pointer are written by the same rule.
//
// THE RESOLVE STEP IS ITS OWN PASS because a model's branch target is a BYTE OFFSET and the V4 byte it
// lands on is known only after every event's translation is known. A target that names no walked event
// cannot be written -- and refusing the whole song for that is the wrong outcome: the FF7-shaped model's
// loop is an unconditional `0xEE Jump` whose target is an offset, so ONE such target refused EVERY looped
// FF7 song on the way to FF6 ("101 The Prelude": "a branch destination (model event offset 396) does not
// correspond to an encoded event"). The degradation is narrow and named: only that branch is dropped,
// its track falls through, and the report says so. The second translation runs only when such a target
// exists; when it does not -- every FF6-native song -- the first pass IS the layout.
base::Result<EncodedSong> layoutSong(const Sequence& sequence, int tracksToWrite,
                                     const SpcExportOptions& options, Ff6Variant variant,
                                     std::uint16_t trackRegionAddr,
                                     std::uint8_t baseRoutingMask, bool dropHeadReverbDepth,
                                     DropTally& drops) {
  const auto translateAll = [&](const std::set<std::uint32_t>* degraded, DropTally& tally) {
    // THE MODEL'S TICK RATE AT THE HEAD TEMPO, for the CT pan-LFO inverse: one driver pan tick is one
    // sequencer tick (docs/94 section 6H), so `$CD`'s countdown is in model ticks. The earliest `0xE8` in
    // the song is its head tempo; a mid-song tempo change would move the rate, which is named in that
    // section rather than modelled here (the corpus's `$CD` sites sit at tick 0-32).
    double ctTickHz = 120.0 * 48.0 / 60.0;
    {
      std::int32_t bestTick = 0;
      std::uint16_t bestPeriod = 0;
      bool found = false;
      for (const Track& scanTrack : sequence.tracks) {
        for (const Event& scanEvent : scanTrack.events) {
          if (scanEvent.opcode != 0xE8 || scanEvent.operandBytes < 2) continue;
          if (found && scanEvent.tick >= bestTick) continue;
          found = true;
          bestTick = scanEvent.tick;
          bestPeriod = static_cast<std::uint16_t>(scanEvent.raw[0] | (scanEvent.raw[1] << 8));
        }
      }
      if (found && bestPeriod != 0) {
        ctTickHz = static_cast<double>(bestPeriod) * akseq::codec::snes::kBpmPerPeriod * 48.0 / 60.0;
      }
    }
    EncodedSong encoded;
    std::uint32_t offset = 0;
    for (int t = 0; t < tracksToWrite; ++t) {
      encoded.trackBase.push_back(offset);
      encoded.tracks.push_back(encodeTrack(sequence.tracks[static_cast<std::size_t>(t)], t, options,
                                           variant, ctTickHz, baseRoutingMask, dropHeadReverbDepth,
                                           degraded, tally));
      for (const EmitItem& item : encoded.tracks.back().items) offset += item.length;
    }
    encoded.span = offset;
    return encoded;
  };
  const auto collectLabels = [&](const EncodedSong& encoded) {
    std::map<std::uint32_t, std::uint32_t> labels;
    for (int t = 0; t < tracksToWrite; ++t) {
      for (const auto& [modelOffset, local] : encoded.tracks[static_cast<std::size_t>(t)].labels) {
        labels.emplace(modelOffset, encoded.trackBase[static_cast<std::size_t>(t)] + local);
      }
    }
    return labels;
  };
  // EVERY DESTINATION THE MODEL ASKS FOR. The `0xEE`/`0xF0`/`0xF1` jumps carry their target directly;
  // an FF6-style `0xC8..0xCA` loop's `$F6` destination is its opener's model offset, which has to be
  // resolved the same way (and is unresolvable only if that offset were never walked).
  const auto collectDestinations = [&]() {
    std::set<std::uint32_t> targets;
    for (int t = 0; t < tracksToWrite; ++t) {
      const std::vector<Event>& events = sequence.tracks[static_cast<std::size_t>(t)].events;
      std::vector<std::size_t> loopStack;
      for (std::size_t j = 0; j < events.size(); ++j) {
        const Event& event = events[j];
        if (event.opcode == 0xEE || event.opcode == 0xEF || event.opcode == 0xF0 ||
            event.opcode == 0xF1) {
          targets.insert(event.target);
        } else if (event.opcode == 0xC8) {
          loopStack.push_back(j);
        } else if ((event.opcode == 0xC9 || event.opcode == 0xCA) && !loopStack.empty()) {
          const std::size_t opened = loopStack.back();
          loopStack.pop_back();
          if (event.opcode == 0xCA) targets.insert(events[opened].offset);
        }
      }
    }
    return targets;
  };

  // PASS 1: translate, then find which destinations have no emitted event to point at.
  DropTally firstDrops;
  EncodedSong first = translateAll(nullptr, firstDrops);
  const std::map<std::uint32_t, std::uint32_t> firstLabels = collectLabels(first);
  std::set<std::uint32_t> degraded;
  {
    const std::set<std::uint32_t> destinations = collectDestinations();
    for (const std::uint32_t target : destinations) {
      if (firstLabels.find(target) == firstLabels.end()) degraded.insert(target);
    }
  }

  EncodedSong out;
  std::map<std::uint32_t, std::uint32_t> labels;
  if (degraded.empty()) {
    out = std::move(first);
    labels = firstLabels;
    drops = std::move(firstDrops);
  } else {
    // PASS 2: the same translation, except that the branches whose destination has no byte fall
    // through and are counted under their named class.
    out = translateAll(&degraded, drops);
    labels = collectLabels(out);
  }

  for (int t = 0; t < tracksToWrite; ++t) {
    // THE TRACK'S OWN BYTE RANGE, for the cross-track check below.
    std::uint32_t trackLength = 0;
    for (const EmitItem& item : out.tracks[static_cast<std::size_t>(t)].items) trackLength += item.length;
    const std::uint32_t trackBase = out.trackBase[static_cast<std::size_t>(t)];
    for (EmitItem& item : out.tracks[static_cast<std::size_t>(t)].items) {
      if (!item.hasDestination) continue;
      const auto target = labels.find(item.destinationModelOffset);
      if (target == labels.end()) {
        return failed<EncodedSong>(
            base::Code::TrackOutOfRange,
            "a branch destination (model event offset " +
                std::to_string(item.destinationModelOffset) +
                ") does not correspond to an encoded event, so the V4 stream cannot express it");
      }
      // A MODEL JUMP THAT LEAVES ITS OWN TRACK BECOMES THIS TRACK'S OWN LOOP POINT.
      //
      // MEASURED DEFECT THIS FIXES (2026-10-19, FF7 999 Unused -> ff6): the FF7-shaped model's loop is an
      // `0xEE Jump` whose `target` is an ABSOLUTE offset in the SOURCE sequence image. For 999 Unused all
      // eight tracks jump to the SONG-START region (targets 11..44, while the eight track starts are 40,
      // 201, 344, ...), so the label table - keyed by model event offset across ALL tracks - resolved them
      // to events in track 0. The written `$F6` therefore pointed into ANOTHER TRACK's bytes: the V4 driver
      // (and this project's own `decodeFf6SpcToFf7`) then reads the neighbour's stream until it happens to
      // re-reach a visited address, which measured as 633 re-decoded notes against the 551 the sequencer
      // plays, with per-track counts wrong on tracks 5-8 (e.g. track 7: 1 played, 69 re-decoded).
      //
      // FF6 addresses each track separately and its only loop is an in-track `$F6`/`$F5` back-edge, so a
      // sequence-global jump has exactly one expressible counterpart: the track's own start. That is also
      // what the FF7 driver's song-global loop means for one channel - play this track again from its
      // beginning. Cross-track branches are still written when the model genuinely names an event in ANOTHER
      // track's stream (nothing here invents one), and every redirect is counted in the report.
      const std::uint32_t destinationLocal = target->second;
      std::uint32_t pointer = 0;
      if (destinationLocal < trackBase || destinationLocal >= trackBase + trackLength) {
        pointer = (static_cast<std::uint32_t>(trackRegionAddr) + trackBase) & 0xFFFFu;
        ++out.crossTrackJumpsRedirected;
      } else {
        pointer = (static_cast<std::uint32_t>(trackRegionAddr) + destinationLocal) & 0xFFFFu;
      }
      item.bytes[item.destinationAt] = static_cast<std::uint8_t>(pointer & 0xFF);
      item.bytes[item.destinationAt + 1] = static_cast<std::uint8_t>((pointer >> 8) & 0xFF);
    }
  }
  base::Result<EncodedSong> result;
  result.value = std::move(out);
  return result;
}

// A WRITER MUST BE CHECKED AGAINST THE FORMAT'S OWN TABLES BEFORE ITS BYTES ARE TRUSTED. Two checks,
// both cheap and both for defect classes this project has actually paid for (docs/49 sections 12 and
// 14.5t):
//   * every command's operand count equals the driver's 60-entry table. A width error does not stay in
//     its own command: the reader consumes operands by the table, so the next byte is read as an
//     opcode and the whole track desynchronises.
//   * FF6-only: no byte is $FC. docs/51: its destination is the game's decision, never the file's.
//     CHRONO TRIGGER'S $FC IS A DIFFERENT COMMAND -- `PercussionOff`, length 0 -- and the CT percussion
//     path emits it deliberately, so the check is variant-scoped rather than global.
base::Result<bool> validateEncodedSong(const EncodedSong& song, Ff6Variant variant) {
  // THE VARIANT'S OWN TABLE: FF6's and CT's 60-byte command-length tables differ on exactly four opcodes
  // ($F9..$FD, docs/94 section 2.2), and the file this writer produces is played by the BASE's driver, so
  // the base's table is the one the bytes must satisfy. The FF6 encoder emits no opcode those four entries
  // describe; the CT encoder emits $FB/$FC as its own percussion pair, which is why the $FC check below is
  // variant-scoped.
  const auto commandLengths = ff6DocumentedCommandLengthsForVariant(variant);
  for (std::size_t t = 0; t < song.tracks.size(); ++t) {
    for (const EmitItem& item : song.tracks[t].items) {
      if (item.length == 0) {
        return failed<bool>(base::Code::CorruptHeader, "the encoder emitted an empty item");
      }
      const std::uint8_t opcode = item.bytes[0];
      if (opcode == 0xFC && variant == Ff6Variant::FinalFantasy6) {
        return failed<bool>(base::Code::UnsupportedValue,
                            "the encoder emitted $FC, whose destination the game CPU decides "
                            "(docs/51) -- this is a defect in the encoder, not in the song");
      }
      if (opcode < kFf6FirstCommand) continue;  // a note/tie/rest: no operand table entry
      const std::size_t index = static_cast<std::size_t>(opcode - kFf6FirstCommand);
      if (index >= commandLengths.size()) {
        return failed<bool>(base::Code::UnknownOpcode,
                            "the encoder emitted opcode 0x" + hex16(opcode) +
                                ", which the V4 command space ($C4-$FF) does not contain");
      }
      if (item.length != 1u + commandLengths[index]) {
        return failed<bool>(base::Code::CorruptHeader,
                            "track " + std::to_string(t) + ": command 0x" + hex16(opcode) +
                                " was emitted with " + std::to_string(item.length - 1) +
                                " operand byte(s); the driver's own table says " +
                                std::to_string(commandLengths[index]));
      }
    }
  }
  return {true, {}};
}

}  // namespace

// --- the encoder entry point -------------------------------------------------------------------

base::Result<SpcExportResult> exportFf6Spc(const codec::akao::Sequence& sequence,
                                           const SpcSnapshot& base,
                                           const SpcExportOptions& options) {
  // 1. THE BASE IS THE USER'S OWN UNEDITED V4 SNAPSHOT, AND ITS DRIVER IS THE ONE THE FILE RUNS: the probe
  //    accepts FF6's V4, Chrono Trigger's rearranged V4-CT and Radical Dreamers' V4-BSGAME (docs/94,
  //    docs/137), because each is the driver its own songs must be written for. It checks the driver's
  //    static tables and the song location the driver's init routine hard-codes (see `probeFf6SpcAram`).
  const Ff6AramProbe probe = probeFf6SpcAram(base.aram());
  const bool ctDriver = probe.variant == Ff6Variant::ChronoTrigger;
  const bool bsgDriver = probe.variant == Ff6Variant::BsGame;
  if (!probe.isFf6) {
    return failed<SpcExportResult>(
        base::Code::BadSignature,
        "the V4 output driver follows the user's own unedited V4 snapshot (FF6's driver, Chrono Trigger's "
        "V4-CT or Radical Dreamers' V4-BSGAME), and this base is not one: " +
            probe.reason);
  }
  // THE TARGET'S DRIVER MUST BE THE BASE'S DRIVER. `ct` is CT's V4-CT target, `rd` is BSGAME's, and `ff6`
  // accepts either older V4 driver (writing a CT snapshot through the ff6 id was the documented route
  // before the `ct` target existed, docs/94 section 6E). Refusing here is the difference between a file
  // that runs the driver it was written for and one that boots a different game's driver and misreads the
  // other variant's `$F9-$FD`/`$F7-$FE` command lengths.
  if (options.requireVariant && probe.variant != options.expectedVariant) {
    const Ff6Variant wanted = options.expectedVariant;
    const char* wantedId = wanted == Ff6Variant::ChronoTrigger
                               ? "ct"
                               : (wanted == Ff6Variant::BsGame ? "rd" : "ff6");
    return failed<SpcExportResult>(
        base::Code::BadSignature,
        std::string("the ") + wantedId + " output driver follows the user's own unedited " +
            ff6VariantName(wanted) + " snapshot, and this base carries " + ff6VariantName(probe.variant) +
            " instead. The wrong base would boot a different driver and misread the other variant's "
            "command lengths; no bytes were written. An `" +
            wantedId + "` export needs a " + ff6VariantName(wanted) + " snapshot as its driver base.");
  }
  if (sequence.tracks.empty()) {
    return failed<SpcExportResult>(base::Code::NoSequence,
                                   "the model has no tracks, so there is nothing to encode");
  }

  // 1b. THE SONG-START ROUTINE (see the block comment above `findV4SongStartLoader`). A `.spc` resumes the
  //     APU at its stored PC and the supplied snapshots are captured mid-song, so the writer redirects the
  //     container's PC into the base driver's own song-reload routine. It is located from its own bytes
  //     for the VARIANT the probe established, and the export REFUSES if it is absent rather than
  //     redirecting into whatever a different snapshot happens to contain.
  const base::Result<Ff6SongStart> songStart = findV4SongStartLoader(base.aram(), probe.variant);
  if (!songStart.ok()) {
    return failed<SpcExportResult>(songStart.error.code, songStart.error.detail);
  }

  // 2. THE TRACKS THE S-DSP CAN SOUND. Eight voices, one track each; the caller's export modal has
  //    already warned about the rest (docs/87 section 3), and this is where the cut is made.
  const int tracksToWrite =
      std::min<int>({static_cast<int>(sequence.tracks.size()),
                     std::clamp(options.maxTracks, 1, kFf6TrackCount), kFf6TrackCount});
  const int droppedTracks = static_cast<int>(sequence.tracks.size()) - tracksToWrite;

  // 2b. THE PS1 REVERB -> FF6'S HARDCODED ECHO (the user's 2026-10-18 request; docs/87 section 4).
  //     A model with no S-DSP state of its own is a PlayStation source: its `0xC2`/`0xEA` reverb is
  //     converted to FF6's measured house echo (EDL 5 = 80 ms, EFB 0x64, static identity FIR, EVOL from
  //     the loudest 0xEA depth; docs/50 sections 9.2-9.3). It is computed BEFORE the layout because the
  //     converted EON mask is the INITIAL routing state the stream encoder compares `$D4`/`$D5` against,
  //     so the static register and the in-stream commands cannot disagree. A song that never used reverb
  //     returns no state here and keeps the base's DSP block (a dry PS1 song must not acquire an echo).
  akseq::codec::akao::SnesEchoState convertedEcho;
  std::vector<std::string> convertedEchoDiagnostics;
  bool echoConverted = false;
  // THE STREAM'S INITIAL ROUTING IS 0, NOT THE BASE'S DSP VALUE. The song-start routine this writer now
  // redirects the driver into (`$0A3F` -> `$0AC3`) clears the EON/NON/PMON shadows (`dp $53/$55/$57`)
  // and copies them into the mirror cells, so every track starts with routing 0 and the stream's own
  // `$D4`/`$D5` cues must re-establish it. Passing the base's/converted mask here would suppress each
  // track's first `$D4` (the encoder assumes the bit is already set) and the exported file would play
  // dry. The static DSP registers below are still written from the model - they are what a listener hears
  // before the first command lands - and the stream's cues then agree with them.
  std::uint8_t streamRoutingMask = 0;
  if (options.writeEchoState && !sequence.snesEcho.present) {
    const ReverbToEchoResult converted = reverbToEcho(sequence, "ff6");
    if (converted.report.songUsedReverb) {
      echoConverted = true;
      convertedEcho = converted.echo;
      convertedEchoDiagnostics = converted.diagnostics;
    } else {
      convertedEchoDiagnostics.push_back(
          "echo: the model carries no S-DSP echo state and no PS1 reverb event, so the base "
          "snapshot's DSP block is kept (a dry song must not acquire an echo)");
    }
  }
  // A model that carries an S-DSP state (an FF6 snapshot capture or the ROM path's corpus defaults) is
  // NOT a PS1 source, and only THAT model's importer head carries the synthetic 0xEA prologue.
  const bool dropHeadReverbDepth = sequence.snesEcho.present;

  // 3. THE BYTECODE, and a check of it against the driver's own operand table before a byte is placed.
  DropTally drops;
  auto layout = layoutSong(sequence, tracksToWrite, options, probe.variant, probe.trackRegionAddr,
                            streamRoutingMask, dropHeadReverbDepth, drops);
  if (!layout.ok()) {
    return failed<SpcExportResult>(layout.error.code, layout.error.detail);
  }
  auto valid = validateEncodedSong(layout.value, probe.variant);
  if (!valid.ok()) {
    return failed<SpcExportResult>(valid.error.code, valid.error.detail);
  }

  // 4. CAPACITY. The base's song region is the only room the writer may use; beyond it are the snapshot's
  //    uploaded samples (FF6/CT: the `$FF` fill run before the sample data; BSGAME: the first used sample
  //    start in the S-DSP's own directory). The byte counts are in the error, because "does not fit" without
  //    them is not a report a user can act on.
  const std::uint16_t capacity = ff6SpcSongRegionCapacity(base, probe);
  if (layout.value.span > capacity) {
    return failed<SpcExportResult>(
        base::Code::EventLimit,
        "the encoded song needs " + std::to_string(layout.value.span) +
            " byte(s) of track region; the base snapshot's song region has " +
            std::to_string(capacity) + " byte(s) available (" +
            (bsgDriver ? std::string("from ARAM $") + hex16(probe.trackRegionAram) +
                             " to the first used sample start in the S-DSP directory, minus its own span " +
                             std::to_string(probe.span)
                       : std::string("its own span ") + std::to_string(probe.span) +
                             " plus the free `$FF` fill before the snapshot's sample data") +
            "). Nothing was written; this is the memory budget, and the writer never truncates a song to "
            "fit it.");
  }

  // 5. COPY THE BASE WHOLESALE, then replace only what the song owns. Every field of this object is
  //    the base's: PC, the SPC700 registers, the 64 KiB of ARAM, the 128 S-DSP registers and every
  //    container byte -- driver image, tables, sample directory, sample bank and zero page included.
  SpcSnapshot out = base;

  std::vector<std::uint8_t> region(layout.value.span, 0);
  for (std::size_t t = 0; t < layout.value.tracks.size(); ++t) {
    std::size_t at = layout.value.trackBase[t];
    for (const EmitItem& item : layout.value.tracks[t].items) {
      std::memcpy(region.data() + at, item.bytes.data(), item.length);
      at += item.length;
    }
  }
  if (!out.writeAramBlock(probe.trackRegionAram, region)) {
    return failed<SpcExportResult>(base::Code::CorruptHeader,
                                   "the encoded track region does not fit in ARAM");
  }

  // 6. THE V4 HEADER: D (unchanged -- it is the base's own track-region address, and the driver's
  //    relocation immediate is what pairs with it), E (D + the new span), the eight track pointers, and
  //    the header's SECOND pointer set. That set's meaning is NOT established (docs/49 section 14.5as
  //    measured it and refuted "the per-track loop point"), so it is MIRRORED rather than invented --
  //    which is what 75 of the 77 songs do.
  const std::uint16_t header = probe.headerAram;
  const std::uint16_t d = probe.trackRegionAddr;
  const std::uint16_t e = static_cast<std::uint16_t>((static_cast<std::uint32_t>(d) + layout.value.span) & 0xFFFFu);
  out.writeAramWord(header, d);
  out.writeAramWord(static_cast<std::uint16_t>(header + 2), e);
  for (int t = 0; t < kFf6TrackCount; ++t) {
    std::uint16_t pointer = e;  // a pointer equal to E is this format's NULL: an unused track
    if (t < tracksToWrite) {
      pointer = static_cast<std::uint16_t>(
          (static_cast<std::uint32_t>(d) + layout.value.trackBase[static_cast<std::size_t>(t)]) & 0xFFFFu);
    }
    out.writeAramWord(static_cast<std::uint16_t>(header + 4 + 2 * t), pointer);
    out.writeAramWord(static_cast<std::uint16_t>(header + 20 + 2 * t), pointer);
  }

  // 6b. THE SONG START: point the restored SPC700 at the BASE DRIVER's own song-reload routine (see the
  //     block comment above findV4SongStartLoader). The base's captured PC is where the dumper caught the
  //     driver in the BASE song's register-refresh loop; entering the reload half instead makes it clear
  //     the base song's active mask, copy the exported header's pointers into dp $02..$11, relocate them
  //     to the song's ARAM base, set each present voice's active bit and clear the per-track
  //     loop/LFO/tuning state before entering the main loop. Only the container's PC and the two start
  //     flags change; SP, the other captured registers, the stack and every driver/sample byte stay the
  //     base's (the reload routine resets SP itself, so - unlike FF4 - no captured caller is needed).
  out.setPc(songStart.value.entry);
  const Ff6StartStatePatch startPatch = forceV4StartPath(out, probe.variant);
  std::vector<std::string> startDiagnostics;
  {
    // THE REPORT'S PREFIX NAMES THE BASE'S DRIVER: "FF6 song start" is the long-standing wording the
    // ff6_spc_export gate reads (and stays byte-compatible with it); a CT or BSGAME base says which driver
    // it entered instead of pretending to be FF6's.
    const char* driverName = bsgDriver ? "BSGAME (V4, Radical Dreamers)"
                                       : (ctDriver ? "Chrono Trigger (V4-CT)" : "FF6");
    std::string startLine =
        std::string(driverName) + " song start: the driver's own song-reload routine is at ARAM $" +
        hex16(songStart.value.entry) + " (its sequence-init half is at $" + hex16(songStart.value.loader) +
        "). The exported container's SPC700 PC (SPC header offsets 0x25/0x26) is set to it, was $" +
        hex16(base.pc()) +
        ", so the driver clears its mid-song state and starts the exported song from tick 0 instead of "
        "resuming the base snapshot's runtime track cursors (dp $02+2t), active mask (dp " +
        (ctDriver || bsgDriver ? std::string("$53") : std::string("$52")) +
        ") and per-track state. The routine sets SP = $FF and jumps to the main loop, so no captured caller "
        "is needed; SP, the registers and the stack are left untouched.";
    if (startPatch.patched) startLine += " Start-path flags forced: " + startPatch.detail + ".";
    startDiagnostics.push_back(std::move(startLine));
  }

  // 7. THE CONTAINER FIELDS THE WRITER OWNS: the ID666 song title and the game field, when the caller
  //    supplied them. Everything else in the 256-byte header is the base's.
  if (!options.title.empty()) out.setTitle(options.title);

  // 8. THE S-DSP ECHO REGISTERS.
  //
  //    ROUTING (EON) IS THE ONE ECHO QUANTITY THE MODEL CARRIES: FF6's `$D4`/`$D5` are per-voice send
  //    bits, which the importer turns into `0xC2`/`0xC3`, so each written track's first echo cue sets
  //    that voice's bit and a track with no cue keeps the initial routing. The stream's own `$D4`/`$D5`
  //    commands then re-set the same bits at play time -- the static register is what a listener hears
  //    before the first command lands. For a PS1 source the initial routing is the CONVERTED EON mask
  //    (step 2b), so the static register and the stream's comparisons use the same state.
  //
  //    THE CHIP-GLOBAL PARAMETERS (EDL/EFB/EVOL/FIR/FLG) ARE NOT IN THE MODEL'S TRACK CUES. They come
  //    from `sequence.snesEcho` when its PROVENANCE IS EXACT -- a snapshot-derived state, whose source
  //    does not begin "FF6 converter:" -- and otherwise:
  //      * a model with NO S-DSP state is a PS1 source, and its own reverb is converted to FF6's
  //        measured hardcoded echo by `reverbToEcho` (step 2b; docs/87 section 4);
  //      * a state reconstructed from corpus defaults (the ROM path's converter) keeps the BASE
  //        SNAPSHOT'S DSP BLOCK, because those EFB/FIR defaults are not this song's. The echo-locales/
  //        Lead decision of 2026-10-18 is implemented literally here: "do not overwrite a snapshot's
  //        FIR with identity"; when no exact state exists, the user's snapshot IS the only exact echo
  //        this song has, and the report says so.
  const bool echoPresent = sequence.snesEcho.present;
  const bool echoIsExact =
      echoPresent && sequence.snesEcho.source.rfind("FF6 converter:", 0) != 0;
  bool echoFromModel = false;
  if (options.writeEchoState && echoIsExact) {
    const codec::akao::SnesEchoState& echo = sequence.snesEcho;
    out.setDsp(0x4D, echo.routingMask);                                       // EON
    out.setDsp(0x2C, static_cast<std::uint8_t>(echo.volume & 0x7F));          // EVOL left
    out.setDsp(0x3C, static_cast<std::uint8_t>(echo.volume & 0x7F));          // EVOL right
    out.setDsp(0x7D, static_cast<std::uint8_t>(echo.delay & 0x0F));           // EDL, 16 ms units
    out.setDsp(0x0D, static_cast<std::uint8_t>(echo.feedback & 0x7F));        // EFB
    for (std::size_t tap = 0; tap < echo.fir.size(); ++tap) {
      out.setDsp(static_cast<std::uint8_t>(0x0F + 0x10 * tap), echo.fir[tap]);  // FIR $0F..$7F
    }
    // FLG ($6C) bit 5 is the hardware's "echo write DISABLED" bit, so ENABLED clears it. The other
    // FLG bits (soft reset, mute, noise clock) are the base's and are preserved.
    std::uint8_t flg = out.dspReg(0x6C);
    flg = echo.enabled ? static_cast<std::uint8_t>(flg & ~0x20u)
                       : static_cast<std::uint8_t>(flg | 0x20u);
    out.setDsp(0x6C, flg);
    echoFromModel = true;
  }
  bool echoFromConversion = false;
  if (options.writeEchoState && echoConverted) {
    // THE PS1 REVERB -> FF6'S HARDCODED ECHO, computed in step 2b. The states are FF6's own measured
    // house echo: EDL 5, EFB 0x64, identity FIR (FF6 animates its filter, so a static identity is the
    // honest fallback and the conversion's diagnostics say so), EVOL from the model's loudest depth.
    const codec::akao::SnesEchoState& echo = convertedEcho;
    out.setDsp(0x4D, echo.routingMask);                                       // EON
    out.setDsp(0x2C, static_cast<std::uint8_t>(echo.volume & 0x7F));          // EVOL left
    out.setDsp(0x3C, static_cast<std::uint8_t>(echo.volume & 0x7F));          // EVOL right
    out.setDsp(0x7D, static_cast<std::uint8_t>(echo.delay & 0x0F));           // EDL, 16 ms units
    out.setDsp(0x0D, static_cast<std::uint8_t>(echo.feedback & 0x7F));        // EFB
    for (std::size_t tap = 0; tap < echo.fir.size(); ++tap) {
      out.setDsp(static_cast<std::uint8_t>(0x0F + 0x10 * tap), echo.fir[tap]);  // FIR $0F..$7F
    }
    std::uint8_t flg = out.dspReg(0x6C);
    flg = echo.enabled ? static_cast<std::uint8_t>(flg & ~0x20u)
                       : static_cast<std::uint8_t>(flg | 0x20u);
    out.setDsp(0x6C, flg);
    echoFromConversion = true;
  }

  // 9. THE WRITER CHECKS ITS OWN OUTPUT WITH ITS OWN READER before returning it. A snapshot the probe
  //    refuses is one the round-trip gate, the future .spc import and an emulator would all have to
  //    argue with; failing here names the defect at its source.
  {
    const Ff6AramProbe written = probeFf6SpcAram(out.aram());
    if (!written.isFf6) {
      return failed<SpcExportResult>(
          base::Code::CorruptHeader,
          "the encoder produced a snapshot its own reader refuses (" + written.reason +
              "); this is a defect in the writer and the file was not returned");
    }
  }

  // 10. THE RESULT: the bytes, the counts, and every loss by class.
  SpcExportResult result;
  result.spc = out.toBytes();
  if (!options.gameTitle.empty()) {
    // The ID666 game field at 0x4E, 32 bytes, NUL padded -- the same convention `setTitle` uses for the
    // song field. The container writer is the only code that owns header bytes besides `SpcSnapshot`.
    constexpr std::size_t kGameFieldOffset = 0x4E;
    constexpr std::size_t kGameFieldSize = 32;
    std::memset(result.spc.data() + kGameFieldOffset, 0, kGameFieldSize);
    const std::size_t count = std::min(options.gameTitle.size(), kGameFieldSize - 1);
    std::memcpy(result.spc.data() + kGameFieldOffset, options.gameTitle.data(), count);
  }

  int notesWritten = 0;
  int eventsWritten = 0;
  int droppedEvents = 0;
  int panSlidesBaked = 0;
  for (const TrackEncoding& track : layout.value.tracks) {
    notesWritten += track.notes;
    eventsWritten += static_cast<int>(track.items.size());
    droppedEvents += track.dropped;
    panSlidesBaked += track.panSlideSteps;
  }
  result.tracksWritten = tracksToWrite;
  result.notesWritten = notesWritten;
  result.eventsWritten = eventsWritten;
  // THE SONG-REGION BUDGET, measured on the base: what this song used and what the base can hold. The
  // export report prints them and the driver's `OutputReport` carries them to the export dialog; a song
  // that needed more was refused above with both numbers, never truncated.
  result.regionBytesUsed = static_cast<int>(layout.value.span);
  result.regionBytesAvailable = static_cast<int>(capacity);
  result.droppedTracks = droppedTracks;
  result.droppedEvents = droppedEvents;

  if (droppedTracks > 0) result.diagnostics.push_back(droppedTracksLine(droppedTracks));
  if (droppedEvents > 0) result.diagnostics.push_back(droppedEventsLine(droppedEvents));
  if (panSlidesBaked > 0) {
    // THE USER'S PAN RULING, COUNTED: FF6 has no pan-LFO command, so a model pan LFO is expanded into the
    // target driver's own `$C7 PanFade` at the model's event ticks. 3 bytes per step, and the count is
    // stated so the memory cost of baking (versus a native command) is visible in the report.
    result.diagnostics.push_back(
        std::to_string(panSlidesBaked) +
        " x a model pan LFO baked into this target's own $C7 PanFade chain (" +
        std::to_string(panSlidesBaked * 3) +
        " byte(s)): FF6 has no pan-LFO command, so the gesture is expanded into pan slides at the model's "
        "event ticks -- the user's 2026-10-20 pan ruling");
  }
  for (std::string& line : startDiagnostics) result.diagnostics.push_back(std::move(line));
  for (const auto& [what, count] : drops) {
    result.diagnostics.push_back(std::to_string(count) + " x " + what);
  }
  if (layout.value.crossTrackJumpsRedirected > 0) {
    result.diagnostics.push_back(
        std::to_string(layout.value.crossTrackJumpsRedirected) +
        " model Jump(s) whose destination leaves their own track were written as that track's own $F6 "
        "loop: FF6 addresses each track separately, and a destination in another track's bytes makes the "
        "driver read the neighbour's stream (measured 2026-10-19: 633 re-decoded notes against the 551 "
        "the sequencer plays)");
  }
  result.diagnostics.push_back(
      std::string(bsgDriver ? "BSGAME (V4, Radical Dreamers)"
                            : (ctDriver ? "CT (V4-CT)" : "FF6")) +
      " output: " + std::to_string(tracksToWrite) + " track(s), " + std::to_string(notesWritten) +
      " note(s), " + std::to_string(eventsWritten) +
      " V4 event(s) written into the base snapshot's song region at ARAM $" +
      hex16(probe.trackRegionAram) + " (used " + std::to_string(layout.value.span) + " of " +
      std::to_string(capacity) +
      " available byte(s), " +
      std::to_string(capacity == 0 ? 0 : (100 * static_cast<int>(layout.value.span)) / static_cast<int>(capacity)) +
      "%); the driver image, tables, sample bank and directory are the base's, byte for byte, and the "
      "container's SPC700 PC is redirected to the driver's own song-reload routine (SP and the other "
      "captured registers are the base's)");
  if (ctDriver || bsgDriver) {
    // PERCUSSION AND THE PER-SLOT TABLES, NAMED. A same-game CT or RD export keeps the base snapshot's own
    // kit table and tuning/envelope pages (the base IS this song's capture), so those ARE what the file runs
    // on; the counts make a silent kit or a lost envelope table visible rather than something the user has to
    // hear to discover.
    int percussionSections = 0;
    int drumNotes = 0;
    for (const TrackEncoding& track : layout.value.tracks) {
      percussionSections += track.percussionSections;
      drumNotes += track.drumNotes;
    }
    const std::string variantLabel = bsgDriver ? "BSGAME" : "CT";
    if (drumNotes > 0) {
      result.diagnostics.push_back(
          std::to_string(drumNotes) + " drum note(s) written inside " + std::to_string(percussionSections) +
          " x $FB/$FC percussion section(s): the model's kit programs (64+drum index) are NOT written as "
          "$DC (that operand is an S-DSP SRCN slot, not a bank row); the driver's own kit table (" +
          (bsgDriver ? std::string("not located for BSGAME, VGMTrans' KEY_BIAS model; the base snapshot's "
                                   "table fields are kept byte for byte")
                     : std::string("ARAM $F120")) +
          ") supplies each entry's sample, key and pan");
    } else {
      result.diagnostics.push_back(
          "the model sounds no " + variantLabel +
          " percussion kit (no program 64+drum index reaches a note), so no $FB/$FC section was written; "
          "the base's kit table is kept unchanged");
    }
    char tablesLine[640];
    std::snprintf(tablesLine, sizeof tablesLine,
                  bsgDriver ? "BSGAME per-slot tables kept from the base snapshot: tuning page ARAM $%04X, "
                              "envelope page ARAM $%04X (the RD driver's instrument loader names both at "
                              "loader $1D33), and the DIR page DSP $5D -> ARAM $%04X; the sample slots the "
                              "written programs address are the base's directory, unchanged. This is the "
                              "driver's real data for a same-game export; the writer does not re-emit an "
                              "approximation of it."
                            : "CT per-program tables kept from the base snapshot: tuning page ARAM $%04X, "
                              "envelope page ARAM $%04X (the driver's own instrument loader names both), "
                              "and the twelve-entry $F120 kit; the DIR/sample slots the written programs "
                              "address are the base's directory, unchanged. This is the driver's real data "
                              "for a same-game export; the writer does not re-emit an approximation of it.",
                  static_cast<unsigned>(probe.tuningTableAram), static_cast<unsigned>(probe.adsrTableAram),
                  static_cast<unsigned>(static_cast<std::uint32_t>(base.dsp()[0x5D]) << 8));
    result.diagnostics.push_back(tablesLine);
    if (options.baseIsSuppliedReference) {
      // THE ONE CASE THE SENTENCE ABOVE WOULD OVERSTATE: the base is 8Cetra's own supplied reference
      // snapshot, which is ANOTHER song of the game. Its tuning/envelope pages and kit are that capture's,
      // so a program whose envelope differs would take the base song's pair. Named, not hidden.
      result.diagnostics.push_back(
          std::string(bsgDriver
                          ? "BSGAME note: the driver base is 8Cetra's SUPPLIED RD reference snapshot (a "
                            "different song). Its per-slot tuning/envelope pages and perf state are that "
                            "capture's; this export does not rewrite them. Open the song from its own RD "
                            "`.spc` to export against its own driver state."
                          : "CT note: the driver base is 8Cetra's SUPPLIED CT reference snapshot (a "
                            "different song, the one with the largest usable song region). Its per-program "
                            "pairs and percussion kit are that capture's; this export does not rewrite them "
                            "(the model's own bank rows are the truthful source and the per-slot table write "
                            "is not implemented yet). Open the song from its own CT `.spc` to export against "
                            "its own driver state."));
    }
    if (bsgDriver) {
      // THE ONE WRITE-LOSS THE BSGAME MODEL FORCES, named. rd-ff7's converter carries the driver's two
      // volume cells ($C4 and the per-track $F4 VolumeAlt) as ONE model 0xA8 Expression whose operand is
      // their product, because the FF7 model has one volume lane; the writer re-emits that product through
      // the driver's `$C4` cell and NEVER emits `$F4` (with the alt cell at unity that would multiply by
      // the alt value a second time). The audible level is exact; the per-cell SPLIT is the unrecoverable
      // part, and a model 0xA3 master-volume event is dropped with the same name.
      result.diagnostics.push_back(
          "BSGAME volume: the model carries the driver's $C4 volume and per-track $F4 VolumeAlt cells as "
          "one combined expression value per change; the writer emits that product through the track's "
          "$C4 command and never re-emits $F4 (a second multiplication). The two multiplicative cells "
          "cannot be separated from their product, so the per-cell split is the one volume fact the model "
          "does not preserve -- the audible level is exact; a model 0xA3 master-volume event has no BSGAME "
          "command and is dropped with a named tally");
    }
  }
  result.diagnostics.push_back(
      ctDriver
          ? "the CT stream contains no $FC CpuControlledJump (that is FF6's meaning): CT's $FB/$FC are "
            "PercussionOn/PercussionOff, which this writer emits around kit notes when the model sounds the "
            "percussion kit (docs/94 §2.2/§6B)"
          : (bsgDriver
                 ? "the BSGAME stream contains no $FC CpuControlledJump (that is FF6's meaning): BSGAME's "
                   "$FB/$FC are PercussionOn/PercussionOff, which this writer emits around kit notes when the "
                   "model sounds the percussion kit; BSGAME's own CPU-controlled commands ($F9/$FA/$FD/$FE) "
                   "are never emitted, and the corpus contains none of them"
                 : "the V4 stream never contains $FC CpuControlledJump: its destination is a bit the game CPU "
                   "writes, not the file (docs/51)"));
  // WHAT LOOP/JUMP MACHINERY WAS WRITTEN, named so an FF7->FF6 conversion says how it carried the
  // source's loops rather than leaving the user to guess (the user's 2026-10-18 conversion request).
  {
    int countedLoops = 0;
    int backEdges = 0;
    int jumps = 0;
    int loopBreaks = 0;
    for (const TrackEncoding& track : layout.value.tracks) {
      countedLoops += track.countedLoopsWritten;
      backEdges += track.backEdgesWritten;
      jumps += track.jumpsWritten;
      loopBreaks += track.loopBreaksWritten;
    }
    if (countedLoops > 0) {
      result.diagnostics.push_back(std::to_string(countedLoops) +
                                   " x a counted loop written as $E2 count + $E3 (the body plays the "
                                   "model's passes; state neutralised at the body's head)");
    }
    if (backEdges > 0) {
      result.diagnostics.push_back(std::to_string(backEdges) +
                                   " x an FF6-style LoopStart/LoopAgain pair written as an $F6 "
                                   "back-edge to the loop start");
    }
    if (jumps > 0) {
      result.diagnostics.push_back(std::to_string(jumps) +
                                   " x an unconditional Jump (0xEE) written as $F6 Goto -- the "
                                   "FF7-shaped model's own loop");
    }
    if (loopBreaks > 0) {
      result.diagnostics.push_back(std::to_string(loopBreaks) +
                                   " x a loop branch/break written as $F5 (count + destination)");
    }
    if (countedLoops + backEdges + jumps + loopBreaks == 0) {
      result.diagnostics.push_back(
          "the model names no loop or branch: the written tracks play once and end with the variant's own "
          "end byte ($EB for FF6/CT, $EC for BSGAME)");
    } else {
      // NAME THE V4 OPCODES THE LOOPS USED. V4 (FF6) spells its control flow `$E2 n` LoopStart,
      // `$E3` LoopEnd, `$F6 u16` Goto, `$F5 count,u16` LoopBreak and `$EB`/`$EC` End (docs/49 section 4);
      // FF4 (V1) spells the same three ideas `$E0`, `$F0`, `$F1`. An FF6 stream therefore loops with
      // `$F6`/`$E2`/`$E3`/`$F5` bytes and never with FF4's, and the in-track back-edge is the object a
      // .spc player hears wrap (Mesen: the exported file's eight pointers return to the loop point).
      result.diagnostics.push_back(
          "V4 loop/branch opcodes written: $E2/$E3 (counted LoopStart/LoopEnd), $F6 (Goto - the "
          "in-track back-edge that carries the model's loop), $F5 (LoopBreak); V4's loop vocabulary is "
          "these, not FF4's $E0/$F0/$F1, and EACH of FF6's driver, Chrono Trigger's rearranged V4-CT and "
          "Radical Dreamers' V4-BSGAME spells them the same way (their command-length tables differ only on "
          "the rows each minor version redefines). The start routine this "
          "writer redirects to runs each loop from the exported header, so the loop is heard from the "
          "file's own bytes");
    }
  }
  if (echoFromModel) {
    result.diagnostics.push_back(
        "DSP echo: EON/EVOL/EDL/EFB/FIR/FLG written from sequence.snesEcho (source: " +
        sequence.snesEcho.source + ")");
  } else if (echoFromConversion) {
    for (const std::string& line : convertedEchoDiagnostics) result.diagnostics.push_back(line);
    result.diagnostics.push_back(
        "DSP echo: EON/EVOL/EDL/EFB/FIR/FLG written from the PS1 REVERB CONVERSION (EON " +
        std::to_string(static_cast<unsigned>(convertedEcho.routingMask)) + ", EVOL " +
        std::to_string(static_cast<unsigned>(convertedEcho.volume)) + ", EDL " +
        std::to_string(static_cast<unsigned>(convertedEcho.delay)) + " x 16 ms, EFB " +
        std::to_string(static_cast<unsigned>(convertedEcho.feedback)) +
        ", eight FIR taps, FLG bit 5 " + (convertedEcho.enabled ? std::string("cleared")
                                                              : std::string("set")) +
        "); the model is a PlayStation source (no S-DSP state of its own), so FF6's measured hardcoded "
        "echo replaces the base snapshot's unrelated registers (docs/50 sections 9.2-9.3, docs/87 "
        "section 4)");
  } else if (echoPresent && options.writeEchoState) {
    result.diagnostics.push_back(
        "echo: the model's state is corpus defaults (source: " + sequence.snesEcho.source +
        "); the base snapshot's DSP block is kept, which is the only exact echo available for this "
        "song -- a snapshot's FIR is never overwritten with the identity filter");
  } else if (echoPresent) {
    result.diagnostics.push_back(
        "echo: options.writeEchoState is false, so the base snapshot's DSP block (including its echo "
        "registers) is kept untouched");
  } else if (options.writeEchoState) {
    for (const std::string& line : convertedEchoDiagnostics) result.diagnostics.push_back(line);
  } else {
    result.diagnostics.push_back(
        "DSP echo: the model carries no usable SnesEchoState and writeEchoState is false; the base "
        "snapshot's DSP block is kept unchanged");
  }

  base::Result<SpcExportResult> done;
  done.value = std::move(result);
  return done;
}

}  // namespace akseq::codec::snes

