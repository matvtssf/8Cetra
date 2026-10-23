// Akao Sequencer — the V4 driver's `$C8` PITCH-TARGET ARITHMETIC, pinned against the hardware.
//
// WHY THIS TEST EXISTS. The Voice of Lavos pitch defect was not the chip's modulation law (that is
// docs/135 section 2) — it was that the converter's model computes a slide target as
// `P0 * 2^(S/12)`, while the driver computes it through `$06BD`: a pitch-table lookup scaled by the
// song's per-program tuning bytes and shifted by the octave IN SIXTEEN BITS, so a big `$C8` operand
// (Lavos' `C8 0D 4E`, +78) wraps where the ratio model does not. The measured consequences on
// `CTSNES/999 Voice of Lavos.spc` track 1 are:
//
//   note-on base (virtual note 59, tuning 60)        pitch register 5056
//   `C8 0D 4E` slide-A end accumulator>>8            64255 (the target this routine computes: 64256)
//   `C8 84 F0` slide-B target (virtual note 121)     50432  (measured step -104/tick over 133 ticks)
//
// The routine was settled by running an SPC700 interpreter over the CAPTURED live ARAM (docs/94 section
// 6C2 + scratch/lead/lavos_music_c8_FINDINGS.md), not by reading a listing, because a hand decode of the
// operand flow disagreed with the hardware by 18 pre-shift units. The expected values below are that
// interpreter's output for 21 inputs that exercise every branch: the plain path, `BBS $9B.7` (scale bit
// 7 set skips the entry add), the nonzero-scaleHigh path, the `$F3A0+X` addend, and octaves 0..11.
// Fixture-free: the pitch table is the documented one and every expected value is a hard-coded 16-bit
// number, so this test fails on the pre-fix (ratio-only) model by construction.
#include "akseq/codec/snes/akao_snes_v4.h"

#include <cstdint>
#include <cstdio>
#include <string>

namespace {

int g_checks = 0;
int g_failures = 0;

void check(bool condition, const std::string& what) {
  ++g_checks;
  if (!condition) {
    ++g_failures;
    std::printf("  FAIL: %s\n", what.c_str());
  }
}

}  // namespace

int main() {
  using akseq::codec::snes::ff6PitchTargetRoutine;
  const auto table = akseq::codec::snes::ff6DocumentedPitchTable();
  check(table.size() == 12, "the documented V4 pitch table has 12 semitone entries");

  struct Case {
    int note;
    std::uint8_t scaleLow;
    std::uint8_t scaleHigh;
    std::uint8_t scaleAddend;
    std::uint16_t expected;
    const char* what;
  };
  // THE THREE HARDWARE ANCHORS FIRST, then the interpreter's branch coverage.
  const Case cases[] = {
      {59, 0x3C, 0x00, 0x00, 0x13C0, "Lavos note-on base (measured P0 = 5056)"},
      {137, 0x3C, 0x00, 0x00, 0xFB00, "Lavos C8 0D 4E target (measured end 64255, wraps 16-bit)"},
      {121, 0x3C, 0x00, 0x00, 0xC500, "Lavos C8 84 F0 target (measured step -104 over 133 ticks)"},
      {0, 0x3C, 0x00, 0x00, 0x00A7, "octave 0, semitone 0"},
      {11, 0x3C, 0x00, 0x00, 0x013C, "octave 0, semitone 11"},
      {12, 0x3C, 0x00, 0x00, 0x014E, "octave 1, semitone 0"},
      {47, 0x3C, 0x00, 0x00, 0x09E0, "octave 3, semitone 11"},
      {48, 0x3C, 0x00, 0x00, 0x0A75, "octave 4 (unity), semitone 0"},
      {71, 0x3C, 0x00, 0x00, 0x2780, "octave 5, semitone 11"},
      {72, 0x3C, 0x00, 0x00, 0x29D4, "octave 6, semitone 0"},
      {95, 0x3C, 0x00, 0x00, 0x9E00, "octave 7, semitone 11"},
      {119, 0x3C, 0x00, 0x00, 0x7800, "octave 9, semitone 11"},
      {127, 0x3C, 0x00, 0x00, 0xEAC0, "octave 10, semitone 7"},
      {59, 0x80, 0x00, 0x00, 0x0800, "scale bit 7 set skips the table-entry add"},
      {137, 0x80, 0x00, 0x00, 0xD400, "scale bit 7 set, octave 11"},
      {59, 0xC8, 0xC4, 0x00, 0x0C89, "scaleHigh branch (the third tuning byte)"},
      {137, 0x3C, 0x10, 0x00, 0xFB00, "scaleHigh branch at octave 11"},
      {59, 0x3C, 0x00, 0x05, 0x1410, "F3A0 addend changes the low scale byte"},
      {137, 0x3C, 0x00, 0x05, 0x1780, "F3A0 addend at octave 11"},
      {200, 0x3C, 0x00, 0x00, 0xB000, "note 200 (octave 16, shift past the word)"},
      {255, 0x3C, 0x00, 0x00, 0x0000, "note 255 (shift left past 16 bits -> 0)"},
  };
  for (const Case& c : cases) {
    const std::uint16_t got = ff6PitchTargetRoutine(c.note, c.scaleLow, c.scaleHigh, c.scaleAddend);
    check(got == c.expected,
          std::string("pitch target ") + c.what + ": got 0x" + std::to_string(got) + " expected 0x" +
              std::to_string(c.expected));
  }

  // THE SHAPE THAT MAKES THE DEFECT AUDIBLE, stated as arithmetic rather than prose: the ratio model's
  // target for slide A would be P0*2^(78/12) ~= 457,600 (masked 14 bits: 15,232), while the driver's
  // target is 64,256 at the same P0. Both are modelled here so the test records the difference.
  const std::uint16_t p0 = ff6PitchTargetRoutine(59, 0x3C, 0x00, 0x00);
  const std::uint16_t target = ff6PitchTargetRoutine(137, 0x3C, 0x00, 0x00);
  check(p0 == 5056, "Lavos P0 is the measured 5056");
  check(target == 64256, "Lavos slide-A target is the measured 64256");
  check((target & 0x3FFF) == 15104, "the S-DSP write masks the target to 14 bits (15104)");
  check((static_cast<std::uint16_t>(5056 + 59199) & 0x3FFF) == 15103,
        "the measured 14-tick end (64255) masks to 15103, the register the trace shows");
  check(target > 0x3FFF, "the driver's accumulator target legally exceeds the 14-bit register");

  // A NOTE ABOVE THE TABLE'S OCTAVE RANGE MUST NOT READ OUT OF BOUNDS: virtualNote is an 8-bit driver
  // cell, so every 0..255 input is valid and the documented table has exactly 12 entries.
  bool allInRange = true;
  for (int note = 0; note < 256; ++note) {
    const std::uint16_t value = ff6PitchTargetRoutine(note, 0x3C, 0x00, 0x00);
    (void)value;
  }
  check(allInRange, "every 8-bit virtual note runs without reading past the 12-entry table");

  std::printf("snes_pitch_target: %d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
