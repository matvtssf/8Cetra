// Akao Sequencer — the Impulse Tracker <-> AKAO LFO mapping, in ONE place.
//
// The user's 2026-10-24 correction, verbatim: "vibrato should be mapping to its own effect not baking to the
// pitch wheel (tremolo and vibrato should be their own effects with their own tabs which we should be able to
// wire to)". The imported model must therefore carry IT's H/U/R/Y effects as the canonical AKAO vibrato,
// tremolo and pan-LFO events (0xB4/0xB5/0xB6, 0xB8/0xB9/0xBA, 0xBC/0xBD/0xBE) instead of per-tick 0xD8/0xA3
// automation, and the writer must invert the mapping so an `.it` round trip keeps the LFOs as IT commands.
//
// THE LAWS (authoritative sources, both on disk and committed in docs/140 §4):
//   * Impulse Tracker: ITTECH.TXT "Hxy/Uxy", and the original source, IT_M_EFF.INC InitCommandH/R/Y +
//     IT_MUSIC.ASM CommandH/UpdateVibrato.
//       - Hxy: speed = 4*x (advance per tick through a 256-entry table), depth = y*4 (Old Effects: <<1).
//       - Uxy: same speed, depth = y   (Old Effects: <<1)  [ITTECH: Uxy depth = y, old effects depth <<= 1].
//       - Rxy: speed = 4*x, depth = y*2   (ShL AH,1 in InitCommandR).
//       - Yxy: speed = x (a 4x larger table: 4 times slower), depth = y*2 (InitCommandY).
//       - LFO amplitude law: delta = (wave * depth * 4 + 128) >> 8, wave = -64..64; the result is in
//         1/64-semitone "fine linear slide" units for pitch, volume units (0..64) for tremolo, pan units
//         (0..64) for panbrello. That law is shared with the sample vibrato (UpdateVibrato).
//       - Tick length = 2.5 / BPM seconds. One H step per tick over a 256-entry table gives
//         rate_Hz = 4*x / (256 * tickSeconds) = x*BPM/160; Y's 1024-entry table gives x*BPM/2560.
//   * AKAO driver (Player): rate_Hz = kAkaoVibratoRate1Hz * 39 / (code * loopLength) (player.cpp
//     lfoRateHzForCode), depth laws measured from the FF7 driver:
//       - vibrato: pitch-relative, positive excursion doubled; small-depth peak ~1.586 cents per depth code.
//       - tremolo: swing = (depth & 0x7F)/128 * wave (player.cpp tremoloSwing).
//       - pan LFO: swing = depth/128 * wave.
//
// THE MAPPING, and why it is an approximation rather than a reimplementation:
//   * IT's LFO is a symmetric sine/hard waveform with unlimited rate; AKAO's is a fixed table with an
//     asymmetric vibrato response (positive offsets doubled) and a discrete rate. The mapping matches the
//     RATE (in Hz) and the peak DEPTH as closely as the discrete operands allow; the SHAPE is the nearest
//     AKAO form (sine->6, ramp->8, square->1, random->12). The rate is derived from the row's BPM, so a tempo
//     change re-emits the arm event with a new rate code -- the driver's own rate unit is code-relative.
//   * DEPTH CODES: vibrato 4*y (H; 8*y under Old Effects), tremolo 4*y, panbrello 4*y; U (fine) y and 2*y
//     under Old Effects. These come from equating the two laws' peak excursions in their own units.
//
// ONE OWNER: this header is included by both it_import.cpp (forward mapping) and it_write.cpp (inverse), so
// an exported .it keeps the same LFO family and the importer/writer can never disagree about a code.

