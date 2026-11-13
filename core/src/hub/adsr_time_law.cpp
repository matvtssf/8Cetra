// Akao Sequencer — the S-DSP envelope rate/time law implementation. See the header for the contract.

#include "akseq/hub/adsr_time_law.h"

#include "akseq/chip/spu_adsr.h"

#include <array>
#include <cmath>
#include <limits>

namespace akseq::hub {
namespace {

constexpr double kRampSampleRate = 44100.0;
constexpr std::uint8_t kMask7 = 0x7F;                                   // 7-bit rate fields
constexpr std::uint8_t kMask5 = static_cast<std::uint8_t>(0x1Fu << 2);  // 5-bit fields

struct EnvelopeTimeTable {
  std::array<double, 128> attackLinear{};
  std::array<double, 128> attackExponential{};
  std::array<std::array<double, 16>, 16> decayExponential{};  // [shift][sustain nibble]
  std::array<double, 32> releaseLinear{};
  bool ready = false;
};

double simulateRampSeconds(std::uint8_t rateField, std::uint8_t rateMask, bool decreasing, bool exponential,
                           std::int32_t startLevel, std::int32_t targetLevel) {
  constexpr long long kCapSamples = 2'000'000;  // ~45 s: longer segments are "never" for this purpose
  akseq::chip::spu::Ramp ramp;
  ramp.reset(rateField, rateMask, decreasing, exponential);
  if (ramp.cycles == 0) return std::numeric_limits<double>::infinity();
  if (static_cast<long long>(ramp.cycles) > kCapSamples) return std::numeric_limits<double>::infinity();
  std::int32_t level = startLevel;
  for (long long sample = 1; sample <= kCapSamples; ++sample) {
    ramp.tick(level);
    const bool done = decreasing ? level <= targetLevel : level >= akseq::chip::spu::kEnvelopeMax;
    if (done) return static_cast<double>(sample) / kRampSampleRate;
  }
  return std::numeric_limits<double>::infinity();
}

const EnvelopeTimeTable& envelopeTimeTable() {
  static EnvelopeTimeTable table;
  if (table.ready) return table;
  for (std::uint8_t rate = 0; rate < 127; ++rate) {
    table.attackLinear[rate] =
        simulateRampSeconds(rate, kMask7, false, false, 0, akseq::chip::spu::kEnvelopeMax);
    table.attackExponential[rate] =
        simulateRampSeconds(rate, kMask7, false, true, 0, akseq::chip::spu::kEnvelopeMax);
  }
  table.attackLinear[127] = std::numeric_limits<double>::infinity();
  table.attackExponential[127] = std::numeric_limits<double>::infinity();
  for (std::uint8_t shift = 0; shift < 16; ++shift) {
    const std::uint8_t rateField = static_cast<std::uint8_t>(shift << 2);
    for (int nibble = 0; nibble < 16; ++nibble) {
      table.decayExponential[shift][static_cast<std::size_t>(nibble)] =
          simulateRampSeconds(rateField, kMask5, true, true, akseq::chip::spu::kEnvelopeMax,
                              akseq::chip::spu::sustainLevelOf(static_cast<std::uint8_t>(nibble)));
    }
  }
  for (std::uint8_t shift = 0; shift < 32; ++shift) {
    const std::uint8_t rateField = static_cast<std::uint8_t>(shift << 2);
    table.releaseLinear[shift] =
        simulateRampSeconds(rateField, kMask5, true, false, akseq::chip::spu::sustainLevelOf(15), 0);
  }
  table.ready = true;
  return table;
}

template <std::size_t N>
std::uint8_t nearestField(const std::array<double, N>& times, double seconds) {
  const double wanted = std::max(seconds, 1.0e-6);
  std::size_t best = 0;
  double bestScore = std::numeric_limits<double>::infinity();
  for (std::size_t field = 0; field < N; ++field) {
    if (!std::isfinite(times[field]) || times[field] <= 0.0) continue;
    const double score = std::abs(std::log(times[field] / wanted));
    if (score < bestScore) {
      bestScore = score;
      best = field;
    }
  }
  return static_cast<std::uint8_t>(best);
}

}  // namespace

double spuAttackSeconds(std::uint8_t rateField, bool exponential) noexcept {
  const EnvelopeTimeTable& table = envelopeTimeTable();
  const std::size_t field = static_cast<std::size_t>(rateField & 0x7F);
  return exponential ? table.attackExponential[field] : table.attackLinear[field];
}

double spuDecaySeconds(std::uint8_t shift, std::uint8_t sustainNibble) noexcept {
  const EnvelopeTimeTable& table = envelopeTimeTable();
  return table.decayExponential[static_cast<std::size_t>(shift & 0x0F)]
                               [static_cast<std::size_t>(sustainNibble & 0x0F)];
}

double spuReleaseSeconds(std::uint8_t shift) noexcept {
  const EnvelopeTimeTable& table = envelopeTimeTable();
  return table.releaseLinear[static_cast<std::size_t>(shift & 0x1F)];
}

std::uint8_t nearestSpuAttackField(double seconds, bool exponential) noexcept {
  const EnvelopeTimeTable& table = envelopeTimeTable();
  return nearestField(exponential ? table.attackExponential : table.attackLinear, seconds);
}

std::uint8_t nearestSpuDecayShift(double seconds, std::uint8_t sustainNibble) noexcept {
  const EnvelopeTimeTable& table = envelopeTimeTable();
  std::array<double, 16> row{};
  for (std::size_t shift = 0; shift < row.size(); ++shift) {
    row[shift] = table.decayExponential[shift][static_cast<std::size_t>(sustainNibble & 0x0F)];
  }
  return nearestField(row, seconds);
}

std::uint8_t nearestSpuReleaseShift(double seconds) noexcept {
  const EnvelopeTimeTable& table = envelopeTimeTable();
  return nearestField(table.releaseLinear, seconds);
}

}  // namespace akseq::hub
