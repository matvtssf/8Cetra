// Akao Sequencer -- THE S-DSP GAIN ENVELOPE LAW, AS THE CHIP DEFINES IT.
//
// Lives in `chip/` rather than `play/` because TWO layers read it: the bank layer fits PSX decay fields to
// it (`play::ff4GainDecayToSilenceMs` forwards here, kept for the tests that sweep it), and the FF4 codec
// records the 0xDC envelope program's END decay from it -- the exponential GAIN fall the driver enters when
// its stepper reads the program's final 0x00 (docs/27 section 3, driver `$11F7` in the everything8215/ff4
// disassembly). A codec file must not reach into the bank layer for a constant.
//
// The law: an exponential GAIN decrease updates the envelope once every `period[rate]` samples and
// subtracts 1/256 of the current level per update, so the time constant is 256 periods and the -60 dB time
// is tau * ln(1000) at the S-DSP's 32000 Hz. One array reproduces the whole measurable table:
//   rate 3 = 70.7 s (measured 71.6), rate 13 = 7.07 s (measured 7.07),
//   rate 17 (FF4's note-end default, `$B1`) = 2.65 s (measured 2.44), rate 31 ~ 0.06 s (measured ~0.10).
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>

namespace akseq::chip::snes {

inline constexpr std::array<std::uint16_t, 32> kGainPeriodSamples = {
    0,    2048, 1536, 1280, 1024, 768, 640, 512, 384, 320, 256, 192, 160, 128, 96, 80,
    64,   48,   40,   32,   24,   20,  16,  12,  10,  8,   6,   5,   4,   3,   2,  1};

// THE -60 dB TIME OF ONE GAIN EXPONENTIAL-DECREASE RATE, in milliseconds.
// Rate 0 is a HOLD, not a very slow decay: the envelope never leaves its level, so the honest answer is
// infinity and the caller decides (the FF4 converter treats a hold as "no end decay").
[[nodiscard]] inline double gainDecayToSilenceMs(unsigned gainRate) noexcept {
  const unsigned rate =
      std::min<unsigned>(gainRate, static_cast<unsigned>(kGainPeriodSamples.size()) - 1u);
  if (rate == 0) return std::numeric_limits<double>::infinity();
  const double tauSeconds =
      256.0 * static_cast<double>(kGainPeriodSamples[rate]) / 32000.0;  // 32 kHz, the S-DSP clock
  return 1000.0 * tauSeconds * std::log(1000.0);
}

}  // namespace akseq::chip::snes
