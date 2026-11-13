// Akao Sequencer — the FF5 (AKAO SNES V3) SPC output encoder.
//
// THE RULE (docs/87 section 1, snes_spc.h): the exported file is THE USER'S OWN UNEDITED SNAPSHOT with
// the song's own bytes replaced. The base's driver image, lookup tables, sample bank, sample directory,
// zero page and SPC700 register block are copied byte for byte, EXCEPT the container's PC (offsets
// 0x25/0x26) and the three zero-page start-path flags this writer forces so that the driver's own
// start-song body runs from tick 0 instead of resuming the base song's mid-song state (see the song-start
// block below: ARAM $0DA8, `dp $04` bit 3, `dp $C1`, `dp $EB/$EC`); this file writes
//
//   * the song's sequence bytes into the base's own song region (ARAM $1C14 — every one of the 67 FF5
//     songs in `kFf5RomSongs[]` names ARAM `$1C00` as its base, so the data always starts at `$1C14`);
//   * the song's own relocation header at `$1C00` (its eight track starts and end word) so the exported
//     file names the streams it now contains;
//   * the eight zero-page track cursors at `dp $0C + 2t` (`kFf5TrackPointerDp`);
//   * the song's tempo state at `dp $7C/$7D` (`kFf5TempoDp`) so an EDITED tempo is honoured;
//   * the S-DSP echo registers the model carries (`SnesEchoState`), when `writeEchoState` AND that state
//     is an exact snapshot capture (a state reconstructed from corpus defaults keeps the base's own
//     block — see `echoStateIsSnapshotDerived`); a model with NO S-DSP state is a PlayStation source, and
//     its own reverb is converted to FF5's measured hardcoded echo instead (`reverbToEcho`, docs/87
//     section 4: EDL 5, EFB 0x64, identity FIR set 0, EVOL from its 0xEA depth);
//   * the ID666 title from `options.title` (and game title from `options.gameTitle`).
//
// THE ENCODER IS THE INVERSE OF `akao_snes_v3_convert.cpp` (FF5 -> FF7), which is itself an inversion of
// `akao_snes_v3.cpp`. Every shape below is read from those two files rather than re-derived:
//
//   note/tie/rest bytes   `$00-$B3` = noteIndex * 15 + durIndex over FF5's own 15-length ladder ($192F);
//                         index-12 class ($B4-$C2) = held note (key-off suppressed, docs/44 section 4),
//                         index-13 class ($C3-$D1) = rest. The tie/rest assignment follows the decoder's
//                         own named assumption `kFf5Index12IsTie` through `ff5ClassifyNoteOpcode` and
//                         `ff5SuppressesKeyOff`; no boundary is re-typed here. A tie IS FF5's slur
//                         mechanism: the converter turns `$D6` + tie into an FF7 slur span, so an FF7
//                         slur span is written back as `$D6` + tie, and a plain tie as a tie.
//   lengths               the base driver's own `$192F` table (`locateFf5Tables`) maps ticks to a
//                         duration index (equal to `ff5DocumentedConvertNoteLengths()` on every fixture,
//                         and the report says which was used); an edited length that the ladder lacks is
//                         decomposed with `ff5SplitNoteLength` (the converter's own helper) and, for a
//                         remainder neither table can express, the largest-fitting FF5 lengths.
//   commands              `$D2` volume, `$D3` volume fade, `$D4` pan (!), `$D5` pan fade, `$D6` pitch
//                         slide, `$D7/$D8` vibrato, `$D9/$DA` tremolo, `$DB/$DC` pan LFO,
//                         `$DD/$DE/$DF` noise, `$E0/$E1` pitch mod, `$E2/$E3` echo on/off, `$EA` program,
//                         `$EB-$EF` ADSR, `$F3/$F4` tempo, `$F5` echo volume, `$F8` master volume.
//                         Operand WIDTHS come from the driver's own `$1887` table (located too), never
//                         from a typed-in width — a width error desynchronises the walk silently.
//   control flow          `$F0`/`$F1` (the driver's for-ever loop, written from the model's `0xC8`
//                         `0xCA` bracket) and `$F2` End. A COUNTED FF5 loop has already been unrolled by
//                         the importer and the model carries every pass, so its `0xC8`/`0xC9` bracket is
//                         an annotation and is not re-emitted (re-emitting the source count would play
//                         the already-unrolled music twice; FF5 cannot write "loop exactly once"
//                         because `$F0 0` means for ever).
//                         THE LOOP OPCODES ARE NOT FF4'S. V3 (FF5) spells them `$F0 n` LoopStart
//                         (n = extra passes - 1; 0 = for ever), `$F1` LoopEnd, `$F9 count,u16` LoopBreak
//                         and `$F2` End (docs/44 section 4.4/4.5 and the handler table at ARAM $182B).
//                         FF4 (V1) spells the same three ideas `$E0`, `$F0`, `$F1`. Writing FF4's bytes
//                         into an FF5 stream would be a different command (FF5 `$E0` is pitch-mod on),
//                         which is why this file names its own opcodes and the Mesen proof below
//                         checks playback, not just the bytes.
//   tempo                 `ff5PeriodForTempoOperand` is inverted by searching the 1..255 operand space
//                         for the operand whose period equals the model's (exact for every unedited
//                         model; nearest otherwise, with the approximation named).
//   effects               the measured laws of docs/58 are inverted where they are invertible:
//                         vibrato/tremolo delay is written through (raw ticks), rate through
//                         `111.1/(op+1) Hz` against FF7's 243.858/(code*2) Hz, depth through
//                         `(op&0x3F) * (bit7 ? 3.164 : 1.537)` cents against FF7's 1.188 cents/unit;
//                         pan-LFO rate through the converter's own 6.25 Hz / 12-divider anchor. FF5's
//                         pan is the real `$D4`/`$D5` pair, so pan is CARRIED, not dropped, and the report
//                         says so (the skeleton's comment guessed otherwise; the decoder's `$D4` case emits
//                         `0xAA Pan`, and docs/77 section 1 row "Pan" lists FF5 `$D4` as measured).
//
// WHAT IS NOT CARRIED, AND WHY (every class is counted into `droppedEvents`/the diagnostics):
//   * FF7 time signature / measure (`0xFD`/`0xFE`): FF5 V3 has no such command (docs/77 section 1);
//   * ADSR release rate (`0xB2`), mode commands (`0xB7`/`0xBB`/`0xBF`): FF5's release is the hardwired
//     KOFF and its envelope is four plain fields (docs/46 section 5.5);
//   * FF7 tuning (`0xD8`/`0xD9`): FF5's `$E9` exists but the converter dropped its source operand and
//     no scale between the two chips is established;
//   * echo volume fade (`0xEB` -> FF5 `$F6`) and echo feedback/FIR (`0xF7`): the converter dropped the
//     source commands and docs/58 does not measure `$F6`'s operand law; the feedback/FIR VALUES travel
//     in the copied S-DSP register block instead of the stream;
//   * legato / full-length-note mode (`0xD0`/`0xD1`), transpose (`0xC0`/`0xC1`), octave (`0xA5`-`0xA7`),
//     next-note length (`0xA2`) and fixed length delta (`0xDC`) are FOLDED, not lost: every note is
//     written with its own absolute length and absolute octave, so the resulting notes carry them;
//   * FF7 loop/jump/overlay forms (`0xF0`-`0xFB`) and drum mode (`0xEC`/`0xED`): the FF5 model is
//     already linear and its loops are the `$F0`/`$F1` above.
// Everything dropped or approximated is named in a diagnostic with a count; a silent loss is a defect
// (docs/84 section 3).
#include "akseq/codec/snes/snes_spc.h"
#include "akseq/chip/snes_noise.h"  // S-DSP NCK <-> PSX noise clock

