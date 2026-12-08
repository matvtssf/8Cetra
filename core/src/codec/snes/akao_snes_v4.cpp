// Akao Sequencer - the AKAO SNES V4 (Final Fantasy VI) decoder. See the header for why it reads the ROM
// and why it does not synthesise a `.spc`.

#include "akseq/codec/snes/akao_snes_v4.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <set>
#include <unordered_map>
#include <unordered_set>

namespace akseq::codec::snes {
namespace {

template <class T>
base::Result<T> failed(base::Code code, std::string detail) {
  base::Result<T> r;
  r.error.code = code;
  r.error.detail = std::move(detail);
  return r;
}

// THE SIZE OF THE SPC700'S ADDRESS SPACE, which is the space the assembled ARAM image models.
constexpr std::size_t kAramBytes = 0x10000;

// A HEX ADDRESS for a refusal sentence. Local to the file so a message cannot drift from the value it
// names at a call site.
std::string hexAddress(std::uint32_t value) {
  char buf[16];
  std::snprintf(buf, sizeof buf, "%X", value);
  return std::string(buf);
}

// The 14 ladder values, in INDEX order (docs/49 section 5). NOT sorted: `48` follows `64` and `36`
// follows `32`. A decoder that sorts them gives the wrong length for those two rows and therefore a
// wrong length for every note that uses them.
constexpr std::array<std::uint8_t, 14> kNoteLadder = {0xC0, 0x60, 0x40, 0x48, 0x30, 0x20,
                                                      0x24, 0x18, 0x10, 0x0C, 0x08, 0x06,
                                                      0x04, 0x03};

// The 60 operand widths for `$C4`..`$FF`, read from the ROM at 0x051E09 (ARAM $18F9).
//
// THESE ARE THE CARTRIDGE'S VALUES, AND THEY ARE NOT THE ONES docs/49 SECTION 4 PRINTS. The document
// states that this table "equals VGMTrans' `FF6_VCMD_LEN_TABLE` byte for byte" and lists a table that
// differs from the ROM at TWENTY of the sixty opcodes — measured by diffing the ROM bytes against the
// printed table, not by reading either one twice. The ROM is the witness here for the same reason it is
// everywhere else in this round: it is what the driver executes. The rows that differ, with the ROM's
// value first: `$D2` 0/1, `$D8` 0/1, `$DD` 1/0, `$E2` 1/2, `$E3` 0/1, `$E4` 0/2, `$E5` 0/2, `$E6` 0/3,
// `$E7` 0/2, `$E9` 1/2, `$EC` 0/2, `$ED` 0/2, `$F0` 1/2, `$F1` 2/0, `$F2` 1/0, `$F3` 2/0, `$F4` 1/3,
// `$F5` 3/2, `$F8` 2/0, `$FC` 2/0.
//
// WHY IT MATTERS EVEN THOUGH THE WALK READS THE ROM AT RUN TIME: this constant is the FALLBACK, and a
// fallback that disagrees with the driver is a silent desync the moment it is used. It is also what a
// test compares the ROM against, so it has to be the right answer rather than the printed one.
//
// The ROM's own semantics read correctly: `$E2 LoopStart` takes the count (1), `$E3 LoopEnd` takes
// nothing (0), `$E4`/`$E6` take nothing (0), `$F5 LoopBreak` takes count + a u16 (3), `$F6 Goto` takes a
// u16 (2), `$FC CpuControlledJump` takes a slot selector (2). The printed table gave `$F5` two and
// `$F6` three, which is the two swapped.
constexpr std::array<std::uint8_t, 60> kCommandLengths = {
    1, 2, 1, 2, 2, 3, 0, 3, 0, 2, 0, 1, 0, 0, 0, 0, 0, 0, 1, 0, 0, 1, 1, 1, 1, 1,
    1, 1, 1, 0, 1, 0, 0, 0, 0, 0, 1, 1, 1, 0, 0, 0, 0, 0, 1, 2, 1, 2, 1, 3, 2, 2,
    2, 0, 0, 0, 2, 0, 0, 0};

// The pitch table, ARAM $178F, byte-identical to FF5's (docs/49 section 7). `$1000` is the S-DSP's
// unity rate, so B at octave 4 plays at the sample's recorded rate.
constexpr std::array<std::uint16_t, 12> kPitchTable = {0x0879, 0x08FA, 0x0983, 0x0A14, 0x0AAD, 0x0B50,
                                                       0x0BFC, 0x0CB2, 0x0D74, 0x0E41, 0x0F1A, 0x1000};

// =============================================================================================
// CHRONO TRIGGER'S MODIFIED V4: THE COMMAND-LENGTH TABLE, AND THE FOUR COMMANDS IT CHANGES
// =============================================================================================
//
// WHY THIS TABLE AND NOT A PARAMETERISED COPY OF FF6'S. The two tables are byte-identical for 56 of
// their 60 entries; the four that differ are four commands that MEAN something else on CT, so the
// widths are a consequence of the meanings rather than a formatting choice. Carrying the table
// verbatim is the honest form: it is what the cartridge contains, measured at ROM 0x73891
// (driver base 0x0724C5 + 0x13CC) and confirmed at ARAM $15CC in all 92 CT `.spc` rips.
//
//   index  opcode  FF6 len / FF6 meaning              CT len / CT meaning
//     53    $F9     0  IncCpuSharedCounter             1  CpuControlledSetValue
//     54    $FA     0  ZeroCpuSharedCounter            3  CpuControlledJumpV2 (selector + u16 dest)
//     55    $FB     0  IgnoreMasterVolume              0  PercussionOn
//     56    $FC     2  CpuControlledJump               0  PercussionOff
//     57    $FD     0  End                             1  VolumeAlt (operand & $7F)
constexpr std::array<std::uint8_t, 60> kCtCommandLengths = {
    1, 2, 1, 2, 2, 3, 0, 3, 0, 2, 0, 1, 0, 0, 0, 0, 0, 0, 1, 0, 0, 1, 1, 1, 1, 1,
    1, 1, 1, 0, 1, 0, 0, 0, 0, 0, 1, 1, 1, 0, 0, 0, 0, 0, 1, 2, 1, 2, 1, 3, 2, 2,
    2, 1, 3, 0, 0, 1, 0, 0};

// CT's own names for the four changed opcodes; every other name is FF6's. The decoder stamps the
// mnemonic from here, so a CT song's event list cannot show FF6 vocabulary on a command that means
// something else.
constexpr const char* kCtCommandF9 = "CpuControlledSetValue";
constexpr const char* kCtCommandFA = "CpuControlledJumpV2";
constexpr const char* kCtCommandFB = "PercussionOn";
constexpr const char* kCtCommandFC = "PercussionOff";
constexpr const char* kCtCommandFD = "VolumeAlt";

// =============================================================================================
// BSGAME (RADICAL DREAMERS' V4): THE COMMAND-LENGTH TABLE AND THE EIGHT COMMANDS IT CHANGES
// =============================================================================================
//
// TRANSCRIBED FROM VGMTrans, THEN VERIFIED AGAINST THE CARTRIDGE. Source: `BSGAME_VCMD_LEN_TABLE` in
// `AkaoSnesScanner.cpp` lines 476-480 (the BSGAME minor-version table the scanner matches at the
// command-length table's ARAM address). Measured: byte-identical to the 60 bytes at ARAM $1864 in ALL 24
// `RDSNES/*.spc` snapshots (24/24). The FF6/CT/BSGAME tables agree on 52 of 60 entries; BSGAME differs
// from FF6 at:
//
//   index  opcode  FF6 len / FF6 meaning              BSGAME len / BSGAME meaning
//     51    $F7     2  EchoFeedbackFade               1  EchoFeedback (ONE byte)
//     52    $F8     2  EchoFirFade                    1  EchoFir (ONE byte, a filter index)
//     53    $F9     0  IncCpuSharedCounter            1  CpuControlledSetValue
//     54    $FA     0  ZeroCpuSharedCounter           3  CpuControlledJumpV2 (selector & $0F + u16 dest)
//     56    $FC     2  CpuControlledJump             0  PercussionOff
//     57    $FD     0  End                            1  Unknown1
//     39    $EB     0  End                            1  End (CONSUMES ONE OPERAND BYTE -- see below)
//
// `$EB` IS THE ONE DISCREPANCY BETWEEN VGMTrans' OWN TWO TABLES, and this build follows the DRIVER's:
// the BSGAME EVENT MAP still classes `$EB` as a zero-operand END (AkaoSnesSeq.cpp line 419), while the
// BSGAME LENGTH TABLE gives it one operand. The walk must consume exactly what the driver's dispatcher
// consumes -- the lengths ARE the driver's data, the event map is VGMTrans' interpretation -- so `$EB`
// takes one operand byte and then ends the track. The 24-file corpus contains ZERO `$EB` occurrences
// (every track ends on `$EC`, `$FF` or a loop), so no fixture can decide between the readings; the
// synthetic-stream test in `tests/rd_snes.cpp` pins the table reading instead of a guess.
constexpr std::array<std::uint8_t, 60> kBsGameCommandLengths = {
    1, 2, 1, 2, 2, 3, 0, 3, 0, 2, 0, 1, 0, 0, 0, 0, 0, 0, 1, 0, 0, 1, 1, 1, 1, 1,
    1, 1, 1, 0, 1, 0, 0, 0, 0, 0, 1, 1, 1, 1, 0, 0, 0, 0, 1, 2, 1, 2, 1, 3, 2, 1,
    1, 1, 3, 0, 0, 1, 0, 0};

// BSGAME's own names for the opcodes it redefines; every other name is FF6's. `$EB` keeps FF6's "End"
// even though its WIDTH is BSGAME's (1) -- the name states the control flow, the width is the table's.
constexpr const char* kBsGameCommandF4 = "VolumeAlt";
constexpr const char* kBsGameCommandF7 = "EchoFeedback";
constexpr const char* kBsGameCommandF8 = "EchoFir";
constexpr const char* kBsGameCommandF9 = "CpuControlledSetValue";
constexpr const char* kBsGameCommandFA = "CpuControlledJumpV2";
constexpr const char* kBsGameCommandFB = "PercussionOn";
constexpr const char* kBsGameCommandFC = "PercussionOff";
constexpr const char* kBsGameCommandFD = "Unknown1";
constexpr const char* kBsGameCommandFE = "Unknown0";

[[nodiscard]] std::uint16_t readU16(std::span<const std::uint8_t> bytes, std::size_t at) {
  return static_cast<std::uint16_t>(bytes[at] | (static_cast<std::uint16_t>(bytes[at + 1]) << 8));
}

// THE COMMAND NAMES, indexed by `opcode - $C4`. Taken from the verified handler map in docs/49 section 4;
// `?` is used for nothing here, because every one of the 60 was disassembled. Names matter more than they
// look: the converter's census is keyed by them, so a name that drifts makes a drop invisible.
constexpr const char* kCommandNames[60] = {
    "Volume",          // C4
    "VolumeFade",      // C5
    "Pan",             // C6
    "PanFade",         // C7
    "PitchSlide",      // C8
    "VibratoOn",       // C9
    "VibratoOff",      // CA
    "TremoloOn",       // CB
    "TremoloOff",      // CC
    "PanSlide",        // CD
    "PanSlideOff",     // CE
    "NoiseFreq",       // CF
    "NoiseOn",         // D0
    "NoiseOff",        // D1
    "PitchModOn",      // D2
    "PitchModOff",     // D3
    "EchoOn",          // D4
    "EchoOff",         // D5
    "Octave",          // D6
    "OctaveUp",        // D7
    "OctaveDown",      // D8
    "TransposeAbs",    // D9
    "TransposeRel",    // DA
    "Tuning",          // DB
    "ProgramChange",   // DC
    "AdsrAR",          // DD
    "AdsrDR",          // DE
    "AdsrSR",          // DF
    "AdsrSL",          // E0
    "AdsrDefault",     // E1
    "LoopStart",       // E2
    "LoopEnd",         // E3
    "SlurOn",          // E4
    "SlurOff",         // E5  (a four-byte `ret` stub: it does nothing)
    "LegatoOn",        // E6
    "LegatoOff",       // E7  (the same stub)
    "OnetimeDuration", // E8
    "JumpToSfxLo",     // E9
    "JumpToSfxHi",     // EA
    "End",             // EB
    "End",             // EC
    "End",             // ED
    "End",             // EE
    "End",             // EF
    "Tempo",           // F0
    "TempoFade",       // F1
    "EchoVolume",      // F2
    "PanFade",         // F3  (docs/49 names $F3 PanFade; the handler writes dp $50 and dp $8C)
    "MasterVolume",    // F4
    "LoopBreak",       // F5
    "Goto",            // F6
    "EchoFeedbackFade",// F7
    "EchoFirFade",     // F8
    "IncCpuSharedCounter",  // F9
    "ZeroCpuSharedCounter", // FA
    "IgnoreMasterVolume",   // FB
    "CpuControlledJump",    // FC
    "End",             // FD
    "End",             // FE
    "End",             // FF
};

// A TRACK STOPS FOLLOWING ITS LOOP AT THIS MANY TICKS. Not a musical limit — it is the same kind of
// bound as the event budget, and it exists because a V4 track's `$F6` is a LOOP: following it without a
// budget decodes the same music forever. Measured while establishing the model: an unbounded follow of
// `316 The Prelude` reaches 7,783,551 notes and 227 million ticks before any other limit trips.
//
// The number is chosen against the corpus rather than picked: the largest total tick count in the
// research census is 83,328 (`215 Blackjack`), so 200,000 is more than twice the longest song this
// soundtrack contains and still finite. A track that reaches it is reported as `GotoLoop` with the
// budget noted, NOT as a complete track.
constexpr std::int32_t kFf6JumpTickBudget = 200000;

[[nodiscard]] const char* commandName(std::uint8_t opcode, Ff6Variant variant) noexcept {
  if (opcode < kFf6FirstCommand) return "Note";
  // THE CT COMMANDS ARE NAMED BY THEIR OWN MEANING, not by FF6's name for the same byte. A
  // decoder that stamped "IncCpuSharedCounter" on a CT `$F9` would make every report about this
  // driver read the wrong command.
  if (variant == Ff6Variant::ChronoTrigger) {
    switch (opcode) {
      case 0xF9: return kCtCommandF9;
      case 0xFA: return kCtCommandFA;
      case 0xFB: return kCtCommandFB;
      case 0xFC: return kCtCommandFC;
      case 0xFD: return kCtCommandFD;
      default: break;
    }
  }
  // THE BSGAME COMMANDS ARE DIFFERENT FROM BOTH FF6'S AND CT'S, and five of them share a byte with a CT
  // command that means something else (`$F4` VolumeAlt vs CT's MasterVolume, `$F7`/`$F8` one-byte echo
  // vs CT's two-byte fades, `$FD` Unknown1 vs CT's VolumeAlt). The names come from VGMTrans' BSGAME map
  // (AkaoSnesSeq.cpp lines 531-543); `$EB`..`$EF` keep the FF6 End names.
  if (variant == Ff6Variant::BsGame) {
    switch (opcode) {
      case 0xF4: return kBsGameCommandF4;
      case 0xF7: return kBsGameCommandF7;
      case 0xF8: return kBsGameCommandF8;
      case 0xF9: return kBsGameCommandF9;
      case 0xFA: return kBsGameCommandFA;
      case 0xFB: return kBsGameCommandFB;
      case 0xFC: return kBsGameCommandFC;
      case 0xFD: return kBsGameCommandFD;
      case 0xFE: return kBsGameCommandFE;
      default: break;
    }
  }
  const std::size_t i = static_cast<std::size_t>(opcode - kFf6FirstCommand);
  return i < 60 ? kCommandNames[i] : "?";
}

// HOW A TRACK READS THE IMAGE. One helper, so the addressing rule appears in exactly one place: every
// pointer a V4 song carries is a ROM-side value, and the driver turns it into an ARAM address with the
// delta it computed at init. Doing it here rather than inline at each site is what makes the `$F6`
// destination and the track pointer provably the same law.
struct Image {
  std::span<const std::uint8_t> rom;
  std::int32_t delta = 0;  // rom - delta == aram

