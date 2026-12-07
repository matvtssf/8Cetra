#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <string_view>

#include "akseq/hub/hub_score.h"

namespace akseq::hub {

enum class EnvelopeHardwareSystem {
  Ff4Gain,
  SnesSdspAdsr,
  PsxSpuAdsr,
  NdsNitroAdsr,
  GcWiiJaudio,
  N64Adsr,
};

[[nodiscard]] EnvelopeHardwareSystem envelopeSystemForDriver(std::string_view driverId);
[[nodiscard]] std::string_view envelopeSystemName(EnvelopeHardwareSystem system);

struct Ff4GainResult {
  // 0 = hold (no decay), 1..31 = S-DSP exponential GAIN decay rate ($02E1).
  std::uint8_t gainRate = 0;
  bool droppedAttack = false;
  bool sustainLevelFolded = false;
};

struct SdspAdsrParams {
  int ar = 15;  // 0..15
  int dr = 7;   // 0..7
  int sl = 7;   // 0..7 -> sustain level = (sl + 1) / 8.0
  int sr = 0;   // 0..31 (0 = infinite hold, 1..31 = exponential decrease)
};

struct NdsAdsrParams {
  std::uint8_t attack = 127;
  std::uint8_t decay = 127;
  std::uint8_t sustain = 127;
  std::uint8_t release = 127;
};

struct WiiRbnkAdsrParams {
  std::uint8_t attack = 127;
  std::uint8_t decay = 127;
  std::uint8_t sustain = 127;
  std::uint8_t release = 127;
  std::uint8_t hold = 0;
};

enum class N64EnvelopeAbi : std::uint8_t {
  Zelda64 = 0,
  Sm64 = 1,
};

struct N64AdsrParams {
  N64EnvelopeAbi abi = N64EnvelopeAbi::Zelda64;
  std::uint16_t attackTicks240 = 0;    // 240 Hz engine ticks; 0 = instant
  std::uint16_t decayTicks240 = 0;     // 240 Hz engine ticks; 0 = instant
  std::uint16_t sustainLevel15 = 32767;  // 0..32767 linear level
  std::uint8_t releaseParam = 235;     // Zelda64 adsrDecayIndex (0..255 @ 60 Hz) or SM64 releaseRate (0..255 @ 240 Hz)
};

// Pivot conversions through neutral physical HubAdsrLane values (seconds and linear sustain).
[[nodiscard]] HubAdsrLane hubEnvelopeFromFf4Gain(std::uint8_t gainRate, std::int32_t tick = 0);
[[nodiscard]] Ff4GainResult ff4GainFromHubEnvelope(const HubAdsrLane& lane);

[[nodiscard]] HubAdsrLane hubEnvelopeFromSdspAdsr(SdspAdsrParams params, std::int32_t tick = 0);
[[nodiscard]] SdspAdsrParams sdspAdsrFromHubEnvelope(const HubAdsrLane& lane);

[[nodiscard]] HubAdsrLane hubEnvelopeFromPsxAdsr(const std::array<std::uint8_t, 8>& fields,
                                                 std::int32_t tick = 0);
[[nodiscard]] std::array<std::uint8_t, 8> psxAdsrFromHubEnvelope(const HubAdsrLane& lane);

[[nodiscard]] HubAdsrLane hubEnvelopeFromNdsAdsr(NdsAdsrParams params, std::int32_t tick = 0);
[[nodiscard]] NdsAdsrParams ndsAdsrFromHubEnvelope(const HubAdsrLane& lane);

[[nodiscard]] HubAdsrLane hubEnvelopeFromWiiRbnkAdsr(WiiRbnkAdsrParams params,
                                                     bool* approximate = nullptr,
                                                     std::int32_t tick = 0);
[[nodiscard]] WiiRbnkAdsrParams wiiRbnkAdsrFromHubEnvelope(const HubAdsrLane& lane);

// N64 (SM64 / Zelda64 OoT/MM) linear envelope laws, measured against live NUS-CZLE-USA RDRAM 0x1A7940.
[[nodiscard]] double n64OotDecayIndexScaleInv(int decayIndex) noexcept;
[[nodiscard]] double n64OotDecayIndexReleaseSeconds(int decayIndex, double level01 = 1.0) noexcept;
[[nodiscard]] double n64Sm64ReleaseRateSeconds(int releaseRate, double level01 = 1.0) noexcept;
[[nodiscard]] std::uint8_t n64OotDecayIndexFromReleaseSeconds(double releaseSeconds,
                                                              double level01 = 1.0) noexcept;
[[nodiscard]] std::uint8_t n64Sm64ReleaseRateFromSeconds(double releaseSeconds,
                                                         double level01 = 1.0) noexcept;
[[nodiscard]] HubAdsrLane hubEnvelopeFromN64Adsr(N64AdsrParams params, std::int32_t tick = 0) noexcept;
[[nodiscard]] N64AdsrParams n64AdsrFromHubEnvelope(const HubAdsrLane& lane,
                                                   N64EnvelopeAbi abi = N64EnvelopeAbi::Zelda64) noexcept;

// Quantizes a neutral HubAdsrLane to the hardware envelope law of targetDriverId by
// round-tripping through that target system's register parameter space.
[[nodiscard]] HubAdsrLane quantizeHubEnvelopeForTarget(const HubAdsrLane& lane,
                                                       std::string_view targetDriverId,
                                                       std::string* note = nullptr);

// Resolved AKAO sequence/bank ADSR realization spec for a selected output driver.
// Ensures both bank articulations and per-note AKAO sequence overrides agree on
// the target driver's hardware envelope law and supported commands.
struct AkaoTargetAdsrSpec {
  EnvelopeHardwareSystem system = EnvelopeHardwareSystem::PsxSpuAdsr;
  HubAdsrLane quantized;
  std::array<std::uint8_t, 8> fields{};  // [AR, DR, SL, SR, RR, am, sm, rm]
  bool emitSustainRate = false;          // 0xB1 (and 0xBB when emitModes)
  bool emitModes = true;                 // 0xB7 / 0xBB / 0xBF
  bool emitRelease = true;               // 0xB2 (false for fixed-KOFF SNES S-DSP)
};

[[nodiscard]] AkaoTargetAdsrSpec akaoAdsrSpecForTarget(const HubAdsrLane& lane,
                                                       std::string_view targetDriverId,
                                                       std::string* note = nullptr);

struct EnvelopeMatrixRow {
  EnvelopeHardwareSystem system = EnvelopeHardwareSystem::PsxSpuAdsr;
  HubAdsrLane quantized;
  Ff4GainResult ff4;
  SdspAdsrParams snes;
  std::array<std::uint8_t, 8> psx{};
  NdsAdsrParams nds;
  WiiRbnkAdsrParams wii;
  N64AdsrParams n64;
};

[[nodiscard]] EnvelopeMatrixRow projectEnvelopeAcrossSystems(const HubAdsrLane& lane);
[[nodiscard]] std::string projectEnvelopeMatrixSummary(const HubAdsrLane& lane);

}  // namespace akseq::hub
