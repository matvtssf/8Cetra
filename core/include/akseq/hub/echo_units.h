// Akao Sequencer — the S-DSP echo register units, as the hub carries them (2026-11-15).
//
// WHY THIS EXISTS. `codec::akao::Sequence::snesEcho` stores the S-DSP's OWN register bytes: the decoders copy
// `$x2C` (EVOL L) and `$x3C` (EFB) verbatim and their comments say so ("signed byte kept raw", ninspc_spc.cpp and
// suzuki_spc.cpp). Projecting `volume / 127.0` therefore read a SIGNED byte as an unsigned level: SD3's
// `Seiken Densetsu 3 / 101 Not Awaken` carries EVOL = 220, which is -36 as the hardware means it, and the plan
// published 1.732 - a wet level 73 % ABOVE full scale, which the engine clamped to full. The user's report
// ("some echo settings are way off", 2026-11-15) is that number.
//
// THE LAW. EVOL is an 8-bit signed level whose bit 0 is ignored; its magnitude is the wet return's gain and a
// negative value inverts the wet signal's phase (the hardware's own two's-complement behaviour - `chip::snes`
// reads it through `signedRegister`). The hub's `HubEchoState::volume` is a 0..1 magnitude, so the magnitude is
// what is projected; the phase inversion is NOT carried and is named in the projection report rather than folded
// into a positive-looking number.

#ifndef AKSEQ_HUB_ECHO_UNITS_H
#define AKSEQ_HUB_ECHO_UNITS_H

#include <algorithm>
#include <cstdint>

namespace akseq::hub {

// The EVOL register byte, as the 0..1 magnitude the hub's echo level carries.
[[nodiscard]] inline double hubEchoVolumeFromEvol(std::uint8_t registerByte) noexcept {
  const int signedLevel = static_cast<int>(static_cast<std::int8_t>(registerByte));
  const int magnitude = std::clamp(signedLevel < 0 ? -signedLevel : signedLevel, 0, 127);
  return static_cast<double>(magnitude) / 127.0;
}

// True when the register byte's sign is an inversion the hub cannot carry (the report names these).
[[nodiscard]] inline bool hubEchoVolumeInverted(std::uint8_t registerByte) noexcept {
  return static_cast<std::int8_t>(registerByte) < 0;
}

}  // namespace akseq::hub

#endif  // AKSEQ_HUB_ECHO_UNITS_H