  [[nodiscard]] bool has(std::uint32_t romAddress) const {
    return romAddress < rom.size();
  }
  [[nodiscard]] std::uint8_t at(std::uint32_t romAddress) const { return rom[romAddress]; }
};

}  // namespace

// --- the documented tables, exposed for tests -------------------------------------------------

std::span<const std::uint8_t> ff6DocumentedNoteLengths() noexcept { return kNoteLadder; }
std::span<const std::uint8_t> ff6DocumentedCommandLengths() noexcept { return kCommandLengths; }
std::span<const std::uint16_t> ff6DocumentedPitchTable() noexcept { return kPitchTable; }

std::uint16_t ff6PitchTargetRoutine(int virtualNote, std::uint8_t scaleLow, std::uint8_t scaleHigh,
                                    std::uint8_t scaleAddend,
                                    std::span<const std::uint16_t> pitchTable) noexcept {
  // THE ROUTINE, OPCODE FOR OPCODE, with the SPC700's 8-bit registers and 16-bit accumulator kept
  // explicit. `$9B` is the scale byte, `$B5/$B6` the 16-bit working value, `$A4` the octave, `$B7/$B8`
  // the pitch-table entry. The measured listing is in docs/94 section 6C2; the operand-flow traps that
  // made a hand decode disagree with the hardware by 18 pre-shift units are the ones now spelled out:
  //  * after the second MUL the code moves the HIGH byte into A and the sum runs through ADDW, so the
  //    later `MOV A,$B5` sets A only and leaves Y holding that high byte (YA is NOT the low byte);
  //  * the `$F381+X` (scaleHigh) branch multiplies the HIGH byte of $B5 by scaleHigh and adds the whole
  //    $B5 word back, it does not use the low byte.
  if (pitchTable.size() < 12) pitchTable = kPitchTable;  // documented fallback, as elsewhere in this file
  const int note = virtualNote & 0xFF;
  const std::uint8_t octave = static_cast<std::uint8_t>(note / 12);
  const std::uint8_t scale = static_cast<std::uint8_t>(scaleLow + scaleAddend);  // 8-bit ADC
  const std::uint16_t entry = pitchTable[static_cast<std::size_t>(note % 12)];
  const std::uint8_t entryLow = static_cast<std::uint8_t>(entry & 0xFF);
  const std::uint8_t entryHigh = static_cast<std::uint8_t>(entry >> 8);

  // $06DD MUL YA: A = scale, Y = entryHigh -> YA = scale * entryHigh.
  std::uint16_t ya = static_cast<std::uint16_t>(scale * entryHigh);
  // $06E0-$06EA: Y = entryLow, A = scale, MUL YA -> A = high(scale*entryLow), Y = 0, ADDW $B5.
  const std::uint8_t entryLowProductHigh = static_cast<std::uint8_t>((scale * entryLow) >> 8);
  ya = static_cast<std::uint16_t>(ya + entryLowProductHigh);  // Y after ADDW is ya's high byte

  // $06EC-$06F7: the scaleHigh branch (the third tuning byte). MEASURED shape.
  if (scaleHigh != 0) {
    const std::uint8_t highByte = static_cast<std::uint8_t>(ya >> 8);
    const std::uint8_t productHigh = static_cast<std::uint8_t>((highByte * scaleHigh) >> 8);
    ya = static_cast<std::uint16_t>(productHigh + ya);
  }

  // $06FB-$0700: `BBS $9B.7` skips the table-entry add when the scale's bit 7 is SET.
  if ((scale & 0x80) == 0) ya = static_cast<std::uint16_t>(ya + entry);

  // $0702-$071F: shift by (octave - 4), LEFT for higher octaves and RIGHT for lower, in SIXTEEN BITS.
  if (octave > 4) {
    const unsigned steps = static_cast<unsigned>(octave) - 4u;
    ya = static_cast<std::uint16_t>(steps >= 16 ? 0u : (static_cast<std::uint32_t>(ya) << steps));
  } else if (octave < 4) {
    ya = static_cast<std::uint16_t>(ya >> (4u - static_cast<unsigned>(octave)));
  }
  return ya;
}

std::span<const std::uint8_t> ff6CtDocumentedCommandLengths() noexcept { return kCtCommandLengths; }
std::span<const std::uint8_t> ff6BsGameDocumentedCommandLengths() noexcept {
  return kBsGameCommandLengths;
}

std::span<const std::uint8_t> ff6DocumentedCommandLengthsForVariant(Ff6Variant variant) noexcept {
  switch (variant) {
    case Ff6Variant::FinalFantasy6: return ff6DocumentedCommandLengths();
    case Ff6Variant::ChronoTrigger: return ff6CtDocumentedCommandLengths();
    case Ff6Variant::BsGame: return ff6BsGameDocumentedCommandLengths();
  }
  return ff6DocumentedCommandLengths();
}

const char* ff6CommandNameForVariant(std::uint8_t opcode, Ff6Variant variant) noexcept {
  return commandName(opcode, variant);
}

// --- classification ---------------------------------------------------------------------------

Ff6NoteClass ff6ClassifyNoteOpcode(std::uint8_t opcode) noexcept {
  if (opcode <= 0xA7) return Ff6NoteClass::Note;              // indices 0..11
  if (opcode <= kFf6Index12MaxOpcode) return Ff6NoteClass::Index12;  // $A8-$B5
  if (opcode <= kFf6NoteMaxOpcode) return Ff6NoteClass::Index13;     // $B6-$C3
  return Ff6NoteClass::Note;  // unreachable for a note byte; the caller checks first
}

const char* ff6NoteClassName(Ff6NoteClass cls) noexcept {
  switch (cls) {
    case Ff6NoteClass::Note: return "note";
    case Ff6NoteClass::Index12: return kFf6Index12IsTie ? "tie" : "rest";
    case Ff6NoteClass::Index13: return kFf6Index12IsTie ? "rest" : "tie";
  }
  return "?";
}

bool ff6SuppressesKeyOff(Ff6NoteClass cls) noexcept {
  switch (cls) {
    case Ff6NoteClass::Index12: return kFf6Index12IsTie;
    case Ff6NoteClass::Index13: return !kFf6Index12IsTie;
    case Ff6NoteClass::Note: return false;
  }
  return false;
}

int ff6LengthForIndex(std::span<const std::uint8_t> ladder, int index) noexcept {
  if (index < 0 || static_cast<std::size_t>(index) >= ladder.size()) return 0;
  return ladder[static_cast<std::size_t>(index)];
}

// --- the image --------------------------------------------------------------------------------

base::Result<Ff6AramImage> buildFf6AramImage(std::span<const std::uint8_t> rom,
                                            const Ff6RomSong& song,
                                            std::uint32_t driverRomBase,
                                            Ff6Variant variant) {
  // THE DRIVER'S ROM COPY IS OPTIONAL AND THE SONG'S IS NOT. When the caller has located this image's own
  // driver window, it must fit; when it has not (`kFf6DriverBaseUnknown`) the copy is skipped -- the walk
  // reads the ROM through the song's own delta and the static tables fall back to the documented values,
  // so nothing here is made wrong by a driver window that was never found. What must fit is the SONG, and
  // the checks below enforce that either way.
  const bool haveDriver = driverRomBase != kFf6DriverBaseUnknown;
  // A CT driver image is LONGER than FF6's: its tables sit at +$1B6D/+$1BB3 in the image, where FF6's
  // end at +$17B6. BSGAME's ladder is higher still (+$1E3B). The window each variant's decode reads is
  // what has to fit.
  const std::uint32_t driverImageBytes = ff6DriverImageBytes(variant);
  if (haveDriver && rom.size() < static_cast<std::size_t>(driverRomBase) + driverImageBytes) {
    return failed<Ff6AramImage>(base::Code::CorruptHeader,
                                "the image is too small to hold the driver window at the address the "
                                "probe located");
  }
  // THE HEADER MUST BE WHERE THE TABLE SAYS, checked against the ROM rather than trusted: the table is
  // OURS (FF6 ships none), so a table/ROM mismatch is exactly the failure this check exists for.
  if (song.romHeader + 0x24 > rom.size()) {
    return failed<Ff6AramImage>(base::Code::TrackOutOfRange,
                                "the song's header runs past the end of the image");
  }
  if (song.romTrackRegion != song.romHeader + 0x24) {
    return failed<Ff6AramImage>(
        base::Code::CorruptHeader,
        "the table's track region is not header + 0x24: the V4 header sits 0x24 bytes BEFORE the "
        "region it describes (docs/49 section 3)");
  }
  if (song.romTrackRegion + song.span > rom.size()) {
    return failed<Ff6AramImage>(base::Code::TrackOutOfRange,
                                "the song's track region runs past the end of the image");
  }
  // The window base is the ROM window the header's addresses are expressed against, so this equality is
  // the table's own consistency condition.
  if (static_cast<std::uint32_t>(song.window) + song.trackRegionAddr != song.romTrackRegion) {
    return failed<Ff6AramImage>(
        base::Code::CorruptHeader,
        "window + track region address does not equal the track region's ROM offset");
  }

  // THE SONG'S COPY INTO ARAM MUST FIT, and this is the guard that makes the rule above a bound rather
  // than a promise. MEASURED BEFORE IT EXISTED: the CT cartridge's 12 mis-shaped headers have spans of
  // 49088..65532 bytes, and the `memcpy` below wrote the region at `$1C24` inside a 64 KiB vector -- up to
  // 7,200 bytes past the end of the allocation. `--snes-song 84 --report` exited 0xC0000374
  // (STATUS_HEAP_CORRUPTION), or silently corrupted the heap and crashed later. A region longer than
  // `kFf6SongRegionCapacity` cannot be copied into a 64 KiB ARAM image at all, so the decode must say so
  // instead of writing it. This check is duplicated in `ff6RomSongRegionProblem` deliberately: that one
  // refuses a ROM header with a caller-readable sentence, this one makes every other caller of the image
  // builder (tests, tools, the `.spc` route) safe by construction.
  if (static_cast<std::uint64_t>(ff6SongAramBase(variant)) + song.span > kAramBytes) {
    const std::uint64_t overflow =
        static_cast<std::uint64_t>(ff6SongAramBase(variant)) + song.span - kAramBytes;
    return failed<Ff6AramImage>(
        base::Code::CorruptHeader,
        "the song's track region (" + std::to_string(song.span) + " bytes) does not fit in the 64 KiB "
        "ARAM image: the driver copies a region to $" + hexAddress(ff6SongAramBase(variant)) +
        " and this one would write " + std::to_string(overflow) + " byte(s) past the end of ARAM");
  }

  Ff6AramImage image;
  image.bytes.assign(kAramBytes, 0);
  // The driver's code and static tables, read from the cartridge's own copy — the SAME bytes the SPC700
  // executes, at the address it executes them from. Skipped when this image's driver was not located.
  if (haveDriver) {
    std::memcpy(image.bytes.data() + kFf6DriverAramBase, rom.data() + driverRomBase,
                driverImageBytes);
  }

  // The song, relocated. `delta` is the one number that relates the two views: every ROM-side pointer in
  // this song becomes an ARAM address by subtracting it, which is the same `subw ya,$00` the driver runs
  // at ARAM $0AD1. The ARAM base is the VARIANT's own sequence-init immediate ($1C24/$2024/$2424).
  const std::uint16_t songAramBase = ff6SongAramBase(variant);
  image.delta = static_cast<std::int32_t>(songAramBase) -
                static_cast<std::int32_t>(song.romTrackRegion);
  std::memcpy(image.bytes.data() + songAramBase, rom.data() + song.romTrackRegion, song.span);

  // THE HEADER IS NOT COPIED, and that is deliberate: the driver reads it from `$1C00` before it relocates
  // the track pointers, and the decoder reads the same three fields out of the ROM directly. Copying it
  // would create a second copy that could disagree with the one the decode reports.
  base::Result<Ff6AramImage> out;
  out.value = std::move(image);
  return out;
}

// --- the song-region validity rule -------------------------------------------------------------

std::string ff6RomSongRegionProblem(const Ff6RomSong& song, std::uint32_t driverRomBase,
                                    Ff6Variant variant) {
  const std::uint32_t span = song.span;
  // 1. THE ARAM COPY CAPACITY. The driver's own sequence-init routine puts the region at $1C24 (FF6),
  //    $2024 (CT) or $2424 (BSGAME), so this is the exact room the format has for the variant -- not a
  //    chosen threshold. MEASURED: the twelve CT false positives are 49088..65532 bytes, so nine of them
  //    overflow this by 5,850..7,200 bytes; the old `memcpy` in `buildFf6AramImage` is what performed that
  //    out-of-bounds write.
  const std::uint32_t aramBase = ff6SongAramBase(variant);
  const std::uint32_t aramCapacity = kAramBytes - aramBase;
  if (span > aramCapacity) {
    return "its track region is " + std::to_string(span) +
           " bytes, but the driver copies the region into a 64 KiB ARAM image at $" +
           hexAddress(aramBase) + " and at most " + std::to_string(aramCapacity) +
           " bytes fit there, so " + std::to_string(span - aramCapacity) +
           " byte(s) would be written past the end of ARAM";
  }
  // 2. THE PLAUSIBILITY BOUND. A song region that occupies half the sound RAM cannot be a song the V4
  //    driver plays; MEASURED, the largest region in the two verified corpora is FF6's 9,248 bytes and
  //    CT's largest is 4,782. This is what refuses the three CT headers whose spans fit the ARAM copy but
  //    are still 49,088..57,028 bytes (indices 86, 90, 92): without it they would decode as silent wrong
  //    music instead of failing.
  if (span > kV4MaxTrackRegionSpan) {
    return "its track region is " + std::to_string(span) +
           " bytes, larger than the " + std::to_string(kV4MaxTrackRegionSpan) +
           "-byte maximum this build accepts for a V4 track region (the largest measured V4 song region "
           "is 9248 bytes, in FF6's table; Chrono Trigger's largest is 4782), so it cannot be a song's "
           "track data";
  }
  // 3. THE REGION MUST NOT BE THE DRIVER'S OWN BYTES. A region that overlaps the driver image located in
  //    this image is code and static tables, not song data. Skipped when no driver was located (the
  //    `.spc`/ARAM route passes `kFf6DriverBaseUnknown`; there the region address was checked as an ARAM
  //    address by `validateV4Song`).
  if (driverRomBase != kFf6DriverBaseUnknown) {
    const std::uint32_t driverImageBytes = ff6DriverImageBytes(variant);
    const std::uint64_t regionStart = song.romTrackRegion;
    const std::uint64_t regionEnd = regionStart + span;
    const std::uint64_t driverStart = driverRomBase;
    const std::uint64_t driverEnd = driverStart + driverImageBytes;
    if (regionStart < driverEnd && driverStart < regionEnd) {
      return "its ROM range 0x" + hexAddress(song.romTrackRegion) + "..0x" +
             hexAddress(static_cast<std::uint32_t>(regionEnd)) + " overlaps the V4 driver image at ROM 0x" +
             hexAddress(driverRomBase) + "..0x" + hexAddress(static_cast<std::uint32_t>(driverEnd)) +
             ": those bytes are the driver's code and static tables, not a song region";
    }
  }
  return {};
}

// --- the walk ---------------------------------------------------------------------------------

namespace {

// PER-TRACK REPLAY STATE. V4 keeps all of this in the driver's zero page — the octave and transpose in
// `$F600+x`/`$F721+x`, the slur and legato flags in the `$0151`-adjacent bytes, the loop counters in the
// `$0160` block — so modelling it per track is what the hardware does, not a simplification.
struct TrackState {
  int octave = kFf6OctaveStartDefault;
  int transpose = 0;
  int lastProgram = -1;
  bool slur = false;
  bool legato = false;
  // THE ONE-SHOT SLUR GATE (`$005D`/`$005E`). `$E4` clears it; the first note whose attack it suppresses
  // consumes it; and a note arriving with the gate already consumed re-keys (`$0473 bne $0490`). `$E6` has
  // no gate at all (docs/49 sections 8.2/8.3).
  // The one-shot gate's progress: 0 = no $E4 has armed it, 1 = armed and waiting for the note it makes
  // ATTACK, 2 = that note took it and the gate is waiting for the one note it RETUNES. $E6 never arms it.
  int slurGateArmed = 0;
  bool echoOn = false;
  bool noiseOn = false;
  bool pitchModOn = false;
  // CT's `$FB`/`$FC` percussion switch, as it stands at the current point of the walk (VGMTrans'
  // AKAOSNES_V4_CT model). FF6's `$FB`/`$FC` are different commands and never touch it. BSGAME's
  // `$FB`/`$FC` are the same pair as CT's and set the same flag.
  bool percussion = false;
  // =============================================================================================
  // BSGAME'S ONE-SHOT DURATION (`$E8`), AND WHY ONLY BSGAME APPLIES IT HERE
  // =============================================================================================
  //
  // VGMTrans' `EVENT_ONETIME_DURATION` (`$E8`, one byte) stores the operand and the NEXT NOTE USES IT AS
  // ITS LENGTH INSTEAD OF THE LADDER'S (`AkaoSnesSeq.cpp` EVENT_NOTE: `if (onetimeDuration != 0) { len =
  // onetimeDuration; onetimeDuration = 0; }`), then time advances by that length, not the ladder entry.
  // VGMTrans applies it for EVERY V4 minor version. This decoder did not, and for FF6 that is a recorded
  // documented loss (docs/50, STATE.md: `$E8` one-time duration is a counted drop -- 228 sites in 17 FF6
  // songs), not something to change this round: FF6 and CT decodes are pinned byte-for-byte by the
  // existing test suite and this task's requirement is to keep them identical.
  //
  // BSGAME USES IT HEAVILY AND IT IS NOT A COSMETIC DIFFERENCE. MEASURED over the 24 RDSNES snapshots:
  // 363 `$E8` sites; song 02 `Under the Moonlight` spends 169+ passes of a three-byte loop whose whole
  // body is `E8 14 62` (set length 20, play one note), and with the ladder's 192 ticks for that note the
  // track's max tick was 69,912 against VGMTrans' exported MIDI duration of 9,022; applying the override
  // gives 9,024 (the MIDI's own -2 staging). So for BsGame the duration is correct and the note records
  // `Ff6Note::durationOverridden` rather than silently carrying a ladder value that is not what plays.
  int onetimeDuration = 0;
  // Last values of the BSGAME one-byte commands, as the driver's shadows hold them at the current point.
  int lastAltVolume = -1;
  int lastEchoFeedback = -1;
  int lastEchoFir = -1;
  // One report-only diagnostic per track for the CPU-controlled/unknown BSGAME commands, so a song that
  // uses them says so once instead of flooding the (bounded) diagnostic list.
  bool cpuControlReported = false;
  bool unknownCommandReported = false;
  // `$E2 LoopStart count` pushes; `$E3 LoopEnd` pops and jumps back while the count has not expired.
  // Count 0 means infinite. Depth is bounded rather than trusted.
  struct LoopFrame {
    std::uint32_t startRomAddress = 0;
    std::int32_t startTick = 0;
    // Passes still to take AFTER the first, and whether the operand said "for ever". Two fields, because
    // one cell cannot mean both "the operand was 0" and "the count has run out".
    int remaining = 0;
    bool infinite = false;
    // WHICH PASS OF THE LOOP IS CURRENTLY RUNNING, 1-based, and the number `$F5 LoopBreak` compares its
    // operand against. V4's driver and VGMTrans both keep it: `AkaoSnesSeq::ReadEvent` initialises
    // `loopIncCount` to 1 when the `$E2` is read (its V4 branch) and increments it at every `$E3`, and
    // `EVENT_LOOP_BREAK` branches when `count == loopIncCount[innermost]`. See the `$F5` handler for the
    // measured defect the per-SITE counter it replaces produced.
    int pass = 1;
  };
  std::array<LoopFrame, kFf6LoopLevelMax> loops{};
  int loopLevel = 0;
  // Where the track has been, so a loop is DETECTED rather than run forever, AND THE TICK IT WAS THERE
  // AT. The census's `goto loop` is exactly "a `$F6` returned to a destination this track already
  // executed", so the same rule is used.
  //
  // THE TICK IS THE WHOLE POINT OF THE MAP. This was a `std::set` and the `$F6` handler stamped the loop
  // with `tick` -- the tick OF THE JUMP -- because the set could not say when the destination was
  // reached. MEASURED DEFECT THAT CAUSED (scratch/ff6/loopdest.py, Gau's theme): source track 2 ends
  // `$F6 Goto 0x75F9` at ROM 0x0087658, and `0x75F9` resolves to 0x00875F9 -- INSIDE the song and 0x5F
  // bytes BEFORE the `$F6`, i.e. a loop back into the tremolo figure at tick ~1530. The stamped tick
  // was 3012, the track's end. The FF7 layout places its `0xC8 LoopStart` at that tick
  // (akao_snes_v4_convert.cpp), so the exported track closed a loop on its own last byte: the figure
  // played pass 1 and then spun silently. Measured against the user's VGMTrans MIDI of the same song,
  // the two nylon-guitar tracks carried 246 notes each against the MIDI's 1024 over the same span --
  // the whole second pass never sounded.
  // Visit maps keyed so forward jumps inside counted `$E2..$E3` loops do not trip false loop stops
  // (`315b Ending Theme (part 2)`), while any `$F6` returning to depth-0 code, the same pass, or the same
  // nested loop state still stops or continues cleanly.
  struct LoopStackKey {
    std::uint32_t pc = 0;
    int depth = 0;
    std::array<std::uint32_t, kFf6LoopLevelMax> start{};
    std::array<int, kFf6LoopLevelMax> rem{};
    bool operator==(const LoopStackKey& o) const noexcept {
      return pc == o.pc && depth == o.depth && start == o.start && rem == o.rem;
    }
  };
  struct LoopStackKeyHash {
    std::size_t operator()(const LoopStackKey& k) const noexcept {
      std::size_t h = std::hash<std::uint32_t>{}(k.pc) ^ (static_cast<std::size_t>(k.depth) << 1);
      for (int i = 0; i < k.depth; ++i) {
        const std::size_t idx = static_cast<std::size_t>(i);
        h ^= std::hash<std::uint32_t>{}(k.start[idx]) + 0x9e3779b9u + (h << 6) + (h >> 2);
        h ^= static_cast<std::size_t>(k.rem[idx]) << (idx * 4);
      }
      return h;
    }
  };
  LoopStackKey makeLoopKey(std::uint32_t address) const noexcept {
    LoopStackKey k;
    k.pc = address;
    k.depth = loopLevel;
    for (int i = 0; i < loopLevel && i < kFf6LoopLevelMax; ++i) {
      const std::size_t idx = static_cast<std::size_t>(i);
      k.start[idx] = loops[idx].startRomAddress;
      k.rem[idx] = loops[idx].remaining;
    }
    return k;
  }
  std::unordered_map<std::uint32_t, std::int32_t> visitedAtDepth0;
  std::unordered_map<std::uint32_t, std::int32_t> visitedCurrentPass;
  std::unordered_map<LoopStackKey, std::int32_t, LoopStackKeyHash> visitedWithStack;
  std::unordered_set<std::uint32_t> usedExits;
};

void addDiagnostic(Ff6Song& song, std::string text) {
  // Bounded: a desynchronised walk can produce thousands of distinct complaints, and a diagnostic list
  // is a report rather than a log. The count is preserved through the walk's own counters.
  if (song.diagnostics.size() < 64) song.diagnostics.push_back(std::move(text));
}

}  // namespace

base::Result<Ff6Song> decodeFf6RomSong(std::span<const std::uint8_t> rom, const Ff6RomSong& song,
                                      const Ff6DecodeOptions& options, std::uint32_t driverRomBase) {
  // THE SONG-REGION VALIDITY RULE, BEFORE ANY BYTE IS COPIED. A header the format's permissive scan
  // predicate accepted is not necessarily a song; the CT cartridge's indices 83..94 are the measured
  // example, and this refusal is what makes opening one a NAMED error (exit code 1, the UI's
  // "could not open" sentence) instead of the heap corruption the ARAM copy performed before this rule.
  //
  // APPLIED ONLY TO A ROM DECODE. A caller that passed `kFf6DriverBaseUnknown` is the `.spc`/ARAM route
  // (`decodeFf6AramSongToFf7`), whose "ROM" is a synthetic view of a snapshot's ARAM: there the region's
  // address is an ARAM address that `validateV4Song` already checked, and the driver-overlap test below
  // would be comparing a synthetic offset with a base that does not exist. The ARAM route is still
  // protected from the copy overflow by the capacity guard inside `buildFf6AramImage`.
  if (driverRomBase != kFf6DriverBaseUnknown) {
    const std::string problem = ff6RomSongRegionProblem(song, driverRomBase, options.variant);
    if (!problem.empty()) {
      return failed<Ff6Song>(base::Code::CorruptHeader,
                             "the V4 header at ROM 0x" + hexAddress(song.romHeader) +
                                 " is not a song region: " + problem);
    }
  }
  auto imageResult = buildFf6AramImage(rom, song, driverRomBase, options.variant);
  if (!imageResult.ok()) {
    return failed<Ff6Song>(imageResult.error.code, imageResult.error.detail);
  }
  const Image img{rom, imageResult.value.delta};

  Ff6Song out;
  out.entry = &song;
  out.title = song.title;
  out.romHeader = song.romHeader;
  out.romTrackRegion = song.romTrackRegion;
  out.window = song.window;
  out.trackRegionAddr = song.trackRegionAddr;
  out.endAddr = song.endAddr;
  out.span = song.span;

  // --- the tables, READ FROM THE ROM, AT THE DRIVER'S OWN ADDRESSES ----------------------------------
  //
  // THE ADDRESSES ARE RELATIVE TO THE DRIVER'S BASE, not to the FF6 cartridge. The driver executes from
  // ARAM $0200, so each of its static tables sits at `driverRomBase + (aram - $0200)` in whatever image
  // is being read -- which for the FF6 cartridge is the absolute address docs/49 records, and for another
  // V4 cartridge is wherever its own copy of the driver was located. When no driver was located at all
  // the reads are SKIPPED, because reading an unrelated stretch of the cartridge and calling it the
  // driver's ladder is exactly the silent-wrong-table failure the checks below exist to catch.
  //
  // AND THE OFFSETS ARE THE VARIANT'S. Chrono Trigger's driver is a rearranged V4: the ladder and pitch
  // table sit at +$1BB3/+$1B6D where FF6's are at +$15D1/+$158F, and the command-length table at +$13CC
  // where FF6's is at +$16F9 (measured; docs/94). Using FF6's offsets on a CT image reads unrelated
  // driver bytes -- which is why the CT ROM decoded today only because those reads happened to fail their
  // content check and fall back to the documented tables, and why the documented table it fell back to
  // was the WRONG one for four opcodes.
  const bool haveDriver = driverRomBase != kFf6DriverBaseUnknown;
  const bool ct = options.variant == Ff6Variant::ChronoTrigger;
  const bool bsg = options.variant == Ff6Variant::BsGame;
  out.variant = options.variant;
  // THE OFFSETS ARE THE VARIANT'S, in ONE dispatch (`ff6*InDriver` in the header): FF6's ladder/pitch/
  // command tables are at +$15D1/+$158F/+$16F9, CT's rearranged copy at +$1BB3/+$1B6D/+$13CC, and
  // BSGAME's at +$1E3B/+$1DF5/+$1664. A variant `if` chain written out here would be a second place for
  // those numbers to drift; the header's helpers are the only copy.
  const std::uint32_t ladderInDriver = ff6NoteLadderInDriver(options.variant);
  const std::uint32_t commandInDriver = ff6CommandLengthsInDriver(options.variant);
  const std::uint32_t pitchInDriver = ff6PitchTableInDriver(options.variant);
  const std::span<const std::uint8_t> documentedCommands =
      ff6DocumentedCommandLengthsForVariant(options.variant);
  const std::uint32_t ladderAt = driverRomBase + ladderInDriver;
  const std::uint32_t commandAt = driverRomBase + commandInDriver;
  const std::uint32_t pitchAt = driverRomBase + pitchInDriver;
  out.tables.noteLadderRomAddress = haveDriver ? ladderAt : 0;
  out.tables.commandLengthRomAddress = haveDriver ? commandAt : 0;
  {
    const bool ladderInRange = haveDriver && ladderAt + kNoteLadder.size() <= rom.size();
    if (ladderInRange) {
      out.tables.noteLengths.assign(rom.begin() + ladderAt,
                                    rom.begin() + ladderAt + kNoteLadder.size());
      // A ladder that is not the ladder would silently change every duration, so it is CHECKED against
      // the documented values rather than merely read. This is the cheap form of the "a table whose
      // content is independently known" rule docs/49 section 2.1 uses to pin the whole mapping.
      out.tables.noteLadderFromRom =
          std::equal(out.tables.noteLengths.begin(), out.tables.noteLengths.end(), kNoteLadder.begin());
      if (!out.tables.noteLadderFromRom) {
        addDiagnostic(out, "the note ladder read from the located driver image is not the documented "
                           "ladder; the documented values are used and the ROM read is recorded as "
                           "failed");
      }
    }
    if (!out.tables.noteLadderFromRom) {
      out.tables.noteLengths.assign(kNoteLadder.begin(), kNoteLadder.end());
    }
  }
  {
    // THE COMMAND LENGTHS ARE CHECKED TOO, and that is a fix rather than symmetry. This table used to be
    // taken from the ROM whenever the read was in range, with no comparison: a wrong command-length table
    // does not fail loudly, it desynchronises the walk at the first command it crosses and produces
    // plausible music from the wrong bytes. The ladder and the pitch table were both compared; this one
    // was the gap, and it is the one that matters most for an image whose driver sits somewhere else.
    //
    // THE COMPARISON IS AGAINST THE VARIANT'S DOCUMENTED TABLE. Comparing a CT image's table against
    // FF6's would reject the four opcodes that make CT's driver CT's, and silently walk with FF6 widths.
    const bool inRange = haveDriver && commandAt + documentedCommands.size() <= rom.size();
    if (inRange) {
      out.tables.commandLengths.assign(rom.begin() + commandAt,
                                       rom.begin() + commandAt + documentedCommands.size());
      out.tables.commandLengthsFromRom =
          std::equal(out.tables.commandLengths.begin(), out.tables.commandLengths.end(),
                     documentedCommands.begin());
      if (!out.tables.commandLengthsFromRom) {
        addDiagnostic(out, "the command-length table read from the located driver image is not the "
                           "documented table; the documented values are used");
        out.tables.commandLengths.assign(documentedCommands.begin(), documentedCommands.end());
      }
    } else {
      out.tables.commandLengths.assign(documentedCommands.begin(), documentedCommands.end());
    }
  }
  {
    const bool inRange = haveDriver && pitchAt + 2 * kPitchTable.size() <= rom.size();
    out.tables.pitchTable.resize(kPitchTable.size());
    if (inRange) {
      for (std::size_t i = 0; i < kPitchTable.size(); ++i) {
        out.tables.pitchTable[i] = readU16(rom, pitchAt + 2 * i);
      }
      if (!std::equal(out.tables.pitchTable.begin(), out.tables.pitchTable.end(), kPitchTable.begin())) {
        addDiagnostic(out, "the pitch table read from the located driver image is not the documented "
                           "table; the documented values are used");
        out.tables.pitchTable.assign(kPitchTable.begin(), kPitchTable.end());
      }
    } else {
      out.tables.pitchTable.assign(kPitchTable.begin(), kPitchTable.end());
    }
  }

  // --- the V4 header, from the ROM -------------------------------------------------------------------
  out.headerBase = readU16(rom, song.romHeader);
  out.headerEnd = readU16(rom, song.romHeader + 2);
  for (int t = 0; t < kFf6TrackCount; ++t) {
    out.headerTrackPointers[static_cast<std::size_t>(t)] = readU16(rom, song.romHeader + 4 + 2 * t);
  }

  std::size_t budget = options.maxEventsPerTrack;
  if (budget == 0) {
    // A generous but finite bound. The largest real track in the census is ~1800 events, so this is two
    // orders of magnitude of headroom against a desynchronised walk and still terminates.
    budget = 200000;
  }

  out.tracks.resize(kFf6TrackCount);

  for (int t = 0; t < kFf6TrackCount; ++t) {
    Ff6Track& track = out.tracks[static_cast<std::size_t>(t)];
    track.index = t;
    track.startPointer = out.headerTrackPointers[static_cast<std::size_t>(t)];
    // THE HEADER'S SECOND POINTER SET IS THE PER-TRACK LOOP POINT, AND IT WAS BEING DISCARDED.
    //
    // The 36-byte V4 header holds the track pointer list TWICE -- `header+4..header+20` and
    // `header+20..header+36`. MEASURED over all 77 songs the two sets are identical for 75 and DIFFER for
    // exactly two, and in both cases the second set is an INTERIOR address inside that track's own span:
    //
    //   103 Awakening : all 8 differ (0x6444 -> 0x649D, 0x64F0 -> 0x6522, ... 0x6701 -> 0x6715)
    //   312 Fanatics  : track 6 interior (0xA369 -> 0xA3A8); tracks 7 and 8 point at the song's END address,
    //                   this format's encoding for NULL (docs/49 section 11)
    //
    // So the second set is the per-track loop pointer: a track that loops from its own start repeats the
    // start pointer, which is why the sets agree for 75 songs. `loopRomAddress` was only ever set from the
    // SEQUENCE's `$F6` destination, so the two songs with genuine interior loop points played with the wrong
    // loop. Read it here; the converter decides what to emit with it (see `headerAltIsInterior`).
    track.headerAltPointer = readU16(rom, song.romHeader + 20 + 2 * t);
    // A POINTER EQUAL TO THE END ADDRESS IS NULL (docs/49 section 11). Rejecting it instead is one of the
    // four traps the census had to handle, and it is how a track that does not exist is encoded.
    if (track.startPointer == song.endAddr) {
      track.end = Ff6TrackEnd::NotStarted;
      continue;
    }

    // THE REGION A TRACK MAY READ. Not the whole song: a track that runs past its own region is
    // desynchronised, and following it is how a walk manufactures tens of thousands of phantom notes out
    // of whatever follows the music.
    const std::uint32_t regionStart = song.romTrackRegion;
    const std::uint32_t regionEnd = song.romTrackRegion + song.span;

    // A CHANNEL START IS A 16-BIT OFFSET FROM THE TRACK REGION, NOT A WINDOW-RELATIVE ADDRESS.
    //
    // docs/49 section 3 gives the V4 header from VGMTrans' own `parseHeader`, and with it the predicate that
    // verifies a pointer list:
    //
    //     every track pointer t:  t == E (NULL)  or  (t - D) mod 0x10000 < span
    //
    // where D is the TRACK REGION address (the header's first word, `song.trackRegionAddr`). So the channel's
    // ROM address is `D + ((t - D) mod 0x10000)` -- which for every pointer at or above D is byte-for-byte the
    // `window + t` this code used to compute, because `window == region - D` in every song in the table. THAT
    // IS WHY 75 SONGS WORKED. It differs only when a pointer is BELOW D, where `window + t` underflows out of
    // the song: `105 Battle Theme` (D = 0xFE69) lists `FE69 0075 023F 0419 FF76 019F 0319 03CE`, and the six
    // below D resolved to 0x080075..0x0803CE -- the driver's area -- so they were rejected as out of range and
    // the song decoded as TWO tracks. That is the user's report: "The Battle Theme ONLY has two tracks
    // displaying, the two string tracks."
    //
    // Under the documented rule those six become D + 0x020C, 0x03D6, 0x05B0, 0x010D, 0x0336, 0x04B0 -- inside
    // the span, and five of them land exactly on a channel setup (`... F6 xx xx C4 vv DC pp C6 pp`, programs
    // 32..37, the instruments the cartridge plays on this song).
    track.startRomAddress =
        regionStart +
        ((static_cast<std::uint32_t>(track.startPointer) - song.trackRegionAddr) & 0xFFFFu);
    // THE LOOP POINTER LIVES IN THE SAME 16-BIT SPACE, so it takes the same arithmetic. Reading it against
    // the window while the start came from the region would put the loop in a different song's data.
    track.headerAltRomAddress =
        regionStart + ((static_cast<std::uint32_t>(track.headerAltPointer) - song.trackRegionAddr) & 0xFFFFu);
    track.headerAltIsInterior =
        track.headerAltPointer != track.startPointer && track.headerAltPointer != song.endAddr &&
        track.headerAltPointer > track.startPointer && track.headerAltPointer < song.endAddr;

    if (!img.has(track.startRomAddress) || track.startRomAddress < regionStart ||
        track.startRomAddress >= regionEnd) {
      track.end = Ff6TrackEnd::OutOfRange;
      addDiagnostic(out, "track " + std::to_string(t) + ": the start pointer is outside the song's own "
                                                          "track region");
      continue;
    }

    TrackState state;
    // THE VOICE'S INITIAL SRCN, WHEN THE CALLER MEASURED ONE. 0 (the default, and every music decode)
    // leaves `lastProgram` at -1 -- the driver's "no program yet" state -- so no music byte changes.
    // A positive `initialProgram` is the CT sound-effect law: the SFX start leaves the voice on sample
    // slot 2, and a stream with no `$DC` keeps it (docs/130 section 5). Recording it on the track is
    // what lets the converter emit the `0xA1 ProgramChange` the bank needs.
    if (options.initialProgram > 0) {
      state.lastProgram = options.initialProgram;
      track.initialProgram = options.initialProgram;
    }
    std::uint32_t pc = track.startRomAddress;
    std::int32_t tick = 0;
    std::size_t events = 0;
    bool done = false;

    while (!done) {
      if (events >= budget) {
        track.end = Ff6TrackEnd::BudgetExhausted;
        track.budgetExhausted = true;
        addDiagnostic(out, "track " + std::to_string(t) +
                               ": the event budget ran out; the track is TRUNCATED, not complete");
        break;
      }
      if (pc < regionStart || pc >= regionEnd) {
        track.end = Ff6TrackEnd::OutOfRange;
        addDiagnostic(out, "track " + std::to_string(t) +
                               ": the walk left its own region at ROM 0x" + std::to_string(pc));
        break;
      }
      ++events;
      // `emplace` KEEPS THE FIRST VISIT, which is what "the loop point is the place the track first
      // stood" means: a counted loop or a second `$F6` re-reaching the same byte must not move it.
      if (state.loopLevel == 0) state.visitedAtDepth0.emplace(pc, tick);
      state.visitedCurrentPass.emplace(pc, tick);
      state.visitedWithStack.emplace(state.makeLoopKey(pc), tick);
      const std::uint8_t opcode = img.at(pc);

      // --- a NOTE, a TIE or a REST ---------------------------------------------------------------
      if (!ff6IsCommand(opcode)) {
        const int noteIndex = opcode / kFf6NoteDivisor;
        const int durIndex = opcode % kFf6NoteDivisor;
        const Ff6NoteClass cls = ff6ClassifyNoteOpcode(opcode);
        // `$E8` ONE-SHOT DURATION, HONOURED FOR FF6/CT TOO (2026-10-27, the delayed-start report). The
        // operand replaces the ladder entry for exactly the next note-like byte, then is spent. This used to
        // be BsGame-only ("FF6/CT pinned to documented-loss behaviour"), and that loss is exactly the user's
        // "the sequence is delaying causing the music to desync": every track of `118 Boss Battle 1.spc` ends
        // its setup with `$E8 02` and then a leading rest; without the override that rest took the ladder's
        // 192 ticks on tracks 0/1/4/6/7 while tracks 2/3 began at 96 -- tracks 190 ticks apart. The in-tree
        // VGMTrans oracle (`scratch/ct/vgm2/Boss Battle 1.mid`, PPQN 48, 90.22 BPM) puts those notes at tick 2.
        int duration = ff6LengthForIndex(out.tables.noteLengths, durIndex);
        bool durationOverridden = false;
        if (state.onetimeDuration != 0) {
          duration = state.onetimeDuration;
          state.onetimeDuration = 0;
          durationOverridden = true;
        }

        // A REST CLEARS **BOTH** FLAGS, AND IT CLEARS THEM BEFORE THE BYTE IS STAMPED. That second half is
        // the fix for "the strings are over slurring when they're not supposed to": the driver's gate
        // (`$04A7`-`$04C2`, docs/49 section 8.1) sends the NOTE class to `$04B6` and the TIE class to
        // `$04E3`, and only the REST class reaches the two clears --
        //     $04B0  tclr1 !$005b    ; clear SLUR
        //     $04B3  tclr1 !$005f    ; clear LEGATO
        // -- so the rest is where a run ends, and it is NOT a slurred event itself. Clearing after the stamp
        // (the first version) left the rest carrying the old flags, which made the emitter keep the run open
        // ACROSS it: two slur figures separated by a rest came out as one window, extending the slur over the
        // rest and into the following notes' region. `$E5`/`$E7` are four-byte `ret` stubs at `$0FD3` and
        // clear nothing, so the rest is the only terminator for both flags.
        //
        // AND THE RUN ITSELF IS CONTINUOUS -- length was never the defect. A live Mesen watch of
        // `FF6SNES/119 The Serpent Trench.spc` (2500 sampled frames, `scratch/lead/ff6_live_slur_rekey.py`)
        // found voices 1 and 2 retuned 445 times each against 21 KON writes while the `$E4` flag was set, so
        // `$E4` really does slur a whole run. The bug was only ever the END of the run: with the legato flag
        // left set past every rest, songs that use `$E6` converted to one `0xCC` per track (11380 flagged
        // notes before this change, 9929 after; 1677 rests inside a window before, 913 after the clear and 0
        // once the emitter ends the run before the rest).
        if (cls == Ff6NoteClass::Index13 && kFf6Index12IsTie) {
          state.slur = false;
          state.legato = false;
          state.slurGateArmed = 0;
        }

        Ff6Note note;
        note.tick = tick;
        note.address = pc;
        note.opcode = opcode;
        note.cls = cls;
        note.duration = duration;
        note.durationOverridden = durationOverridden;
        note.noteIndex = noteIndex;
        note.durationIndex = durIndex;
        note.program = state.lastProgram;
        note.slur = state.slur;
        note.legato = state.legato;
        // THE `$E4` FIGURE, note by note: the note written after the `$E4` SOUNDS and arms the gate; the note
        // after THAT is retuned into it (the gate's one-shot is spent there); a later note attacks until the
        // next `$E4` re-arms. `$E6 LegatoOn` has no gate: every note of its run is retuned while the previous
        // one sounds, which is the continuous legato its flag describes.
        if (cls == Ff6NoteClass::Note) {
          if (state.slur && state.slurGateArmed == 0) {
            note.slurArmed = true;      // the `$E4`'s own note: it ATTACKS
            state.slurGateArmed = 1;    // and the gate is now waiting for the note to spend it on
          } else if (state.slur && state.slurGateArmed == 1) {
            note.slurRetune = true;     // bent into the note before it -- the gate is spent here
            state.slurGateArmed = 2;
          }
        }
        note.key = (cls == Ff6NoteClass::Note) ? state.octave * 12 + noteIndex + state.transpose : 0;
        note.order = out.executionOrder++;
        track.notes.push_back(note);

        switch (cls) {
          case Ff6NoteClass::Note: ++out.noteCount; break;
          case Ff6NoteClass::Index12:
            if (kFf6Index12IsTie) ++out.tieCount; else ++out.restCount;
            break;
          case Ff6NoteClass::Index13:
            if (kFf6Index12IsTie) ++out.restCount; else ++out.tieCount;
            break;
        }
        // The rest's own flag clearing happens ABOVE, before the note is stamped -- see the comment there.

        track.endTick = tick + duration;
        tick += duration;
        pc += 1;
        continue;
      }

      // --- a COMMAND ------------------------------------------------------------------------------
      const std::size_t index = static_cast<std::size_t>(opcode - kFf6FirstCommand);
      const std::uint8_t operands =
          index < out.tables.commandLengths.size() ? out.tables.commandLengths[index] : 0;
      // WIDENED to the address width BEFORE the comparison rather than after: a `$C4`-space command near
      // the end of a song would otherwise be compared as u8 arithmetic and pass a bound it does not.
      const std::uint32_t operandBytes = static_cast<std::uint32_t>(operands);
      if (pc + 1 + operandBytes > regionEnd) {
        track.end = Ff6TrackEnd::OutOfRange;
        addDiagnostic(out, "track " + std::to_string(t) +
                               ": a command's operands run past the end of the track region");
        break;
      }
      std::array<std::uint8_t, 3> raw{};
      for (std::uint32_t i = 0; i < operandBytes && i < raw.size(); ++i) {
        raw[static_cast<std::size_t>(i)] = img.at(pc + 1 + i);
      }
      const std::uint32_t next = pc + 1 + operandBytes;

      Ff6Event event;
      event.address = pc;
      event.order = out.executionOrder++;
      event.tick = tick;
      event.opcode = opcode;
      event.operandBytes = operands;
      event.raw = raw;
      event.mnemonic = commandName(opcode, options.variant);
      track.events.push_back(event);
      ++out.commandCounts[opcode];

      const auto relo = [&](std::size_t lo, std::size_t hi) -> std::uint32_t {
        // A `$F6`/`$F5` destination is stored the way the TRACK POINTERS are: a 16-bit offset from the track
        // region, `D + ((operand - D) mod 0x10000)` (docs/49 section 3's predicate). That is byte-for-byte
        // `window + operand` whenever the operand is at or above D, which is why the old form worked for 75
        // songs; it differs only BELOW D, where `window + operand` underflowed out of the song and the walk
        // left its region. MEASURED on `105 Battle Theme`, whose six unreadable channels each begin
        // `... F6 xx xx C4 vv DC pp C6 pp` with a destination that only resolves under the documented rule.
        const std::uint16_t operand =
            static_cast<std::uint16_t>(raw[lo] | (static_cast<std::uint16_t>(raw[hi]) << 8));
        return static_cast<std::uint32_t>(regionStart) +
               ((static_cast<std::uint32_t>(operand) - song.trackRegionAddr) & 0xFFFFu);
      };

      switch (opcode) {
        case 0xC4:  // Volume
          break;
        case 0xC5:  // VolumeFade
          break;
        case 0xC6:  // Pan
          break;
        case 0xC7:  // PanFade
          break;
        case 0xC8: {  // PitchSlide / Portamento: (length, semitones)
          Ff6PitchSlide slide;
          slide.tick = tick;
          slide.address = pc;
          slide.lengthOperand = raw[0];
          slide.semitoneOperand = static_cast<std::int8_t>(raw[1]);
          track.pitchSlides.push_back(slide);
          break;
        }
        case 0xC9: {  // VibratoOn: (delay, frequency operand, amplitude operand)
          Ff6LfoSetting lfo;
          lfo.tick = tick;
          lfo.address = pc;
          lfo.delay = raw[0];
          // THE OPERAND ROLES ARE MEASURED, NOT READ OFF THE DOCUMENTED ORDER. A direct cartridge
          // measurement (docs/82 section 3, 2026-10-19) shows operand 2 is the FREQUENCY knob
          // (f = 102.63/op2 Hz, tempo-independent) and operand 3 - masked to 6 bits, confirmed by
          // raw2=127 measuring the same amplitude as 63 - is the AMPLITUDE knob (pitch-relative p-p,
          // 0.783 cents per step). The old reading had these swapped and coupled through a rate-law
          // increment that is real but is not the frequency of anything. The mask is applied HERE, once,
          // so every consumer sees the same 0..63 amplitude operand the driver uses.
          lfo.frequencyOperand = raw[1];
          lfo.amplitudeOperand = static_cast<std::uint8_t>(raw[2] & 0x3F);
          track.vibrato.push_back(lfo);
          break;
        }
        case 0xCA:  // VibratoOff
          break;
        case 0xCB: {  // TremoloOn: the same handler shape, so the same measured operand roles
          Ff6LfoSetting lfo;
          lfo.tick = tick;
          lfo.address = pc;
          lfo.delay = raw[0];
          lfo.frequencyOperand = raw[1];
          lfo.amplitudeOperand = static_cast<std::uint8_t>(raw[2] & 0x3F);
          track.tremolo.push_back(lfo);
          break;
        }
        case 0xCC:  // TremoloOff
          break;
        case 0xCD:  // PanSlide
          break;
        case 0xCE:  // PanSlideOff
          break;
        case 0xCF:  // NoiseFreq
          break;
        case 0xD0: state.noiseOn = true; break;
        case 0xD1: state.noiseOn = false; break;
        case 0xD2: state.pitchModOn = true; break;
        case 0xD3: state.pitchModOn = false; break;
        case 0xD4: state.echoOn = true; break;
        case 0xD5: state.echoOn = false; break;
        case 0xD6: state.octave = raw[0]; break;                       // Octave, ABSOLUTE
        case 0xD7: state.octave += 1; break;                           // OctaveUp
        case 0xD8: state.octave -= 1; break;                           // OctaveDown
        case 0xD9: state.transpose = static_cast<std::int8_t>(raw[0]); break;  // TransposeAbs
        case 0xDA: state.transpose += static_cast<std::int8_t>(raw[0]); break; // TransposeRel
        case 0xDB: break;                                             // Tuning (per-note fine tune)
        case 0xDC:                                                     // ProgramChange
          // FF6 writes the operand STRAIGHT INTO SRCN, so the program number IS the sample number:
          // there is no drum table and no KEY_BIAS to pass it through (docs/49 section 10A).
          state.lastProgram = raw[0];
          break;
        case 0xDD: case 0xDE: case 0xDF: case 0xE0:                    // AdsrAR/DR/SR/SL
          ++out.adsrWrites;
          break;
        case 0xE1:                                                     // AdsrDefault
          ++out.adsrWrites;
          break;
        case 0xE2: {                                                   // LoopStart count
          if (state.loopLevel < kFf6LoopLevelMax) {
            TrackState::LoopFrame frame;
            frame.startRomAddress = next;
            frame.startTick = tick;
            // `remaining` counts the passes still to take AFTER the first, and `infinite` is the
            // OPERAND's business alone. Keeping them apart is the fix: `count` served as both, so 0
            // meant "for ever" while the same cell counting down to 0 meant "done", and the loop could
            // only be made to terminate by taking one pass fewer than the cartridge does.
            frame.remaining = raw[0];
            frame.infinite = raw[0] == 0;
            // V4 starts the incrementing counter at 1 when the loop is entered, so the LoopBreak inside
            // the FIRST pass sees 1 (VGMTrans treats V1/V2/V3 differently; this decoder is FF6 only).
            frame.pass = 1;
            state.loops[static_cast<std::size_t>(state.loopLevel)] = frame;
            ++state.loopLevel;
            state.visitedCurrentPass.clear();
          } else {
            addDiagnostic(out, "track " + std::to_string(t) +
                                   ": a loop nested deeper than the four levels the driver supports");
          }
          break;
        }
        case 0xE3: {                                                   // LoopEnd
          if (state.loopLevel == 0) {
            track.end = Ff6TrackEnd::LoopEndUnbalanced;
            addDiagnostic(out, "track " + std::to_string(t) + ": an $E3 with no matching $E2");
            done = true;
            break;
          }
          TrackState::LoopFrame& frame = state.loops[static_cast<std::size_t>(state.loopLevel - 1)];
          if (frame.infinite) {
            // INFINITE. Recorded as the track's loop and stopped, rather than spun: the decoder's job is
            // one pass of the music, and the player decides what to do with the loop.
            track.loopRomAddress = frame.startRomAddress;
            track.loopTick = frame.startTick;
            track.end = Ff6TrackEnd::GotoLoop;
            done = true;
            break;
          }
          // THE `$E3` IS WHERE THE PASS COUNTER MOVES, and it has to move BEFORE the jump back: a
          // `$F5 LoopBreak` sitting between the `$E2` and this `$E3` is evaluated during the pass that is
          // ending here, and the next pass runs with the incremented number.
          ++frame.pass;
          // `$E2 n` PLAYS THE BODY n+1 TIMES, AND WE PLAYED IT n. MEASURED, three ways, on Gau's theme
          // (the user's VGMTrans MIDI and the cartridge's own bytes; scratch/ff6/tremolo.py,
          // sections.py, gau_stream.cpp):
          //
          //   * the stream says `$E2 31` at ROM 0x0087673 with a TWO-BYTE body (0x0087674-5, closed by
          //     `$E3` at 0x0087676). We decoded 62 notes for that figure -- 31 x 2 -- and VGMTrans'
          //     program-34 track for the same figure carries 64, i.e. 32 x 2;
          //   * the shortfall ACCUMULATES across the pass exactly one iteration at a time: our figures
          //     begin 12, 24, 30, 42 and 48 ticks before VGMTrans' do, each step one six-tick body;
          //   * VGMTrans' last figure ends at tick 3048, the pass boundary, where ours stopped at 3006
          //     -- a 42-tick hole in a part that never rests there.
          //
          // And the shape agrees with itself once the first pass is whole: the guitars' loop body runs
          // 48..3072 (the figures tiled to a 3024-tick period) instead of 48..3012, which is exactly the
          // period the six melodic tracks loop at (3072..6096). Before the fix their body was 60 ticks
          // short of the song's own period.
          if (frame.remaining > 0) {
            --frame.remaining;
            pc = frame.startRomAddress;
            state.visitedCurrentPass.clear();
            continue;  // without advancing `next`
          }
          --state.loopLevel;
          state.visitedCurrentPass.clear();
          break;
        }
        case 0xE4:  // SlurOn
          // THE TWO FLAGS ARE MUTUALLY EXCLUSIVE, and that is the driver's own code rather than a
          // simplification: docs/50 section 6.1 reads `$E4` at ARAM `$15B4` as "sets this half's slur
          // flag, clears its one-shot gate, and CLEARS LEGATO", and `$E6` at `$15DE` as the mirror. The
          // two flags sit in the same key-on gate (`$046F`), so a track that issued one and then the
          // other had both set here -- which no run of the driver can produce. The notes it stamped were
          // therefore counted under both headings, and (now that the converter emits the run as FF7's
          // `0xCC`) the two readings would agree on the emission and disagree on the census.
          state.slur = true;
          state.legato = false;
          // THE GATE IS ARMED HERE AND CONSUMED BY ONE NOTE (`$15BD tclr1 !$005d`, then `$0475`). This is
          // the whole of "slurs were too aggressive": without the gate, every note of the flagged run was
          // treated as slurred, so Awakening's six `$E4`s over a 55-note string line produced ONE 3840-tick
          // window instead of six short figures.
          state.slurGateArmed = 0;  // re-armed below by the note this $E4 precedes
          break;
        case 0xE5:  // SlurOff
          // THE CONVERTER HONOURS IT EVEN THOUGH THE DRIVER DOES NOT, and that is a deliberate reading of the
          // SCORE rather than of the handler. `$0FD3` is a four-byte `ret`, so the cartridge's own flag byte is
          // untouched here -- but the composer writes `$E5` exactly where a figure ENDS, and the user's
          // description of Gau's theme turns on it: "C#4 to B3 to A3 to G#3 to A3 slur off before A3 is done so
          // it doesn't tie to next note". Ending the state here is what stops the last note of one figure from
          // bending the first note of the next. Carrying the flag until a rest instead is what over-slurred
          // every song with a sparse `$E4`; and leaving the gate one-shot is what left the G#3 -> A3 bend out.
          state.slur = false;
          state.slurGateArmed = 0;
          break;
        case 0xE6:  // LegatoOn
          // Legato is tested FIRST in the key-on decision and has NO one-shot gate, so every note while it
          // is set is suppressed until a rest clears it (docs/49 section 8.4).
          state.legato = true;
          state.slur = false;
          state.slurGateArmed = 0;
          break;
        case 0xE7:  // LegatoOff
          // Honoured for the same reason as `$E5`: it is where the score ends the figure.
          state.legato = false;
          state.slurGateArmed = 0;
          break;
        case 0xE8:                                                     // OnetimeDuration
          // THE OPERAND BECOMES THE NEXT NOTE-LIKE BYTE'S LENGTH INSTEAD OF THE LADDER'S, for EVERY V4 variant
          // (VGMTrans applies it for every minor version; docs/49 section 14.5). FF6/CT used to be no-ops here
          // on the belief that their decodes were pinned to a "counted drop" -- the in-tree VGMTrans MIDI for the
          // reported song shows otherwise: `scratch/ct/vgm2/Boss Battle 1.mid` puts the first notes on tick 2,
          // which is the `$E8 02` operand, while the pinned decode delayed those tracks by 190 ticks.
          state.onetimeDuration = raw[0];
          break;
        case 0xE9: case 0xEA:                                          // JumpToSfxLo/Hi
          addDiagnostic(out, "track " + std::to_string(t) +
                                 ": an SFX jump, which no song in the 77-song census uses");
          break;
        case 0xEB: case 0xEC: case 0xED: case 0xEE: case 0xEF:         // End (duplicated)
          // BSGAME'S `$EB` CARRIES ONE OPERAND BYTE (its length table says 1; FF6's says 0). The generic
          // operand consume above has already taken it from the variant's table, so the control flow is
          // the same End as the others -- see the length-table comment for the VGMTrans discrepancy.
          track.end = Ff6TrackEnd::End;
          track.endRomAddress = pc;
          done = true;
          break;
        case 0xF0:                                                     // Tempo
          out.tempoOperands.push_back(raw[0]);
          break;
        case 0xF1: break;                                              // TempoFade
        case 0xF2: break;                                              // EchoVolume
        case 0xF3: break;                                              // PanFade
        case 0xF4:                                                     // FF6 MasterVolume / BSGAME VolumeAlt
          // THE SAME BYTE IS A DIFFERENT COMMAND ON BSGAME: FF6's `$F4` is the master volume; BSGAME's is
          // `VolumeAlt`, a SECOND volume cell the driver masks to $7F and multiplies the `$C4` volume by
          // (VGMTrans EVENT_VOLUME_ALT -> addExpression(vol & $7F)). Recorded typed and raw; the converter
          // (which owns the model mapping) reads it from here. FF6/CT keep the no-op they always had.
          if (bsg) {
            Ff6VolumeAlt alt;
            alt.tick = tick;
            alt.address = pc;
            alt.operand = raw[0];
            track.altVolume.push_back(alt);
            state.lastAltVolume = raw[0];
          }
          break;
        case 0xF5: {                                                   // LoopBreak count, u16 dest
          const std::uint32_t destination = relo(1, 2);
          // ---- THE BREAK IS TAKEN ON THE LOOP'S `count`-TH PASS, NOT ON THE SITE'S `count`-TH VISIT ----
          //
          // MEASURED DEFECT, and the user's report: "there are sequences completely missing compared to
          // what is being imported ... It's because you're repeating the entire imported song twice."
          //
          // `105 Battle Theme` track 0 (ROM 0x08FE96) is `$E2 01` -- two passes of the loop -- and the
          // `$F5 02` at 0x08FEFD asks to leave that loop on its SECOND pass, landing on the volta at
          // 0x08FF21. This handler used to count VISITS TO THE SITE and jump while `visits <= count`, so
          // it jumped on the FIRST pass, every traversal. The walk then played the volta immediately,
          // reached the track's `$F6` at tick 4512 instead of 7584, and stopped there -- so the 1536 ticks
          // of music between the break and the `$E3` (the phrase VGMTrans' MIDI plays at ticks
          // 2016..3552) were never decoded at all, and the `$E3` that would have run the loop's second
          // pass was never reached. Every one of the seven looping channels came out at 59% of the
          // reference's notes, and the player then filled the timeline by repeating that short pass --
          // which is the "repeating the entire imported song twice" the user saw.
          //
          // VGMTrans' rule, from its own source (AkaoSnesSeq.cpp: `EVENT_LOOP_BREAK` branches when
          // `count == loopIncCount[prevLoopLevel]`; V4 sets `loopIncCount` to 1 at `EVENT_LOOP_START` and
          // increments it at `EVENT_LOOP_END`): the operand is compared against the PASS NUMBER of the
          // INNERMOST OPEN LOOP. So with `$E2 01` (two passes) the break fires on pass 2 only.
          //
          // AND THE LAST PASS ENDS THE LOOP: VGMTrans pops the level when `loopDecCount - 1 == 0`, i.e.
          // when no passes remain after this one, and otherwise leaves the level open while control goes
          // to the volta (the sequence's own `$E3` is then never reached on that traversal).
          bool taken = false;
          if (state.loopLevel > 0) {
            const TrackState::LoopFrame& frame =
                state.loops[static_cast<std::size_t>(state.loopLevel - 1)];
            taken = raw[0] == frame.pass;
            if (taken && frame.remaining == 0) --state.loopLevel;
          }
          if (taken) {
            if (destination >= regionStart && destination < regionEnd) {
              pc = destination;
              state.visitedCurrentPass.clear();
              continue;
            }
            addDiagnostic(out, "track " + std::to_string(t) +
                                   ": an $F5 destination outside the song's own region");
          }
          break;
        }
        case 0xF6: {                                                   // Goto u16 dest
          const std::uint32_t destination = relo(0, 1);
          if (destination < regionStart || destination >= regionEnd) {
            track.end = Ff6TrackEnd::OutOfRange;
            addDiagnostic(out, "track " + std::to_string(t) + ": an $F6 destination outside the song's "
                                                              "own region");
            done = true;
            break;
          }
          // A GOTO IS THE SONG'S LOOP: the destination is the loop point and the driver keeps taking it.
          //
          // THE DECODE STOPS AT THE FIRST RETURN TO A PLACE THIS TRACK HAS ALREADY BEEN, and that decision
          // was MEASURED rather than reasoned: following the loop instead unrolls the music many times
          // over, and 44 of the 77 songs then need more than the 65535 bytes FF7's header can express
          // (measured: `201 Terra` needs 97,519 bytes). A sequence encodes ONE PASS and says where it
          // loops; that is exactly what the target format is for, so the loop is RECORDED here and the
          // caller loops it.
          //
          // The loop POINT is the first place the track was ever at, which includes a `$F6` that returns
          // to the track's own start. The first destination the track has already visited is the loop.
          //
          // AND ITS TICK IS THE DESTINATION'S, NOT THIS JUMP'S. `loopTick` is what the FF7 layout turns
          // into `0xC8 LoopStart`, so stamping it with the tick of the `$F6` put the loop at the END of
          // the track: the music before it played once and the track then spun on its last byte. Every
          // FF6 song was affected; the two that lost music outright were Gau's nylon guitars, whose
          // `$F6` sits 0x5F bytes AFTER its own destination.
          std::optional<std::int32_t> revisitedTick;
          if (const auto it = state.visitedAtDepth0.find(destination); it != state.visitedAtDepth0.end()) {
            revisitedTick = it->second;
          } else if (const auto itCur = state.visitedCurrentPass.find(destination);
                     itCur != state.visitedCurrentPass.end()) {
            revisitedTick = itCur->second;
          } else if (const auto itStack = state.visitedWithStack.find(state.makeLoopKey(destination));
                     itStack != state.visitedWithStack.end()) {
            revisitedTick = itStack->second;
          }
          if (revisitedTick.has_value()) {
            const std::int32_t loopStartTick = *revisitedTick;
            track.sectionLoops.push_back(Ff6SectionLoop{loopStartTick, tick, destination, false});

            if (ct && options.ctContinuation) {
              std::uint32_t chosenExit = 0;
              if (std::find(track.ctExitDestinations.begin(), track.ctExitDestinations.end(), next) !=
                      track.ctExitDestinations.end() &&
                  !state.usedExits.contains(next)) {
                chosenExit = next;
              } else {
                for (const std::uint32_t candidate : track.ctExitDestinations) {
                  if (candidate >= regionStart && candidate < regionEnd &&
                      !state.usedExits.contains(candidate) &&
                      !state.visitedAtDepth0.contains(candidate)) {
                    chosenExit = candidate;
                    break;
                  }
                }
              }
              if (chosenExit != 0) {
                track.sectionLoops.back().continuedAfter = true;
                state.usedExits.insert(chosenExit);
                if (track.ctContinuationRomAddress == 0) {
                  track.ctContinuationRomAddress = chosenExit;
                  track.ctLoopEndTick = tick;
                  track.loopRomAddress = destination;
                  track.loopTick = loopStartTick;
                }
                track.continuationTicks.push_back(tick);
                state.visitedCurrentPass.clear();
                pc = chosenExit;
                continue;
              }
            } else if (!ct && !bsg && options.ff6Continuation && options.cpuJumpBranch == 0) {
              std::uint32_t chosenExit = 0;
              for (const std::uint32_t candidate : track.ff6ExitDestinations) {
                if (candidate >= regionStart && candidate < regionEnd &&
                    !state.usedExits.contains(candidate) &&
                    !state.visitedAtDepth0.contains(candidate)) {
                  chosenExit = candidate;
                  break;
                }
              }
              if (chosenExit != 0) {
                track.sectionLoops.back().continuedAfter = true;
                state.usedExits.insert(chosenExit);
                track.continuationTicks.push_back(tick);
                state.visitedCurrentPass.clear();
                pc = chosenExit;
                continue;
              }
            }

            track.loopRomAddress = destination;
            track.loopTick = loopStartTick;
            track.end = Ff6TrackEnd::GotoLoop;
            done = true;
            break;
          }
          pc = destination;
          continue;
        }
        case 0xF7:                                                     // FF6 EchoFeedbackFade / BSGAME EchoFeedback
          // BSGAME's `$F7` is ONE byte: the S-DSP echo feedback coefficient the source asks for (VGMTrans
          // EVENT_ECHO_FEEDBACK; FF6's `$F7` is a TWO-byte FADE, i.e. the same byte is a different command
          // with a different width). The FF7 model has no feedback command, so this is a typed record the
          // converter can name as an approximation rather than a cue; it is also kept in `track.events`.
          if (bsg) {
            Ff6EchoSetting echo;
            echo.tick = tick;
            echo.address = pc;
            echo.value = raw[0];
            track.echoFeedback.push_back(echo);
            state.lastEchoFeedback = raw[0];
          }
          break;
        case 0xF8:                                                     // FF6 EchoFirFade / BSGAME EchoFir
          // BSGAME's `$F8` is ONE byte: an INDEX into the driver's FIR filter table (VGMTrans
          // EVENT_ECHO_FIR). The table itself is not located for BSGAME (FF6's is unfound too, Rule E-2), so
          // the index is recorded and cannot be resolved to the eight coefficients here -- the converter
          // reports exactly that instead of inventing a filter.
          if (bsg) {
            Ff6EchoSetting echo;
            echo.tick = tick;
            echo.address = pc;
            echo.value = raw[0];
            track.echoFir.push_back(echo);
            state.lastEchoFir = raw[0];
          }
          break;
        case 0xF9:
          // FF6: IncCpuSharedCounter (no operand). CT: CpuControlledSetValue (ONE operand -- the value
          // the game CPU compares in `$FA`'s conditional jump). BSGAME: the SAME command as CT's.
          // The width comes from the variant's command table, so the operand has already been consumed;
          // the value is runtime state the sequence does not carry further meaning for. Counted (and
          // reported once per track) rather than modelled: it is not music.
          if (bsg) {
            ++track.cpuSetValueSites;
            if (!state.cpuControlReported) {
              state.cpuControlReported = true;
              addDiagnostic(out, "track " + std::to_string(t) +
                                     ": BSGAME CPU-controlled commands are present ($F9 CpuControlledSetValue"
                                     "/$FA CpuControlledJumpV2); they set runtime state the GAME CPU reads, so "
                                     "the events are recorded and counted but no branch or value is modelled");
            }
          }
          break;
        case 0xFA:
          // FF6: ZeroCpuSharedCounter (no operand). CT/BSGAME: CpuControlledJumpV2 -- one selector byte
          // plus a u16 destination. THE JUMP IS NOT TAKEN, deliberately: like FF6's `$FC` the branch depends
          // on a value the GAME CPU writes, and VGMTrans' CT/BSGAME models do not follow it either (they
          // record the command and continue). Following it would decode a section the cartridge may never
          // play; continuing gives one linear pass, which is what this decoder does for FF6's `$FC` in its
          // fall-through mode. The event is kept in `track.events` so a report can count the sites.
          if (ct || bsg) {
            track.cpuJumpSites++;
            out.cpuJumpSites++;
            if (ct) {
              // THE GAME'S EXIT ADDRESS. Recorded, not taken: the branch's condition is a value the GAME CPU
              // writes, so a plain music decode keeps continuing linearly. `ctContinuation` is the one
              // MEASURED exception (docs/175 WP-H): when this destination is the byte right after the
              // track's `$F6` back-edge, it is the game's own exit into the continuation (CT 102's bridge
              // and ending) and the walk takes it there.
              track.ctExitDestinations.push_back(relo(1, 2));
            }
            if (bsg && !state.cpuControlReported) {
              state.cpuControlReported = true;
              addDiagnostic(out, "track " + std::to_string(t) +
                                     ": BSGAME CPU-controlled commands are present ($F9 CpuControlledSetValue"
                                     "/$FA CpuControlledJumpV2); they set runtime state the GAME CPU reads, so "
                                     "the events are recorded and counted but no branch or value is modelled");
            }
          }
          break;
        case 0xFB:
          // FF6: IgnoreMasterVolume. CT/BSGAME: PercussionOn -- no operand; the driver switches the
          // track's note interpretation to the percussion table (the converter reuses the measured CT path).
          if (ct || bsg) state.percussion = true;
          break;
        case 0xFC: {                                                   // CpuControlledJump (FF6)
          if (ct || bsg) {
            // CT/BSGAME: PercussionOff -- no operand (FF6's `$FC` takes a u16 destination, and the
            // variant's table already gave this branch the right width).
            state.percussion = false;
            break;
          }
          const std::uint32_t destination = relo(0, 1);
          track.cpuJumpSites++;
          track.cpuJumpDestinations.push_back(destination);
          out.cpuJumpSites++;

          if (options.cpuJumpBranch == 0 && !options.ff6Continuation) {
            track.end = Ff6TrackEnd::CpuJump;
            track.stoppedOnCpuJump = true;
            track.endRomAddress = pc;
            addDiagnostic(out, "track " + std::to_string(t) +
                                   ": stopped at an $FC CpuControlledJump at ROM 0x" +
                                   std::to_string(pc) +
                                   " — the destination is a real address, but whether the jump is TAKEN is a "
                                   "bit in dp $DD that the GAME CPU writes and the sequence never contains, "
                                   "so this track's music after this point is not decidable from the ROM "
                                   "alone (docs/51)");
            done = true;
            break;
          } else if (options.cpuJumpBranch == 0 && options.ff6Continuation) {
            // Record the `$FC` exit destination and fall through so the current tier plays out to its
            // `$F6` loop point before continuing into this destination (no truncated tiers).
            if (std::find(track.ff6ExitDestinations.begin(), track.ff6ExitDestinations.end(), destination) ==
                track.ff6ExitDestinations.end()) {
              track.ff6ExitDestinations.push_back(destination);
            }
            pc += 3;
            continue;
          } else if (options.cpuJumpBranch == 1) {
            // Fall through: treat CPU bit as 0, continue to the section's loop
            pc += 3;
            continue;
          } else if (options.cpuJumpBranch == 2) {
            // Take gate 1, fall through on gate 2
            if (track.cpuJumpSites == 1) {
              pc = destination;
              continue;
            } else {
              pc += 3;
              continue;
            }
          } else if (options.cpuJumpBranch >= 3) {
            // Take gate 1 and gate 2
            pc = destination;
            continue;
          }
          break;
        }
        case 0xFD:
          // FF6: End (one of the duplicated terminators). CT: VolumeAlt -- ONE operand (masked to $7F
          // by the driver), an alternate volume command the converter maps to the model's Expression.
          // BSGAME: Unknown1 -- ONE operand, and it does NOT end the track (VGMTrans maps it to
          // EVENT_UNKNOWN1 and continues the walk). Recorded and reported; no semantics are invented.
          if (ct) break;
          if (bsg) {
            if (!state.unknownCommandReported) {
              state.unknownCommandReported = true;
              addDiagnostic(out, "track " + std::to_string(t) +
                                     ": BSGAME's $FD Unknown1 / $FE Unknown0 are present; VGMTrans records them "
                                     "as unknown events and continues, so the site(s) are recorded/counted and "
                                     "no model meaning is assumed");
            }
            break;
          }
          [[fallthrough]];
        case 0xFE:                                                     // FF6 End / BSGAME Unknown0
          if (bsg) {
            // BSGAME's `$FE` is Unknown0: no operands, but NOT a terminator (VGMTrans: EVENT_UNKNOWN0).
            if (!state.unknownCommandReported) {
              state.unknownCommandReported = true;
              addDiagnostic(out, "track " + std::to_string(t) +
                                     ": BSGAME's $FD Unknown1 / $FE Unknown0 are present; VGMTrans records them "
                                     "as unknown events and continues, so the site(s) are recorded/counted and "
                                     "no model meaning is assumed");
            }
            break;
          }
          [[fallthrough]];
        case 0xFF:                                                     // End (duplicated / the last one)
          track.end = Ff6TrackEnd::End;
          track.endRomAddress = pc;
          done = true;
          break;
        default:
          break;
      }
      if (done) break;
      pc = next;
    }

    if (track.end == Ff6TrackEnd::End || track.end == Ff6TrackEnd::GotoLoop ||
        track.end == Ff6TrackEnd::BreakCycle) {
      track.endRomAddress = track.endRomAddress != 0 ? track.endRomAddress : pc;
    }
    track.endTick = tick;
    track.octaveAtEnd = state.octave;
    track.transpose = state.transpose;
    track.lastProgram = state.lastProgram;
    track.echoOn = state.echoOn;
    track.noiseOn = state.noiseOn;
    track.pitchModOn = state.pitchModOn;
    track.percussion = state.percussion;
    // BSGAME's typed one-byte command state, as the track left it. FF6/CT tracks leave every field at its
    // default (-1 / 0), so their songs are unchanged.
    if (bsg) {
      track.lastAltVolume = state.lastAltVolume;
      track.lastEchoFeedback = state.lastEchoFeedback;
      track.lastEchoFir = state.lastEchoFir;
    }
    out.maxTicks = std::max(out.maxTicks, tick);
  }

  // BSGAME's SONG-LEVEL last values: the driver's shadows are per song, so the last value any track left
  // is the one the song ends holding. -1 when no track named one (which is every FF6/CT decode).
  if (bsg) {
    for (const Ff6Track& track : out.tracks) {
      if (track.lastAltVolume >= 0) out.lastAltVolume = track.lastAltVolume;
      if (track.lastEchoFeedback >= 0) out.lastEchoFeedback = track.lastEchoFeedback;
      if (track.lastEchoFir >= 0) out.lastEchoFir = track.lastEchoFir;
    }
    out.cpuSetValueSites = 0;
    for (const Ff6Track& track : out.tracks) out.cpuSetValueSites += track.cpuSetValueSites;
  }

  // --- the song-level summary ------------------------------------------------------------------------
  out.tempoChangeCount = static_cast<int>(out.tempoOperands.size());
  if (!out.tempoOperands.empty()) out.tempoOperand = out.tempoOperands.back();

  // THE SAMPLES THE SONG NAMES, ascending and unique. FF6 selects a sample by writing its number into
  // SRCN, so these ARE sample numbers and not program numbers in some other space.
  {
    std::set<int> ids;
    for (const Ff6Track& track : out.tracks) {
      for (const Ff6Note& note : track.notes) {
        if (note.program > 0) ids.insert(note.program);
      }
      if (track.lastProgram > 0) ids.insert(track.lastProgram);
    }
    out.sampleIds.assign(ids.begin(), ids.end());
  }

  out.tracksNotTerminated = 0;
  for (const Ff6Track& track : out.tracks) {
    if (track.end == Ff6TrackEnd::NotStarted) continue;
    if (track.end != Ff6TrackEnd::End && track.end != Ff6TrackEnd::GotoLoop) {
      ++out.tracksNotTerminated;
    }
  }
  out.complete = out.tracksNotTerminated == 0;
  // THE ONE DIAGNOSTIC A CALLER MUST NOT MISS. Four of the 77 songs cannot terminate (docs/49 section
  // 11); a decode of one of them is a LOWER BOUND, and saying so here is what stops it being presented
  // as the whole song.
  if (!out.complete) {
    addDiagnostic(out, "this song does not decode to a terminator on every track (" +
                           std::to_string(out.tracksNotTerminated) +
                           " track(s) stopped early), so its note counts are LOWER BOUNDS");
  }
  base::Result<Ff6Song> result;
  result.value = std::move(out);
  return result;
}

}  // namespace akseq::codec::snes
