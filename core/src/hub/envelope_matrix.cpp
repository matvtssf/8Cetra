#include "akseq/hub/envelope_matrix.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <limits>
#include <sstream>

#include "akseq/chip/snes_gain.h"
#include "akseq/chip/snes_sdsp_envelope.h"
#include "akseq/chip/ym2612_eg.h"
#include "akseq/codec/nds/nds_envelope.h"
#include "akseq/codec/snes/snes_conversion_table.h"
#include "akseq/hub/adsr_time_law.h"
#include "akseq/hub/envelope_projection.h"
#include "akseq/play/akao_bank.h"
#include "akseq/play/psx_envelope_law.h"

namespace akseq::hub {
namespace {

constexpr double kSdspSampleRate = 32000.0;
constexpr double kSdspKoffSeconds = 256.0 / kSdspSampleRate;  // 0.008 s hardware KOFF fade

constexpr std::array<double, 8> kWiiMeasuredReleaseSeconds = {
    0.0453, 0.0369, 0.0301, 0.0226, 0.0151, 0.00748, 0.00377, 0.00131,
};

constexpr double kN64EngineTickHz = 240.0;
constexpr double kN64AudioFrameHz = 60.0;
constexpr double kN64EnvelopeMax = 32767.0;
constexpr double kN64ReleaseHoldSeconds = 60.0;  // finite HUB0 representation for releaseParam == 0 hold

[[nodiscard]] std::string toLowerAscii(std::string_view input) {
  std::string out;
  out.reserve(input.size());
  for (const char ch : input) {
    out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
  }
  return out;
}

[[nodiscard]] bool startsWithAny(std::string_view value,
                                 std::initializer_list<std::string_view> prefixes) {
  for (const std::string_view prefix : prefixes) {
    if (value.rfind(prefix, 0) == 0) return true;
  }
  return false;
}

[[nodiscard]] double sdspSimulatedSeconds(SdspAdsrParams params, double* outDecaySeconds) {
  chip::SdspEnvelope::Registers reg;
  reg.attackRate = static_cast<std::uint8_t>(std::clamp(params.ar, 0, 15));
  reg.decayRate = static_cast<std::uint8_t>(std::clamp(params.dr, 0, 7));
  reg.sustainLevel = static_cast<std::uint8_t>(std::clamp(params.sl, 0, 7));
  reg.sustainRate = static_cast<std::uint8_t>(std::clamp(params.sr, 0, 31));
  chip::SdspEnvelope env;
  env.configure(reg);

  constexpr std::uint32_t kCapSamples = 32000u * 30u;
  std::uint32_t attackSamples = 0;
  while (env.stage() == chip::SdspEnvelopeStage::Attack && attackSamples < kCapSamples) {
    env.step();
    ++attackSamples;
  }
  std::uint32_t decaySamples = 0;
  while (env.stage() == chip::SdspEnvelopeStage::Decay && decaySamples < kCapSamples) {
    env.step();
    ++decaySamples;
  }
  if (outDecaySeconds != nullptr) {
    *outDecaySeconds = static_cast<double>(decaySamples) / kSdspSampleRate;
  }
  return static_cast<double>(attackSamples) / kSdspSampleRate;
}

const std::array<double, 127>& psxExpSustainSecondsTable() {
  static const std::array<double, 127> table = [] {
    std::array<double, 127> out{};
    std::array<std::uint8_t, 8> probe{0, 0, 15, 0, 0, 0, codec::snes::kPsxSustainModeExponentialDecrease, 0};
    for (int sr = 0; sr <= 126; ++sr) {
      probe[3] = static_cast<std::uint8_t>(sr);
      out[static_cast<std::size_t>(sr)] = play::measurePsxEnvelope(probe).sustainDecaySeconds;
    }
    return out;
  }();
  return table;
}

const std::array<double, 16>& sdspAttackSecondsTable() {
  static const std::array<double, 16> table = [] {
    std::array<double, 16> out{};
    for (int ar = 0; ar <= 15; ++ar) {
      out[static_cast<std::size_t>(ar)] = sdspSimulatedSeconds(SdspAdsrParams{ar, 7, 7, 0}, nullptr);
    }
    return out;
  }();
  return table;
}

const std::array<std::array<double, 8>, 8>& sdspDecaySecondsTable() {
  static const std::array<std::array<double, 8>, 8> table = [] {
    std::array<std::array<double, 8>, 8> out{};
    for (int sl = 0; sl <= 7; ++sl) {
      for (int dr = 0; dr <= 7; ++dr) {
        double sec = 0.0;
        (void)sdspSimulatedSeconds(SdspAdsrParams{15, dr, sl, 0}, &sec);
        out[static_cast<std::size_t>(sl)][static_cast<std::size_t>(dr)] = sec;
      }
    }
    return out;
  }();
  return table;
}

// YM2612 stages are measured by the shared envelope-generator law at the base keycode and rate
// scaling.  The tables make the reverse conversion (a physical lane -> raw AR/DR/SL/SR/RR) a
// quantized nearest-match, which is the same pivot every other system in this file uses.
struct Ym2612Tables {
  std::array<double, 32> attack{};
  std::array<std::array<double, 32>, 16> decay{};    // [sustainLevel][decayRate]
  std::array<std::array<double, 32>, 16> sustain{};  // [sustainLevel][sustainRate]; [0] = hold
  std::array<std::array<double, 16>, 16> release{};  // [sustainLevel][releaseRate]
};

const Ym2612Tables& ym2612Tables() {
  static const Ym2612Tables tables = [] {
    Ym2612Tables out;
    for (int ar = 0; ar < 32; ++ar) {
      out.attack[static_cast<std::size_t>(ar)] = chip::ym2612::attackSeconds(ar, 0, 0);
    }
    for (int sl = 0; sl < 16; ++sl) {
      for (int dr = 0; dr < 32; ++dr) {
        out.decay[static_cast<std::size_t>(sl)][static_cast<std::size_t>(dr)] =
            chip::ym2612::decaySeconds(dr, sl, 0, 0);
      }
      out.sustain[static_cast<std::size_t>(sl)][0] = 0.0;  // SR 0 holds the sustain forever
      for (int sr = 1; sr < 32; ++sr) {
        out.sustain[static_cast<std::size_t>(sl)][static_cast<std::size_t>(sr)] =
            chip::ym2612::sustainSeconds(sr, sl, 0, 0);
      }
      for (int rr = 0; rr < 16; ++rr) {
        out.release[static_cast<std::size_t>(sl)][static_cast<std::size_t>(rr)] =
            chip::ym2612::releaseSeconds(rr, sl, 0, 0);
      }
    }
    return out;
  }();
  return tables;
}

double ym2612SustainAmplitude(int sustainLevel) {
  return std::exp2(-static_cast<double>(chip::ym2612::sustainEnv(sustainLevel)) / 64.0);
}

int nearestYm2612Rate(double wantedSeconds, const double* values, int count) {
  if (!(wantedSeconds > 0.0)) return count - 1;
  int best = 0;
  double bestError = std::numeric_limits<double>::infinity();
  for (int i = 0; i < count; ++i) {
    const double got = values[i];
    const double error = std::abs(std::log((got + 1.0e-9) / (wantedSeconds + 1.0e-9)));
    if (error < bestError) {
      bestError = error;
      best = i;
    }
  }
  return best;
}

}  // namespace

EnvelopeHardwareSystem envelopeSystemForDriver(std::string_view driverId) {
  const std::string lower = toLowerAscii(driverId);
  if (lower == "ff4ds" || lower == "ds" || lower == "nds" || lower == "ff3ds" || lower == "ctds" ||
      lower.ends_with("_ds") || lower.ends_with("-ds") || lower.ends_with("ds") ||
      startsWithAny(lower, {"nds", "ds", "nitro", "2sf"})) {
    return EnvelopeHardwareSystem::NdsNitroAdsr;
  }
  if (lower == "ff7" || lower == "ff8" || lower == "ff9" || lower == "ffx" || lower == "psx" ||
      lower == "ps2" || lower.ends_with("psx") || startsWithAny(lower, {"psf", "xgpsx", "fftpsx"})) {
    return EnvelopeHardwareSystem::PsxSpuAdsr;
  }
  if (lower == "ff4" || lower == "ff4snes" || lower == "ff2us") {
    return EnvelopeHardwareSystem::Ff4Gain;
  }
  if (lower == "ff5" || lower == "ff6" || lower == "lufia1" || lower == "lufia2" ||
      lower == "ct" || lower == "smw" || lower == "smas" || lower == "alttp" || lower == "sd2" || lower == "sd3" ||
      lower == "rd" || lower == "smrpg" || lower == "actraiser" || lower == "actraiser2" ||
      lower == "supermetroid" || lower == "sfc" || lower == "spc" ||
      lower == "konamisnes" || lower == "konaminspc" || lower == "capcomsnes" ||
      lower == "mmx1" || lower == "mmx2" || lower.ends_with("snes") ||
      startsWithAny(lower, {"ff5", "ff6", "snes", "lufia", "chrono_trigger", "som", "brr",
                            "ninspc", "suzuki", "actraiser", "smw", "smas", "alttp", "sd2", "sd3",
                            "smrpg"})) {
    return EnvelopeHardwareSystem::SnesSdspAdsr;
  }
  if (startsWithAny(lower, {"gc", "wii", "jaudio", "rbnk", "rsar", "mm9", "wiishop"})) {
    return EnvelopeHardwareSystem::GcWiiJaudio;
  }
  if (startsWithAny(lower, {"n64", "z64", "usf", "oot", "mm"})) {
    return EnvelopeHardwareSystem::N64Adsr;
  }
  if (lower == "genesis" || lower == "megadrive" || lower == "md" || lower == "genesis32x" ||
      lower == "32x" || lower == "segacd" || lower == "segacd32x" ||
      startsWithAny(lower, {"genesis", "megadrive"})) {
    return EnvelopeHardwareSystem::Ym2612Adsr;
  }
  return EnvelopeHardwareSystem::PsxSpuAdsr;
}

std::string_view envelopeSystemName(EnvelopeHardwareSystem system) {
  switch (system) {
    case EnvelopeHardwareSystem::Ff4Gain:
      return "FF4 GAIN (S-DSP $02E1)";
    case EnvelopeHardwareSystem::SnesSdspAdsr:
      return "SNES S-DSP ADSR";
    case EnvelopeHardwareSystem::PsxSpuAdsr:
      return "PSX SPU ADSR";
    case EnvelopeHardwareSystem::NdsNitroAdsr:
      return "NDS Nitro ADSR";
    case EnvelopeHardwareSystem::GcWiiJaudio:
      return "GC/Wii JAudio/RBNK";
    case EnvelopeHardwareSystem::N64Adsr:
      return "N64 Audio ADSR";
    case EnvelopeHardwareSystem::Ym2612Adsr:
      return "Genesis YM2612 ADSR";
  }
  return "Unknown";
}

HubAdsrLane hubEnvelopeFromFf4Gain(std::uint8_t gainRate, std::int32_t tick) {
  HubAdsrLane lane;
  lane.tick = tick;
  lane.attackSeconds = 0.0;
  lane.exponentialAttack = false;
  lane.decaySeconds = 0.0;
  lane.sustainLevel = 1.0;
  lane.releaseSeconds = kSdspKoffSeconds;
  if (gainRate == 0 || gainRate == 0xFF) {
    lane.sustainDecaySeconds = 0.0;
  } else {
    const std::uint8_t clamped = static_cast<std::uint8_t>(std::min<int>(gainRate, 31));
    lane.sustainDecaySeconds = chip::snes::gainDecayToSilenceMs(clamped) / 1000.0;
  }
  return lane;
}

Ff4GainResult ff4GainFromHubEnvelope(const HubAdsrLane& lane) {
  Ff4GainResult result;
  result.droppedAttack = lane.attackSeconds > 0.005;

  double targetDecaySeconds = std::max(0.0, lane.sustainDecaySeconds);
  if (targetDecaySeconds <= 1e-4 && lane.sustainLevel < 0.90 && lane.decaySeconds > 1e-4) {
    // Fold decaying low-sustain envelopes into an approximate GAIN decay so plucked/piano notes
    // do not turn into infinite holds on FF4 GAIN hardware.
    const double drop = std::max(0.1, 1.0 - std::clamp(lane.sustainLevel, 0.0, 0.99));
    targetDecaySeconds = lane.decaySeconds / drop;
    result.sustainLevelFolded = true;
  }

  if (targetDecaySeconds <= 1e-4) {
    result.gainRate = 0;
    return result;
  }

  std::uint8_t bestRate = 1;
  double bestErr = std::numeric_limits<double>::infinity();
  for (std::uint8_t r = 1; r <= 31; ++r) {
    const double ms = chip::snes::gainDecayToSilenceMs(r);
    if (!std::isfinite(ms) || ms <= 0.0) continue;
    const double sec = ms / 1000.0;
    const double err = std::abs(std::log(std::max(1e-5, sec) / std::max(1e-5, targetDecaySeconds)));
    if (err < bestErr) {
      bestErr = err;
      bestRate = r;
    }
  }
  result.gainRate = bestRate;
  return result;
}

HubAdsrLane hubEnvelopeFromSdspAdsr(SdspAdsrParams params, std::int32_t tick) {
  HubAdsrLane lane;
  lane.tick = tick;
  params.ar = std::clamp(params.ar, 0, 15);
  params.dr = std::clamp(params.dr, 0, 7);
  params.sl = std::clamp(params.sl, 0, 7);
  params.sr = std::clamp(params.sr, 0, 31);

  lane.attackSeconds = sdspAttackSecondsTable()[static_cast<std::size_t>(params.ar)];
  lane.exponentialAttack = false;
  lane.decaySeconds =
      sdspDecaySecondsTable()[static_cast<std::size_t>(params.sl)][static_cast<std::size_t>(params.dr)];
  lane.sustainLevel = std::clamp((static_cast<double>(params.sl) + 1.0) / 8.0, 0.0, 1.0);
  lane.sustainDecaySeconds =
      params.sr > 0 ? chip::snes::gainDecayToSilenceMs(params.sr) / 1000.0 : 0.0;
  lane.releaseSeconds = kSdspKoffSeconds;
  return lane;
}

SdspAdsrParams sdspAdsrFromHubEnvelope(const HubAdsrLane& lane) {
  SdspAdsrParams best;
  const double targetAttack = std::max(0.0, lane.attackSeconds);
  const double targetSustain = std::clamp(lane.sustainLevel, 0.0, 1.0);
  const double targetDecay = std::max(0.0, lane.decaySeconds);
  const double targetSusDecay = std::max(0.0, lane.sustainDecaySeconds);

  const auto& attackTable = sdspAttackSecondsTable();
  const auto& decayTable = sdspDecaySecondsTable();

  double bestAttackErr = std::numeric_limits<double>::infinity();
  for (int ar = 0; ar <= 15; ++ar) {
    const double sec = attackTable[static_cast<std::size_t>(ar)];
    const double err = std::abs(sec - targetAttack);
    if (err < bestAttackErr) {
      bestAttackErr = err;
      best.ar = ar;
    }
  }

  best.sl = std::clamp(static_cast<int>(std::lround(targetSustain * 8.0 - 1.0)), 0, 7);

  if (best.sl == 7) {
    best.dr = 7;
  } else {
    double bestDecayErr = std::numeric_limits<double>::infinity();
    for (int dr = 0; dr <= 7; ++dr) {
      const double sec =
          decayTable[static_cast<std::size_t>(best.sl)][static_cast<std::size_t>(dr)];
      const double err = std::abs(sec - targetDecay);
      if (err < bestDecayErr) {
        bestDecayErr = err;
        best.dr = dr;
      }
    }
  }

  if (targetSusDecay <= 1e-4) {
    best.sr = 0;
  } else {
    double bestSrErr = std::numeric_limits<double>::infinity();
    for (int sr = 1; sr <= 31; ++sr) {
      const double ms = chip::snes::gainDecayToSilenceMs(sr);
      if (!std::isfinite(ms) || ms <= 0.0) continue;
      const double sec = ms / 1000.0;
      const double err = std::abs(std::log(std::max(1e-5, sec) / std::max(1e-5, targetSusDecay)));
      if (err < bestSrErr) {
        bestSrErr = err;
        best.sr = sr;
      }
    }
  }
  return best;
}

HubAdsrLane hubEnvelopeFromPsxAdsr(const std::array<std::uint8_t, 8>& fields, std::int32_t tick) {
  const play::PsxEnvelopeTimes times = play::measurePsxEnvelope(fields);
  HubAdsrLane lane;
  lane.tick = tick;
  lane.attackSeconds = times.attackSeconds;
  lane.exponentialAttack = play::adsrFromFields(fields.data()).attackExponential;
  lane.decaySeconds = times.decaySeconds;
  lane.sustainLevel = times.sustainLevel;
  lane.releaseSeconds = times.releaseSeconds;
  lane.sustainDecaySeconds = times.sustainDecaySeconds;
  return lane;
}

std::array<std::uint8_t, 8> psxAdsrFromHubEnvelope(const HubAdsrLane& lane) {
  const std::optional<PsxEnvelopeProjection> proj = projectEnvelopeToPsx(lane);
  std::array<std::uint8_t, 8> fields =
      proj.has_value() ? proj->fields : std::array<std::uint8_t, 8>{1, 15, 15, 127, 0, 4, 0, 4};

  if (lane.sustainDecaySeconds > 1e-4) {
    const auto& sustainTable = psxExpSustainSecondsTable();
    int bestSr = 126;
    double bestErr = std::numeric_limits<double>::infinity();
    for (int sr = 0; sr <= 126; ++sr) {
      const double sec = sustainTable[static_cast<std::size_t>(sr)];
      if (!(sec > 0.0)) continue;
      const double err =
          std::abs(std::log(std::max(1e-5, sec) / std::max(1e-5, lane.sustainDecaySeconds)));
      if (err < bestErr) {
        bestErr = err;
        bestSr = sr;
      }
    }
    fields[3] = static_cast<std::uint8_t>(bestSr);
    fields[6] = codec::snes::kPsxSustainModeExponentialDecrease;
  } else {
    fields[3] = 0x7F;
    fields[6] = codec::snes::kPsxSustainModeHold;
  }
  return fields;
}

HubAdsrLane hubEnvelopeFromNdsAdsr(NdsAdsrParams params, std::int32_t tick) {
  HubAdsrLane lane;
  lane.tick = tick;
  lane.attackSeconds = codec::nds::attackMs(params.attack) / 1000.0;
  lane.exponentialAttack = true;
  const double dMs = codec::nds::decayMs(params.decay, params.sustain);
  lane.decaySeconds =
      (params.sustain >= 127 || dMs > 4.0 * codec::nds::kPsxDecayFieldMs[15]) ? 0.0 : (dMs / 1000.0);
  const double susNorm = std::clamp(static_cast<double>(params.sustain) / 127.0, 0.0, 1.0);
  lane.sustainLevel = susNorm * susNorm;
  lane.sustainDecaySeconds = 0.0;
  lane.releaseSeconds = codec::nds::releaseDb40Ms(params.release) / 1000.0;
  return lane;
}

NdsAdsrParams ndsAdsrFromHubEnvelope(const HubAdsrLane& lane) {
  NdsAdsrParams params;

  const double targetAttackMs = std::max(0.0, lane.attackSeconds * 1000.0);
  double bestAtkErr = std::numeric_limits<double>::infinity();
  for (int a = 0; a <= 127; ++a) {
    const double err = std::abs(codec::nds::attackMs(a) - targetAttackMs);
    if (err < bestAtkErr) {
      bestAtkErr = err;
      params.attack = static_cast<std::uint8_t>(a);
    }
  }

  const double targetSus = std::clamp(lane.sustainLevel, 0.0, 1.0);
  params.sustain =
      static_cast<std::uint8_t>(std::clamp(static_cast<int>(std::lround(127.0 * std::sqrt(targetSus))),
                                           0, 127));

  if (params.sustain >= 127 || lane.decaySeconds <= 1e-6) {
    params.decay = 127;
  } else {
    double bestDecErr = std::numeric_limits<double>::infinity();
    for (int d = 0; d <= 127; ++d) {
      const double sec = codec::nds::decayMs(d, params.sustain) / 1000.0;
      const double err = std::abs(sec - lane.decaySeconds);
      if (err < bestDecErr) {
        bestDecErr = err;
        params.decay = static_cast<std::uint8_t>(d);
      }
    }
  }

  const double targetRelMs = std::max(0.0, lane.releaseSeconds * 1000.0);
  double bestRelErr = std::numeric_limits<double>::infinity();
  for (int r = 0; r <= 127; ++r) {
    const double err = std::abs(codec::nds::releaseDb40Ms(r) - targetRelMs);
    if (err < bestRelErr) {
      bestRelErr = err;
      params.release = static_cast<std::uint8_t>(r);
    }
  }
  return params;
}

HubAdsrLane hubEnvelopeFromWiiRbnkAdsr(WiiRbnkAdsrParams params, bool* approximate,
                                         std::int32_t tick) {
  if (params.attack == 127 && params.decay == 127 && params.sustain == 127 && params.hold == 0) {
    if (approximate != nullptr) *approximate = false;
    HubAdsrLane lane;
    lane.tick = tick;
    lane.attackSeconds = 0.0;
    lane.exponentialAttack = false;
    lane.decaySeconds = 0.0;
    lane.sustainLevel = 1.0;
    lane.sustainDecaySeconds = 0.0;
    if (params.release >= 120 && params.release <= 127) {
      lane.releaseSeconds = kWiiMeasuredReleaseSeconds[params.release - 120];
    } else {
      lane.releaseSeconds = codec::nds::releaseDb40Ms(params.release) / 1000.0;
      if (approximate != nullptr) *approximate = true;
    }
    return lane;
  }

  if (approximate != nullptr) *approximate = true;
  return hubEnvelopeFromNdsAdsr(
      NdsAdsrParams{params.attack, params.decay, params.sustain, params.release}, tick);
}

WiiRbnkAdsrParams wiiRbnkAdsrFromHubEnvelope(const HubAdsrLane& lane) {
  if (lane.attackSeconds <= 0.002 && lane.sustainLevel >= 0.95 &&
      lane.decaySeconds <= 0.002 && lane.releaseSeconds <= 0.060) {
    int bestIdx = 0;
    double bestErr = std::numeric_limits<double>::infinity();
    for (int i = 0; i < static_cast<int>(kWiiMeasuredReleaseSeconds.size()); ++i) {
      const double err = std::abs(kWiiMeasuredReleaseSeconds[i] - lane.releaseSeconds);
      if (err < bestErr) {
        bestErr = err;
        bestIdx = i;
      }
    }
    return WiiRbnkAdsrParams{127, 127, 127, static_cast<std::uint8_t>(120 + bestIdx), 0};
  }
  const NdsAdsrParams nds = ndsAdsrFromHubEnvelope(lane);
  return WiiRbnkAdsrParams{nds.attack, nds.decay, nds.sustain, nds.release, 0};
}

double n64OotDecayIndexScaleInv(int decayIndex) noexcept {
  if (decayIndex <= 0) return std::numeric_limits<double>::infinity();
  if (decayIndex >= 251) {
    // Verified directly from NUS-CZLE-USA.usflib RDRAM 0x1A7940 (adsrDecayTable[251..255]):
    // 251 -> 0.75, 252 -> 0.66, 253 -> 0.50, 254 -> 0.33, 255 -> 0.25.
    static constexpr double kTail[5] = {0.75, 0.66, 0.5, 0.33, 0.25};
    return kTail[std::clamp(decayIndex, 251, 255) - 251];
  }
  if (decayIndex >= 128) return 251.0 - static_cast<double>(decayIndex);
  if (decayIndex >= 16) return 4.0 * (143.0 - static_cast<double>(decayIndex));
  return 60.0 * (23.0 - static_cast<double>(decayIndex));
}

double n64OotDecayIndexReleaseSeconds(int decayIndex, double level01) noexcept {
  if (decayIndex <= 0) return std::numeric_limits<double>::infinity();
  if (level01 <= 0.0) return 0.0;
  return std::max(level01, 0.0) * n64OotDecayIndexScaleInv(decayIndex) / kN64AudioFrameHz;
}

double n64Sm64ReleaseRateSeconds(int releaseRate, double level01) noexcept {
  if (releaseRate <= 0) return std::numeric_limits<double>::infinity();
  if (level01 <= 0.0) return 0.0;
  const double level = std::clamp(level01, 0.0, 1.0) * kN64EnvelopeMax;
  const double ticks = std::ceil(level / (24.0 * static_cast<double>(releaseRate)));
  return ticks / kN64EngineTickHz;
}

std::uint8_t n64OotDecayIndexFromReleaseSeconds(double releaseSeconds, double level01) noexcept {
  if (!std::isfinite(releaseSeconds) || releaseSeconds >= 30.0) return 0;
  if (releaseSeconds <= 1e-6) return 255;
  const double effectiveLevel01 = level01 > 0.05 ? std::min(level01, 1.0) : 1.0;
  std::uint8_t bestIndex = 235;
  double bestErr = std::numeric_limits<double>::infinity();
  for (int idx = 1; idx <= 255; ++idx) {
    const double sec = n64OotDecayIndexReleaseSeconds(idx, effectiveLevel01);
    if (!std::isfinite(sec) || sec <= 0.0) continue;
    const double err = std::abs(std::log(sec / releaseSeconds));
    if (err < bestErr) {
      bestErr = err;
      bestIndex = static_cast<std::uint8_t>(idx);
    }
  }
  return bestIndex;
}

std::uint8_t n64Sm64ReleaseRateFromSeconds(double releaseSeconds, double level01) noexcept {
  if (!std::isfinite(releaseSeconds) || releaseSeconds >= 30.0) return 0;
  if (releaseSeconds <= 1e-6) return 255;
  const double effectiveLevel01 = level01 > 0.05 ? std::min(level01, 1.0) : 1.0;
  std::uint8_t bestRate = 1;
  double bestErr = std::numeric_limits<double>::infinity();
  for (int rate = 1; rate <= 255; ++rate) {
    const double sec = n64Sm64ReleaseRateSeconds(rate, effectiveLevel01);
    if (!std::isfinite(sec) || sec <= 0.0) continue;
    const double err = std::abs(std::log(sec / releaseSeconds));
    if (err < bestErr) {
      bestErr = err;
      bestRate = static_cast<std::uint8_t>(rate);
    }
  }
  return bestRate;
}

HubAdsrLane hubEnvelopeFromN64Adsr(N64AdsrParams params, std::int32_t tick) noexcept {
  HubAdsrLane lane;
  lane.tick = tick;
  lane.attackSeconds = static_cast<double>(params.attackTicks240) / kN64EngineTickHz;
  lane.exponentialAttack = false;
  lane.decaySeconds = static_cast<double>(params.decayTicks240) / kN64EngineTickHz;
  lane.sustainLevel =
      std::clamp(static_cast<double>(params.sustainLevel15) / kN64EnvelopeMax, 0.0, 1.0);
  lane.sustainDecaySeconds = 0.0;
  lane.linearRelease = true;
  const double effectiveLevel01 = lane.sustainLevel > 0.05 ? lane.sustainLevel : 1.0;
  const double sec =
      params.abi == N64EnvelopeAbi::Sm64
          ? n64Sm64ReleaseRateSeconds(params.releaseParam, effectiveLevel01)
          : n64OotDecayIndexReleaseSeconds(params.releaseParam, effectiveLevel01);
  lane.releaseSeconds = std::isfinite(sec) ? sec : kN64ReleaseHoldSeconds;
  return lane;
}

N64AdsrParams n64AdsrFromHubEnvelope(const HubAdsrLane& lane, N64EnvelopeAbi abi) noexcept {
  N64AdsrParams params;
  params.abi = abi;
  params.attackTicks240 = static_cast<std::uint16_t>(
      std::clamp<long long>(std::llround(std::max(0.0, lane.attackSeconds) * kN64EngineTickHz), 0, 65535));
  params.decayTicks240 = static_cast<std::uint16_t>(
      std::clamp<long long>(std::llround(std::max(0.0, lane.decaySeconds) * kN64EngineTickHz), 0, 65535));
  const double sustain01 = std::clamp(lane.sustainLevel, 0.0, 1.0);
  params.sustainLevel15 = static_cast<std::uint16_t>(
      std::clamp<long long>(std::llround(sustain01 * kN64EnvelopeMax), 0, 32767));
  const double effectiveLevel01 = sustain01 > 0.05 ? sustain01 : 1.0;
  params.releaseParam = abi == N64EnvelopeAbi::Sm64
                            ? n64Sm64ReleaseRateFromSeconds(lane.releaseSeconds, effectiveLevel01)
                            : n64OotDecayIndexFromReleaseSeconds(lane.releaseSeconds, effectiveLevel01);
  return params;
}

HubAdsrLane hubEnvelopeFromYm2612Adsr(Ym2612AdsrParams params, std::int32_t tick) {
  HubAdsrLane lane;
  lane.tick = tick;
  const int ar = std::clamp(static_cast<int>(params.attackRate), 0, 31);
  const int dr = std::clamp(static_cast<int>(params.decayRate), 0, 31);
  const int sr = std::clamp(static_cast<int>(params.sustainRate), 0, 31);
  const int sl = std::clamp(static_cast<int>(params.sustainLevel), 0, 15);
  const int rr = std::clamp(static_cast<int>(params.releaseRate), 0, 15);
  lane.attackSeconds = chip::ym2612::attackSeconds(ar, 0, 0);
  lane.exponentialAttack = true;
  lane.decaySeconds = chip::ym2612::decaySeconds(dr, sl, 0, 0);
  lane.sustainLevel = std::clamp(ym2612SustainAmplitude(sl), 0.0, 1.0);
  // SR 0 holds the sustain level indefinitely; every other rate decays from the sustain
  // attenuation toward silence (env 1023).
  lane.sustainDecaySeconds = sr == 0 ? 0.0 : chip::ym2612::sustainSeconds(sr, sl, 0, 0);
  lane.releaseSeconds = chip::ym2612::releaseSeconds(rr, sl, 0, 0);
  lane.linearRelease = false;
  return lane;
}

Ym2612AdsrParams ym2612AdsrFromHubEnvelope(const HubAdsrLane& lane) {
  Ym2612AdsrParams params;
  const Ym2612Tables& tables = ym2612Tables();
  const double wantedSustain = std::clamp(lane.sustainLevel, 0.0, 1.0);
  int sustainLevel = 0;
  double bestError = std::numeric_limits<double>::infinity();
  for (int sl = 0; sl < 16; ++sl) {
    const double error = std::abs(ym2612SustainAmplitude(sl) - wantedSustain);
    if (error < bestError) {
      bestError = error;
      sustainLevel = sl;
    }
  }
  params.sustainLevel = static_cast<std::uint8_t>(sustainLevel);
  params.attackRate = static_cast<std::uint8_t>(
      nearestYm2612Rate(lane.attackSeconds, tables.attack.data(), 32));
  params.decayRate = static_cast<std::uint8_t>(
      nearestYm2612Rate(lane.decaySeconds, tables.decay[static_cast<std::size_t>(sustainLevel)].data(), 32));
  if (!(lane.sustainDecaySeconds > 0.0)) {
    params.sustainRate = 0;
  } else {
    params.sustainRate = static_cast<std::uint8_t>(
        1 + nearestYm2612Rate(lane.sustainDecaySeconds,
                              tables.sustain[static_cast<std::size_t>(sustainLevel)].data() + 1, 31));
  }
  params.releaseRate = static_cast<std::uint8_t>(
      nearestYm2612Rate(lane.releaseSeconds,
                        tables.release[static_cast<std::size_t>(sustainLevel)].data(), 16));
  return params;
}

HubAdsrLane quantizeHubEnvelopeForTarget(const HubAdsrLane& lane, std::string_view targetDriverId,
                                         std::string* note) {
  if (note != nullptr) note->clear();
  const EnvelopeHardwareSystem sys = envelopeSystemForDriver(targetDriverId);
  switch (sys) {
    case EnvelopeHardwareSystem::Ff4Gain: {
      const Ff4GainResult gain = ff4GainFromHubEnvelope(lane);
      if (note != nullptr && (gain.droppedAttack || gain.sustainLevelFolded)) {
        *note = "FF4 GAIN quantization: ";
        if (gain.droppedAttack) *note += "dropped attack; ";
        if (gain.sustainLevelFolded) *note += "folded sustain level into GAIN decrease rate";
      }
      return hubEnvelopeFromFf4Gain(gain.gainRate, lane.tick);
    }
    case EnvelopeHardwareSystem::SnesSdspAdsr: {
      const SdspAdsrParams snes = sdspAdsrFromHubEnvelope(lane);
      if (note != nullptr && lane.releaseSeconds > 0.020) {
        *note = "SNES S-DSP KOFF locks hardware release to 8 ms";
      }
      return hubEnvelopeFromSdspAdsr(snes, lane.tick);
    }
    case EnvelopeHardwareSystem::PsxSpuAdsr: {
      const std::array<std::uint8_t, 8> psx = psxAdsrFromHubEnvelope(lane);
      return hubEnvelopeFromPsxAdsr(psx, lane.tick);
    }
    case EnvelopeHardwareSystem::NdsNitroAdsr: {
      const NdsAdsrParams nds = ndsAdsrFromHubEnvelope(lane);
      return hubEnvelopeFromNdsAdsr(nds, lane.tick);
    }
    case EnvelopeHardwareSystem::GcWiiJaudio: {
      bool approx = false;
      const WiiRbnkAdsrParams wii = wiiRbnkAdsrFromHubEnvelope(lane);
      return hubEnvelopeFromWiiRbnkAdsr(wii, &approx, lane.tick);
    }
    case EnvelopeHardwareSystem::N64Adsr: {
      const N64AdsrParams n64 = n64AdsrFromHubEnvelope(lane, N64EnvelopeAbi::Zelda64);
      if (note != nullptr && n64.releaseParam == 0) {
        *note = "N64 decay index 0 holds release indefinitely (clamped to 60 s finite hub floor)";
      }
      return hubEnvelopeFromN64Adsr(n64, lane.tick);
    }
    case EnvelopeHardwareSystem::Ym2612Adsr: {
      const Ym2612AdsrParams ym = ym2612AdsrFromHubEnvelope(lane);
      if (note != nullptr) *note = "YM2612 envelope quantized to its 32/15-step operator rate grid";
      return hubEnvelopeFromYm2612Adsr(ym, lane.tick);
    }
  }
  return lane;
}

AkaoTargetAdsrSpec akaoAdsrSpecForTarget(const HubAdsrLane& lane, std::string_view targetDriverId,
                                         std::string* note) {
  AkaoTargetAdsrSpec spec;
  spec.system = envelopeSystemForDriver(targetDriverId);
  if (spec.system == EnvelopeHardwareSystem::PsxSpuAdsr) {
    if (note != nullptr) note->clear();
    spec.fields = psxAdsrFromHubEnvelope(lane);
    spec.quantized = hubEnvelopeFromPsxAdsr(spec.fields, lane.tick);
    spec.emitModes = true;
    spec.emitRelease = true;
    spec.emitSustainRate = (spec.fields[3] > 0 || spec.fields[6] != 0);
    return spec;
  }
  spec.quantized = quantizeHubEnvelopeForTarget(lane, targetDriverId, note);
  spec.fields = psxAdsrFromHubEnvelope(spec.quantized);
  spec.emitSustainRate = (spec.fields[3] > 0 || spec.fields[6] != 0);
  if (spec.system == EnvelopeHardwareSystem::SnesSdspAdsr) {
    spec.emitModes = false;
    spec.emitRelease = false;
  } else if (spec.system == EnvelopeHardwareSystem::Ff4Gain) {
    spec.emitModes = false;
    spec.emitRelease = true;
  } else {
    spec.emitModes = true;
    spec.emitRelease = true;
  }
  return spec;
}

EnvelopeMatrixRow projectEnvelopeAcrossSystems(const HubAdsrLane& lane) {
  EnvelopeMatrixRow row;
  row.system = EnvelopeHardwareSystem::PsxSpuAdsr;
  row.quantized = lane;
  row.ff4 = ff4GainFromHubEnvelope(lane);
  row.snes = sdspAdsrFromHubEnvelope(lane);
  row.psx = psxAdsrFromHubEnvelope(lane);
  row.nds = ndsAdsrFromHubEnvelope(lane);
  row.wii = wiiRbnkAdsrFromHubEnvelope(lane);
  row.n64 = n64AdsrFromHubEnvelope(lane, N64EnvelopeAbi::Zelda64);
  row.ym2612 = ym2612AdsrFromHubEnvelope(lane);
  return row;
}

std::string projectEnvelopeMatrixSummary(const HubAdsrLane& lane) {
  const EnvelopeMatrixRow row = projectEnvelopeAcrossSystems(lane);
  char buf[768];
  std::snprintf(buf, sizeof(buf),
                "Hub[A=%.4fs D=%.4fs SL=%.3f SD=%.4fs R=%.4fs] -> "
                "FF4[GAIN=%u] SNES[AR=%d DR=%d SL=%d SR=%d] "
                "PSX[AR=%u DR=%u SL=%u SR=%u RR=%u] "
                "NDS[A=%u D=%u S=%u R=%u] WII[A=%u D=%u S=%u R=%u] "
                "N64[A=%u D=%u S=%u R=%u] YM2612[AR=%u DR=%u SL=%u SR=%u RR=%u]",
                lane.attackSeconds, lane.decaySeconds, lane.sustainLevel, lane.sustainDecaySeconds,
                lane.releaseSeconds, static_cast<unsigned>(row.ff4.gainRate), row.snes.ar,
                row.snes.dr, row.snes.sl, row.snes.sr, static_cast<unsigned>(row.psx[0]),
                static_cast<unsigned>(row.psx[1]), static_cast<unsigned>(row.psx[2]),
                static_cast<unsigned>(row.psx[3]), static_cast<unsigned>(row.psx[4]),
                static_cast<unsigned>(row.nds.attack), static_cast<unsigned>(row.nds.decay),
                static_cast<unsigned>(row.nds.sustain), static_cast<unsigned>(row.nds.release),
                static_cast<unsigned>(row.wii.attack), static_cast<unsigned>(row.wii.decay),
                static_cast<unsigned>(row.wii.sustain), static_cast<unsigned>(row.wii.release),
                static_cast<unsigned>(row.n64.attackTicks240), static_cast<unsigned>(row.n64.decayTicks240),
                static_cast<unsigned>(row.n64.sustainLevel15), static_cast<unsigned>(row.n64.releaseParam),
                static_cast<unsigned>(row.ym2612.attackRate), static_cast<unsigned>(row.ym2612.decayRate),
                static_cast<unsigned>(row.ym2612.sustainLevel), static_cast<unsigned>(row.ym2612.sustainRate),
                static_cast<unsigned>(row.ym2612.releaseRate));
  return std::string(buf);
}

}  // namespace akseq::hub
