// Akao Sequencer — the S-DSP envelope RATE <-> TIME law, shared by the hub realization and the projection.
//
// The hub's envelope lane states SECONDS; the AKAO model's ADSR commands state the chip's RATE FIELDS. Both directions
// come from SIMULATING the measured generator (`chip::spu::Ramp` in `chip/spu_adsr.h`), the same model the player
// renders with - no guessed byte law. `...Seconds` report what a field asks for (the inverse direction used by the
// projection); `nearest...Field` pick the field whose simulated segment time is nearest (in ratio) to the hub's seconds
// (the realize direction). Tables are built once per process; the hardware "never ticks" fields are INF, not
// approximations.
#pragma once

#include <cstdint>

namespace akseq::hub {

// Attack: `rateField` is the 7-bit composed field (shift<<2 | step). The mode is the one the caller states.
[[nodiscard]] double spuAttackSeconds(std::uint8_t rateField, bool exponential) noexcept;

// Decay: `shift` is the register's 4-bit decay field; `sustainNibble` the sustain level (level = (n+1)/16).
[[nodiscard]] double spuDecaySeconds(std::uint8_t shift, std::uint8_t sustainNibble) noexcept;

// Release: `shift` is the register's 5-bit release field.
[[nodiscard]] double spuReleaseSeconds(std::uint8_t shift) noexcept;

// The nearest field for a wanted time, compared as a ratio (a 10x-too-slow rate is as wrong as 10x-too-fast).
[[nodiscard]] std::uint8_t nearestSpuAttackField(double seconds, bool exponential) noexcept;
[[nodiscard]] std::uint8_t nearestSpuDecayShift(double seconds, std::uint8_t sustainNibble) noexcept;
[[nodiscard]] std::uint8_t nearestSpuReleaseShift(double seconds) noexcept;

}  // namespace akseq::hub
