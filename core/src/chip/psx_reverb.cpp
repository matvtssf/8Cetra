// Akao Sequencer - the PSX (8Cetra) reverb chooser. See `chip/psx_reverb.h` for what it is, why it is
// driver-neutral, and which drivers call it with which measured delay.
//
// THE IMPLEMENTATION MOVED HERE FROM `codec/snes/akao_snes_v1.cpp` (FF4's converter) because the chooser
// describes the two CHIPS, not one game's driver: the source side is any SNES driver's echo delay and the
// target side is the six PSX presets. FF4 was the first caller, not the owner. Its behaviour is unchanged by
// the move -- the table, the rule and the arithmetic are the same code, re-namespaced.
#include "akseq/chip/psx_reverb.h"

#include <algorithm>
#include <array>

namespace akseq::chip {

// The preset's own delay PATHS in milliseconds: every non-zero buffer address field, which is what a reverb
// "tap" length is. `psxPresets` derives the shortest and longest from these, and the delay comparison uses
// the closest one, so all three readings come from one list rather than three copies.
//
// CORRECTED: THIS USED TO READ `n * 4 / 22050` -- twice as long -- because it counted one 8-byte unit as four
// reverb STEPS rather than as four halfwords. `SpuReverb::step()` advances the work address by two halfwords
// per 22050 Hz step (one L and one R sample), so a unit is TWO steps. Every extent this table reports was
// therefore double its real length, and the preset choice was made on those extents: 240 ms used to land on
// Studio Small (90 ms) when it belongs to Studio Medium (209 ms), and the distance reported for the 80 ms
// echo was +79.8 ms when it is +0.1 ms. The factor is corrected here rather than in the renderer because
// `addr_ += 2` is the ported PeOPS behaviour and matches the hardware; this arithmetic was the guess.
[[nodiscard]] static std::array<double, 16> presetPathsMs(const spu::ReverbPreset& preset) noexcept {
  constexpr double kMsPerUnit = 2.0 / 22050.0 * 1000.0;
  const std::array<std::uint16_t, 16> fields = {
      preset.mLSAME,  preset.mRSAME,  preset.mLCOMB1, preset.mRCOMB1, preset.mLCOMB2,
      preset.mRCOMB2, preset.mLDIFF,  preset.mRDIFF,  preset.mLCOMB3, preset.mRCOMB3,
      preset.mLCOMB4, preset.mRCOMB4, preset.mLAPF1,  preset.mRAPF1,  preset.mLAPF2,
      preset.mRAPF2};
  std::array<double, 16> out{};
  for (std::size_t i = 0; i < out.size(); ++i) {
    out[i] = static_cast<double>(fields[i]) * kMsPerUnit;
  }
  return out;
}

std::span<const PsxReverbPreset> psxPresets() noexcept {
  static const std::array<PsxReverbPreset, 6> table = [] {
    std::array<PsxReverbPreset, 6> out{};
    for (std::size_t i = 0; i < out.size(); ++i) {
      // Types 1..6: 0 is Room and is not reachable through reverbPresetForType.
      const spu::ReverbPreset& preset = spu::kReverbPresets[i + 1];
      const std::array<double, 16> paths = presetPathsMs(preset);
      double shortest = 0.0;
      double longest = 0.0;
      bool first = true;
      for (const double path : paths) {
        if (path <= 0.0) continue;  // a zero address is a disabled section, not a zero-length delay
        shortest = first ? path : std::min(shortest, path);
        longest = std::max(longest, path);
        first = false;
      }
      out[i].type = static_cast<unsigned>(i + 1);
      out[i].name = preset.name;
      out[i].shortestPathMs = shortest;
      out[i].longestPathMs = longest;
    }
    return out;
  }();
  return table;
}

PsxReverbChoice psxReverbFromEchoDelay(int echoVolume, double echoDelayMs) noexcept {
  PsxReverbChoice mapping;

  // THE WET VOLUME, full scale onto full scale. A source echo return level is 7-bit and the depth is
  // compared against 10240 as full wet (`spu_reverb.h` setDepth), so the honest mapping is 0..127 ->
  // 0..10240. Passing the raw byte through - which is what the converters used to do - asks for
  // 127/10240 = 1.2% wet, i.e. no audible echo at all.
  const int volume = std::clamp(echoVolume, 0, 127);
  const double scaled = static_cast<double>(volume) * static_cast<double>(kPsxReverbDepthFullWet) / 127.0;
  mapping.depth = static_cast<std::uint16_t>(std::lround(scaled));

  // THE PRESET THIS PROJECT EMITS: HALL. The user's request, and the topology's answer. See the header for
  // why a single ~80 ms tap plus a feedback is closer to Hall's long diffuse network than to Half Echo's
  // 79.9 ms extent - which is what the previous nearest-extent rule chose, exactly right on the delay and
  // wrong on the tail.
  const std::span<const PsxReverbPreset> presets = psxPresets();
  constexpr unsigned kHallType = 4;
  for (const PsxReverbPreset& preset : presets) {
    if (preset.type != kHallType) continue;
    mapping.reverbType = preset.type;
    mapping.presetName = preset.name;
    mapping.presetLongestPathMs = preset.longestPathMs;
    break;
  }
  mapping.delayErrorMs = mapping.presetLongestPathMs - echoDelayMs;

  // THE RULE THAT WAS REPLACED, COMPUTED ANYWAY AND REPORTED. Nearest EXTENT was the old choice, and it is
  // kept as a reading so the diagnostics and `psfinfo` can show both answers instead of silently dropping
  // the old one.
  double bestError = 1.0e18;
  for (const PsxReverbPreset& preset : presets) {
    const double error = std::fabs(preset.longestPathMs - echoDelayMs);
    if (error < bestError) {
      bestError = error;
      mapping.nearestExtentType = preset.type;
      mapping.nearestExtentName = preset.name;
      mapping.nearestExtentErrorMs = preset.longestPathMs - echoDelayMs;
    }
  }

  // NOT CONVERTED, and false by construction rather than by omission.
  mapping.feedbackConverted = false;
  mapping.firConverted = false;
  return mapping;
}

// The Hall preset's own delay path closest to the source echo delay, in ms. This is the number a user's
// question actually asks for - "what does this tap best match inside Hall" - and it is measured from the
// preset table rather than described, for the same reason every other figure here is.
double closestHallPathMs(double echoDelayMs) noexcept {
  const spu::ReverbPreset& hall = spu::kReverbPresets[4];  // Room is 0, so Hall is 4
  double best = 0.0;
  double bestError = 1.0e18;
  for (const double path : presetPathsMs(hall)) {
    if (path <= 0.0) continue;  // a disabled section is not a delay
    const double error = std::fabs(path - echoDelayMs);
    if (error < bestError) {
      bestError = error;
      best = path;
    }
  }
  return best;
}

unsigned reverbTypeForDelay(double echoDelayMs) noexcept {
  return psxReverbFromEchoDelay(0, echoDelayMs).reverbType;
}

}  // namespace akseq::chip