#ifndef AKSEQ_CODEC_IT_IT_LFO_MAP_H
#define AKSEQ_CODEC_IT_IT_LFO_MAP_H

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace akseq::codec::it {

// The AKAO driver's LFO-table rate constant (player.h kAkaoVibratoRate1Hz), quoted rather than included so
// the codec does not depend on the playback library.
inline constexpr double kAkaoLfoRate1Hz = 6.25;  // a code-1 LFO on the sine form runs at 6.25 Hz

// loopLengths of the AKAO forms we map onto (count - 3 - loopStart; lfo_forms.h):
//   shape 1 square (5,0), shape 6 sine (159,117), shape 8 triangle (67,48), shape 9 triangle (19,0),
//   shape 12 noise (259,0).
inline constexpr int akaoLoopLength(int shape) {
  switch (shape) {
    case 1: return 2;
    case 6: return 39;
    case 8: return 16;
    case 9: return 16;
    case 12: return 256;
    default: return 39;
  }
}

// The AKAO arm-event's rate code for a target frequency on a given shape. 0 means "no LFO" to the driver, so
// the result is clamped to 1..127 (code 1 is the fastest the table can run, 127 the slowest).
inline int akaoRateCodeForHz(double hz, int shape) {
  if (!(hz > 0.0)) return 1;
  const double code = (kAkaoLfoRate1Hz * 39.0) / (hz * static_cast<double>(akaoLoopLength(shape)));
  const int rounded = static_cast<int>(std::lround(code));
  return std::clamp(rounded, 1, 127);
}

// The inverse: the frequency a code yields on a shape (used by the writer to recover IT's speed nibble).
inline double akaoHzForRateCode(int code, int shape) {
  const int divisor = code <= 0 ? 1 : code;
  return (kAkaoLfoRate1Hz * 39.0) / (static_cast<double>(divisor) *
                                     static_cast<double>(akaoLoopLength(shape)));
}

// The AKAO shape for an IT LFO waveform byte (0 sine, 1 ramp down, 2 square, 3 random per ITTECH/sample ViT).
// AKAO's own forms: 6 = sine, 1 = square, 8 = triangle/ramp, 12 = deterministic noise table.
inline int akaoShapeForItWaveform(int waveform) {
  switch (waveform & 3) {
    case 0: return 6;
    case 1: return 8;
    case 2: return 1;
    default: return 12;
  }
}

// The writer's inverse: the IT waveform byte an AKAO shape round-trips through. IT has no triangle table,
// so the AKAO triangle forms (8, 9) ride the ramp-down table — the closest of the three real waveforms and
// the pairing the importer itself established. The default is IT's sine, which is also IT's power-on
// waveform: a sine-shaped AKAO LFO needs no S3x/S4x/S5x cell at all.
inline int itWaveformForAkaoShape(int shape) {
  switch (shape) {
    case 6: return 0;    // sine
    case 8: case 9: return 1;  // triangle -> ramp down (no triangle table in IT)
    case 1: return 2;    // square
    case 12: return 3;   // noise
    default: return 0;
  }
}

// The AKAO vibrato/tremolo/pan depth code for an IT depth value in the driver's own units.
//   * Hxy: depth = y*4; each IT LFO unit is 1/64 semitone -> peak = 4y/64 semitone = y*6.25 cents; the AKAO
//     vibrato's peak is ~1.586 cents per code -> 4y.  (Old Effects doubles the IT depth => 8y.)
//   * Uxy: depth = y -> y.
//   * Rxy / Yxy: depth = y*2 in 64ths of the volume/pan range; AKAO swing = code/128 -> code = 4y.
inline int akaoVibratoDepthForIt(int depthUnits) {
  // IT amplitude law: delta = (wave * depthUnits * 4 + 128) >> 8 with wave in [-64, 64], so the peak is
  // depthUnits fine-linear-slide units, and one such unit is 1/64 semitone = 1.5625 cents. The AKAO vibrato's
  // measured peak is ~1.586 cents per depth code, so the code is peakCents / 1.586 ~= depthUnits * 0.985.
  const double peakCents = static_cast<double>(depthUnits) * 1.5625;
  const double code = peakCents / 1.586;
  return std::clamp(static_cast<int>(std::lround(code)), 1, 127);
}

inline int akaoVolumeSwingDepthForIt(int depthUnits) {
  // Rxy/Yxy store y*2 in 1/64 range units; AKAO swing fraction = code/128; (2y/64) = code/128 -> code = 4y.
  return std::clamp(2 * depthUnits, 1, 127);
}

// The inverse of akaoVibratoDepthForIt for the writer: the IT H/U depth nibble that the AKAO depth code
// represents (before old-effects scaling), 0..15.
inline int itHDepthForAkaoVibratoDepth(int depthCode) {
  const double peakCents = static_cast<double>(depthCode) * 1.586;
  const double units = peakCents * 100.0 / 6.25;  // H amplitude is y*6.25 cents per nibble step
  const int y = static_cast<int>(std::lround(units / 100.0));
  return std::clamp(y, 1, 15);
}

inline int itUDepthForAkaoVibratoDepth(int depthCode) {
  const double peakCents = static_cast<double>(depthCode) * 1.586;
  const double y = peakCents / 1.5625;  // U amplitude is y*1.5625 cents per nibble step
  return std::clamp(static_cast<int>(std::lround(y)), 1, 15);
}

inline int itTremoloDepthForAkaoDepth(int depthCode) {
  // AKAO swing = code/128; IT peak = 2y/64 -> y = code/4.
  return std::clamp(static_cast<int>(std::lround(static_cast<double>(depthCode) / 4.0)), 1, 15);
}

inline int itPanbrelloDepthForAkaoDepth(int depthCode) {
  return itTremoloDepthForAkaoDepth(depthCode);
}

// IT's LFO speed nibble -> frequency, from the row's tempo. H/U/R advance a 256-entry table by 4*x per tick;
// Y advances a 1024-entry table by x per tick. tick length = 2.5/BPM seconds.
inline double itVibratoHzForSpeedNibble(int x, int bpm) {
  if (x <= 0 || bpm <= 0) return 0.0;
  return static_cast<double>(x) * static_cast<double>(bpm) / 160.0;
}

inline double itPanbrelloHzForSpeedNibble(int x, int bpm) {
  if (x <= 0 || bpm <= 0) return 0.0;
  return static_cast<double>(x) * static_cast<double>(bpm) / 2560.0;
}

// The writer's inverse: recover the IT speed nibble from an AKAO rate code + the row's BPM.
inline int itVibratoSpeedNibbleForAkaoCode(int code, int shape, int bpm) {
  if (bpm <= 0) return 0;
  const double hz = akaoHzForRateCode(code, shape);
  const int x = static_cast<int>(std::lround(hz * 160.0 / static_cast<double>(bpm)));
  return std::clamp(x, 1, 15);
}

inline int itPanbrelloSpeedNibbleForAkaoCode(int code, int shape, int bpm) {
  if (bpm <= 0) return 0;
  const double hz = akaoHzForRateCode(code, shape);
  const int x = static_cast<int>(std::lround(hz * 2560.0 / static_cast<double>(bpm)));
  return std::clamp(x, 1, 15);
}

}  // namespace akseq::codec::it

#endif  // AKSEQ_CODEC_IT_IT_LFO_MAP_H
