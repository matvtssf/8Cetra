// Akao Sequencer -- SNESMOD (Impulse Tracker -> Super Famicom SPC700) reader.
//
// SNESMOD stores an 8-channel Impulse Tracker module after the SPC700 driver.  The corpus in
// `I:\music work\gen\boss` was produced by the extended SMCONV lineage documented in its embedded
// help (`<module>` at ARAM $1AC1, Super SNESMod NoFX driver); upstream SMCONV places the same module
// format at ARAM $1A00.  This header is the pure decoder for both layouts.
#pragma once

#include "akseq/base/error.h"
#include "akseq/codec/akao/akao_seq.h"

#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace akseq::codec::snes {

inline constexpr int kSnesModChannels = 8;
inline constexpr int kSnesModModelPpqn = 24;
inline constexpr int kSnesModNoteModelKeyOffset = 12;
inline constexpr std::uint32_t kSnesModModifiedTickNumerator = 0x4E00u;
inline constexpr std::uint32_t kSnesModUpstreamTickNumerator = 0x5000u;

enum class SnesModVariant : std::uint8_t {
  Unknown = 0,
  SnesMod = 1,
  Celes = 2,
  PitchMod = 3,
  SuperNoFx = 4,
};

struct SnesModProbe {
  bool isSnesMod = false;
  SnesModVariant variant = SnesModVariant::Unknown;
  std::uint16_t moduleAram = 0;
  std::uint16_t driverAram = 0;
  std::uint32_t tickNumerator = kSnesModUpstreamTickNumerator;
  std::uint8_t directoryPage = 2;
  std::string reason;
};

struct SnesModEnvelopeNode {
  std::uint8_t level = 64;     // 0..64
  std::uint8_t duration = 0;   // ticks
  std::int16_t delta = 0;      // signed 8.8 level units per tick
};

struct SnesModInstrument {
  bool present = false;
  std::uint8_t fadeout = 0;        // IT fadeout / 4, driver ticks
  std::uint8_t sampleIndex = 0;    // 0-based module sample
  std::uint8_t globalVolume = 128;
  bool setPanEnabled = false;
  std::uint8_t pan = 32;           // 0 left .. 64 right
  std::uint8_t sustain = 0xFF;     // byte offset into envelope data; 0xFF disabled
  std::uint8_t loopStart = 0xFF;
  std::uint8_t loopEnd = 0xFF;
  std::vector<SnesModEnvelopeNode> envelope;
  std::uint16_t sourceAram = 0;
};

struct SnesModSample {
  bool present = false;
  std::uint8_t defaultVolume = 64;
  std::uint8_t globalVolume = 64;
  std::int16_t pitchBase = 0;      // signed 16-bit; 64 units per semitone, relative to 8363 Hz at C-5
  std::uint8_t directoryIndex = 0;
  bool setPanEnabled = false;
  std::uint8_t pan = 32;
  std::uint16_t sourceAram = 0;
};

struct SnesModEcho {
  std::int8_t volumeLeft = 0;
  std::int8_t volumeRight = 0;
  std::uint8_t delay = 0;
  std::int8_t feedback = 0;
  std::array<std::int8_t, 8> fir{127, 0, 0, 0, 0, 0, 0, 0};
  std::uint8_t enableMask = 0;
};

struct SnesModSong {
  akao::Sequence sequence;  // driver == SourceDriver::SnesMod
  SnesModProbe probe;
  std::string songName;

  std::uint16_t moduleAram = 0;
  std::uint8_t initialVolume = 128;
  std::uint8_t initialTempo = 125;
  std::uint8_t initialSpeed = 6;
  std::array<std::uint8_t, kSnesModChannels> channelVolume{};
  std::array<std::uint8_t, kSnesModChannels> channelPan{};

  SnesModEcho echo;
  std::array<SnesModInstrument, 64> instruments{};
  std::array<SnesModSample, 64> samples{};

  bool wavetableCycleEnabled = false;  // S48 seen; sample 0 is the 32-sample wavetable pulse
  bool hasVolumeEnvelope = false;
  bool hasAdsrCommands = false;
  bool hasEchoCommands = false;
  bool hasPitchModulation = false;
  bool hasNoise = false;
  std::int32_t loopStartTick = -1;
  std::int32_t loopEndTick = -1;

  std::vector<std::string> report;
};

[[nodiscard]] SnesModProbe probeSnesModSpc(std::span<const std::uint8_t> aram,
                                           std::span<const std::uint8_t> dsp = {});

[[nodiscard]] base::Result<SnesModSong> decodeSnesModSpc(
    std::span<const std::uint8_t> spcBytes);

[[nodiscard]] base::Result<SnesModSong> decodeSnesModAram(
    std::span<const std::uint8_t> aram, const SnesModProbe& probe);

// The driver's timer law: timer target = floor(numerator / tempo), tick rate = 8000 / target Hz
// (nonzero timer target; 0 is 256).  At PPQN 24 the model BPM is 2.5 * tickRate.
[[nodiscard]] double snesModBpmFor(std::uint8_t tempo,
                                   std::uint32_t tickNumerator = kSnesModModifiedTickNumerator) noexcept;

// The byte Command_Tempo (Txx) stores in the module, following the driver's exact branches:
// 0x20..0x7F -> 0x80, 0x80..0xFF -> the byte, 0x10..0x1F -> tempo + low nibble (8-bit),
// 0x00..0x0F -> tempo - byte with a 0x80 floor (T00 still raises a tempo below 0x80 to 0x80).
[[nodiscard]] std::uint8_t snesModTempoAfterCommand(std::uint8_t tempo, std::uint8_t param) noexcept;

[[nodiscard]] const char* snesModVariantName(SnesModVariant variant) noexcept;

}  // namespace akseq::codec::snes
