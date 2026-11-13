// Akao Sequencer — the S-DSP ENVELOPE GENERATOR, from the measured law (docs/46 §2.2–§2.7).
//
// WHY THIS IS IN `chip/`. The envelope is the chip's, not the player's: the S-DSP's 11-bit internal level E
// (0..2047), its 32 kHz sample clock, its 15-bit down-counter rate table, its four phases (attack / decay /
// sustain / release) and its register encoding (ADSR1/ADSR2) are hardware facts. A renderer that talks to this
// class sounds like the S-DSP; a renderer that approximates in seconds does not (docs/189 P3c).
//
// THE LAW, AS MEASURED (docs/46, Mesen MCP + the reference models; every value below is [V] there):
//   * Rate table §2.2: 32 indices, index 0 = hold (period 65535), 1..31 from 2048 down to 1 samples.
//   * ATTACK §2.3: AR 15 = rate 31 with +1024 per sample (peak on the third sample); AR 0..14 = rate
//     (AR<<1)|1 with +32 per update, 64 updates to the peak. Measured durations: AR0 4096 ms … AR14 6 ms.
//   * DECAY §2.5: rate (DR<<1)|0x10; each update E -= ((E-1)>>8)+1; the phase ends when (E>>8) == SL.
//     With SL=7 the decay is ZERO time (the peak is already at the target).
//   * SUSTAIN §2.6: SR=0 holds; SR>0 continues the same exponential decay at rate index SR. The measured
//     table's "silence" column is when E reaches 0.
//   * RELEASE §2.7: hardware KOFF is a fixed E -= 8 per 32 kHz sample, i.e. silence in exactly 256 samples
//     (8.00 ms) from the peak. GAIN-mode release (FF4's $B1) is a different law and lives in snes_gain.h.
//
// WHAT THIS CLASS DOES NOT DO: GAIN mode (ADSR1 bit 7 clear). That mode's exponential decrease is the measured
// law in snes_gain.h; a caller that wants it drives its own GAIN ramp (the engine does).
//
// ONE SAMPLE AT A TIME, AT 32 kHz. `step()` is the chip's clock; a host-rate caller steps it at its own rate (the
// engine currently approximates by stepping per host sample; the 32 kHz → host resample of the envelope is a
// later increment and is named where it matters).

#ifndef AKSEQ_CHIP_SNES_SDSP_ENVELOPE_H
#define AKSEQ_CHIP_SNES_SDSP_ENVELOPE_H

#include <cstdint>

namespace akseq::chip {

enum class SdspEnvelopeStage : std::uint8_t { Off = 0, Attack = 1, Decay = 2, Sustain = 3, Release = 4 };

class SdspEnvelope {
 public:
  // ADSR1/ADSR2 decoded to their fields (the register layout is in docs/46 §2.1).
  struct Registers {
    int attackRate = 15;    // AR 0..15 (15 = instant)
    int decayRate = 0;      // DR 0..7
    int sustainLevel = 7;   // SL 0..7
    int sustainRate = 0;    // SR 0..31 (0 = hold)
  };

  // Key-on: E = 0, the attack phase begins, the rate counter starts clean.
  void configure(const Registers& registers) noexcept;
  // Key-off: the fixed hardware release (E -= 8 per sample; 256 samples from the peak).
  void keyOff() noexcept;
  // Advance one 32 kHz sample. Inert once Off.
  void step() noexcept;

  [[nodiscard]] int level() const noexcept { return level_; }        // E, 0..2047
  [[nodiscard]] int envx() const noexcept { return level_ >> 4; }    // the displayed 7-bit level, 0..127
  [[nodiscard]] SdspEnvelopeStage stage() const noexcept { return stage_; }
  [[nodiscard]] bool silent() const noexcept { return stage_ == SdspEnvelopeStage::Off; }
  [[nodiscard]] const Registers& registers() const noexcept { return registers_; }

  // THE RATE TABLE (docs/46 §2.2), in 32 kHz samples. Index 0 is the hold; 1..31 are the measured periods.
  [[nodiscard]] static int periodForRate(int rateIndex) noexcept;

 private:
  void stepAttack() noexcept;
  void stepDecayOrSustain(bool sustainPhase) noexcept;

  Registers registers_{};
  SdspEnvelopeStage stage_ = SdspEnvelopeStage::Off;
  int level_ = 0;
  // Samples since the phase began. The measured update cadence is anchored per phase (every `period` samples),
  // which reproduces the docs/46 durations exactly; the hardware's global down-counter gives the same cadence.
  std::uint32_t sincePhase = 0;
};

}  // namespace akseq::chip

#endif  // AKSEQ_CHIP_SNES_SDSP_ENVELOPE_H
