// Akao Sequencer — hub ADSR-seconds -> PSX ADSR fields (docs/156 increment 8).

#include "akseq/hub/envelope_projection.h"

#include "akseq/play/psx_envelope_law.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <mutex>
#include <string>

namespace akseq::hub {
namespace {

constexpr double kSampleRate = 44100.0;

// The eight-field AKAO form built from the search variables. The mode bytes' bit 2 selects the exponential
// segment (play::adsrFromFields reads exactly this bit).
std::array<std::uint8_t, 8> buildFields(int attackRate, bool attackExponential, int decayShift,
                                       int sustainLevelIndex, int releaseShift,
                                       bool releaseExponential = false) {
  std::array<std::uint8_t, 8> fields{};
  fields[0] = static_cast<std::uint8_t>(attackRate & 0x7F);
  fields[1] = static_cast<std::uint8_t>(decayShift & 0x0F);
  fields[2] = static_cast<std::uint8_t>(sustainLevelIndex & 0x0F);
  fields[3] = 0;  // sustain rate: the hub lane has no such field (see the header)
  fields[4] = static_cast<std::uint8_t>(releaseShift & 0x1F);
  fields[5] = attackExponential ? 4 : 0;
  fields[6] = 0;  // sustain: neither exponential nor decreasing
  fields[7] = releaseExponential ? 4 : 0;
  return fields;
}

int sustainIndexClosest(double level) {
  // sustainLevelOf(n) = (n+1)*0x800 / 0x7FFF; invert and clamp to the 16 legal indices.
  const double raw = level * 32767.0 / 2048.0 - 1.0;
  const int index = static_cast<int>(std::lround(raw));
  return std::clamp(index, 0, 15);
}

struct SustainEnvelopeCache {
  std::once_flag once;
  std::array<double, 16> decaySeconds{};
  std::array<std::array<double, 32>, 2> releaseSeconds{};
};

const std::array<std::array<double, 127>, 2>& attackSecondsTable() {
  static const std::array<std::array<double, 127>, 2> table = [] {
    std::array<std::array<double, 127>, 2> out{};
    for (int exp = 0; exp <= 1; ++exp) {
      for (int rate = 0; rate < 127; ++rate) {
        out[static_cast<std::size_t>(exp)][static_cast<std::size_t>(rate)] =
            play::measurePsxEnvelope(buildFields(rate, exp == 1, 0, 15, 0), kSampleRate).attackSeconds;
      }
    }
    return out;
  }();
  return table;
}

const SustainEnvelopeCache& sustainRowCache(int sustainIndex) {
  static std::array<SustainEnvelopeCache, 16> rows;
  const int clamped = std::clamp(sustainIndex, 0, 15);
  SustainEnvelopeCache& row = rows[static_cast<std::size_t>(clamped)];
  std::call_once(row.once, [&row, clamped]() {
    for (int shift = 0; shift < 16; ++shift) {
      row.decaySeconds[static_cast<std::size_t>(shift)] =
          play::measurePsxEnvelope(buildFields(0, false, shift, clamped, 0), kSampleRate).decaySeconds;
    }
    for (int exp = 0; exp <= 1; ++exp) {
      for (int shift = 0; shift < 32; ++shift) {
        row.releaseSeconds[static_cast<std::size_t>(exp)][static_cast<std::size_t>(shift)] =
            play::measurePsxEnvelope(buildFields(0, false, 0, clamped, shift, exp == 1), kSampleRate)
                .releaseSeconds;
      }
    }
  });
  return row;
}

}  // namespace

bool isPsxEnvelopeTarget(std::string_view targetDriverId) noexcept {
  return targetDriverId == "ff7" || targetDriverId == "ff8" || targetDriverId == "ff9";
}

std::optional<PsxEnvelopeProjection> projectEnvelopeToPsx(const HubAdsrLane& lane,
                                                          std::string* reason) {
  if (lane.attackSeconds < 0.0 || lane.decaySeconds < 0.0 || lane.releaseSeconds < 0.0) {
    if (reason != nullptr) *reason = "the hub lane carries a negative segment time (no measured envelope)";
    return std::nullopt;
  }
  if (lane.sustainLevel < 0.0 || lane.sustainLevel > 1.0) {
    if (reason != nullptr) *reason = "the hub sustain level is outside 0..1";
    return std::nullopt;
  }

  PsxEnvelopeProjection projection;
  const int sustainIndex = sustainIndexClosest(lane.sustainLevel);
  const auto& attacks = attackSecondsTable();
  const SustainEnvelopeCache& row = sustainRowCache(sustainIndex);

  // Attack: search the 7-bit rate and both segment shapes against the memoized measured table.
  double bestAttackError = std::numeric_limits<double>::max();
  int bestAttackRate = 0;
  bool bestAttackExponential = false;
  for (int exponential = 0; exponential <= 1; ++exponential) {
    for (int rate = 0; rate < 0x7F; ++rate) {
      const double error = std::abs(
          attacks[static_cast<std::size_t>(exponential)][static_cast<std::size_t>(rate)] -
          lane.attackSeconds);
      if (error < bestAttackError) {
        bestAttackError = error;
        bestAttackRate = rate;
        bestAttackExponential = exponential == 1;
      }
    }
  }

  // Decay: 16 shifts, with the sustain level fixed by the lane.
  double bestDecayError = std::numeric_limits<double>::max();
  int bestDecayShift = 0;
  for (int shift = 0; shift < 16; ++shift) {
    const double error =
        std::abs(row.decaySeconds[static_cast<std::size_t>(shift)] - lane.decaySeconds);
    if (error < bestDecayError) {
      bestDecayError = error;
      bestDecayShift = shift;
    }
  }

  // Release: 32 shifts in both segment shapes. The release starts from the projected sustain level, which the
  // lane fixes. When the source did not explicitly request linear release, evaluate exponential first so ties
  // at low sustain (e.g. SL=0 where exp -1 clamp equals a slow linear slope) avoid 16x over-long linear tails
  // if a note keys off before decay finishes.
  double bestReleaseError = std::numeric_limits<double>::max();
  int bestReleaseShift = 0;
  bool bestReleaseExponential = false;
  const std::array<int, 2> releaseOrder = lane.linearRelease ? std::array<int, 2>{0, 1} : std::array<int, 2>{1, 0};
  for (const int exponential : releaseOrder) {
    for (int shift = 0; shift < 32; ++shift) {
      const double error = std::abs(
          row.releaseSeconds[static_cast<std::size_t>(exponential)][static_cast<std::size_t>(shift)] -
          lane.releaseSeconds);
      if (error < bestReleaseError) {
        bestReleaseError = error;
        bestReleaseShift = shift;
        bestReleaseExponential = exponential == 1;
      }
    }
  }

  projection.fields = buildFields(bestAttackRate, bestAttackExponential, bestDecayShift, sustainIndex,
                                  bestReleaseShift, bestReleaseExponential);
  projection.measured = play::measurePsxEnvelope(projection.fields, kSampleRate);
  projection.attackErrorSeconds = std::abs(projection.measured.attackSeconds - lane.attackSeconds);
  projection.decayErrorSeconds = std::abs(projection.measured.decaySeconds - lane.decaySeconds);
  projection.releaseErrorSeconds = std::abs(projection.measured.releaseSeconds - lane.releaseSeconds);
  projection.sustainLevelError =
      std::abs(projection.measured.sustainLevel - lane.sustainLevel);
  return projection;
}

std::optional<PsxEnvelopeProjection> projectEnvelopeToTarget(const HubAdsrLane& lane,
                                                             std::string_view targetDriverId,
                                                             std::string* reason) {
  if (!isPsxEnvelopeTarget(targetDriverId)) {
    if (reason != nullptr) {
      *reason = "target '" + std::string(targetDriverId) +
                "' does not use the PlayStation ADSR form; its envelope mapping is the H3c SNES/IT step";
    }
    return std::nullopt;
  }
  return projectEnvelopeToPsx(lane, reason);
}

}  // namespace akseq::hub