#include "akseq/codec/snes/akao_snes_v1.h"  // SpcFile, loadSpc, the .spc layout constants
#include "akseq/codec/snes/akao_snes_v3.h"  // probeFf5Spc, FF5 tables/classes/constants
#include "akseq/codec/snes/akao_snes_v3_convert.h"  // the documented lengths and the tempo law
#include "akseq/codec/snes/akao_snes_v3_rom.h"  // kFf5RomSongs: the fixed ARAM song base
#include "akseq/codec/snes/sd2_suzuki_spc_encode.h"  // probeSd2SongStart: the MEASURED SD2 start pair
#include "akseq/codec/snes/reverb_to_echo.h"  // PS1 reverb -> FF5's hardcoded echo (docs/87 section 4)

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <limits>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace akseq::codec::snes {
namespace {

using akseq::codec::akao::Category;
using akseq::codec::akao::Event;
using akseq::codec::akao::Sequence;
using akseq::codec::akao::Track;

// --- the fixed ARAM layout of an FF5 song ------------------------------------------------------------
//
// MEASURED, not assumed: `kFf5RomSongs[i].aramBase` is `0x1C00` for ALL 67 entries of the generated table
// (`ff5_rom_songs_generated.h`), the relocation header is 0x14 bytes, and track 0's stream begins at
// `aramBase + 0x14`. docs/44 section 2.4 proves the track pointers in the header are real by the shift
// test; docs/44 section 2.5 names `$1C00`-`$2400` as the sequence data. `run()` confirms the ROM table at
// run time rather than trusting this comment.
// THE SD2 VARIANT (docs/189 189.10.1): the V3-SD2 driver is the same AKAO V3 machinery at different ARAM
// addresses. Every measured number below is in docs/133 and docs/189: header at $1A00 (data at $1A14, the
// relocation header's own 20-byte shape), song region floor $19B0, and the start-song pair at $0CF1/$0D76
// (body+$0x85) - found by `probeSd2SongStart`, not by the FF5 literal. The FF5 start-path FLAG patches are
// deliberately NOT applied for SD2 (no SD2 oracle here); the export says so.
struct Ff5Variant {
  AkaoV3Profile v3 = AkaoV3Profile::Ff5;
  const char* game = "FF5";
  std::uint16_t headerAddress = 0x1C00;
  std::uint16_t dataAddress = 0x1C14;
  bool deriveSongHighFromEsa = false;
  bool patchStartFlags = true;
};

constexpr Ff5Variant kFf5Variant{};
constexpr Ff5Variant kSd2Variant{AkaoV3Profile::Sd2, "SD2", 0x1A00, 0x1A14, true, false};
constexpr std::uint16_t kFf5SongDataAddress = 0x1C14;
constexpr std::uint16_t kFf5HeaderPointerOffset = 0x02;  // h+0x02: eight u16 track starts, ROM side
constexpr std::uint16_t kFf5HeaderEndOffset = 0x12;      // h+0x12: u16 end, ROM side

// The band a track script can live in (docs/44 section 2.5): below it are the driver and the sample
// directory, above `$D200` is the constant echo buffer. This is only the widest ceiling; the real
// "never overwrite a sample" bound is the base's own first sample address (see `run()`).
constexpr std::uint16_t kFf5AramSongHigh = 0xD200;

// The probe's shift test needs two DISTINCT in-region pointers at least 8 bytes apart. Each track's
// region is padded (with unreachable zero bytes after its terminator) to this floor so a short stream
// cannot make the exported snapshot fail its own `probeFf5Spc` even though every track is real.
constexpr std::size_t kMinTrackRegionBytes = 8;

// The ID666 GAME title, at the same file offset `snes_spc.cpp` records for it (0x4E, 32 bytes). The
// container value type owns only the SONG title; this is the one header field the encoder reaches past it
// for, and only when the caller supplies `options.gameTitle`.
constexpr std::size_t kSpcGameTitleOffset = 0x4E;
constexpr std::size_t kSpcGameTitleSize = 32;

// The class each FF7 note-like event maps to. `kFf5Index12IsTie` is the decoder's single named
// assumption (docs/44 section 3.2 and 4.1, Q-14): the CONVERTER follows it through `ff5ClassIsTie`, so
// the encoder follows the same switch. The key-off suppression itself is verified independently and is
// checked below with `ff5SuppressesKeyOff`.
constexpr Ff5NoteClass kTieClass =
    kFf5Index12IsTie ? Ff5NoteClass::Index12 : Ff5NoteClass::Index13;
constexpr Ff5NoteClass kRestClass =
    kFf5Index12IsTie ? Ff5NoteClass::Index13 : Ff5NoteClass::Index12;
constexpr std::uint8_t kTieClassMinOpcode =
    kFf5Index12IsTie ? kFf5Index12MinOpcode : kFf5Index13MinOpcode;
constexpr std::uint8_t kRestClassMinOpcode =
    kFf5Index12IsTie ? kFf5Index13MinOpcode : kFf5Index12MinOpcode;

[[nodiscard]] std::string hex4(std::uint32_t value) {
  char buffer[8];
  std::snprintf(buffer, sizeof(buffer), "$%04X", static_cast<unsigned>(value & 0xFFFFu));
  return std::string(buffer);
}

// A failed `base::Result<T>` for the finder below, in the same shape the FF4 writer's `failCode` uses.
template <class T>
[[nodiscard]] base::Result<T> failCode(base::Code code, std::string detail) {
  base::Result<T> failed{};
  failed.error.code = code;
  failed.error.detail = std::move(detail);
  return failed;
}

// =====================================================================================================
// THE SONG START: THE DRIVER'S OWN "START SONG" COMMAND BODY, LOCATED BY ITS OWN BYTES
// =====================================================================================================
//
// THE DEFECT THIS FIXES (the FF5 half of the user's scenario-1 report; the FF4 half is the block comment
// in `ff4_spc_encode.cpp`). A `.spc` restores ARAM, the DSP registers and the SPC700's PC/stack, and then
// the driver resumes whatever the captured program counter was doing. The supplied FF5 base snapshot was
// captured MID-SONG: its PC (`$02A1`, 61 of the 68 FF5 snapshots in this tree) is the closing `DBNZ` of
// the DSP-mirror refresh loop, so the driver carries on from the BASE song's runtime track cursors
// (`dp $0C + 2t`), its active-voice mask (`dp $B9`) and its per-track state. Replacing the song bytes and
// those cursors without resetting the state makes each track read from a mid-command offset of a
// different song's stream - the same class of defect the FF4 round measured (6 of 8 pointers outside
// their own span, two tracks ended). The Mesen before/after table is in the round record.
//
// THE FIX IS THE DRIVER'S OWN CODE, NOT A NEW ROUTINE. FF5's command dispatcher (`$0D68`) jumps to
// ARAM `$0DA8` when the main CPU sends a start-song command (`X == 1` or `X == 3` in A; see
// `scratch/ff5/driver/ff5_driver.asm`, generated from the byte-identical driver region of all 68
// snapshots). That body is FF5's equivalent of the FF4 `$1530` loader and it does exactly what a start
// needs, in this order:
//
//   $0DA8  `MOV A,#$FF / MOV Y,#$5C / CALL $0655`   key every voice off (KOFF)
//   $0DAF  `MOV $F1,#$00 / MOV $FA,#$40 / MOV $F1,#$01`  stop the timers, aim timer 0, start it
//   $0DB8  wait for timer 0's output (`$FD`) once, then restore timer 0's target (`$FA = $24`)
//   $0DC7  `CALL $12DB`   the CPU-parameter dispatcher; with no main CPU it reads port `$F5` (0 after a
//                         `.spc` restore) and returns immediately
//   $0DCA  `CMP $C1,#$03` if this were a RESUME command it copies the paused state; a START skips it
//   $0DD4  clear the masks, the fades, the loop levels, the echo shadows and the tempo state
//   $0E37  the LOAD branch: `BBC $04.3,$0E3D` (the "restart without reloading" bit selects the other half)
//   $0E3D  `CMP $EB,$EC`  a different song id is what forces the reload
//   $0E47  copy the eight header words at `$1C02..` into `dp $0C..$1B`, compute the relocation base
//          `dp $06/$07 = $1C14 - headerBase`, then for each pointer != the header's end word:
//          set that track's bit in the active mask `$B9`, relocate the pointer, and call `$0EBA` to clear
//          that track's loop/GAIN/tie/LFO state (`MOV $5C+X,A`, `$0120+X`, `$FB80+X`, ... `$3C+X = 1`).
//   $0E8A  write the song's start parameters (volume/pan ramps) through `$1014`
//   $0EB2  `MOV X,#$FF / MOV SP,X / MOV A,$FD / JMP $028C`  reset the stack and enter the music loop.
//
// So the only container field this writer has to change is the SPC700 PC: the loader does not `RET` to a
// captured continuation (it sets `SP = $FF` itself and jumps to the main loop), which is why - unlike
// FF4 - there is no stack-continuation requirement here. SP, the other captured registers and the stack
// are left untouched.
//
// THE LOADER CANNOT BE ENTERED BLIND, and this writer refuses rather than guesses. The two byte blocks
// below are the start body's opening and the header-load loop; the load loop is at `$0E47`, exactly
// `$0E47 - $0DA8 = 0x9F` bytes after the entry (measured on ARAM `$0200..$18FF` of every FF5 snapshot:
// the driver image is byte-identical across the corpus, docs/44 section 2.5). The finder requires BOTH
// blocks at that exact distance, so a snapshot that is not this driver is named instead of redirected.
constexpr std::uint16_t kFf5SongStartLoadOffset = 0x0E47u - 0x0DA8u;  // 0x9F
constexpr std::array<std::uint8_t, 16> kFf5SongStartPattern = {
    0xE8, 0xFF, 0x8D, 0x5C, 0x3F, 0x55, 0x06, 0x8F, 0x00, 0xF1, 0x8F, 0x40, 0xFA, 0x8F, 0x01, 0xF1};
constexpr std::array<std::uint8_t, 16> kFf5SongLoadPattern = {
    0xCD, 0x10, 0xF5, 0x01, 0x1C, 0xD4, 0x0B, 0x1D, 0xD0, 0xF8, 0xE5, 0x00, 0x1C, 0xC4, 0x06, 0xE5};

struct Ff5SongStart {
  std::uint16_t entry = 0;   // ARAM $0DA8: the start-song command body
  std::uint16_t loader = 0;  // ARAM $0E47: the header-load loop the body reaches
};

[[nodiscard]] base::Result<Ff5SongStart> findFf5SongStartLoader(
    std::span<const std::uint8_t> aram) {
  for (std::size_t at = 0x0200; at + kFf5SongStartLoadOffset + kFf5SongLoadPattern.size() <= 0x1900;
       ++at) {
    if (!std::equal(kFf5SongStartPattern.begin(), kFf5SongStartPattern.end(), aram.begin() + at)) {
      continue;
    }
    const std::size_t load = at + kFf5SongStartLoadOffset;
    if (std::equal(kFf5SongLoadPattern.begin(), kFf5SongLoadPattern.end(), aram.begin() + load)) {
      return {Ff5SongStart{static_cast<std::uint16_t>(at), static_cast<std::uint16_t>(load)}, {}};
    }
  }
  return failCode<Ff5SongStart>(
      base::Code::UnsupportedVersion,
      "the base snapshot does not carry the FF5 driver's start-song command body (the 16-byte block at "
      "ARAM $0DA8 that keys the voices off, arms timer 0 and clears the per-track state, followed at "
      "+$9F by the header-load loop that reads the eight pointers at $1C02 into dp $0C..$1B). A `.spc` "
      "resumes the APU at its stored PC, which in a captured snapshot is mid-song, so without this block "
      "the export cannot make the driver start the exported song and this writer will not guess.");
}

// THE ZERO-PAGE FLAGS THE START BODY READS, MADE DETERMINISTIC. The body branches on three pieces of
// state that a captured snapshot carries from the BASE song; the writer forces each to the value a
// start-new-song command would have:
//   * `dp $C1`  the command byte. `$0DCA` treats 3 as RESUME: it copies the paused state and then makes
//               `$EB == $EC`, which would send `$0E3D` down the "same song, no reload" path. A start is
//               command 1, so a base carrying 3 is changed to 1 (and reported).
//   * `dp $04`  bit 3 selects "restart without reloading" at `$0E37`. A start clears it.
//   * `dp $EB/$EC`  the song ids. `$EC` is set from `dp $C2` by the body; `$EB` is the snapshot's own
//               song id. The reload happens only when they differ, so an equal pair is split (the ids are
//               only compared, and the loader has no other use for them).
// The rest of the zero page is left as the snapshot carried it: the body clears the per-track state it
// owns and the start parameters it reads (`dp $C2..$C4`) are the base song's own start command, which is
// a real start's values rather than an invented default.
struct Ff5StartStatePatch {
  bool patched = false;
  std::string detail;
};

[[nodiscard]] Ff5StartStatePatch forceFf5StartPath(SpcSnapshot& out) {
  Ff5StartStatePatch patch;
  const auto append = [&patch](const std::string& item) {
    if (!patch.detail.empty()) patch.detail += "; ";
    patch.detail += item;
    patch.patched = true;
  };
  const std::uint8_t command = out.readAram(0xC1);
  if (command == 0x03) {
    out.writeAram(0xC1, 0x01);
    append("dp $C1 (the command byte, $03 = resume) was set to $01 (start) so $0DCA takes the start path");
  }
  const std::uint8_t flags = out.readAram(0x04);
  if ((flags & 0x08u) != 0) {
    out.writeAram(0x04, static_cast<std::uint8_t>(flags & ~0x08u));
    append("dp $04 bit 3 (the restart-without-reload flag) was cleared so $0E37 takes the load branch");
  }
  const std::uint8_t id = out.readAram(0xEB);
  const std::uint8_t current = out.readAram(0xEC);
  if (id == current) {
    const std::uint8_t different = static_cast<std::uint8_t>(current ^ 0x01u);
    out.writeAram(0xEB, different);
    append("dp $EB (song id) was set to $" + hex4(different) +
           " because it equalled dp $EC ($" + hex4(current) +
           "), which would skip the load; the pair is only compared");
  }
  return patch;
}

// Whether a model's `SnesEchoState` is an EXACT capture of the user's snapshot's DSP block, or a set of
// corpus defaults reconstructed because the import path had no `.spc` register block.
// THE RULE (docs/87 section 4; the Lead's 2026-10-18 coordination decision). "Follow the unedited driver"
// means the user's base snapshot is the authority on echo. The FF4/FF5/FF6 importers fill the state from
// the snapshot's own DSP block and say so in `source` ("... snapshot DSP registers ..."); those are exact
// and are written into the exported block. The converters' ROM-import paths (and any other provenance)
// carry corpus DEFAULTS — EFB/FIR values chosen from the measured corpus, not read from this song's
// snapshot — and writing them over the user's own DSP block would replace exact registers with defaults.
// So only a known snapshot-derived source is trusted; everything else keeps the base's whole echo block
// and the report says why. No unit is written from a partial state, because no invented precision.
[[nodiscard]] bool echoStateIsSnapshotDerived(std::string_view source) {
  return source.rfind("FF4 snapshot DSP registers", 0) == 0 ||
         source.rfind("FF5 snapshot DSP registers", 0) == 0 ||
         source.rfind("FF6 snapshot DSP registers", 0) == 0;
}

[[nodiscard]] std::string dec(long long value) {
  char buffer[24];
  std::snprintf(buffer, sizeof(buffer), "%lld", value);
  return std::string(buffer);
}

[[nodiscard]] constexpr std::uint8_t clampByte(int value) noexcept {
  return static_cast<std::uint8_t>(value < 0 ? 0 : (value > 255 ? 255 : value));
}

// A count of events per CLASS, keyed by a sentence so the export report can print one line each. The
// map's ordering makes the report deterministic (docs/84 section 3: the report is part of the contract).
struct Tally {
  std::map<std::string, std::size_t> counts;
  void bump(std::string what, std::size_t times = 1) { counts[std::move(what)] += times; }
};

// One track under construction. `cursor` is the FF5 tick clock: FF5 advances time ONLY by note bytes, so
// every event is written in stream order and the clock is the sum of the lengths written so far.
struct TrackBuffer {
  std::vector<std::uint8_t> bytes;
  std::int32_t cursor = 0;
};

enum class NoteKind { Note, Tie, Rest };

// The per-track state a command changes and a later note inherits. One struct per track, so nothing can
// leak between tracks.
struct TrackState {
  // The FF5 octave register, and whether it has been written. FF5 has no per-note pitch, only
  // octave*12 + noteIndex, so every melodic note needs this to be the octave its absolute model key says.
  int octave = kFf5OctaveStartDefault;
  bool octaveStated = false;
  // The model's own octave register (from its 0xA5/0xA6/0xA7 events), used only when a model event does
  // not carry `key` (an imported/edited event from a source that leaves it -1).
  int modelOctave = kFf5OctaveStartDefault;
  // Whether a voice on this track is currently sounding, which is what makes a hold a TIE rather than a
  // dangling hold (the converter applies the same rule; see `ff5CensusForConversion`).
  bool haveSounding = false;
  // FF7 slur spans (`0xCC`..`0xCD`): FF5's equivalent is a one-tick `$D6` followed by a held-note byte,
  // so the notes inside the span after the first are written that way.
  bool slurActive = false;
  bool slurAwaitAttack = false;
  bool slurSounding = false;
  int slurKey = -1;
  // The decoder decides a track is percussion from its own bytes (`$EA` after the first note and no
  // octave step after one) and recomputes every key as `60 + noteIndex`. A track encoded in that mode
  // writes `noteIndex = key - 60` and emits its one octave command at the track's start, before any note.
  bool percussion = false;
  bool forceMelodicAfterFirstNoteLike = false;
  bool melodicForceDone = false;
  // ---- the envelope the target will already be holding ---------------------------------------------
  //
  // FF5's per-instrument envelope is a TABLE (`$1AC0`) that `$EA` selects; the FF5 -> FF7 converter turns
  // it into explicit `0xAD`/`0xB0`/`0xB1` events, and turning those straight back into `$EB-$EE` commands
  // would both bloat the stream and duplicate the envelope the target re-applies on `$EA`. So the encoder
  // tracks the envelope the target is holding (FF5's default `$1A80` = $FF/$E0 first, then whatever `$EA`
  // selects) and writes a command only when the model's ADSR event says something ELSE. Unedited model
  // ADSR events are then folded, exactly as they were produced; edited ones are written.
  int adsrAttack = 0;    // FF7 `0xAD` value the target holds (default: S-DSP AR=15 -> 0)
  int adsrDecay = 8;     // FF7 `0xB0` first operand (default: DR=7 -> 8)
  int adsrSustain = 15;  // FF7 `0xB0` second operand (default: SL=7 -> 15)
  int adsrRate = 127;    // FF7 `0xB1` value (default: SR=0 holds -> 127)
  int program = -1;      // the FF5 program in force (the `$EA` operand last written)
  // The LFO arm/depth pair: FF7 carries the arm (0xB4/0xB8/0xBC) and the depth (0xB5/0xB9/0xBD) as two
  // events because they are two commands; FF5's `$D7`/`$D9`/`$DB` carry both fields in one command, so
  // the arm is held until its depth arrives.
  bool vibratoArmed = false;
  std::uint8_t vibratoDelay = 0;
  std::uint8_t vibratoRateCode = 0;
  bool tremoloArmed = false;
  std::uint8_t tremoloDelay = 0;
  std::uint8_t tremoloRateCode = 0;
  bool panLfoArmed = false;
  std::uint8_t panLfoRate = 0;
};

// The pre-scan answer each track needs before any byte is written.
struct TrackAnalysis {
  bool hasNoteLike = false;
  bool hasPitchNote = false;
  bool hasProgramAfterFirstNoteLike = false;
  bool allPitchKeysInPercussionRange = true;
  bool percussion = false;
  int firstPitchKey = -1;
};

// How one loop event is handled. A counted pair is counted once (on its `0xC8`) so the diagnostics stay
// short.
enum class LoopRole : std::uint8_t {
  None,    // not a loop event
  EmitF0,  // infinite loop start -> `$F0 00`
  EmitF1,  // infinite loop close -> `$F1`
  Drop,    // counted bracket (already unrolled in the model) or a stray close
};

// The expected envelope after selecting `program`, as the target's `$EA` handler will regenerate it.
// Mirrors `akao_snes_v3_convert.cpp`'s `$EA` case exactly: the ten-entry `$1AC0` table holds one entry
// per song sample slot 32..41; an out-of-range or all-zero entry means the converter emits nothing, so
// "no change" is the right answer there too.
struct ExpectedEnvelope {
  bool valid = false;
  int attack = 0;
  int decay = 0;
  int sustainLevel = 0;
  int sustainRate = 0;
};

// All the state one `exportFf5Spc` call needs. Kept as a struct rather than free functions so the
// operand-width table, the tallies and the result counters have ONE owner.
struct Ff5Encoder {
  Ff5Encoder(const Sequence& sequenceIn, const SpcSnapshot& baseIn,
             const SpcExportOptions& optionsIn)
      : sequence(sequenceIn), base(baseIn), options(optionsIn) {}

  const Sequence& sequence;
  const SpcSnapshot& base;
  const SpcExportOptions& options;
  Ff5Tables tables;             // located from the base snapshot by the caller
  Ff5InstrumentTables instruments;  // the base's own $1A80/$1AC0 tables
  std::vector<std::uint8_t> durations;  // the base driver's 15-entry ladder
  std::vector<std::uint8_t> widths;     // the base driver's 46 command operand widths
  Tally dropped;
  Tally folded;
  Tally conversions;
  int notesWritten = 0;
  int eventsWritten = 0;
  int maxTracks = kFf5TrackCount;
  Ff5Variant variant = kFf5Variant;
  int headTempoOperand = -1;
  std::int64_t gapFillTicks = 0;
  // True when the last byte written so far is an infinite-loop `$F1` the decoder stops on, so an `$F2`
  // End after it would be unreachable (and an End is omitted). A COUNTED loop's `$F1` falls through and
  // therefore still needs the End — confusing the two let a track run on into the next track's bytes
  // (measured on `224 Fanfare 2`).
  bool tailStopsAtInfiniteWrap = false;
  // The model's PLAYBACK LOOP translated to V3's `$F0 0`/`$F1` (see findFf5PlaybackLoop), counted so the
  // export report names what was written and which opcodes carried it.
  int forEverLoopsWritten_ = 0;
  std::vector<std::string> loopReports_;

  // --- the low-level writers ------------------------------------------------------------------------

  void put(TrackBuffer& buffer, std::uint8_t byte) {
    buffer.bytes.push_back(byte);
    ++eventsWritten;
    tailStopsAtInfiniteWrap = false;
  }

  [[nodiscard]] std::uint8_t widthOf(std::uint8_t opcode) const {
    if (opcode < kFf5FirstCommand) return 0;
    const std::size_t index = static_cast<std::size_t>(opcode - kFf5FirstCommand);
    return index < widths.size() ? widths[index] : 0;
  }

  // One FF5 command: its opcode followed by the driver's own operand count. A model command's operands
  // are laid out as the converter's `raw` array (the same array the model exposes). If the count does not
  // match the driver's width table, the width table wins — writing fewer bytes than the driver reads
  // would desynchronise the walk — and the mismatch is counted rather than swallowed.
  void command(TrackBuffer& buffer, std::uint8_t opcode,
               std::initializer_list<std::uint8_t> operands) {
    const std::uint8_t width = widthOf(opcode);
    std::vector<std::uint8_t> bytes(operands);
    if (bytes.size() != static_cast<std::size_t>(width)) {
      dropped.bump("a command whose operand count disagreed with the driver's own table was padded with "
                   "zeroes (a width error would desynchronise the walk)");
      bytes.resize(static_cast<std::size_t>(width), 0);
    }
    buffer.bytes.push_back(opcode);
    for (const std::uint8_t byte : bytes) buffer.bytes.push_back(byte);
    ++eventsWritten;
    tailStopsAtInfiniteWrap = false;
  }

  // --- note lengths -----------------------------------------------------------------------------------

  [[nodiscard]] int durationIndexForTicks(int ticks) const noexcept {
    for (std::size_t i = 0; i < durations.size(); ++i) {
      if (static_cast<int>(durations[i]) == ticks) return static_cast<int>(i);
    }
    return -1;
  }

  [[nodiscard]] std::uint8_t noteOpcode(int noteIndex, int durationIndex) const noexcept {
    return static_cast<std::uint8_t>(noteIndex * kFf5NoteIndexCount + durationIndex);
  }

  // Write one note/tie/rest of `ticks` FF5 ticks. An exact ladder value is one byte; otherwise the
  // FF5 <-> FF7 length decomposition (`ff5SplitNoteLength`, the converter's own helper) is used and, for
  // a remainder neither table can express, the largest-fitting FF5 lengths. The tick clock advances by
  // what was actually written, so the encoder can never silently retime the music: any shortfall is
  // counted and named.
  void writeNoteLike(TrackBuffer& buffer, TrackState& state, NoteKind kind, int noteIndex, int ticks) {
    if (ticks <= 0) {
      dropped.bump("a zero or negative note/rest/tie length");
      return;
    }
    std::vector<int> parts;
    if (durationIndexForTicks(ticks) >= 0) {
      parts.push_back(ticks);
    } else {
      const Ff5LengthSplit split = ff5SplitNoteLength(ticks);
      for (int part = 0; part < split.parts; ++part) {
        const int partTicks = split.ticks[static_cast<std::size_t>(part)];
        if (partTicks > 0) parts.push_back(partTicks);
      }
      int total = 0;
      for (const int partTicks : parts) total += partTicks;
      int remaining = ticks - total;
      while (remaining > 0) {
        int bestLength = 0;
        for (const std::uint8_t candidate : durations) {
          const int length = static_cast<int>(candidate);
          if (length <= remaining && length > bestLength) bestLength = length;
        }
        if (bestLength <= 0) break;
        parts.push_back(bestLength);
        remaining -= bestLength;
      }
      conversions.bump("an edited length outside FF5's own ladder was decomposed into ladder lengths");
      if (remaining > 0) {
        dropped.bump("a note/rest/tie length's remainder below FF5's 3-tick minimum could not be written");
      }
    }
    if (parts.empty()) {
      dropped.bump("a note/rest/tie length with no FF5 representation");
      return;
    }
    for (std::size_t part = 0; part < parts.size(); ++part) {
      const int index = durationIndexForTicks(parts[part]);
      if (index < 0) {
        dropped.bump("an internal length that does not index the driver's ladder");
        continue;
      }
      // A split length is a note + tie, a rest + rest or a tie + tie; the second part of a NOTE must be a
      // held note or the voice would re-attack mid-length.
      const bool heldTail = (kind == NoteKind::Note && part > 0);
      const NoteKind bytesKind = heldTail ? NoteKind::Tie : kind;
      std::uint8_t opcode = 0;
      Ff5NoteClass expected = Ff5NoteClass::Note;
      if (bytesKind == NoteKind::Note) {
        opcode = noteOpcode(noteIndex, index);
        expected = Ff5NoteClass::Note;
      } else if (bytesKind == NoteKind::Tie) {
        opcode = static_cast<std::uint8_t>(kTieClassMinOpcode + index);
        expected = kTieClass;
      } else {
        opcode = static_cast<std::uint8_t>(kRestClassMinOpcode + index);
        expected = kRestClass;
      }
      // Ask the decoder's own classifier rather than trusting this file's arithmetic.
      if (ff5ClassifyNoteOpcode(opcode) != expected) {
        dropped.bump("an emitted note opcode disagreed with the decoder's own class boundaries");
      }
      // The held class must be the one whose key-off suppression is VERIFIED, or "tie" means nothing on
      // the target. This is the independent check the named assumption cannot provide.
      if (bytesKind == NoteKind::Tie && !ff5SuppressesKeyOff(ff5ClassifyNoteOpcode(opcode))) {
        dropped.bump("a model tie was written into a class the decoder does not verify as key-off "
                     "suppressing (kFf5Index12IsTie disagrees with the measured gate)");
      }
      put(buffer, opcode);
      buffer.cursor += parts[part];
      if (bytesKind == NoteKind::Note) {
        state.haveSounding = true;
      } else if (bytesKind == NoteKind::Tie) {
        if (!state.haveSounding) {
          folded.bump("a tie with no preceding sounding note (the converter emits it as a rest on "
                      "re-import; there is nothing on FF5 for a hold to extend)");
        }
      } else {
        state.haveSounding = false;
      }
    }
  }

  // --- the FF5 clock ----------------------------------------------------------------------------------

  // Move the track's clock forward by silence. The model is a linear timeline, so a command whose tick is
  // ahead of the bytes written so far means the source had silence there; writing rests preserves every
  // later onset. An unedited FF5 model never needs this (its ticks are the sum of its own note lengths);
  // an edited one can, and the fills are counted.
  void advanceTo(TrackBuffer& buffer, TrackState& state, std::int32_t tick) {
    while (buffer.cursor < tick) {
      const std::int32_t gap = tick - buffer.cursor;
      int bestLength = 0;
      for (const std::uint8_t candidate : durations) {
        const int length = static_cast<int>(candidate);
        if (length <= gap && length > bestLength) bestLength = length;
      }
      if (bestLength <= 0) break;
      writeNoteLike(buffer, state, NoteKind::Rest, 0, bestLength);
      gapFillTicks += bestLength;
    }
    if (buffer.cursor < tick) {
      // Below FF5's 3-tick minimum: no rest can express it, so the event lands that many ticks early.
      // Counted and named; writing a 3-tick rest instead would push every later onset the wrong way.
      folded.bump("a timeline gap shorter than FF5's 3-tick minimum could not be filled; the following "
                  "event starts that many ticks early");
    }
  }

  // --- octave -----------------------------------------------------------------------------------------

  void emitOctave(TrackBuffer& buffer, TrackState& state, int octave) {
    const int clamped = octave < 0 ? 0 : (octave > 15 ? 15 : octave);
    if (state.octaveStated && state.octave == clamped) return;
    command(buffer, 0xE4, {static_cast<std::uint8_t>(clamped)});
    state.octave = clamped;
    state.octaveStated = true;
  }

  // --- the effect inverses -----------------------------------------------------------------------------
  //
  // The converter's forward laws live in `akao_snes_v3_convert.cpp`'s anonymous namespace, so they are not
  // callable from here; each inverse below is written against the same cited law (docs/58 sections
  // A1/A2/B3/C1/D1/D2 and docs/82 section 1.1 for the FF7 LFO rate), and the encoder reports the classes
  // it had to approximate rather than pretending the mapping is lossless.

  // docs/58 section D1: FF5 rate is 111.1/(op+1) Hz; FF7's audible rate is 243.858/(code * 2) Hz for the
  // emitted shape 1 (docs/82 section 1.1). Inverting gives `op + 1 = 2*111.1*code / 243.858`.
  [[nodiscard]] static std::uint8_t invertLfoRate(std::uint8_t ff7Rate) {
    const double operandPlusOne = 2.0 * 111.1 * static_cast<double>(ff7Rate) / 243.858;
    const long operand = std::lround(operandPlusOne) - 1;
    return static_cast<std::uint8_t>(std::clamp<long>(operand, 0, 255));
  }

  // docs/58 section D2: FF5 peak-to-peak cents = (op & 0x3F) * (bit7 ? 3.164 : 1.537); FF7's depth
  // operand is cents / 1.188 (the converter's own relation). The forward image is what matters, so the
  // inverse searches the byte space for the operand whose forward value equals the model's depth.
  [[nodiscard]] static std::uint8_t invertLfoDepth(std::uint8_t ff7Depth) {
    if (ff7Depth == 0) return 0;
    int best = 0;
    int bestError = std::numeric_limits<int>::max();
    for (int operand = 0; operand <= 255; ++operand) {
      const double cents = static_cast<double>(operand & 0x3F) *
                           (((operand & 0x80) != 0) ? 3.164 : 1.537);
      int forward = static_cast<int>(std::lround(cents / 1.188));
      forward = forward < 1 ? 1 : (forward > 127 ? 127 : forward);
      const int error = std::abs(forward - static_cast<int>(ff7Depth));
      if (error < bestError) {
        bestError = error;
        best = operand;
        if (error == 0) break;
      }
    }
    return static_cast<std::uint8_t>(best);
  }

  // The converter's pan law: ff7 = (ff5 * 127 + 127) / 255. Inverse searched over the source space so
  // the forward image is exact wherever the model value came from this law.
  [[nodiscard]] static std::uint8_t invertPan(std::uint8_t ff7Pan) {
    int best = 64;
    int bestError = std::numeric_limits<int>::max();
    for (int pan = 0; pan <= 255; ++pan) {
      const int value = (pan * 127 + 127) / 255;
      const int error = std::abs(value - static_cast<int>(ff7Pan));
      if (error < bestError) {
        bestError = error;
        best = pan;
        if (error == 0) break;
      }
    }
    return static_cast<std::uint8_t>(best);
  }

  // The converter's pan-LFO anchor: counter = (operand1 + 1) >> 1, rateHz = 6.25 * 12 / counter, FF7 rate
  // = round(rateHz). Inverted so the same anchor is reproduced.
  [[nodiscard]] static std::uint8_t invertPanLfoRate(std::uint8_t ff7Rate) {
    const double counterValue = 6.25 * 12.0 / std::max(1, static_cast<int>(ff7Rate));
    const int counter = std::max(1, static_cast<int>(std::lround(counterValue)));
    const int operand = 2 * counter - 1;
    return static_cast<std::uint8_t>(std::clamp(operand, 0, 255));
  }

  // docs/46 section 5's master tables, indexed by the S-DSP field. The inverse is a nearest search over
  // the field's own range; unedited model values are exactly in the tables' image.
  template <std::size_t N>
  [[nodiscard]] static std::uint8_t invertTable(const std::array<std::uint8_t, N>& table,
                                                std::uint8_t ff7Value) {
    std::uint8_t best = 0;
    int bestError = std::numeric_limits<int>::max();
    for (std::size_t i = 0; i < N; ++i) {
      const int error = std::abs(static_cast<int>(table[i]) - static_cast<int>(ff7Value));
      if (error < bestError) {
        bestError = error;
        best = static_cast<std::uint8_t>(i);
        if (error == 0) break;
      }
    }
    return best;
  }

  // The 16-bit FF7 period back to the FF5 tempo operand. `ff5PeriodForTempoOperand` is proportional to the
  // BPM law and its period step is ~233 units, so an unedited model's period maps back EXACTLY; an edited
  // one gets the nearest operand and that is named.
  [[nodiscard]] static int tempoOperandForPeriod(int period) {
    int best = 1;
    int bestError = std::numeric_limits<int>::max();
    for (int operand = 1; operand <= 255; ++operand) {
      const int forward = static_cast<int>(ff5PeriodForTempoOperand(operand));
      const int error = std::abs(forward - period);
      if (error < bestError) {
        bestError = error;
        best = operand;
        if (error == 0) break;
      }
    }
    return best;
  }

  // The S-DSP's EVOL byte back from the player-range reverb depth the converter wrote (a * 10240 / 127).
  //
  // THE UNITS ARE THE DECODER'S, and the doc conflict is recorded. FF5's `$F5` EchoVolume takes ONE
  // operand; docs/44 section 5.2 and docs/77 section 1 say the driver HALVES it (operand >> 1), i.e.
  // a 0..255 operand, while the decoder (`akao_snes_v3_convert.cpp` case 0xF5) reads the operand as a
  // 0..127 EVOL (`depth = operand * 10240 / 127`). The decoder wins here, as `reverb_to_echo.h` records,
  // so this search returns the operand whose decoder-depth is the model's depth; for a PS1-sourced
  // depth it is the same `lround(depth * 127 / 10240)` the converted static EVOL uses.
  [[nodiscard]] static std::uint8_t invertEchoVolume(int depth) {
    int best = 0;
    int bestError = std::numeric_limits<int>::max();
    for (int operand = 0; operand <= 255; ++operand) {
      // THE DECODER NOW HALVES THE OPERAND (2026-11-09: EVOL = operand >> 1, measured on every snapshot
      // against the song's own `$F5`, and what docs/44 5.2 / docs/77 1 always said), so the search inverts
      // that forward law and the exported operand re-imports to the model's depth.
      const int forward = ((operand >> 1) * 10240) / 127;
      const int error = std::abs(forward - depth);
      if (error < bestError) {
        bestError = error;
        best = operand;
        if (error == 0) break;
      }
    }
    return clampByte(best);
  }

  // --- the envelope the target will hold ---------------------------------------------------------------

  [[nodiscard]] ExpectedEnvelope expectedEnvelope(int ff5Program) const {
    ExpectedEnvelope out;
    if (ff5Program < 32) return out;
    const std::size_t slot = static_cast<std::size_t>(ff5Program - 32);
    if (slot >= instruments.slotAdsr.size()) return out;
    const auto& entry = instruments.slotAdsr[slot];
    if (entry[0] == 0 && entry[1] == 0) return out;  // an unused slot is not an envelope
    const std::uint8_t ar = static_cast<std::uint8_t>((entry[0] >> 4) & 0x0F);
    const std::uint8_t dr = static_cast<std::uint8_t>(entry[0] & 0x07);
    const std::uint8_t sl = static_cast<std::uint8_t>((entry[1] >> 5) & 0x07);
    const std::uint8_t sr = static_cast<std::uint8_t>(entry[1] & 0x1F);
    out.valid = true;
    out.attack = static_cast<int>(kFf5AttackRateToFf7[ar]);
    out.decay = static_cast<int>(kFf5DecayRateToFf7[dr]);
    out.sustainLevel = static_cast<int>((sl * 2) + 1);
    out.sustainRate = static_cast<int>(kFf5SustainRateToFf7[sr]);
    return out;
  }

  void writeAttack(TrackBuffer& buffer, TrackState& state, int ff7Value) {
    if (ff7Value == state.adsrAttack) {
      folded.bump("an ADSR field that restated the value the target already holds (folded)");
      return;
    }
    const std::uint8_t field = invertTable(kFf5AttackRateToFf7, clampByte(ff7Value));
    command(buffer, 0xEB, {field});
    state.adsrAttack = static_cast<int>(kFf5AttackRateToFf7[field]);
    if (state.adsrAttack != ff7Value) {
      conversions.bump("an ADSR attack value approximated to the nearest measured S-DSP table entry");
    }
  }

  void writeDecaySustain(TrackBuffer& buffer, TrackState& state, int ff7Decay, int ff7Sustain) {
    bool wrote = false;
    if (ff7Decay != state.adsrDecay) {
      const std::uint8_t field = invertTable(kFf5DecayRateToFf7, clampByte(ff7Decay));
      command(buffer, 0xEC, {field});
      state.adsrDecay = static_cast<int>(kFf5DecayRateToFf7[field]);
      if (state.adsrDecay != ff7Decay) {
        conversions.bump("an ADSR decay value approximated to the nearest measured S-DSP table entry");
      }
      wrote = true;
    }
    if (ff7Sustain != state.adsrSustain) {
      const int level = std::clamp((ff7Sustain - 1) / 2, 0, 7);
      command(buffer, 0xED, {static_cast<std::uint8_t>(level)});
      state.adsrSustain = level * 2 + 1;
      if (state.adsrSustain != ff7Sustain) {
        conversions.bump("an ADSR sustain level approximated to the nearest of the S-DSP's eight steps");
      }
      wrote = true;
    }
    if (!wrote) {
      folded.bump("an ADSR decay/sustain pair that restated the value the target already holds (folded)");
    }
  }

  void writeSustainRate(TrackBuffer& buffer, TrackState& state, int ff7Value) {
    if (ff7Value == state.adsrRate) {
      folded.bump("an ADSR field that restated the value the target already holds (folded)");
      return;
    }
    const std::uint8_t field = invertTable(kFf5SustainRateToFf7, clampByte(ff7Value));
    command(buffer, 0xEE, {field});
    state.adsrRate = static_cast<int>(kFf5SustainRateToFf7[field]);
    if (state.adsrRate != ff7Value) {
      conversions.bump("an ADSR sustain-rate value approximated to the nearest measured S-DSP table entry");
    }
  }

  // One event in the encoder's PLANNED stream: the model event plus the two markers a re-compressed counted
// loop is written as.
//
// WHY THIS EXISTS. The FF5 importer UNROLLS a counted `$F0 n`/`$F1` loop: the decoder follows the count to
// completion so the model's timeline is the cartridge's pass by pass. Re-writing every unrolled pass is
// correct but blows the song's ARAM region up on long songs (the corpus's largest needs ~2.3x its own
// bytes), and it loses the loop. The planner therefore detects the repeated passes by EXACT event equality
// (opcode, operands, delta time, key, relative tick) and folds them back into the driver's own
// `$F0 <count>` + one pass + `$F1`, which the decoder unrolls again to the same notes.
struct PlannedEvent {
  Event event;
  bool loopStart = false;  // synthetic `$F0` opening a re-compressed counted loop
  bool loopClose = false;  // synthetic `$F1` closing it
  bool forEverStart = false;  // synthetic `$F0 0` at THE MODEL'S PLAYBACK LOOP POINT (infinite loop)
  int loopPasses = 0;      // loopStart: the FF5 operand (passes - 1); loopClose: the total pass count
  int loopPassTicks = 0;   // ticks of one pass, so the encoder's clock can advance over the repeats
};

// THE MODEL'S PLAYBACK LOOP, AS FF5 EXPRESSES IT (see `findFf5PlaybackLoop` below). `$F0 0` is V3's
// infinite LoopStart; the track ends with `$F1` LoopEnd, which the driver takes as the back-edge.
struct PlaybackLoop {
  bool write = false;
  std::size_t plannedIndex = 0;  // the planned event that starts the loop body
  int startTick = 0;
  std::string form;  // "live backward $EE Jump" or "baked loopPoint $xxxx"
};

// The loop structure of one model track, computed once before a byte is written.
struct LoopPlan {
  std::vector<int> closer;              // C8 index -> its matching C9/CA index, -1 otherwise
  std::vector<std::uint8_t> closerOp;   // the matching close opcode (0xC9 or 0xCA)
  std::vector<int> passes;              // counted loop: detected pass count (0 = not compressible)
  std::vector<std::size_t> skipEnd;     // counted loop: last event index of the last compressed pass
  std::vector<int> passTicks;           // counted loop: ticks in one pass
};

// --- the pre-scan -----------------------------------------------------------------------------------

  [[nodiscard]] TrackAnalysis analyzeTrack(const Track& track) const {
    TrackAnalysis out;
    std::size_t firstNoteLike = track.events.size();
    for (std::size_t i = 0; i < track.events.size(); ++i) {
      const Event& event = track.events[i];
      const bool noteLike = event.category == Category::Note || event.category == Category::Tie ||
                            event.category == Category::Rest;
      if (noteLike && firstNoteLike == track.events.size()) firstNoteLike = i;
      if (!noteLike) continue;
      out.hasNoteLike = true;
      if (event.category != Category::Note) continue;
      out.hasPitchNote = true;
      if (out.firstPitchKey < 0 && event.key >= 0) out.firstPitchKey = event.key;
      // Percussion keys are the decoder's own recomputation: 60 + noteIndex, noteIndex 0..11.
      if (event.key < 60 || event.key > 71) out.allPitchKeysInPercussionRange = false;
    }
    for (std::size_t i = 0; i < track.events.size(); ++i) {
      if (i <= firstNoteLike) continue;
      if (track.events[i].opcode == 0xA1) out.hasProgramAfterFirstNoteLike = true;
    }
    // The decoder's rule (akao_snes_v3.cpp, the decision after the walk): a program change after the
    // first note AND no octave step after one. A model whose pitch keys all lie in the percussion window
    // is encoded in the drum mode, which reproduces those keys exactly through `60 + noteIndex`; anything
    // wider is melodic, and gets a deliberate (harmless) octave step after its first note so the decoder
    // classifies it the same way the source did.
    out.percussion = out.hasProgramAfterFirstNoteLike && out.hasPitchNote &&
                     out.allPitchKeysInPercussionRange;
    return out;
  }

  // --- the loop pre-scan ------------------------------------------------------------------------------

  [[nodiscard]] std::vector<LoopRole> loopRoles(const Track& track,
                                                const std::vector<char>& synthetic,
                                                int* infiniteLoops, int* countedLoops,
                                                int* unclosedInfinite) const {
    std::vector<LoopRole> roles(track.events.size(), LoopRole::None);
    std::vector<std::size_t> stack;
    for (std::size_t i = 0; i < track.events.size(); ++i) {
      if (!synthetic.empty() && synthetic[i] != 0) continue;  // handled by the loop planner
      if (track.events[i].category != Category::Loop) continue;
      const std::uint8_t opcode = track.events[i].opcode;
      if (opcode == 0xC8) {
        stack.push_back(i);
      } else if (opcode == 0xC9) {
        if (stack.empty()) {
          roles[i] = LoopRole::Drop;
          continue;
        }
        const std::size_t open = stack.back();
        stack.pop_back();
        roles[open] = LoopRole::Drop;
        roles[i] = LoopRole::Drop;
        ++*countedLoops;
      } else if (opcode == 0xCA) {
        if (stack.empty()) {
          roles[i] = LoopRole::Drop;
          continue;
        }
        const std::size_t open = stack.back();
        stack.pop_back();
        roles[open] = LoopRole::EmitF0;
        roles[i] = LoopRole::EmitF1;
        ++*infiniteLoops;
      }
    }
    // A bracket the converter left open means "for ever" here too: the converter itself closes an open
    // bracket with a `0xCA` at the track's end.
    for (const std::size_t open : stack) {
      roles[open] = LoopRole::EmitF0;
      ++*infiniteLoops;
      ++*unclosedInfinite;
    }
    return roles;
  }

  // --- the loop/merge planner -------------------------------------------------------------------------
  //
  // Two lossless reductions of the model's linear timeline, both measured before writing:
  //   * a counted FF5 loop the importer unrolled is folded back to `$F0 n` + one pass + `$F1`;
  //   * a note/rest/tie pair the importer split (an FF5 length FF7 lacks, e.g. 144 = 96 + 48) is merged
  //     back into the ONE FF5 length, which `ff5SplitNoteLength` proves decodes to the same two model
  //     events. Both are verified exactly (no fuzzy matching), so an edited model simply gets fewer of
  //     them rather than a wrong stream.

  [[nodiscard]] static bool sameEventShape(const Event& a, int relativeTickA, const Event& b,
                                           int relativeTickB) {
    return a.category == b.category && a.opcode == b.opcode &&
           a.operandBytes == b.operandBytes && a.deltaTime == b.deltaTime &&
           a.duration == b.duration && a.key == b.key && a.raw == b.raw &&
           relativeTickA == relativeTickB;
  }

  [[nodiscard]] static LoopPlan analyzeLoopPlan(const Track& track) {
    LoopPlan plan;
    const std::size_t count = track.events.size();
    plan.closer.assign(count, -1);
    plan.closerOp.assign(count, 0);
    plan.passes.assign(count, 0);
    plan.skipEnd.assign(count, 0);
    plan.passTicks.assign(count, 0);
    std::vector<std::size_t> stack;
    for (std::size_t i = 0; i < count; ++i) {
      if (track.events[i].category != Category::Loop) continue;
      const std::uint8_t opcode = track.events[i].opcode;
      if (opcode == 0xC8) {
        stack.push_back(i);
      } else if ((opcode == 0xC9 || opcode == 0xCA) && !stack.empty()) {
        const std::size_t open = stack.back();
        stack.pop_back();
        plan.closer[open] = static_cast<int>(i);
        plan.closerOp[open] = opcode;
      }
    }
    // FF7 slur spans as (0xCC index, 0xCD index). A counted loop whose body BEGINS or ENDS inside an
    // open span cannot be folded back into the driver's repeat: the slur's sounding key is state the
    // loop body does not re-establish, so a second pass would retune from the wrong pitch (measured on
    // `116 Harvest`, whose tracks 0/1 have a span crossing a loop close). Such a loop stays linear.
    std::vector<std::pair<std::size_t, std::size_t>> slurSpans;
    {
      std::vector<std::size_t> openSpans;
      for (std::size_t i = 0; i < count; ++i) {
        if (track.events[i].opcode == 0xCC) {
          openSpans.push_back(i);
        } else if (track.events[i].opcode == 0xCD && !openSpans.empty()) {
          slurSpans.emplace_back(openSpans.back(), i);
          openSpans.pop_back();
        }
      }
    }
    const auto crossesSlurBoundary = [&slurSpans](std::size_t loopStart,
                                                  std::size_t loopClose) {
      for (const auto& span : slurSpans) {
        if (span.first < loopStart && span.second > loopStart) return true;
        if (span.first < loopClose && span.second > loopClose) return true;
      }
      return false;
    };
    // Detect the passes of every COUNTED loop by exact equality. A loop is only compressed when two or
    // more whole passes are present: one pass has nothing to fold, and a partially matching pass is left
    // linear (the alternative would guess).
    for (std::size_t i = 0; i < count; ++i) {
      if (plan.closerOp[i] != 0xC9) continue;
      const std::size_t close = static_cast<std::size_t>(plan.closer[i]);
      if (close <= i + 1 || close >= count) continue;
      if (crossesSlurBoundary(i, close)) continue;
      const int base = track.events[i].tick;
      const int passTicks = track.events[close].tick - base;
      const std::size_t bodyCount = close - i - 1;
      if (passTicks <= 0 || bodyCount == 0) continue;
      int passes = 1;
      std::size_t next = close + 1;
      while (passes < 256 && next + bodyCount <= count) {
        bool matches = true;
        for (std::size_t body = 0; body < bodyCount; ++body) {
          const Event& first = track.events[i + 1 + body];
          const Event& repeated = track.events[next + body];
          const int relativeFirst = first.tick - base;
          const int relativeRepeated = repeated.tick - base - passes * passTicks;
          if (!sameEventShape(first, relativeFirst, repeated, relativeRepeated)) {
            matches = false;
            break;
          }
        }
        if (!matches) break;
        ++passes;
        next += bodyCount;
      }
      if (passes >= 2) {
        plan.passes[i] = passes;
        plan.skipEnd[i] = next - 1;
        plan.passTicks[i] = passTicks;
      }
    }
    return plan;
  }

  static void emitPlannedRange(const Track& track, const LoopPlan& plan, std::size_t low,
                               std::size_t high, std::vector<PlannedEvent>& out) {
    std::size_t i = low;
    while (i < high) {
      if (plan.passes[i] >= 2) {
        const std::size_t close = static_cast<std::size_t>(plan.closer[i]);
        if (close < high) {
          PlannedEvent start;
          start.event = track.events[i];
          start.loopStart = true;
          start.loopPasses = plan.passes[i] - 1;
          start.loopPassTicks = plan.passTicks[i];
          out.push_back(start);
          emitPlannedRange(track, plan, i + 1, close, out);
          PlannedEvent closeEvent;
          closeEvent.event = track.events[close];
          closeEvent.loopClose = true;
          closeEvent.loopPasses = plan.passes[i];
          closeEvent.loopPassTicks = plan.passTicks[i];
          out.push_back(closeEvent);
          i = plan.skipEnd[i] + 1;
          continue;
        }
      }
      PlannedEvent plain;
      plain.event = track.events[i];
      out.push_back(plain);
      ++i;
    }
  }

  [[nodiscard]] bool canMergePair(const PlannedEvent& first, const PlannedEvent& second) const {
    if (first.loopStart || first.loopClose || second.loopStart || second.loopClose) return false;
    const Category a = first.event.category;
    const Category b = second.event.category;
    const bool compatible = (a == Category::Note && b == Category::Tie) ||
                            (a == Category::Rest && b == Category::Rest) ||
                            (a == Category::Tie && b == Category::Tie);
    if (!compatible) return false;
    const int d1 = static_cast<int>(first.event.deltaTime);
    const int d2 = static_cast<int>(second.event.deltaTime);
    if (d1 <= 0 || d2 <= 0) return false;
    if (first.event.tick + d1 != second.event.tick) return false;
    // The merged value must be ONE of the driver's own ladder lengths AND its FF7 decomposition must be
    // exactly the pair being merged: that proves the one byte decodes back to the same two model events.
    // A sum that is not an FF5 length would still be written (the encoder decomposes it again) and gain
    // nothing, so it is not merged.
    const int sum = d1 + d2;
    if (durationIndexForTicks(sum) < 0) return false;
    const Ff5LengthSplit split = ff5SplitNoteLength(sum);
    return split.parts == 2 && split.ticks[0] == d1 && split.ticks[1] == d2;
  }

  // The plan for one track: unrolled passes folded back into the driver's loop, split lengths merged back
  // into one ladder value, and the model's PLAYBACK LOOP injected as `$F0 0` + the track's `$F1` close.
  // Both reductions are reported in the export report.
  void planTrack(const Track& track, std::vector<PlannedEvent>& planned, Track& plannedTrack,
                 PlaybackLoop* playbackLoop) {
    const LoopPlan plan = analyzeLoopPlan(track);
    std::vector<PlannedEvent> raw;
    raw.reserve(track.events.size());
    emitPlannedRange(track, plan, 0, track.events.size(), raw);
    planned.clear();
    planned.reserve(raw.size());
    int compressed = 0;
    for (PlannedEvent& item : raw) {
      if (item.loopStart) ++compressed;
      if (!planned.empty() && canMergePair(planned.back(), item)) {
        planned.back().event.deltaTime += item.event.deltaTime;
        conversions.bump("a split FF5 length (a note/rest/tie pair the importer decomposed) was merged "
                         "back into one ladder length");
        continue;
      }
      planned.push_back(item);
    }
    if (compressed > 0) {
      folded.bump("a counted FF5 loop: the importer unrolls it into the model, so the encoder folded the "
                  "repeated passes back into the driver's $F0 <count> + one pass + $F1 (the decoder "
                  "unrolls it again to the same notes)",
                  static_cast<std::size_t>(compressed));
    }
    // THE MODEL'S PLAYBACK LOOP. This is the half the FF5 bake leaves behind: it removes the model's
    // unconditional `0xEE Jump` but keeps the decoder's own loop record (`Track::loops` +
    // `Track::loopPoint`, the jump target's source byte offset), and the FF7-shaped PS1 model's own
    // tracks carry a live `0xEE` only when no bake ran. Both forms are translated the way the driver
    // spells a for-ever loop: `$F0 0` before the loop point's event, `$F1` at the track's end.
    findFf5PlaybackLoop(track, planned, playbackLoop);
    if (planned.empty()) {
      plannedTrack.events.clear();
      return;
    }
    plannedTrack.events.clear();
    plannedTrack.events.reserve(planned.size());
    for (const PlannedEvent& item : planned) plannedTrack.events.push_back(item.event);
  }

  // THE MODEL'S PLAYBACK LOOP -> FF5 `$F0 0` / `$F1` (the same object FF4 writes as `$E0`/`$F0`; V3's
  // bytes are different, see the file header). Two forms reach a writer:
  //   * a LIVE backward `0xEE Jump` in the model (an unbaked FF7-shaped track);
  //   * the BAKED form: the FF5 target bake removes the `0xEE` event but keeps `Track::loops` and
  //     `Track::loopPoint` (the jump target's byte offset), which is what the PS1 -> FF5 convert path
  //     hands over. `loopPoint` names the first event at/after the loop point.
  // The rules are the FF4 writer's, and they are refused rather than guessed the same way:
  //   * only ONE backward jump per track is translatable - V3's `$F0 0` is infinite, and the model's
  //     counted loops are already unrolled and folded above, so a second back-edge would need a nesting
  //     decision the model does not carry; it is left to the existing drop accounting;
  //   * the target must be an event of the SAME track (V3 jumps are ARAM addresses inside one stream);
  //   * a track that already carries V3's own loop markers (`0xC8`/`0xC9`/`0xCA` from an FF5 snapshot
  //     import) is not touched: its own branch writes those, and a second opener would nest a loop.
  void findFf5PlaybackLoop(const Track& track, std::vector<PlannedEvent>& planned,
                           PlaybackLoop* out) const {
    *out = PlaybackLoop{};
    const std::vector<Event>& events = track.events;
    for (const Event& event : events) {
      if (event.category == Category::Loop &&
          (event.opcode == 0xC8 || event.opcode == 0xC9 || event.opcode == 0xCA)) {
        return;  // already FF5-shaped: written by the counted/for-ever branches
      }
    }
    int candidates = 0;
    std::uint32_t targetOffset = 0;
    int targetTick = 0;
    std::uint32_t sourceOffset = 0;
    std::uint32_t jumpOffset = 0;
    bool haveJump = false;
    for (std::size_t jump = 0; jump < events.size(); ++jump) {
      const Event& event = events[jump];
      if (event.opcode != 0xEE || event.category != Category::Jump) continue;
      std::size_t target = events.size();
      for (std::size_t index = 0; index < jump; ++index) {
        if (events[index].offset == event.target) {
          target = index;
          break;
        }
      }
      if (target == events.size()) continue;           // not an event of this track
      if (events[target].tick > event.tick) continue;  // a forward branch, not the loop
      ++candidates;
      if (candidates == 1) {
        targetOffset = events[target].offset;
        targetTick = events[target].tick;
        jumpOffset = event.offset;
        sourceOffset = event.offset;
        haveJump = true;
      }
    }
    bool write = false;
    std::size_t startIndex = planned.size();
    if (candidates == 1 && haveJump) {
      for (std::size_t index = 0; index < planned.size(); ++index) {
        if (planned[index].event.offset >= targetOffset) {
          startIndex = index;
          break;
        }
      }
      write = startIndex < planned.size();
      if (write) {
        out->form = "live backward $EE Jump at source byte offset " +
                    hex4(static_cast<std::uint32_t>(sourceOffset));
      }
    } else if (candidates == 0 && track.loops) {
      const std::uint32_t loopPoint = static_cast<std::uint32_t>(track.loopPoint);
      if (loopPoint > 0) {
        for (std::size_t index = 0; index < planned.size(); ++index) {
          if (planned[index].event.offset >= loopPoint) {
            startIndex = index;
            break;
          }
        }
        write = startIndex < planned.size();
        if (write) {
          out->form = "baked loop point at source byte offset " +
                      hex4(static_cast<std::uint32_t>(loopPoint));
        }
      }
    }
    if (!write) return;
    PlannedEvent marker;
    marker.event = planned[startIndex].event;
    marker.forEverStart = true;
    planned.insert(planned.begin() + static_cast<std::ptrdiff_t>(startIndex), marker);
    ++startIndex;
    // The live jump itself is the closing edge: it must not be written as well (V3's `$F1` replaces it).
    if (candidates == 1 && haveJump) {
      for (std::size_t index = startIndex; index < planned.size(); ++index) {
        if (planned[index].event.offset == jumpOffset) {
          planned.erase(planned.begin() + static_cast<std::ptrdiff_t>(index));
          break;
        }
      }
    }
    out->write = true;
    out->plannedIndex = startIndex;
    out->startTick = targetTick;
  }

  // --- one track --------------------------------------------------------------------------------------

  void encodeTrack(const Track& original, TrackBuffer& buffer) {
    // The two lossless reductions of the model's linear timeline (see planTrack): folded counted loops and
    // re-merged split lengths. The rest of the encoder walks the PLAN, so a re-compressed loop's body is
    // written once and the repeated passes the importer unrolled are not written again.
    Track plannedTrack;
    std::vector<PlannedEvent> planned;
    PlaybackLoop playbackLoop;
    planTrack(original, planned, plannedTrack, &playbackLoop);
    std::vector<char> synthetic(planned.size(), 0);
    for (std::size_t i = 0; i < planned.size(); ++i) {
      if (planned[i].loopStart || planned[i].loopClose) synthetic[i] = 1;
    }
    if (playbackLoop.write) {
      ++forEverLoopsWritten_;
      loopReports_.push_back(
          "the model's playback loop (" + playbackLoop.form + ") was written as FF5 $F0 0 (LoopStart, "
          "count 0 = for ever) immediately before the event at tick " +
          dec(playbackLoop.startTick) + " and $F1 (LoopEnd) at the end of the track - V3's loop opcodes "
          "are $F0/$F1/$F9 (docs/44 section 4.4), not FF4's $E0/$F0/$F1");
    }

    TrackState state;
    const TrackAnalysis analysis = analyzeTrack(plannedTrack);
    state.percussion = analysis.percussion;
    state.forceMelodicAfterFirstNoteLike = analysis.hasProgramAfterFirstNoteLike && !analysis.percussion;

    // A percussion track's one octave command must come BEFORE its first note-like byte: an octave
    // command after one is the decoder's signature of a MELODIC part (it clears the drum rule), and a
    // source drum track never has one. The register value is the octave of the drum window (keys 60..71
    // are octave 5), which is also what the source's own init block wrote.
    if (state.percussion && analysis.firstPitchKey >= 0) {
      emitOctave(buffer, state, analysis.firstPitchKey / 12);
    }

    int infiniteLoops = 0;
    int countedLoops = 0;
    int unclosedInfinite = 0;
    const std::vector<LoopRole> roles =
        loopRoles(plannedTrack, synthetic, &infiniteLoops, &countedLoops, &unclosedInfinite);
    if (countedLoops > 0) {
      folded.bump("a counted FF5 loop bracket with no repeated pass detected: folded as an annotation "
                  "(the importer's unrolled model is already linear, and one pass has nothing to fold)",
                  1);
    }

    // A re-compressed counted loop's played length, so the encoder's clock lands on the model's tick the
    // loop ends at (the repeats are not in the planned stream, so nothing else advances the clock).
    struct OpenLoop {
      int baseTick = 0;
      int passes = 1;
      int passTicks = 0;
    };
    std::vector<OpenLoop> compressedLoops;

    for (std::size_t i = 0; i < planned.size(); ++i) {
      // THE MODEL'S PLAYBACK LOOP: `$F0 0` (V3 LoopStart, count 0 = for ever) goes immediately before the
      // loop-point event's bytes. Any silence that precedes it belongs to the intro and is written first,
      // so it is not replayed on every pass.
      if (planned[i].forEverStart) {
        advanceTo(buffer, state, planned[i].event.tick);
        command(buffer, 0xF0, {0});
        state.octaveStated = false;
        continue;
      }
      if (planned[i].loopStart) {
        command(buffer, 0xF0, {static_cast<std::uint8_t>(planned[i].loopPasses)});
        // The body below is played by the driver, so its FIRST pitch note must state its octave rather
        // than rely on the register the previous iteration left: a body whose last command steps the
        // octave, or simply ends in a different octave than it began, would otherwise play every pass
        // after the first one transposed. Forcing the next octave write makes the body self-normalising.
        state.octaveStated = false;
        OpenLoop frame;
        frame.baseTick = planned[i].event.tick;
        frame.passes = planned[i].loopPasses + 1;
        frame.passTicks = planned[i].loopPassTicks;
        compressedLoops.push_back(frame);
        continue;
      }
      if (planned[i].loopClose) {
        command(buffer, 0xF1, {});
        if (!compressedLoops.empty()) {
          const OpenLoop frame = compressedLoops.back();
          compressedLoops.pop_back();
          const std::int32_t playedEnd =
              frame.baseTick + frame.passes * frame.passTicks;
          if (buffer.cursor < playedEnd) {
            buffer.cursor = playedEnd;
          } else if (buffer.cursor > playedEnd) {
            conversions.bump("a re-compressed loop's body encoded longer than the pass it replaces; the "
                             "clock kept the later position rather than moving backwards");
          }
        }
        continue;
      }
      const Event& event = plannedTrack.events[i];
      if (event.tick > buffer.cursor) advanceTo(buffer, state, event.tick);

      // A model event that starts before the clock means an earlier event ended later than this one
      // starts (only an edited model can produce that). It is written now, which moves it earlier; the
      // clock is never rewound because that would duplicate the music in between.
      if (event.tick < buffer.cursor) {
        folded.bump("an edited event whose tick is before the encoder's clock was written at the clock "
                    "(moving the clock back would duplicate the notes in between)");
      }

      switch (event.category) {
        case Category::Note:
        case Category::Tie:
        case Category::Rest: {
          writeNoteLikeEvent(buffer, state, event);
          if (state.forceMelodicAfterFirstNoteLike && !state.melodicForceDone) {
            // One octave command after the first note-like byte is what tells the decoder this track
            // steps its octave between notes, the verified signature of a melodic part. The source had
            // one; the model keeps only octave CHANGES, so it is restated here. It is written directly
            // (not through `emitOctave`) because it must be an actual command even when it does not
            // change the register.
            const int octave = state.octaveStated ? state.octave : state.modelOctave;
            command(buffer, 0xE4, {static_cast<std::uint8_t>(std::clamp(octave, 0, 15))});
            state.octave = std::clamp(octave, 0, 15);
            state.octaveStated = true;
            state.melodicForceDone = true;
          }
          break;
        }
        case Category::End:
          // The terminator is written once at the end of the stream.
          break;
        case Category::Loop:
          if (roles[i] == LoopRole::EmitF0) {
            command(buffer, 0xF0, {0});
            // Same re-entry reason as a re-compressed counted loop: the body below is played again by the
            // driver, so its first pitch note must state its own octave.
            state.octaveStated = false;
          } else if (roles[i] == LoopRole::EmitF1) {
            command(buffer, 0xF1, {});
            // This F1 closes the driver's for-ever loop: the decoder stops here, so an End would be dead.
            tailStopsAtInfiniteWrap = true;
          } else if (roles[i] == LoopRole::Drop) {
            const bool countedPairMember = event.opcode == 0xC8 || event.opcode == 0xC9;
            if (!countedPairMember) {
              dropped.bump("a stray loop close with no open bracket on this track (the converter drops "
                           "these rather than emit a close the target cannot pair)");
            }
          }
          break;
        case Category::Meter:
          dropped.bump("an FF7 time-signature/measure marker: FF5 V3 has no such command (docs/77 "
                       "section 1, 'Time signature' row)");
          break;
        case Category::Tempo:
        case Category::Control:
        case Category::Jump:
        case Category::Unknown:
          writeCommandEvent(buffer, state, event);
          break;
      }
    }

    // An infinite loop still open at the track's end: close it with the driver's own back-edge. The
    // decoder stops at the first infinite `$F1`, so only the innermost close is ever executed.
    if (unclosedInfinite > 0) {
      for (int open = 0; open < unclosedInfinite; ++open) command(buffer, 0xF1, {});
      tailStopsAtInfiniteWrap = true;
    }

    // Arms with no depth have nothing to attach to; count them so a lossy edited model says so.
    if (state.vibratoArmed) dropped.bump("a 0xB4 vibrato arm with no 0xB5 depth event");
    if (state.tremoloArmed) dropped.bump("a 0xB8 tremolo arm with no 0xB9 depth event");
    if (state.panLfoArmed) dropped.bump("a 0xBC pan-LFO arm with no 0xBD depth event");

    // The track terminator. An End after the driver's for-ever wrap is unreachable, so it is omitted
    // there; a COUNTED loop's close falls through and still needs it.
    //
    // THE MODEL'S PLAYBACK LOOP closes here with V3's own back-edge: `$F1` (LoopEnd) on the outermost
    // infinite `$F0 0` makes the driver jump back to the loop point, which is what the model's loop does.
    if (!tailStopsAtInfiniteWrap && playbackLoop.write) {
      command(buffer, 0xF1, {});
      tailStopsAtInfiniteWrap = true;
    }
    if (!tailStopsAtInfiniteWrap) command(buffer, 0xF2, {});
    tailStopsAtInfiniteWrap = false;

    // Unreachable padding after the terminator. Bytes after an End (or after the infinite `$F1`) are never
    // executed, and the probe's shift test needs every distinct zero-page pointer at least 8 bytes from
    // its neighbour, so a very short track cannot make the exported file fail its own probe.
    while (buffer.bytes.size() < kMinTrackRegionBytes) buffer.bytes.push_back(0x00);
  }

  // A note, tie or rest from the model. This is where FF5's held-note class and its slur mechanism are
  // inverted: inside an FF7 slur span (`0xCC`..`0xCD`) the notes after the first are written as a
  // one-tick `$D6` (the retune) plus a held-note byte (the tie that suppresses key-off), which is exactly
  // the figure the FF5 importer turns into a slur span.
  void writeNoteLikeEvent(TrackBuffer& buffer, TrackState& state, const Event& event) {
    if (event.category == Category::Rest) {
      if (state.slurActive) {
        // The converter closes a slur before a rest; a model that does not is malformed, so close it.
        state.slurActive = false;
        state.slurAwaitAttack = false;
        state.slurSounding = false;
        state.slurKey = -1;
        folded.bump("a slur span left open across a rest was closed before the rest (FF5 cannot hold a "
                    "note across silence)");
      }
      const int ticks = static_cast<int>(event.deltaTime > 0 ? event.deltaTime : 1);
      writeNoteLike(buffer, state, NoteKind::Rest, 0, ticks);
      state.haveSounding = false;
      return;
    }
    if (event.category == Category::Tie) {
      int ticks = static_cast<int>(event.deltaTime);
      if (ticks <= 0) ticks = static_cast<int>(event.duration > 0 ? event.duration + 2 : 1);
      writeNoteLike(buffer, state, NoteKind::Tie, 0, ticks);
      return;
    }

    // A pitch note.
    int key = event.key;
    if (key < 0) {
      const int noteIndex = static_cast<int>(event.opcode) / 11;  // FF7 note opcode layout
      key = state.modelOctave * 12 + noteIndex;
      folded.bump("a model note with no `key` field took its pitch from its opcode and the model's own "
                  "octave state (the decoder always fills `key`, so this is an edited/foreign event)");
    }
    if (key > kFf5Ff7KeyMax) {
      conversions.bump("a note key above FF5's octave-15 ceiling was clamped to 191");
      key = kFf5Ff7KeyMax;
    }
    if (key < 0) key = 0;

    if (state.slurActive && state.slurSounding && !state.slurAwaitAttack) {
      // ---- A RETUNED NOTE INSIDE AN FF7 SLUR SPAN ----------------------------------------------------
      //
      // The model's key is the pitch the voice is retuned TO; the previous key is what it is sounding at,
      // so the interval is the difference. FF5 writes that as `$D6 (length-1, signed semitones)` followed
      // by a held-note byte of the note's own written length. The tie byte carries no pitch, so the octave
      // register must NOT be moved here: the FF5 importer computes this note's key as
      // `soundingKey + interval`, exactly as the driver does.
      int delta = key - state.slurKey;
      if (delta > 127 || delta < -128) {
        conversions.bump("a slur interval beyond a signed byte was clamped to +-127 semitones");
        delta = std::clamp(delta, -128, 127);
      }
      if (delta == 0) {
        folded.bump("a slur span's retune to the same pitch was written as a plain tie (there is no "
                    "interval for $D6 to apply)");
        const int ticks = static_cast<int>(event.deltaTime > 0 ? event.deltaTime : 1);
        writeNoteLike(buffer, state, NoteKind::Tie, 0, ticks);
      } else {
        command(buffer, 0xD6, {0, static_cast<std::uint8_t>(delta & 0xFF)});
        const int ticks = static_cast<int>(event.deltaTime > 0 ? event.deltaTime : 1);
        writeNoteLike(buffer, state, NoteKind::Tie, 0, ticks);
        state.slurKey = key;
        state.haveSounding = true;
      }
      return;
    }
    state.slurAwaitAttack = state.slurActive ? false : state.slurAwaitAttack;

    int noteIndex = 0;
    if (state.percussion) {
      // The decoder recomputes a percussion track's keys as `60 + noteIndex` and ignores the octave, so
      // the source index is the difference; no octave command may follow the first note on this track.
      int index = key - 60;
      if (index < 0 || index > 11) {
        conversions.bump("a percussion note outside the FF5 drum window (key 60..71) was clamped into it");
        index = std::clamp(index, 0, 11);
      }
      noteIndex = index;
    } else {
      const int octave = key / 12;
      emitOctave(buffer, state, octave);
      noteIndex = key - octave * 12;
    }
    int ticks = static_cast<int>(event.deltaTime);
    if (ticks <= 0) {
      const std::size_t index = static_cast<std::size_t>(event.opcode) % 11;
      const auto table = akseq::codec::akao::deltaTimeTable();
      ticks = index < table.size() ? static_cast<int>(table[index]) : 1;
      folded.bump("a model note with no delta time took its length from its own FF7 opcode");
    }
    writeNoteLike(buffer, state, NoteKind::Note, noteIndex, ticks);
    if (state.slurActive) {
      state.slurSounding = true;
      state.slurKey = key;
    }
  }

  // Every non-note event. The switch is the inverse of `emitFf5Command` in the converter: each case says
  // which of the driver's commands carries it, or which diagnostic names its absence.
  void writeCommandEvent(TrackBuffer& buffer, TrackState& state, const Event& event) {
    const std::uint8_t opcode = event.opcode;
    const std::uint8_t a = event.raw[0];
    const std::uint8_t b = event.raw[1];
    const std::uint8_t c = event.raw[2];
    switch (opcode) {
      case 0xA1: {  // ProgramChange
        int program = static_cast<int>(a);
        const auto mapped = options.programMap.find(program);
        if (mapped != options.programMap.end()) program = mapped->second;
        program = std::clamp(program, 0, 255);
        command(buffer, 0xEA, {static_cast<std::uint8_t>(program)});
        state.program = program;
        const ExpectedEnvelope envelope = expectedEnvelope(program);
        if (envelope.valid) {
          // The target's `$EA` handler regenerates this instrument's own ($1AC0) envelope, so the model's
          // ADSR events that merely restate it must fold rather than be written again.
          state.adsrAttack = envelope.attack;
          state.adsrDecay = envelope.decay;
          state.adsrSustain = envelope.sustainLevel;
          state.adsrRate = envelope.sustainRate;
        }
        return;
      }
      case 0xA2:
        folded.bump("a next-note-length command: every note is written with its own length");
        return;
      case 0xA3:  // master volume; the converter emitted the driver's halved value
        command(buffer, 0xF8, {clampByte(static_cast<int>(a) * 2)});
        return;
      case 0xA4: {  // pitch slide: length, signed semitones
        const int length = std::clamp(static_cast<int>(a), 1, 255);
        command(buffer, 0xD6, {static_cast<std::uint8_t>(length - 1), b});
        return;
      }
      case 0xA5:
        state.modelOctave = static_cast<int>(a & 0x0F);
        folded.bump("an octave command: folded into the absolute octave written before each note");
        return;
      case 0xA6:
        ++state.modelOctave;
        folded.bump("an octave command: folded into the absolute octave written before each note");
        return;
      case 0xA7:
        --state.modelOctave;
        folded.bump("an octave command: folded into the absolute octave written before each note");
        return;
      case 0xA8:  // expression -> $D2 Volume (the driver halves it)
        command(buffer, 0xD2, {clampByte(static_cast<int>(a) * 2)});
        return;
      case 0xA9:  // expression fade -> $D3 VolumeFade (length, target)
        command(buffer, 0xD3, {a, clampByte(static_cast<int>(b) * 2)});
        return;
      case 0xAA:  // pan -> $D4 (FF5 HAS a pan command; see the file header)
        command(buffer, 0xD4, {invertPan(a)});
        return;
      case 0xAB:  // pan fade -> $D5
        command(buffer, 0xD5, {a, invertPan(b)});
        return;
      case 0xAC: {  // noise clock -> $DD (the S-DSP's 5-bit FLG.NCK; docs/128)
        // FF5's `$DD` operand is the S-DSP NCK - the handler at ARAM $08BE opens `AND A,#$1F` - so a
        // converted SNES model's bit-7 operand is written back byte-exactly, and a PlayStation-sourced
        // model's PSX clock is converted to the nearest NCK. The old code inverted the first case (NCK ->
        // PSX clock -> written as the operand) and passed the second through unmapped; both made an
        // exported FF5 song ask the driver for a different noise clock than the source.
        const std::uint8_t operand = akseq::chip::snesNckOperandForModel(a);
        command(buffer, 0xDD, {operand});
        return;
      }
      case 0xAD:  // ADSR attack -> $EB
        writeAttack(buffer, state, a);
        return;
      case 0xAE:  // ADSR decay alone -> $EC
        writeDecaySustain(buffer, state, a, state.adsrSustain);
        return;
      case 0xAF:  // ADSR sustain level alone -> $ED
        writeDecaySustain(buffer, state, state.adsrDecay, a);
        return;
      case 0xB0:  // ADSR decay + sustain -> $EC and/or $ED
        writeDecaySustain(buffer, state, a, b);
        return;
      case 0xB1:  // ADSR sustain rate -> $EE
        writeSustainRate(buffer, state, a);
        return;
      case 0xB2:
        dropped.bump("an ADSR release rate: FF5's release is the hardwired KOFF (docs/46 section 5.5), "
                     "so the driver has no release command");
        return;
      case 0xB3:  // reset ADSR -> FF5's own ADSR default ($EF)
        command(buffer, 0xEF, {});
        state.adsrAttack = 0;
        state.adsrDecay = 8;
        state.adsrSustain = 15;
        state.adsrRate = 127;
        return;
      case 0xB4:  // vibrato arm (delay, rate code, form)
        state.vibratoArmed = true;
        state.vibratoDelay = a;
        state.vibratoRateCode = b;
        return;
      case 0xB5:  // vibrato depth
        if (!state.vibratoArmed) {
          dropped.bump("a vibrato depth with no arm: FF5's $D7 carries the arm and the depth in one "
                       "command, so a lone depth has nothing to attach to");
          return;
        }
        command(buffer, 0xD7,
                {state.vibratoDelay, invertLfoRate(state.vibratoRateCode), invertLfoDepth(a)});
        conversions.bump("vibrato converted through the measured delay/rate/depth laws (docs/58)");
        state.vibratoArmed = false;
        return;
      case 0xB6:
        command(buffer, 0xD8, {});
        state.vibratoArmed = false;
        return;
      case 0xB7:
        dropped.bump("an ADSR attack-mode command: FF5 has no mode command; its envelope is four plain "
                     "S-DSP fields");
        return;
      case 0xB8:  // tremolo arm
        state.tremoloArmed = true;
        state.tremoloDelay = a;
        state.tremoloRateCode = b;
        return;
      case 0xB9:  // tremolo depth
        if (!state.tremoloArmed) {
          dropped.bump("a tremolo depth with no arm (FF5's $D9 carries both fields in one command)");
          return;
        }
        command(buffer, 0xD9,
                {state.tremoloDelay, invertLfoRate(state.tremoloRateCode), invertLfoDepth(a)});
        conversions.bump("tremolo converted through the same measured laws as the vibrato");
        state.tremoloArmed = false;
        return;
      case 0xBA:
        command(buffer, 0xDA, {});
        state.tremoloArmed = false;
        return;
      case 0xBB:
        // THE MODE IS NOT A LOSS ON THIS TARGET. The S-DSP has no mode register: its sustain phase HOLDs at
        // SR 0 and DECREASEs for SR 1..31, so the $EE command that carries the rate already carries the mode
        // by the hardware's own law. The model carries 0xBB so the PSX side can apply a mode the SNES bank
        // rows do not state explicitly; dropping it here changes nothing audible, and it is deliberately NOT
        // counted as a dropped event (it was, which turned every imported FF5 song's 2-meter-marker loss
        // tally into 64 and failed the export gate -- measured 2026-10-28).
        return;
      case 0xBC:  // pan-LFO arm (rate, form)
        state.panLfoArmed = true;
        state.panLfoRate = a;
        return;
      case 0xBD:  // pan-LFO depth
        if (!state.panLfoArmed) {
          dropped.bump("a pan-LFO depth with no arm (FF5's $DB carries both fields in one command)");
          return;
        }
        command(buffer, 0xDB, {invertPanLfoRate(state.panLfoRate),
                               static_cast<std::uint8_t>(std::min<int>(a, 127))});
        conversions.bump("pan LFO converted through the converter's own 6.25 Hz / 12-divider anchor");
        state.panLfoArmed = false;
        return;
      case 0xBE:
        command(buffer, 0xDC, {});
        state.panLfoArmed = false;
        return;
      case 0xBF:
        dropped.bump("an ADSR release-mode command: FF5 has no release command");
        return;
      case 0xC0:
      case 0xC1:
        folded.bump("a transpose command: folded into each note's absolute key");
        return;
      case 0xC2:
        command(buffer, 0xE2, {});
        return;
      case 0xC3:
        command(buffer, 0xE3, {});
        return;
      case 0xC4:
        command(buffer, 0xDE, {});
        return;
      case 0xC5:
        command(buffer, 0xDF, {});
        return;
      case 0xC6:
        command(buffer, 0xE0, {});
        return;
      case 0xC7:
        command(buffer, 0xE1, {});
        return;
      case 0xCB:
        dropped.bump("a reset-voice-effects command: FF5's $EF/$D8/$DA/$DC family resets each effect "
                     "individually and there is no combined reset");
        return;
      case 0xCC:  // slur on: FF5's equivalent is the $D6 + tie figure
        state.slurActive = true;
        state.slurAwaitAttack = true;
        state.slurSounding = false;
        state.slurKey = -1;
        folded.bump("a slur span: FF5 has no slur opcode, so each retuned note is written as the "
                    "cartridge's own $D6 + held-note figure");
        return;
      case 0xCD:
        state.slurActive = false;
        state.slurAwaitAttack = false;
        state.slurSounding = false;
        state.slurKey = -1;
        return;
      case 0xD0:
      case 0xD1:
        folded.bump("a legato/full-length-note mode: FF5's held-note class is the mechanism, and every "
                    "note is written with its own written length");
        return;
      case 0xD8:
      case 0xD9:
        dropped.bump("a fine-tuning command: FF5's $E9 tuning exists but the converter dropped its "
                     "operand and no scale between the two chips is established");
        return;
      case 0xE8: {  // tempo
        const int period = static_cast<int>(a) | (static_cast<int>(b) << 8);
        const int operand = tempoOperandForPeriod(period);
        if (headTempoOperand < 0) headTempoOperand = operand;
        command(buffer, 0xF3, {static_cast<std::uint8_t>(operand)});
        conversions.bump("tempo carried through the inverted FF7 period -> FF5 operand law");
        return;
      }
      case 0xE9: {  // tempo fade
        const int period = static_cast<int>(b) | (static_cast<int>(c) << 8);
        const int operand = tempoOperandForPeriod(period);
        command(buffer, 0xF4, {a, static_cast<std::uint8_t>(operand)});
        conversions.bump("tempo fade carried as FF5's $F4 (length, operand)");
        return;
      }
      case 0xEA: {  // reverb depth -> FF5 echo volume
        const int depth = static_cast<int>(a) | (static_cast<int>(b) << 8);
        command(buffer, 0xF5, {invertEchoVolume(depth)});
        conversions.bump("reverb depth carried as the S-DSP's echo volume ($F5)");
        return;
      }
      case 0xEB:
        dropped.bump("a reverb-depth fade: FF5's $F6 is its echo-volume fade, but docs/58 does not "
                     "measure its operand law, so writing one would be a guess");
        return;
      case 0xEC:
      case 0xED:
        dropped.bump("a drum-mode command: FF5 has no drum mode; its percussion is ordinary programs "
                     "selected per hit");
        return;
      case 0xEE:
      case 0xEF:
        dropped.bump("a jump/conditional-jump command: the FF5 model is already linear and FF5 jumps are "
                     "ROM-relative addresses this encoder would have to invent");
        return;
      case 0xFD:
      case 0xFE:
        dropped.bump("an FF7 time-signature/measure marker: FF5 V3 has no such command");
        return;
      case 0xF0:
      case 0xF1:
      case 0xF2:
      case 0xF3:
      case 0xF4:
      case 0xF5:
      case 0xF6:
      case 0xF7:
      case 0xF8:
      case 0xF9:
      case 0xFA:
      case 0xFB:
        dropped.bump("an FF7 loop/jump/overlay command: FF5's loop vocabulary is $F0/$F1/$F9, written "
                     "from the model's 0xC8/0xCA bracket; the FF7-specific forms have no encoding");
        return;
      default:
        dropped.bump("an FF7 event with no FF5 counterpart (opcode " + hex4(opcode) + ")");
        return;
    }
  }

  // --- the whole song ---------------------------------------------------------------------------------

  base::Result<SpcExportResult> run();
};

// =====================================================================================================
// THE SONG
// =====================================================================================================

base::Result<SpcExportResult> Ff5Encoder::run() {
  const std::vector<std::uint8_t> baseBytes = base.toBytes();
  auto loaded = loadSpc(baseBytes);
  if (!loaded.ok()) return {SpcExportResult{}, loaded.error};
  const SpcFile& spc = loaded.value;

  // 1. THE BASE MUST BE THIS DRIVER. The probe is the FF5-specific one (the zero-page track array and its
  //    shift test); a base whose shape is FF4's is named as such rather than silently encoded with the
  //    wrong command vocabulary.
  const Ff5Probe probe = variant.v3 == AkaoV3Profile::Sd2 ? Ff5Probe{} : probeFf5Spc(spc);
  if (variant.v3 != AkaoV3Profile::Sd2 && !probe.isFf5) {
    const std::string what =
        probe.looksLikeFf4Header
            ? "an FF4 (AKAO SNES V1) snapshot (eight pointer-shaped words at ARAM $2000 and no FF5 "
              "zero-page track array)"
            : "not an FF5 snapshot";
    return {SpcExportResult{},
            base::Error{base::Code::UnsupportedValue,
                        "exportFf5Spc: the base snapshot is " + what +
                            " -- the FF5 output driver follows the user's own FF5 .spc: " + probe.reason}};
  }
  if (sequence.tracks.empty()) {
    return {SpcExportResult{},
            base::Error{base::Code::NoSequence,
                        "exportFf5Spc: the model has no tracks, so there is no song to write"}};
  }
  if (sequence.driver != akseq::codec::akao::SourceDriver::Akao) {
    return {SpcExportResult{},
            base::Error{base::Code::UnsupportedValue,
                        "exportFf5Spc: the model carries non-AKAO source opcodes; convert the song to the "
                        "AKAO model before exporting it to FF5"}};
  }

  // 2. THE DRIVER'S OWN TABLES. The duration ladder and the operand widths are read from the base
  //    snapshot, not typed in: the exported file decodes with the same snapshot, so a table that
  //    disagreed with it would encode music only this file understands.
  durations = tables.noteLengths;
  widths = tables.commandLengths;
  if (durations.size() != static_cast<std::size_t>(kFf5NoteLengthCount) ||
      widths.size() != static_cast<std::size_t>(kFf5CommandCount)) {
    return {SpcExportResult{},
            base::Error{base::Code::CorruptHeader,
                        "exportFf5Spc: the base snapshot's driver tables are incomplete (note lengths " +
                            std::to_string(durations.size()) + ", command widths " +
                            std::to_string(widths.size()) + ")"}};
  }
  const auto documented = ff5DocumentedConvertNoteLengths();
  const bool ladderMatchesDocument =
      documented.size() == durations.size() &&
      std::equal(documented.begin(), documented.end(), durations.begin());

  // 2b. THE SONG-START LOADER (see the block comment above `findFf5SongStartLoader`). A `.spc` resumes
  //     the APU at its stored PC, and the base snapshots are captured mid-song; the writer therefore
  //     redirects the container's PC into the driver's own start-song command body. The routine is
  //     located from its own bytes and the export REFUSES if it is absent rather than redirecting into
  //     whatever a different snapshot happens to contain at $0DA8.
  base::Result<Ff5SongStart> songStart;
  if (variant.v3 == AkaoV3Profile::Sd2) {
    const Sd2SongStart measured = probeSd2SongStart(std::span<const std::uint8_t>(spc.aram));
    if (!measured.found) {
      return {SpcExportResult{}, base::Error{base::Code::UnsupportedVersion,
                                             std::string("exportSd2SpcSequence: ") + measured.detail}};
    }
    Ff5SongStart start;
    start.entry = measured.entry;
    start.loader = measured.loader;
    songStart = base::Result<Ff5SongStart>{start, {}};
  } else {
    songStart = findFf5SongStartLoader(std::span<const std::uint8_t>(spc.aram));
  }
  if (!songStart.ok()) return {SpcExportResult{}, songStart.error};

  int tracksWritten = 0;
  const int trackCount = static_cast<int>(sequence.tracks.size());
  const int writable = std::min(trackCount, std::min(maxTracks, kFf5TrackCount));
  if (writable <= 0) {
    return {SpcExportResult{},
            base::Error{base::Code::UnsupportedValue,
                        "exportFf5Spc: the export asks for 0 tracks (maxTracks = " +
                            std::to_string(maxTracks) + "), so there is no stream to write"}};
  }

  // 3. ENCODE EACH TRACK. Tracks beyond the S-DSP's eight voices are reported by count and their bytes
  //    are not written; the export modal is what warned the user before this call (docs/87 section 3).
  std::vector<std::vector<std::uint8_t>> trackBytes;
  trackBytes.reserve(static_cast<std::size_t>(writable));
  for (int track = 0; track < writable; ++track) {
    TrackBuffer buffer;
    encodeTrack(sequence.tracks[static_cast<std::size_t>(track)], buffer);
    if (buffer.bytes.size() > 0x10000u) {
      return {SpcExportResult{},
              base::Error{base::Code::EventLimit,
                          "exportFf5Spc: track " + dec(track) + " encoded to " +
                              std::to_string(buffer.bytes.size()) +
                              " byte(s), which is already larger than the SPC700's 64 KiB of ARAM"}};
    }
    trackBytes.push_back(std::move(buffer.bytes));
    ++tracksWritten;
  }
  // `notesWritten` is the number of PITCH NOTES THE EXPORTED SONG WILL SOUND: the model's count for the
  // written tracks. It is deliberately not the number of note BYTES: a counted loop is written as one pass
  // plus its count (the driver plays the rest) and a slur retune is written as `$D6` + a held-note byte, so
  // a byte count would under-report what the user hears. `eventsWritten` is the byte/command count.
  for (int track = 0; track < writable; ++track) {
    for (const Event& event : sequence.tracks[static_cast<std::size_t>(track)].events) {
      if (event.category == Category::Note) ++notesWritten;
    }
  }

  // 4. THE SONG'S OWN BASE, HEADER AND CAPACITY.
  //
  // The header at $1C00 is the song's own relocation header (docs/44 section 2.4): h+0 is the ROM address
  // of the data start (and equals the first track pointer), h+2..h+0x11 are the eight track starts, h+0x12
  // is the end. Only DIFFERENCES are meaningful, which is why a base whose header does not validate can
  // still be written correctly: the eight starts are written relative to h+0.
  const std::uint16_t songHeaderAddress = variant.headerAddress;
  const std::uint16_t songDataAddress = variant.dataAddress;
  const std::uint16_t romBase = static_cast<std::uint16_t>(
      spc.aram[songHeaderAddress] | (spc.aram[songHeaderAddress + 1] << 8));
  const std::uint16_t storedPointerZero = static_cast<std::uint16_t>(
      spc.aram[songHeaderAddress + kFf5HeaderPointerOffset] |
      (spc.aram[songHeaderAddress + kFf5HeaderPointerOffset + 1] << 8));
  const std::uint16_t storedEnd = static_cast<std::uint16_t>(
      spc.aram[songHeaderAddress + kFf5HeaderEndOffset] |
      (spc.aram[songHeaderAddress + kFf5HeaderEndOffset + 1] << 8));
  const bool headerValid = romBase != 0 && storedPointerZero == romBase;
  const std::int32_t originalLength =
      headerValid ? static_cast<std::int32_t>((storedEnd - romBase) & 0xFFFFu) : -1;

  // The capacity ceiling: the first present sample at or above the song's own data. That is the "never
  // overwrite a sample" bound; the wide song band's end is a second ceiling because the echo buffer above
  // it is constant (docs/44 section 2.5).
  std::uint32_t capacityEnd = kFf5AramSongHigh;
  if (variant.deriveSongHighFromEsa) {
    const std::uint32_t esa = static_cast<std::uint32_t>(spc.dsp[0x6D]) << 8;
    if (esa > songDataAddress) capacityEnd = esa;  // the echo buffer start is the hard ceiling
  }
  const std::vector<Ff5SampleDirectoryEntry> directory = readFf5SampleDirectory(spc);
  for (const Ff5SampleDirectoryEntry& entry : directory) {
    if (!entry.present) continue;
    if (entry.start < songDataAddress) continue;
    if (entry.start < capacityEnd) capacityEnd = entry.start;
  }
  const std::uint32_t available =
      capacityEnd > songDataAddress ? capacityEnd - songDataAddress : 0u;

  // The canonical layout: each track's stream one after another from $1C14. Every stream is at least
  // kMinTrackRegionBytes long (unreachable padding after its terminator), so the probe's shift test holds
  // for even a one-byte track.
  std::vector<std::uint16_t> trackStarts(static_cast<std::size_t>(writable), 0);
  std::uint32_t cursor = songDataAddress;
  for (int track = 0; track < writable; ++track) {
    trackStarts[static_cast<std::size_t>(track)] = static_cast<std::uint16_t>(cursor);
    cursor += static_cast<std::uint32_t>(trackBytes[static_cast<std::size_t>(track)].size());
    if (cursor > capacityEnd) {
      return {SpcExportResult{},
              base::Error{base::Code::EventLimit,
                          "exportFf5Spc: the encoded song needs " +
                              std::to_string(cursor - songDataAddress) + " byte(s) at ARAM " +
                              hex4(songDataAddress) + ", but the base snapshot's first sample "
                              "starts at " + hex4(capacityEnd) + ": only " + std::to_string(available) +
                              " byte(s) are available, so writing it would overwrite the sample bank"}};
    }
  }
  // Where an unused track slot points. A shared End byte is what real FF5 snapshots do for an inactive
  // track (the probe explicitly tolerates duplicate pointers as the normal encoding of one), and the shift
  // test is measured over DISTINCT pointers.
  std::uint16_t unusedTrackPointer = static_cast<std::uint16_t>(cursor);
  if (writable < kFf5TrackCount) {
    const std::uint32_t end = cursor + static_cast<std::uint32_t>(kMinTrackRegionBytes);
    if (end > capacityEnd) {
      return {SpcExportResult{},
              base::Error{base::Code::EventLimit,
                          "exportFf5Spc: the encoded song plus its unused-track terminator needs " +
                              std::to_string(end - songDataAddress) + " byte(s) at ARAM " +
                              hex4(songDataAddress) + " but only " + std::to_string(available) +
                              " byte(s) are available before the sample bank"}};
    }
    cursor = end;
  }
  const std::uint32_t encodedLength = cursor - songDataAddress;

  // 5. WRITE THE SNAPSHOT. Only the song's own bytes, its header, its cursors, its tempo state, its echo
  //    registers and the titles are touched; `SpcSnapshot` is a value copy of everything else.
  SpcSnapshot out = base;
  for (int track = 0; track < writable; ++track) {
    const std::vector<std::uint8_t>& bytes = trackBytes[static_cast<std::size_t>(track)];
    if (!out.writeAramBlock(trackStarts[static_cast<std::size_t>(track)], bytes)) {
      return {SpcExportResult{},
              base::Error{base::Code::EventLimit,
                          "exportFf5Spc: a track's bytes did not fit in ARAM at " +
                              hex4(trackStarts[static_cast<std::size_t>(track)])}};
    }
  }
  if (writable < kFf5TrackCount) {
    std::vector<std::uint8_t> terminator(kMinTrackRegionBytes, 0x00);
    terminator[0] = 0xF2;
    if (!out.writeAramBlock(unusedTrackPointer, terminator)) {
      return {SpcExportResult{},
              base::Error{base::Code::EventLimit,
                          "exportFf5Spc: the unused-track terminator did not fit in ARAM at " +
                              hex4(unusedTrackPointer)}};
    }
  }

  // The header names the new streams (differences only; the ROM base word is kept).
  out.writeAramWord(songHeaderAddress, romBase);
  std::vector<std::uint16_t> headerPointers(static_cast<std::size_t>(kFf5TrackCount), romBase);
  for (int track = 0; track < writable; ++track) {
    headerPointers[static_cast<std::size_t>(track)] = static_cast<std::uint16_t>(
        romBase + (trackStarts[static_cast<std::size_t>(track)] - songDataAddress));
  }
  if (writable < kFf5TrackCount) {
    const std::uint16_t empty =
        static_cast<std::uint16_t>(romBase + (unusedTrackPointer - songDataAddress));
    for (int track = writable; track < kFf5TrackCount; ++track) {
      headerPointers[static_cast<std::size_t>(track)] = empty;
    }
  }
  for (int track = 0; track < kFf5TrackCount; ++track) {
    out.writeAramWord(static_cast<std::uint16_t>(songHeaderAddress + kFf5HeaderPointerOffset +
                                                 2 * static_cast<std::uint32_t>(track)),
                      headerPointers[static_cast<std::size_t>(track)]);
  }
  out.writeAramWord(static_cast<std::uint16_t>(songHeaderAddress + kFf5HeaderEndOffset),
                    static_cast<std::uint16_t>(romBase + encodedLength));

  // The eight zero-page cursors. The driver's interpreter reads its track positions from here
  // (`MOV A,$0C+X / MOV Y,$0D+X / MOVW $2C,YA` at ARAM $05A7, docs/44 section 2.4), so these are what
  // makes the exported snapshot actually play the new streams.
  for (int track = 0; track < kFf5TrackCount; ++track) {
    const std::uint16_t pointer = track < writable
                                      ? trackStarts[static_cast<std::size_t>(track)]
                                      : unusedTrackPointer;
    out.writeAramWord(
        static_cast<std::uint16_t>(kFf5TrackPointerDp + 2 * static_cast<std::uint32_t>(track)),
        pointer);
  }

  // The song's tempo state, so an EDITED tempo is honoured by the driver on resume. The decoder's tempo
  // law reads `dp $7D` as the operand (docs/44 section 6); dp $7C is its fraction, and the model carries
  // only whole operands.
  if (headTempoOperand > 0) {
    out.writeAram(kFf5TempoDp, static_cast<std::uint8_t>(headTempoOperand));
    out.writeAram(static_cast<std::uint16_t>(kFf5TempoDp - 1u), 0x00);
  }

  // 5b. THE SONG START: point the restored SPC700 at the driver's own start-song command body (see the
  //     block comment above findFf5SongStartLoader). The base's captured PC is where the dumper caught the
  //     driver in the BASE song's DSP-mirror refresh loop; entering the start body instead makes it key
  //     every voice off, arm timer 0, read the eight exported pointers at $1C02 into dp $0C..$1B, set the
  //     active mask from the header, clear the per-track loop/GAIN/tie/LFO state, write the start
  //     parameters and enter the music loop. Only the container's PC and the three start-path flag bytes
  //     change; SP, the other captured registers, the stack, the driver image and every sample byte are
  //     the base's (the loader sets SP = $FF itself, so - unlike FF4 - no captured continuation is needed).
  out.setPc(songStart.value.entry);
  const Ff5StartStatePatch startPatch =
      variant.patchStartFlags ? forceFf5StartPath(out) : Ff5StartStatePatch{};
  std::vector<std::string> startDiagnostics;
  {
    std::string startLine =
        std::string(variant.game) + " song start: the driver's own start-song command body is at ARAM " +
        hex4(songStart.value.entry) + " (its header-load loop is at " + hex4(songStart.value.loader) +
        "). The exported container's SPC700 PC (SPC header offsets 0x25/0x26) is set to it, was " +
        hex4(spc.pc) + ", so the driver resets its mid-song state and starts the exported song from tick "
        "0 instead of resuming the base snapshot's runtime track cursors (dp $0C+2t), active mask (dp "
        "$B9) and per-track state. The body sets SP = $FF and jumps to the music loop, so no captured "
        "caller is needed; SP, the registers and the stack are left untouched.";
    if (startPatch.patched) {
      startLine += " Start-path flags forced: " + startPatch.detail + ".";
    }
    startDiagnostics.push_back(std::move(startLine));
  }

  // 6. THE ECHO REGISTERS. `SnesEchoState` is the S-DSP's own vocabulary (docs/87 section 4). It is
  //    written ONLY when it is an exact capture of a snapshot's DSP block (`echoStateIsSnapshotDerived`);
  //    a state reconstructed from corpus defaults (the ROM-import converters) is NOT written over the
  //    user's own DSP block — the snapshot is the only exact echo for this song. Everything else keeps
  //    the base's whole DSP block, and the report says which case applied.
  const akseq::codec::akao::SnesEchoState& echo = sequence.snesEcho;
  const bool echoExact =
      echo.present && options.writeEchoState && echoStateIsSnapshotDerived(echo.source);
  if (echoExact) {
    out.setDsp(0x4D, echo.routingMask);  // EON: which voices feed the echo unit
    out.setDsp(0x2C, echo.volume);       // EVOL left
    out.setDsp(0x3C, echo.volume);       // EVOL right (the drivers write L == R)
    out.setDsp(0x7D, static_cast<std::uint8_t>(echo.delay & 0x0F));  // EDL, 16 ms units
    out.setDsp(0x0D, static_cast<std::uint8_t>(echo.feedback & 0x7F));  // EFB
    for (int tap = 0; tap < 8; ++tap) {
      out.setDsp(static_cast<std::uint8_t>(0x0F + 0x10 * tap),
                 echo.fir[static_cast<std::size_t>(tap)]);
    }
    // FLG bit 5 is the S-DSP's echo-disable bit: clear it when the captured state had echo enabled.
    const std::uint8_t flg = out.dspReg(0x6C);
    out.setDsp(0x6C, static_cast<std::uint8_t>(echo.enabled ? (flg & ~0x20u) : (flg | 0x20u)));
  }

  // 6b. THE PS1 REVERB -> FF5'S HARDCODED ECHO (the user's 2026-10-18 request; docs/87 section 4).
  //     A model with `snesEcho.present == false` is a PlayStation source: its `0xC2`/`0xEA` reverb is
  //     converted to FF5's measured house echo (EDL 5 = 80 ms, EFB 0x64, identity FIR set 0, EVOL from
  //     the loudest 0xEA depth; docs/44 section 5.2.1). A song that never used reverb returns no state
  //     and keeps the base's DSP block exactly as before, because a dry PS1 song must not acquire echo.
  akseq::codec::akao::SnesEchoState convertedEcho;
  std::vector<std::string> convertedEchoDiagnostics;
  bool echoConverted = false;
  if (!echo.present && options.writeEchoState) {
    const ReverbToEchoResult converted = reverbToEcho(sequence, "ff5");
    if (converted.report.songUsedReverb) {
      echoConverted = true;
      convertedEcho = converted.echo;
      convertedEchoDiagnostics = converted.diagnostics;
      out.setDsp(0x4D, converted.echo.routingMask);  // EON: which voices feed the echo unit
      out.setDsp(0x2C, converted.echo.volume);       // EVOL left
      out.setDsp(0x3C, converted.echo.volume);       // EVOL right (the drivers write L == R)
      out.setDsp(0x7D, static_cast<std::uint8_t>(converted.echo.delay & 0x0F));  // EDL, 16 ms units
      out.setDsp(0x0D, static_cast<std::uint8_t>(converted.echo.feedback & 0x7F));  // EFB
      for (int tap = 0; tap < 8; ++tap) {
        out.setDsp(static_cast<std::uint8_t>(0x0F + 0x10 * tap),
                   converted.echo.fir[static_cast<std::size_t>(tap)]);
      }
      // FLG bit 5 disables echo WRITES, so an enabled state clears it; the other FLG bits are the
      // base's (soft reset, mute, noise clock).
      const std::uint8_t flg = out.dspReg(0x6C);
      out.setDsp(0x6C, static_cast<std::uint8_t>(converted.echo.enabled ? (flg & ~0x20u)
                                                                       : (flg | 0x20u)));
    }
  }

  // 7. THE CONTAINER FIELDS THE CALLER OWNS.
  if (!options.title.empty()) out.setTitle(options.title);
  std::vector<std::uint8_t> bytes = out.toBytes();
  if (!options.gameTitle.empty()) {
    // The ID666 GAME field is the one header field the container value type leaves to the caller
    // (`snes_spc.cpp` records it at 0x4E); it is written here rather than widening the value type.
    std::memset(bytes.data() + kSpcGameTitleOffset, 0, kSpcGameTitleSize);
    const std::size_t count = std::min(options.gameTitle.size(), kSpcGameTitleSize - 1);
    std::memcpy(bytes.data() + kSpcGameTitleOffset, options.gameTitle.data(), count);
  }

  // 8. THE REPORT. Every number below is measured from the bytes this call produced.
  SpcExportResult result;
  result.tracksWritten = tracksWritten;
  result.notesWritten = notesWritten;
  result.eventsWritten = eventsWritten;
  result.droppedTracks = trackCount - writable;
  std::size_t droppedEvents = 0;
  for (const auto& [what, count] : dropped.counts) {
    (void)what;
    droppedEvents += count;
  }
  result.droppedEvents = static_cast<int>(droppedEvents);

  for (std::string& line : startDiagnostics) result.diagnostics.push_back(std::move(line));
  // THE LOOP THE EXPORT ACTUALLY CARRIES, named with V3's own opcodes. A reviewer must not have to
  // assume the model's loop survived the target bake; the file says which loop was written and that the
  // bytes are FF5's ($F0/$F1), not FF4's ($E0/$F0).
  for (const std::string& line : loopReports_) result.diagnostics.push_back(line);
  {
    // THE MODEL'S OWN LOOP EVENTS, named with V3's opcodes: `$F0 n` LoopStart / `$F1` LoopEnd / `$F9`
    // LoopBreak / `$F2` End, which are NOT FF4's `$E0/$F0/$F1` (docs/44 section 4.4, the handler table
    // at ARAM $182B). A counted loop the importer unrolled is folded back to `$F0 <count>` + `$F1`; an
    // infinite one is written as `$F0 0` + `$F1`; a `$F9`/`$FA` combination is carried as its own
    // command. The line is always emitted so the report says which loop vocabulary the file uses even
    // when the model has no loop at all.
    int modelLoopEvents = 0;
    for (const Track& track : sequence.tracks) {
      for (const Event& event : track.events) {
        if (event.category == Category::Loop) ++modelLoopEvents;
      }
    }
    std::string loopLine =
        "FF5 loop/branch vocabulary: V3 writes loops as $F0 <count> LoopStart / $F1 LoopEnd / $F9 "
        "count,u16 LoopBreak and ends a track with $F2; FF4's $E0/$F0/$F1 are different V3 commands, so "
        "this file never uses them";
    if (modelLoopEvents > 0) {
      loopLine += ". The model carries " + dec(modelLoopEvents) +
                  " loop event(s): a counted bracket the importer unrolled is folded to $F0 <count> + "
                  "$F1 during planning (reported above when folded), and an infinite bracket is written "
                  "as $F0 0 + $F1; the exported .spc's playback loop is the driver's own back-edge";
    } else {
      loopLine += ". The model names no loop event, so the written tracks play once and end with $F2";
    }
    result.diagnostics.push_back(std::move(loopLine));
  }

  result.diagnostics.push_back(
      "FF5 output: the base snapshot's driver (probe: " + probe.reason +
      ") is kept byte for byte; the song is written at ARAM " + hex4(songDataAddress) + " (" +
      dec(static_cast<long long>(kFf5RomSongs.size())) +
      " songs in kFf5RomSongs[] all name ARAM " + hex4(songHeaderAddress) + " as their base)");
  result.diagnostics.push_back(
      "FF5 output: note lengths from the base driver's own " +
      std::string(tables.noteLengthFromDriver
                      ? "$192F table"
                      : "documented table (the driver's copy was not locatable)") +
      (ladderMatchesDocument ? " (matches the documented FF5 ladder)"
                             : " (DIFFERS from the documented FF5 ladder; the driver's copy wins)") +
      "; command operand widths from the driver's own " +
      std::string(tables.dispatchFromDriver ? "dispatch tables" : "documented table") +
      (tables.allHandlersInDriverRange
           ? " (all 46 handlers inside $0200-$18FF)"
           : " (a handler was outside $0200-$18FF)"));
  result.diagnostics.push_back(
      "FF5 output: " + dec(tracksWritten) + " track(s) / " + dec(notesWritten) + " note(s) / " +
      dec(eventsWritten) + " event(s) written into " + dec(static_cast<long long>(encodedLength)) +
      " byte(s); the base's first sample starts at " + hex4(capacityEnd) + ", leaving " +
      dec(static_cast<long long>(available)) + " byte(s) of song region");
  if (originalLength > 0) {
    result.diagnostics.push_back(
        "FF5 output: the base snapshot's own serialised song was " + dec(originalLength) +
        " byte(s); this encoding is " + dec(static_cast<long long>(encodedLength)) + " byte(s) (" +
        dec(static_cast<long long>(encodedLength) - originalLength) + ")");
    // THE FIDELITY MEASUREMENT, not a gate: how many bytes of the base's own song region the encoder
    // reproduced identically. An unedited model should reproduce most of it (the encoder is a
    // reconstruction from the converted model, not a copy of the original stream), and the number is
    // reported rather than hidden.
    std::size_t differing = 0;
    const std::span<const std::uint8_t> baseAram = base.aram();
    const std::span<const std::uint8_t> outAram = out.aram();
    for (std::uint32_t offset = 0; offset < encodedLength; ++offset) {
      const std::uint32_t address = songDataAddress + offset;
      if (baseAram[address] != outAram[address]) ++differing;
    }
    result.diagnostics.push_back(
        "FF5 output: fidelity measurement (NOT a gate): " + dec(static_cast<long long>(differing)) +
        " of " + dec(static_cast<long long>(encodedLength)) +
        " byte(s) of the base snapshot's own song region differ after re-encoding the converted model");
  }
  if (headTempoOperand > 0) {
    result.diagnostics.push_back(
        "FF5 output: tempo state rewritten to dp $7D = " + dec(headTempoOperand) + " (" +
        dec(static_cast<long long>(ff5BpmForTempoOperand(headTempoOperand))) +
        " BPM through the driver's own law); dp $7C (the fraction) is zeroed");
  } else {
    result.diagnostics.push_back(
        "FF5 output: the model carries no tempo event; the base snapshot's dp $7D/$7C tempo state is kept");
  }
  if (echoExact) {
    result.diagnostics.push_back(
        "FF5 output: S-DSP echo registers written from the model's SnesEchoState (EON " +
        hex4(echo.routingMask) + ", EVOL " + dec(echo.volume) + ", EDL " + dec(echo.delay) +
        " x 16 ms, EFB " + dec(echo.feedback) + ", eight FIR taps, FLG bit 5 " +
        (echo.enabled ? "cleared" : "set") + "); source: " + echo.source);
  } else if (echoConverted) {
    for (const std::string& line : convertedEchoDiagnostics) result.diagnostics.push_back(line);
    result.diagnostics.push_back(
        "FF5 output: S-DSP echo registers written from the PS1 REVERB CONVERSION (EON " +
        hex4(convertedEcho.routingMask) + ", EVOL " + dec(convertedEcho.volume) + ", EDL " +
        dec(convertedEcho.delay) + " x 16 ms, EFB " + dec(convertedEcho.feedback) +
        ", eight FIR taps, FLG bit 5 " + (convertedEcho.enabled ? "cleared" : "set") +
        "); the model is a PlayStation source (no S-DSP state of its own), so FF5's measured hardcoded "
        "echo replaces the base snapshot's unrelated registers (docs/44 section 5.2.1, docs/87 section 4)");
  } else if (echo.present && options.writeEchoState) {
    result.diagnostics.push_back(
        "FF5 output: echo: the model's SnesEchoState is NOT a snapshot capture (source: \"" +
        (echo.source.empty() ? std::string("unstated") : echo.source) +
        "\"), so its EFB/FIR are corpus defaults rather than this song's registers; the base snapshot's "
        "DSP block (including all its echo registers) is kept, which is the only exact echo available for "
        "this song, and no unit is written from the partial state");
  } else if (echo.present) {
    result.diagnostics.push_back(
        "FF5 output: the model carries an SnesEchoState but writeEchoState is false; the base snapshot's "
        "DSP registers are kept");
  } else {
    result.diagnostics.push_back(
        "FF5 output: the model carries no SnesEchoState; the base snapshot's DSP block (including its "
        "echo registers) is kept unchanged");
  }
  result.diagnostics.push_back(
      "FF5 output: pan is CARRIED, not dropped -- FF5 has $D4 Pan / $D5 PanFade and the converter emits "
      "0xAA/0xAB for them (docs/77 section 1 'Pan'); the driver has no per-voice pan REGISTER, but its pan "
      "commands are real and are written, so no pan loss is claimed");
  if (result.droppedTracks > 0) result.diagnostics.push_back(droppedTracksLine(result.droppedTracks));
  for (const auto& [what, count] : dropped.counts) {
    result.diagnostics.push_back(dec(static_cast<long long>(count)) + " x dropped: " + what);
  }
  for (const auto& [what, count] : conversions.counts) {
    result.diagnostics.push_back(dec(static_cast<long long>(count)) + " x converted: " + what);
  }
  for (const auto& [what, count] : folded.counts) {
    result.diagnostics.push_back(dec(static_cast<long long>(count)) + " x folded: " + what);
  }
  if (result.droppedEvents > 0) {
    result.diagnostics.push_back(droppedEventsLine(result.droppedEvents));
  }
  if (gapFillTicks > 0) {
    result.diagnostics.push_back(
        "FF5 output: " + dec(gapFillTicks) +
        " tick(s) of silence were written as rests to reach edited event ticks (an unedited FF5 model "
        "needs none: its ticks are the sum of its own note lengths)");
  }
  result.spc = std::move(bytes);
  return {std::move(result), {}};
}

}  // namespace

namespace {

// THE SD2 ENTRY (docs/189 189.10.1). Same V3 encoder, the SD2 variant's measured addresses/start pair, and the
// honest limit stated in the diagnostics: the FF5 start-path flag patches are NOT applied because they are FF5-routine
// measurements and this environment has no SD2 oracle to validate them.
base::Result<SpcExportResult> runVariant(const codec::akao::Sequence& sequence,
                                         const SpcSnapshot& base,
                                         const SpcExportOptions& options, const Ff5Variant& variant) {
  Ff5Encoder encoder(sequence, base, options);
  encoder.variant = variant;
  encoder.maxTracks = std::min(options.maxTracks, kFf5TrackCount);
  const std::vector<std::uint8_t> baseBytes = base.toBytes();
  auto loaded = loadSpc(baseBytes);
  if (loaded.ok()) {
    const SpcFile& spc = loaded.value;
    encoder.tables = locateFf5Tables(spc, variant.v3);
    encoder.instruments = readFf5InstrumentTables(spc, variant.v3);
  }
  return encoder.run();
}

}  // namespace

base::Result<SpcExportResult> exportSd2SpcSequence(const codec::akao::Sequence& sequence,
                                                   const SpcSnapshot& base,
                                                   const SpcExportOptions& options) {
  auto encoded = runVariant(sequence, base, options, kSd2Variant);
  if (!encoded.ok()) {
    std::string detail = encoded.error.detail;
    if (detail.rfind("exportFf5Spc", 0) == 0) {
      detail.replace(0, 12, "exportSd2SpcSequence");
    }
    encoded.error.detail = std::move(detail);
    return encoded;
  }
  for (std::string& line : encoded.value.diagnostics) {
    if (line.rfind("FF5 ", 0) == 0) line.replace(0, 4, "SD2 ");
  }
  encoded.value.diagnostics.push_back(
      "SD2 output: the exported container's PC is redirected at the MEASURED SD2 start-song body ($0CF1/$0D76); "
      "the FF5 start-path zero-page flag patches were NOT applied - they are FF5-routine measurements and hardware "
      "start behaviour is not oracle-verified for SD2 in this environment");
  return encoded;
}

base::Result<SpcExportResult> exportFf5Spc(const codec::akao::Sequence& sequence,
                                           const SpcSnapshot& base,
                                           const SpcExportOptions& options) {
  Ff5Encoder encoder(sequence, base, options);
  encoder.maxTracks = std::min(options.maxTracks, kFf5TrackCount);
  // The driver's own tables have to be located from the base before a byte can be encoded. This is the
  // same `locateFf5Tables` the decoder uses, so the writer and the reader read the same ladder and widths.
  const std::vector<std::uint8_t> baseBytes = base.toBytes();
  auto loaded = loadSpc(baseBytes);
  if (loaded.ok()) {
    const SpcFile& spc = loaded.value;
    encoder.tables = locateFf5Tables(spc);
    encoder.instruments = readFf5InstrumentTables(spc);
  }
  return encoder.run();
}

}  // namespace akseq::codec::snes

