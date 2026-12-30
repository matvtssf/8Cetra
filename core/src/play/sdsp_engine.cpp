// Akao Sequencer — the first native S-DSP renderer slice (docs/189 P3a/P3b). See sdsp_engine.h.

#include "akseq/play/sdsp_engine.h"

#include "akseq/chip/snes_gain.h"
#include "akseq/config/driver.h"
#include "akseq/chip/snes_gaussian.h"
#include "akseq/hub/envelope_matrix.h"
#include "akseq/play/akao_bank.h"
#include "akseq/play/lfo_forms.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace akseq::play {
namespace {

constexpr double kSdspRate = 32000.0;
constexpr int kDefaultRootKey = 60;

// The hardware question, shared by the note-pitch clamp and the PMON step ceiling.  An empty id
// keeps the engine's own default S-DSP shape, as the pitch clamp has always done.
[[nodiscard]] bool isSdspHardwareDriverId(const std::string& id) {
  if (id.empty()) return true;
  const config::MusicSystemDriver* driver = config::driverById(id);
  return driver == nullptr || config::isSdspHardwareVersion(driver->akaoVersion);
}

// Bit-exact S-DSP BRR decode step (matching core/src/play/akao_bank.cpp::brrDecodeStep):
// half-scale filters, 16-bit clamp, then doubling wrap in a 16-bit register.
[[nodiscard]] inline std::int32_t sdspBrrDecodeStep(std::int32_t nibble, int shift, int filter,
                                                    std::int32_t p1, std::int32_t p2Full) noexcept {
  std::int32_t s = shift <= 12 ? ((nibble * (1 << shift)) >> 1) : (nibble < 0 ? -2048 : 0);
  const std::int32_t p2 = p2Full >> 1;
  switch (filter) {
    case 1:
      s += p1 >> 1;
      s += (-p1) >> 5;
      break;
    case 2:
      s += p1;
      s -= p2;
      s += p2 >> 4;
      s += (p1 * -3) >> 6;
      break;
    case 3:
      s += p1;
      s -= p2;
      s += (p1 * -13) >> 7;
      s += (p2 * 3) >> 4;
      break;
    default:
      break;
  }
  s = std::clamp<std::int32_t>(s, -32768, 32767);
  return static_cast<std::int16_t>(static_cast<std::uint16_t>(static_cast<std::uint32_t>(s) << 1));
}

void decodeBrrLoopPass(std::span<const std::uint8_t> brr, std::size_t startBlock, std::size_t blockCount,
                       std::int32_t& p1, std::int32_t& p2, std::vector<std::int16_t>& out) {
  out.clear();
  out.reserve(blockCount * 16);
  for (std::size_t b = 0; b < blockCount; ++b) {
    const std::uint8_t* const block = brr.data() + (startBlock + b) * 9;
    const std::uint8_t header = block[0];
    const int shift = header >> 4;
    const int filter = (header >> 2) & 3;
    for (std::size_t byte = 0; byte < 8; ++byte) {
      const std::uint8_t packed = block[1 + byte];
      for (int half = 0; half < 2; ++half) {
        int nibble = half == 0 ? (packed >> 4) : (packed & 0x0F);
        if (nibble >= 8) nibble -= 16;
        const std::int32_t value = sdspBrrDecodeStep(nibble, shift, filter, p1, p2);
        p2 = p1;
        p1 = value;
        out.push_back(static_cast<std::int16_t>(value));
      }
    }
  }
}

// THE CAPCOM V3 ENGINE IS SHARED. Mega Man X2 (`mmx2`) and Mega Man X1 (`mmx1`) are sibling
// builds of the same SPC700 driver: the pitch quantization ($0D64), the 14-bit VxPITCH wrap,
// the slur/legato glide and the LFO laws are the same code. Every engine test that used to
// say `id == "mmx2"` asks this instead, so the X1 session cannot silently lose the laws the
// X2 session has.
bool isCapcomSnesDriver(const std::string& id) { return id == "mmx2" || id == "mmx1"; }

std::optional<int> ordinalOfSampleId(const std::string& id) {
  const std::size_t colon = id.rfind(':');
  if (colon == std::string::npos || colon + 1 >= id.size()) return std::nullopt;
  int value = 0;
  for (std::size_t i = colon + 1; i < id.size(); ++i) {
    if (id[i] < '0' || id[i] > '9') return std::nullopt;
    value = value * 10 + (id[i] - '0');
    if (value > 100000) return std::nullopt;
  }
  return value;
}

// THE S-DSP's GAIN exponential-decrease release: the closest measured rate to the hub's release seconds (docs/45's
// table through chip::snes::gainDecayToSilenceMs), turned into a per-host-sample multiplier. Using the MEASURED
// rate table rather than a seconds formula keeps the release shape the cartridge's, which is what the note-off
// law is: FF4 fades every note with GAIN = $B1 (exp decrease, rate 17) instead of keying off.
double releaseFactorFor(double releaseSeconds, double hostRate) noexcept {
  double bestDiff = 1e18;
  unsigned bestRate = 17;  // FF4's and this project's documented note-off default when nothing else fits
  for (unsigned rate = 1; rate < chip::snes::kGainPeriodSamples.size(); ++rate) {
    const double seconds = chip::snes::gainDecayToSilenceMs(rate) / 1000.0;
    const double diff = std::abs(seconds - releaseSeconds);
    if (diff < bestDiff) {
      bestDiff = diff;
      bestRate = rate;
    }
  }
  const double tauSeconds =
      256.0 * static_cast<double>(chip::snes::kGainPeriodSamples[bestRate]) / 32000.0;
  return std::exp(-1.0 / (tauSeconds * hostRate));
}

// The hub echo -> the chip's register state. The hub's fields are the hardware units (EDL 16 ms, signed EFB,
// EVOL 0..1, signed FIR); MVOL has no hub home yet, so the output stage runs at unity and the gap is named.
codec::akao::SnesEchoState echoStateOf(const hub::HubEchoState& hub) noexcept {
  codec::akao::SnesEchoState state;
  state.present = true;
  state.delay = static_cast<std::uint8_t>(std::clamp(hub.delayUnits16Ms, 0, 15));
  state.feedback = static_cast<std::uint8_t>(static_cast<std::int8_t>(std::clamp(hub.feedbackSigned, -128, 127)));
  state.volume = static_cast<std::uint8_t>(
      std::clamp<std::int64_t>(static_cast<std::int64_t>(std::llround(std::clamp(hub.volume, 0.0, 1.0) * 127.0)),
                               0, 127));
  if (hub.volumeSplit) {
    state.volumeSplit = true;
    state.volumeLeft = static_cast<std::int8_t>(
        std::clamp<std::int64_t>(static_cast<std::int64_t>(std::llround(hub.volumeLeft * 127.0)), -128, 127));
    state.volumeRight = static_cast<std::int8_t>(
        std::clamp<std::int64_t>(static_cast<std::int64_t>(std::llround(hub.volumeRight * 127.0)), -128, 127));
  }
  for (std::size_t i = 0; i < state.fir.size() && i < hub.fir.size(); ++i) {
    state.fir[i] = static_cast<std::uint8_t>(static_cast<std::int8_t>(std::clamp(hub.fir[i], -128, 127)));
  }
  state.routingMask = hub.routingMask;
  state.enabled = hub.enabled;
  state.mainVolume = 127;  // unity; the hub has no MVOL field (named gap in docs/189 P3b)
  state.source = hub.source;
  return state;
}

void sdspPanGains(double rawPan, std::string_view sourceDriver, double* leftOut, double* rightOut) noexcept {
  const double pan = std::clamp(rawPan, -1.0, 1.0);
  if (sourceDriver == "ninspc" || sourceDriver == "n-spc" || sourceDriver == "actraiser" ||
      sourceDriver == "actraiser2" || sourceDriver == "smw" || sourceDriver == "smas" ||
      sourceDriver == "alttp" || sourceDriver == "supermetroid" ||
      sourceDriver == "konaminspc") {
    constexpr std::array<double, 21> kNinSpcPanTable = {
        0.0 / 127.0,   1.0 / 127.0,   3.0 / 127.0,   7.0 / 127.0,   13.0 / 127.0,  21.0 / 127.0,  30.0 / 127.0,
        41.0 / 127.0,  52.0 / 127.0,  66.0 / 127.0,  81.0 / 127.0,  94.0 / 127.0,  103.0 / 127.0, 110.0 / 127.0,
        115.0 / 127.0, 119.0 / 127.0, 122.0 / 127.0, 124.0 / 127.0, 125.0 / 127.0, 126.0 / 127.0, 127.0 / 127.0};
    auto evalPanTable = [&](double pos) noexcept -> double {
      const double clamped = std::clamp(pos, 0.0, 20.0);
      const std::size_t idx = static_cast<std::size_t>(clamped);
      if (idx >= 20) return kNinSpcPanTable[20];
      const double frac = clamped - static_cast<double>(idx);
      return kNinSpcPanTable[idx] + frac * (kNinSpcPanTable[idx + 1] - kNinSpcPanTable[idx]);
    };
    const double rightPos = (1.0 + pan) * 10.0;
    *leftOut = evalPanTable(20.0 - rightPos);
    *rightOut = evalPanTable(rightPos);
    return;
  }
  if (sourceDriver == "konamisnes") {
    // Hub pan for KonamiSnes is already mapped through the version's pan table (`konamiSnesMidiPan`).
    *leftOut = 0.5 * (1.0 - pan);
    *rightOut = 0.5 * (1.0 + pan);
    return;
  }
  if (sourceDriver == "suzuki" || sourceDriver == "sd3" || sourceDriver == "smrpg") {
    // Suzuki S-DSP balance law: clamp(1.0 +- pan, 0, 1) (SMRPG DSP VOLL/R measured).
    *leftOut = std::clamp(1.0 - pan, 0.0, 1.0);
    *rightOut = std::clamp(1.0 + pan, 0.0, 1.0);
    return;
  }
  if (sourceDriver == "lufia" || sourceDriver == "lufia1" || sourceDriver == "lufia2") {
    // THE NEVERLAND PAN LAW (L2 measured on l2_pan: pan byte 0x00 = hard LEFT (71/-180 dB), 0x40 = BOTH SIDES
    // FULL (74/74), 0x7F = hard RIGHT with about -30 dB of leakage on the opposite side). The driver computes
    // the opposite-side attenuation in $1E6A as (side*256)/63 with the low byte of a DIV stored - which is
    // $FF (full) only while 0x3F <= byte <= 0x41 and near-zero (0..62) everywhere else, so the audible law is
    // three positions with a three-step centre band, not a linear ramp. Hub pan 0 = byte 0x40, and one hub
    // unit = 0x40 bytes, so the centre band is |pan| <= 1/64 (0.0156); model the leakage as silent.
    if (std::abs(pan) <= 0.02) {
      *leftOut = 1.0;
      *rightOut = 1.0;
    } else if (pan < 0.0) {
      *leftOut = 1.0;
      *rightOut = 0.0;
    } else {
      *leftOut = 0.0;
      *rightOut = 1.0;
    }
    return;
  }
  if (sourceDriver == "ff4" || sourceDriver == "ff5") {
    // FF4/FF5 S-DSP divide (vol * pan) an extra time, halving VxL+VxR relative to Expr.
    *leftOut = 0.25 * (1.0 - pan);
    *rightOut = 0.25 * (1.0 + pan);
    return;
  }
  *leftOut = 0.5 * (1.0 - pan);
  *rightOut = 0.5 * (1.0 + pan);
}

}  // namespace

std::optional<SdspSampleSource> sdspSampleFromAram(std::span<const std::uint8_t> aram, int directoryPage,
                                                   int entry) noexcept {
  if (entry < 0) return std::nullopt;
  const std::size_t directoryAddress =
      (static_cast<std::size_t>(directoryPage & 0xFF) << 8) + static_cast<std::size_t>(entry) * 4;
  if (directoryAddress + 4 > aram.size()) return std::nullopt;
  const std::size_t start = static_cast<std::size_t>(aram[directoryAddress]) |
                            (static_cast<std::size_t>(aram[directoryAddress + 1]) << 8);
  const std::size_t loop = static_cast<std::size_t>(aram[directoryAddress + 2]) |
                           (static_cast<std::size_t>(aram[directoryAddress + 3]) << 8);
  if (start + 9 > aram.size()) return std::nullopt;
  // Walk the 9-byte blocks to the END flag; the loop flag is read from the END block only (the same law
  // `decodeBrr` documents: FF4's looped instruments set bit 1 on every block, the one-shots on none).
  std::size_t endBlock = 0;
  bool endFlag = false;
  bool loopFlag = false;
  for (std::size_t address = start; address + 9 <= aram.size(); address += 9) {
    const std::uint8_t header = aram[address];
    endBlock = address;
    if ((header & 0x01) != 0) {
      endFlag = true;
      loopFlag = (header & 0x02) != 0;
      break;
    }
  }
  if (!endFlag) return std::nullopt;
  SdspSampleSource source;
  source.brr = aram.subspan(start, endBlock - start + 9);
  source.aramStart = static_cast<std::uint32_t>(start);
  source.aramEnd = static_cast<std::uint32_t>(endBlock + 9);
  source.looped = false;
  source.loopBlock = 0;
  if (loopFlag && loop >= start && loop < endBlock + 9 && (loop - start) % 9 == 0) {
    source.looped = true;
    source.loopBlock = (loop - start) / 9;
  }
  return source;
}

std::uint64_t SdspEngine::frameAtTick(std::int32_t tick) const noexcept {
  if (tick <= 0) return 0;
  const double rate = static_cast<double>(config_.sampleRate);
  return static_cast<std::uint64_t>(std::max(0.0, std::round(secondsAtTick(tick) * rate)));
}

double SdspEngine::secondsAtTick(std::int32_t tick) const noexcept {
  if (tick <= 0) return 0.0;
  const double ppqn = static_cast<double>(schedule_.ticksPerQuarter > 0 ? schedule_.ticksPerQuarter : 48);
  double seconds = 0.0;
  std::int32_t at = 0;
  double bpm = bpmAtTick(0);
  for (const hub::HubTempoPoint& point : schedule_.tempoMap) {
    if (point.tick <= 0 || point.tick > tick) continue;
    seconds += static_cast<double>(point.tick - at) * 60.0 / (bpm * ppqn);
    at = point.tick;
    if (point.bpm > 0.0) bpm = point.bpm;
  }
  seconds += static_cast<double>(tick - at) * 60.0 / (bpm * ppqn);
  return std::max(0.0, seconds);
}

double SdspEngine::bpmAtTick(std::int32_t tick) const noexcept {
  double bpm = 120.0;
  for (const hub::HubTempoPoint& point : schedule_.tempoMap) {
    if (point.tick > tick) break;
    if (point.bpm > 0.0) bpm = point.bpm;
  }
  return bpm;
}

double SdspEngine::tickAtFrameF(double frame) const noexcept {
  if (frame <= 0.0) return 0.0;
  const double ppqn = static_cast<double>(schedule_.ticksPerQuarter > 0 ? schedule_.ticksPerQuarter : 48);
  const double rate = static_cast<double>(config_.sampleRate > 0 ? config_.sampleRate : 44100u);
  const auto framesPerTick = [&](double currentBpm) noexcept {
    return rate * 60.0 / (currentBpm * ppqn);
  };
  double frames = 0.0;
  std::int32_t tick = 0;
  double bpm = bpmAtTick(0);
  for (const hub::HubTempoPoint& point : schedule_.tempoMap) {
    if (point.tick <= 0) continue;
    const double segment =
        point.tick > tick ? static_cast<double>(point.tick - tick) * framesPerTick(bpm) : 0.0;
    if (frames + segment > frame) break;
    frames += segment;
    tick = point.tick;
    if (point.bpm > 0.0) bpm = point.bpm;
  }
  const double left = std::max(0.0, frame - frames);
  const double result = static_cast<double>(tick) + left / framesPerTick(bpm);
  if (schedule_.lengthTicks > 0) return std::min(result, static_cast<double>(schedule_.lengthTicks));
  return result;
}

std::int32_t SdspEngine::tickAtFrame(std::uint64_t frame) const noexcept {
  std::int32_t lo = 0;
  std::int32_t hi = schedule_.lengthTicks > 0 ? schedule_.lengthTicks : 1;
  while (lo < hi) {
    const std::int32_t mid = lo + (hi - lo + 1) / 2;
    if (frameAtTick(mid) <= frame) {
      lo = mid;
    } else {
      hi = mid - 1;
    }
  }
  return lo;
}

SdspEngine::SdspEngine() {
  for (auto& gain : trackGainOverride_) gain.store(-1, std::memory_order_relaxed);
  for (auto& pan : trackPanOverride_) pan.store(-1, std::memory_order_relaxed);
}
SdspEngine::~SdspEngine() = default;

std::size_t SdspEngine::voiceCount() const noexcept { return voices_.size(); }

SdspVoiceView SdspEngine::voiceView(std::size_t slot) const noexcept {
  SdspVoiceView view;
  if (slot >= voices_.size()) return view;
  const Voice& voice = voices_[slot];
  view.active = voice.active;
  view.envelope = voice.active ? std::clamp(voice.envelope, 0.0, 1.0) : 0.0;
  view.track = voice.track;
  view.vibratoCents = voice.active ? voice.vibratoCents : 0.0;
  view.instrumentVibratoCents = voice.active ? voice.instrumentVibratoCents : 0.0;
  return view;
}

bool SdspEngine::configure(const SdspEngineConfig& config, const HubSchedule& schedule,
                           std::string* error) {
  const auto fail = [&](const std::string& sentence) {
    if (error != nullptr) *error = "sdsp engine: " + sentence;
    return false;
  };
  if (config.sampleRate < 8000) return fail("the host sample rate must be at least 8000 Hz");
  if (config.maxVoices <= 0) return fail("maxVoices must be positive");
  if (!validateHubSchedule(schedule, nullptr)) return fail("the plan failed validateHubSchedule");

  config_ = config;
  schedule_ = schedule;
  status_ = SdspEngineStatus{};
  echoWetEnergy_ = 0.0;
  plannedNotes_ = 0;
  plannedNotesWithSample_ = 0;
  renderedFrames_ = 0;
  noteOns_.clear();
  noteOffs_.clear();
  controlEvents_.clear();
  echoVolumeEvents_.clear();
  nextEchoVolume_ = 0;
  pitchSlideEvents_.clear();
  trackPitchDelta_.clear();
  vibratoStates_.clear();
  vibratoFrames_.clear();
  nextVibrato_.clear();
  tremoloStates_.clear();
  tremoloFrames_.clear();
  nextTremolo_.clear();
  panLfoStates_.clear();
  panLfoFrames_.clear();
  nextPanLfo_.clear();
  nextNoteOn_ = 0;
  nextNoteOff_ = 0;
  nextControl_ = 0;
  nextPitchSlide_ = 0;
  muteMaskApplied_ = mutedTracks_.load(std::memory_order_relaxed);

  // ---- the sample set: decode once, keep the loop the caller's DIR says ---------------------------------
  samples_.clear();
  samples_.reserve(config_.samples.size());
  for (const SdspSampleSource& source : config_.samples) {
    DecodedSample decoded;
    decoded.nativeEnvelope = source.nativeEnvelope;
    decoded.nativeSource = source.nativeSource;
    if (!source.pcm.empty()) {
      // SOFTWARE-MIXER MATERIAL (docs/189 P5): the caller's already-decoded PCM, with sample-domain loop points. No
      // format conversion happens here - the caller's decoder owns that - and the same pitch/envelope/mix code runs.
      decoded.pcm.assign(source.pcm.begin(), source.pcm.end());
      decoded.looping = source.looped && decoded.pcm.size() > 1;
      if (decoded.looping) {
        decoded.loopStart = std::min(source.loopStartSamples, decoded.pcm.size() - 2);
        decoded.loopEnd = source.loopEndSamples > decoded.loopStart
                             ? std::min(source.loopEndSamples, decoded.pcm.size())
                             : decoded.pcm.size();
        if (decoded.loopEnd <= decoded.loopStart + 1) decoded.looping = false;
      }
      decoded.sourceRate = kSdspRate;
      decoded.rootKey = kDefaultRootKey;
      // THE SOURCE'S OWN PITCH LAW (an IT import): the frames are the module's own and `sourceRateHz` is its
      // c5 speed, so the plan's PSX-bank rate/key fold must not override them.
      if (source.sourceRateHz > 0.0) {
        decoded.sourceRate = source.sourceRateHz;
        decoded.nativePitch = true;
      }
      if (source.rootKey >= 0) {
        decoded.rootKey = source.rootKey;
        decoded.nativePitch = true;
      }
      decoded.tuneCents = source.tuneCents;
      // IT'S SUSTAIN LOOP: valid only inside the PCM, and only when it is a real region.
      if (source.sustainLooped) {
        const std::size_t sustainStart = std::min(source.sustainStartSamples, decoded.pcm.size());
        const std::size_t sustainEnd = std::min(source.sustainEndSamples, decoded.pcm.size());
        if (sustainStart + 1 < sustainEnd) {
          decoded.sustainLooped = true;
          decoded.sustainStart = sustainStart;
          decoded.sustainEnd = sustainEnd;
        }
      }
      samples_.push_back(std::move(decoded));
      continue;
    }
    const BrrStream stream = decodeBrr(source.brr);
    decoded.pcm = stream.pcm;
    decoded.looping = source.looped && stream.ended && !stream.pcm.empty();
    if (decoded.looping) {
      const std::size_t loopSample = source.loopBlock * 16;
      decoded.loopStart = std::min(loopSample, stream.pcm.size() > 1 ? stream.pcm.size() - 2 : 0);
      decoded.loopEnd = stream.pcm.size();
      if (decoded.loopEnd <= decoded.loopStart + 1) {
        decoded.looping = false;
      } else if (source.loopBlock < stream.blocks) {
        // Real S-DSP keeps (p1, p2) live across BRR loop wraps. For short loops with a nonzero IIR filter,
        // wrapping can feed nonzero history back into a high-shift block and produce non-periodic noise (e.g.
        // Dracula X drum 0 hihat: 32-sample loop, filter=2, shift=11). Matched periodic loops are untouched.
        const std::size_t loopBlocks = stream.blocks - source.loopBlock;
        const std::size_t loopStartByte = source.loopBlock * 9;
        const std::size_t loopSamples = loopBlocks * 16;
        if (loopBlocks > 0 && loopBlocks <= 64 && loopStartByte + loopBlocks * 9 <= source.brr.size() &&
            (source.brr[loopStartByte] & 0x0Cu) != 0 &&
            loopSample + loopSamples <= stream.pcm.size()) {
          std::int32_t p1 = stream.pcm.back();
          std::int32_t p2 = stream.pcm.size() >= 2 ? stream.pcm[stream.pcm.size() - 2] : 0;
          std::vector<std::int16_t> curPass;
          decodeBrrLoopPass(source.brr, source.loopBlock, loopBlocks, p1, p2, curPass);
          if (!std::equal(curPass.begin(), curPass.end(),
                          stream.pcm.begin() + static_cast<std::ptrdiff_t>(loopSample))) {
            std::vector<std::int16_t> prevPass = curPass;
            decoded.pcm.insert(decoded.pcm.end(), curPass.begin(), curPass.end());
            bool converged = false;
            constexpr std::size_t kMaxUnrollSamples = 16384;
            constexpr std::size_t kMaxUnrollPasses = 512;
            for (std::size_t pass = 1; pass < kMaxUnrollPasses &&
                                       (decoded.pcm.size() - stream.pcm.size()) < kMaxUnrollSamples;
                 ++pass) {
              decodeBrrLoopPass(source.brr, source.loopBlock, loopBlocks, p1, p2, curPass);
              if (curPass == prevPass) {
                decoded.loopStart = decoded.pcm.size() - loopSamples;
                decoded.loopEnd = decoded.pcm.size();
                converged = true;
                break;
              }
              decoded.pcm.insert(decoded.pcm.end(), curPass.begin(), curPass.end());
              prevPass.swap(curPass);
            }
            if (!converged) {
              decoded.loopStart = stream.pcm.size();
              decoded.loopEnd = decoded.pcm.size();
            }
          }
        }
      }
    }
    decoded.sourceRate = kSdspRate;
    decoded.rootKey = kDefaultRootKey;
    samples_.push_back(std::move(decoded));
  }
  // THE CALLER'S OWN SAMPLE IDS, when it supplied them (the GC engine): index i answers sampleIds[i], and the
  // hub's namespaced id is looked up in that table. Empty keeps the historical ordinal parse.
  const auto resolveSampleIndex = [this](const std::string& id) -> std::optional<int> {
    if (!config_.sampleIds.empty()) {
      for (std::size_t i = 0; i < config_.sampleIds.size() && i < samples_.size(); ++i) {
        if (config_.sampleIds[i] == id) return static_cast<int>(i);
      }
      return std::nullopt;
    }
    return ordinalOfSampleId(id);
  };
  for (const hub::HubSample& sample : schedule_.samples) {
    const std::optional<int> ordinal = resolveSampleIndex(sample.id);
    if (!ordinal.has_value() || *ordinal < 0 || static_cast<std::size_t>(*ordinal) >= samples_.size()) continue;
    DecodedSample& decoded = samples_[static_cast<std::size_t>(*ordinal)];
    // A NATIVE SOURCE STATS ITS OWN PITCH (the IT mixer): the plan's bank-derived rate/key fold would detune it.
    if (!decoded.nativePitch) {
      if (sample.sampleRate > 0) decoded.sourceRate = static_cast<double>(sample.sampleRate);
      decoded.rootKey = sample.rootKey;
      decoded.tuneCents = sample.tuneCents;
    }
    // Unfold `storedRateHz` out of the PSX-baked unity key for key-tracked filters even when `buildBankPcmMaterial`
    // populated `sourceRateHz=44100` / `rootKey=unityKey` (`nativePitch=true`); native IT/GC PCM keeps its own rate.
    if (!decoded.nativeSource && sample.storedRateHz > 0) {
      decoded.filterRateHz = static_cast<double>(sample.storedRateHz);
    }
  }

  // ---- the echo output stage: the hub's S-DSP state -> the chip unit -------------------------------------
  // THE NOISE ROUTING LANE (docs/254).  A snapshot's captured NON/FLG are the initial state for every
  // family; a source whose DSP block was not captured (SNESMOD's all-zero block) states the routing in
  // its command stream, so the hub's lane supplies both the initial value and the mid-song changes.
  initialNoiseMask_ = config_.noiseMask;
  initialNoiseClock_ = config_.noiseRate;
  noiseMaskEvents_.clear();
  noiseClockEvents_.clear();
  nextNoiseMask_ = 0;
  nextNoiseClock_ = 0;
  if (schedule_.noise.has_value()) {
    const hub::HubNoiseState& noiseState = *schedule_.noise;
    initialNoiseMask_ = noiseState.voiceMask;
    initialNoiseClock_ = static_cast<int>(noiseState.clock) & 0x1F;
    noiseMaskEvents_.reserve(noiseState.maskPoints.size());
    for (const hub::HubNoiseMaskPoint& point : noiseState.maskPoints) {
      noiseMaskEvents_.push_back(NoiseMaskEvent{frameAtTick(point.tick), point.voiceMask});
    }
    noiseClockEvents_.reserve(noiseState.clockPoints.size());
    for (const hub::HubNoiseClockPoint& point : noiseState.clockPoints) {
      noiseClockEvents_.push_back(
          NoiseClockEvent{frameAtTick(point.tick), static_cast<int>(point.clock) & 0x1F});
    }
    std::stable_sort(noiseMaskEvents_.begin(), noiseMaskEvents_.end(),
                     [](const NoiseMaskEvent& a, const NoiseMaskEvent& b) { return a.frame < b.frame; });
    std::stable_sort(noiseClockEvents_.begin(), noiseClockEvents_.end(),
                     [](const NoiseClockEvent& a, const NoiseClockEvent& b) { return a.frame < b.frame; });
  }
  noiseMask_ = initialNoiseMask_;
  noise_.reset();
  noise_.configure(initialNoiseClock_);
  noiseClock_ = 0.0;
  // THE PITCH-MODULATION ROUTING LANE (docs/254): PMON is one bit per voice; bit 0 is ignored.
  initialPitchModMask_ = static_cast<std::uint8_t>(config_.pitchModulationMask & 0xFEu);
  pitchModMaskEvents_.clear();
  nextPitchModMask_ = 0;
  if (schedule_.pitchModulation.has_value()) {
    const hub::HubPitchModState& pmon = *schedule_.pitchModulation;
    initialPitchModMask_ = static_cast<std::uint8_t>(pmon.voiceMask & 0xFEu);
    pitchModMaskEvents_.reserve(pmon.maskPoints.size());
    for (const hub::HubPitchModMaskPoint& point : pmon.maskPoints) {
      pitchModMaskEvents_.push_back(
          PitchModMaskEvent{frameAtTick(point.tick), static_cast<std::uint8_t>(point.voiceMask & 0xFEu)});
    }
    std::stable_sort(pitchModMaskEvents_.begin(), pitchModMaskEvents_.end(),
                     [](const PitchModMaskEvent& a, const PitchModMaskEvent& b) {
                       return a.frame < b.frame;
                     });
  }
  pitchModMask_ = initialPitchModMask_;
  echoConfigured_ = false;
  dryGain_ = 1.0;
  echoRoutingMask_ = 0;
  if (schedule_.echo.has_value()) {
    echoConfigured_ = echo_.configure(echoStateOf(*schedule_.echo), static_cast<double>(config_.sampleRate));
    echoRoutingMask_ = schedule_.echo->routingMask;
    // MVOL is the DRY path's gain on the hardware (`out = MVOL*voiceSum + echoReturn`, docs/175 WP-G); the hub
    // carries no MVOL field yet, so the stage runs at unity and the gap is named rather than invented.
    dryGain_ = 1.0;
    // THE PLAN'S OWN ECHO-WRITE ENABLE (FLG bit 5, carried by the hub echo state): the transport's reverb
    // bypass/solo buttons restore this state when they let go, exactly as the Player's `songReverbEnabled_` does.
    planEchoEnabled_ = echoConfigured_ && echo_.enabled();
  }

  // ---- the level lanes as TIME-VARYING EVENTS (measured defect, the Lufia corpus A/B) ---------------------
  // The engine sampled a track's volume/pan once at each note's start and ignored the Expression lane
  // entirely, so the Lufia $F1 volume contour and every mid-note fade/pan move never sounded. Each lane
  // point becomes an event that updates every sounding voice of its track as it comes due.
  // THE HUB'S FILTER LANE BECOMES THE ENGINE'S EVENTS (2026-11-28): whatever carried a `HubFilterPoint` - a
  // tracker's Zxx through the projection, or any future source - is sounded by the same per-voice filter, which is
  // what makes the lane CENTRAL rather than per-format. A caller whose data is not in the hub (Conker's driver: its
  // model states no filter command) replaces this set with `setFilterEvents` after configure().
  {
    std::vector<FilterEvent> laneEvents;
    for (const ScheduleTrack& track : schedule_.tracks) {
      for (const hub::HubFilterPoint& point : track.filters) {
        FilterEvent event;
        event.frame = frameAtTick(point.tick);
        event.track = track.id;
        event.cutoffHz = point.cutoffHz;
        event.cutoffSemitones = point.cutoffSemitones;
        event.amount = static_cast<int>(std::lround(point.resonance * 127.0));
        event.enabled = point.enabled;
        laneEvents.push_back(event);
      }
    }
    if (!laneEvents.empty()) {
      std::stable_sort(laneEvents.begin(), laneEvents.end(),
                       [](const FilterEvent& a, const FilterEvent& b) { return a.frame < b.frame; });
      filterEvents_ = std::move(laneEvents);
      nextFilter_ = 0;
      for (TrackFilterState& state : trackFilters_) state = TrackFilterState{};
    }
  }
  int maxTrackId = -1;
  for (const ScheduleTrack& track : schedule_.tracks) {
    maxTrackId = std::max(maxTrackId, track.id);
  }
  vibratoStates_.assign(static_cast<std::size_t>(std::max(maxTrackId, 0)) + 1, VibratoState{});
  vibratoFrames_.assign(vibratoStates_.size(), {});
  nextVibrato_.assign(vibratoStates_.size(), 0);
  tremoloStates_.assign(static_cast<std::size_t>(std::max(maxTrackId, 0)) + 1, TremoloState{});
  tremoloFrames_.assign(tremoloStates_.size(), {});
  nextTremolo_.assign(tremoloStates_.size(), 0);
  panLfoStates_.assign(vibratoStates_.size(), PanLfoState{});
  panLfoFrames_.assign(vibratoStates_.size(), {});
  nextPanLfo_.assign(vibratoStates_.size(), 0);
  for (const ScheduleTrack& track : schedule_.tracks) {
    if (track.id < 0 || static_cast<std::size_t>(track.id) >= vibratoStates_.size()) continue;
    for (const hub::HubVibrato& point : track.vibratos) {
      vibratoFrames_[static_cast<std::size_t>(track.id)].push_back(frameAtTick(point.tick));
    }
      for (const hub::HubTremolo& point : track.tremolos) {
        tremoloFrames_[static_cast<std::size_t>(track.id)].push_back(frameAtTick(point.tick));
      }
    for (const hub::HubPanLfo& point : track.panLfos) {
      panLfoFrames_[static_cast<std::size_t>(track.id)].push_back(frameAtTick(point.tick));
    }
  }
  const bool usesFadeStartEndPairs =
      schedule_.sourceDriver == "ninspc" || schedule_.sourceDriver == "n-spc" ||
      schedule_.sourceDriver == "actraiser" ||
      schedule_.sourceDriver == "actraiser2" || schedule_.sourceDriver == "smw" ||
      schedule_.sourceDriver == "smas" || schedule_.sourceDriver == "alttp" ||
      schedule_.sourceDriver == "supermetroid" ||
      schedule_.sourceDriver == "suzuki" ||
      schedule_.sourceDriver == "sd2" || schedule_.sourceDriver == "sd3" ||
      schedule_.sourceDriver == "smrpg" || schedule_.sourceDriver == "nes" ||
      schedule_.sourceDriver == "ff1" || schedule_.sourceDriver == "ff2" ||
      schedule_.sourceDriver == "ff3";
  std::vector<hub::HubControlPoint> ffGlobalVolumes;
  if (schedule_.sourceDriver == "ff5" || schedule_.sourceDriver == "ff6" ||
      schedule_.sourceDriver == "sd2") {
    for (const ScheduleTrack& track : schedule_.tracks) {
      if (track.id != 0) continue;
      for (const hub::HubControlPoint& c : track.controls) {
        if (c.param == hub::HubLevelParam::Volume) ffGlobalVolumes.push_back(c);
      }
    }
  }
  for (const ScheduleTrack& track : schedule_.tracks) {
    std::array<double, 4> currentLevel = {1.0, 1.0, 0.0, 1.0};
    bool hasOwnVolume = false;
    for (const hub::HubControlPoint& c : track.controls) {
      if (c.param == hub::HubLevelParam::Volume) { hasOwnVolume = true; break; }
    }
    if (!hasOwnVolume && track.id != 0 && !ffGlobalVolumes.empty()) {
      for (const hub::HubControlPoint& c : ffGlobalVolumes) {
        ControlEvent ev;
        ev.frame = frameAtTick(c.tick);
        ev.track = track.id;
        ev.param = c.param;
        ev.value = c.value;
        controlEvents_.push_back(ev);
      }
    }
    for (std::size_t idx = 0; idx < track.controls.size(); ++idx) {
      const hub::HubControlPoint& control = track.controls[idx];
      const std::size_t pIdx = static_cast<std::size_t>(control.param) & 3u;
      const std::uint64_t startFrame = frameAtTick(control.tick);
      if (control.fadeTicks > 0) {
        const std::int32_t endTick = control.tick + control.fadeTicks;
        const std::uint64_t endFrame = frameAtTick(endTick);
        // Two conventions exist across projections:
        // 1) effect_lanes / source_byte_projection emits (fadeStart at tick with value=from, fadeTicks=len)
        //    followed by (fadeEnd at tick+len with value=target, fadeTicks=0).
        // 2) akao_projection / lufia_projection emits one point at tick with value=target, fadeTicks=len.
        double fromVal = currentLevel[pIdx];
        double toVal = control.value;
        if (usesFadeStartEndPairs) {
          for (std::size_t nextIdx = idx + 1; nextIdx < track.controls.size(); ++nextIdx) {
            if (track.controls[nextIdx].tick > endTick) break;
            if (track.controls[nextIdx].param == control.param &&
                track.controls[nextIdx].tick == endTick &&
                track.controls[nextIdx].fadeTicks == 0) {
              fromVal = control.value;
              toVal = track.controls[nextIdx].value;
              break;
            }
          }
        }
        const int steps = std::clamp(control.fadeTicks, 1, 64);
        for (int s = 0; s <= steps; ++s) {
          const double frac = static_cast<double>(s) / static_cast<double>(steps);
          ControlEvent stepEv;
          stepEv.frame = startFrame + static_cast<std::uint64_t>(
                                          std::llround(static_cast<double>(endFrame > startFrame ? endFrame - startFrame : 0) * frac));
          stepEv.track = track.id;
          stepEv.param = control.param;
          stepEv.value = fromVal + (toVal - fromVal) * frac;
          controlEvents_.push_back(stepEv);
        }
        currentLevel[pIdx] = toVal;
      } else {
        ControlEvent event;
        event.frame = startFrame;
        event.track = track.id;
        event.param = control.param;
        event.value = control.value;
        controlEvents_.push_back(event);
        currentLevel[pIdx] = control.value;
      }
    }
  }
  std::stable_sort(controlEvents_.begin(), controlEvents_.end(),
                   [](const ControlEvent& a, const ControlEvent& b) { return a.frame < b.frame; });
  // ECHO VOLUME AUTOMATION (the song's $F2 EchoVolume / model 0xEA events): frame-domain points applied in
  // applyEvents, exactly like the level lanes. A hub without the lane keeps the static echo volume.
  if (schedule_.echo.has_value()) {
    for (const hub::HubEchoVolumePoint& point : schedule_.echo->volumePoints) {
      EchoVolumeEvent event;
      event.frame = frameAtTick(std::max<std::int32_t>(0, point.tick));
      event.volume = std::clamp(point.volume, 0.0, 1.0);
      echoVolumeEvents_.push_back(event);
    }
    std::stable_sort(echoVolumeEvents_.begin(), echoVolumeEvents_.end(),
                     [](const EchoVolumeEvent& a, const EchoVolumeEvent& b) { return a.frame < b.frame; });
  }
  // ---- dynamic echo routing (see the header): a track with a ReverbSend lane follows it; a track with
  // none keeps the snapshot's captured EON bit ----
  trackEchoSend_.fill(0);
  initialTrackEchoSend_.fill(0);
  trackEchoLane_.fill(0);
  if (echoConfigured_) {
    for (const ScheduleTrack& track : schedule_.tracks) {
      if (track.id < 0 || track.id >= 64) continue;
      const bool maskOn = track.id < 8 && ((echoRoutingMask_ >> track.id) & 1u) != 0u;
      initialTrackEchoSend_[static_cast<std::size_t>(track.id)] = maskOn ? 1 : 0;
      trackEchoSend_[static_cast<std::size_t>(track.id)] = maskOn ? 1 : 0;
      for (const hub::HubControlPoint& control : track.controls) {
        if (control.param == hub::HubLevelParam::ReverbSend) {
          trackEchoLane_[static_cast<std::size_t>(track.id)] = 1;
          break;
        }
      }
    }
  }

  // THE PITCH-SLIDE LANE (the hub pitch lane; JAS/gc/SNES pitch bends). The hub stores an absolute endPitch, so
  // convert it here to a semitone delta against the active note on the track at that tick, ramping over
  // `slide.durationTicks`, and reset the track's pitch delta to 0 at each new note-on.
  trackPitchDelta_.assign(static_cast<std::size_t>(std::max(maxTrackId, 0)) + 1, 0.0);
  const bool isMmx2Slides = isCapcomSnesDriver(schedule_.sourceDriver) ||
                            isCapcomSnesDriver(config_.targetDriver);
  for (const ScheduleTrack& track : schedule_.tracks) {
    for (const ScheduleNote& note : track.notes) {
      PitchSlideEvent resetEv;
      resetEv.frame = frameAtTick(note.startTick);
      resetEv.track = track.id;
      resetEv.semitones = 0.0;
      pitchSlideEvents_.push_back(resetEv);
    }
    double currentDelta = 0.0;
    std::int32_t lastNoteTick = -1;
    bool activeSlideOnNote = false;
    std::vector<hub::HubPitchSlide> sortedSlides = track.slides;
    std::stable_sort(sortedSlides.begin(), sortedSlides.end(),
                     [](const hub::HubPitchSlide& a, const hub::HubPitchSlide& b) { return a.tick < b.tick; });
    for (std::size_t slideIdx = 0; slideIdx < sortedSlides.size(); ++slideIdx) {
      const hub::HubPitchSlide& slide = sortedSlides[slideIdx];
      double fromPitch = 60.0;
      std::int32_t noteTick = -1;
      bool hasNextNote = false;
      std::uint64_t nextNoteFrame = 0;
      for (const ScheduleNote& note : track.notes) {
        if (note.startTick <= slide.tick) {
          fromPitch = note.pitch;
          noteTick = note.startTick;
        } else if (!hasNextNote) {
          hasNextNote = true;
          nextNoteFrame = frameAtTick(note.startTick);
        }
      }
      if (noteTick != lastNoteTick) {
        currentDelta = 0.0;
        lastNoteTick = noteTick;
        activeSlideOnNote = false;
      }
      std::uint64_t nextBoundaryFrame = (std::numeric_limits<std::uint64_t>::max)();
      if (hasNextNote) nextBoundaryFrame = std::min(nextBoundaryFrame, nextNoteFrame);
      if (slideIdx + 1 < sortedSlides.size() && sortedSlides[slideIdx + 1].tick > slide.tick) {
        nextBoundaryFrame = std::min(nextBoundaryFrame, frameAtTick(sortedSlides[slideIdx + 1].tick));
      }
      const double targetDelta = slide.endPitch - fromPitch;
      const std::uint64_t startFrame = frameAtTick(slide.tick);
      if (slide.durationTicks > 0) {
        // Hardware $0821..$0832 snaps current pitch to the previous note's target when a new
        // portamento slide interrupts an unfinished glide on the same sounding note.
        if (isMmx2Slides && activeSlideOnNote) {
          PitchSlideEvent snapEv;
          snapEv.frame = startFrame;
          snapEv.track = track.id;
          snapEv.semitones = currentDelta;
          pitchSlideEvents_.push_back(snapEv);
        }
        const std::uint64_t endFrame = frameAtTick(slide.tick + slide.durationTicks);
        const std::uint64_t spanFrames = endFrame > startFrame ? endFrame - startFrame : 0;
        const int steps = std::clamp<int>(
            static_cast<int>(std::ceil(static_cast<double>(std::max<std::uint64_t>(spanFrames, 1)) /
                                       (static_cast<double>(config_.sampleRate) * 0.008))),
            1, 256);
        for (int s = 1; s <= steps; ++s) {
          const double frac = static_cast<double>(s) / static_cast<double>(steps);
          PitchSlideEvent stepEv;
          stepEv.frame = startFrame + static_cast<std::uint64_t>(std::llround(static_cast<double>(spanFrames) * frac));
          if (stepEv.frame >= nextBoundaryFrame) break;
          stepEv.track = track.id;
          stepEv.semitones = currentDelta + (targetDelta - currentDelta) * frac;
          pitchSlideEvents_.push_back(stepEv);
        }
        if (!isMmx2Slides && nextBoundaryFrame < endFrame && spanFrames > 0) {
          const double clippedFrac = std::clamp(
              static_cast<double>(nextBoundaryFrame > startFrame ? nextBoundaryFrame - startFrame : 0) /
                  static_cast<double>(spanFrames),
              0.0, 1.0);
          currentDelta = currentDelta + (targetDelta - currentDelta) * clippedFrac;
        } else {
          currentDelta = targetDelta;
        }
      } else {
        PitchSlideEvent event;
        event.frame = startFrame;
        event.track = track.id;
        event.semitones = targetDelta;
        pitchSlideEvents_.push_back(event);
        currentDelta = targetDelta;
      }
      activeSlideOnNote = true;
    }
  }
  std::stable_sort(pitchSlideEvents_.begin(), pitchSlideEvents_.end(),
                   [](const PitchSlideEvent& a, const PitchSlideEvent& b) { return a.frame < b.frame; });

  // ---- schedule the notes: resolve the sample, the track's volume/pan, its ADSR lane ----------------------
  const bool quantizeTarget =
      !config_.targetDriver.empty() &&
      hub::envelopeSystemForDriver(config_.targetDriver) !=
          hub::envelopeSystemForDriver(schedule_.sourceDriver);
  std::uint64_t nextNoteId = 1;
  for (const ScheduleTrack& track : schedule_.tracks) {
    std::vector<hub::HubAdsrLane> quantizedEnvelopes;
    const std::vector<hub::HubAdsrLane>* activeEnvelopes = &track.envelopes;
    if (quantizeTarget && !track.envelopes.empty()) {
      quantizedEnvelopes.reserve(track.envelopes.size());
      for (const hub::HubAdsrLane& rawLane : track.envelopes) {
        quantizedEnvelopes.push_back(
            hub::quantizeHubEnvelopeForTarget(rawLane, config_.targetDriver));
      }
      activeEnvelopes = &quantizedEnvelopes;
    }
    for (const ScheduleNote& note : track.notes) {
      NoteOn on;
      on.frame = frameAtTick(note.startTick);
      on.noteId = nextNoteId++;
      on.track = note.track;
      on.pitch = note.pitch;
      on.gain = std::clamp(note.velocity, 0.0, 1.0);
      on.slurred = note.slurred;
      // THE SOURCE'S VELOCITY-TO-GAIN LAW (docs/200 §200.18): N64 EAD AudioSeq uses
      // velocitySquare = (velocity/127)^2 (docs/166 §4.6 / docs/165 §7.2) while Conker's compact engine is
      // linear. HubNote::velocity stays the musical 0..1 velocity; the engine squares it only for a hub that
      // states that law, so the dynamics match the console and the exports keep the source byte.
      if (schedule_.velocitySquared) on.gain *= on.gain;
      double pan = 0.0;
      // A LANE POINT IS AN ABSOLUTE LEVEL, SO THE LAST ONE AT OR BEFORE THE NOTE WINS - it is NOT a factor to
      // multiply in. These used to be `on.volume *= value` / `on.expression *= value`, which is only right for a
      // track with ONE point: a track with fifty of them multiplied fifty fractions together and collapsed
      // toward silence as the song went on (measured 2026-11-14: SMRPG 105 had 1127 of 1825 notes at volume 0,
      // and its full-mix RMS fell from -5.6 dB under the oracle at 0 s to -22 dB by 8 s). The live ControlEvent
      // path below always assigned, so the two halves of the same lane disagreed.
      for (const ControlEvent& control : controlEvents_) {
        if (control.frame > on.frame) break;
        if (control.track != track.id) continue;
        if (control.param == hub::HubLevelParam::Volume) {
          on.volume = std::clamp(control.value, 0.0, 1.0);
        } else if (control.param == hub::HubLevelParam::Expression) {
          on.expression = std::clamp(control.value, 0.0, 1.0);
        } else if (control.param == hub::HubLevelParam::Pan) {
          pan = std::clamp(control.value, -1.0, 1.0);
        } else if (control.param == hub::HubLevelParam::ReverbSend) {
          on.reverbSend = std::clamp(control.value, 0.0, 1.0);
        }
      }
      on.pan = pan;
      sdspPanGains(pan, schedule_.sourceDriver, &on.panLeft, &on.panRight);
      for (const hub::HubAdsrLane& lane : *activeEnvelopes) {
        if (lane.tick > note.startTick) break;
        on.attackSeconds = std::max(0.0, lane.attackSeconds);
        on.exponentialAttack = lane.exponentialAttack;
        on.decaySeconds = std::max(0.0, lane.decaySeconds);
        on.sustainLevel = std::clamp(lane.sustainLevel, 0.0, 1.0);
        on.sustainDecaySeconds = std::max(0.0, lane.sustainDecaySeconds);
        on.linearRelease = lane.linearRelease;
        on.releaseSeconds = std::max(0.0, lane.releaseSeconds * config_.releaseScale);
      }
      on.sampleIndex = -1;
      const hub::HubRegion* matchedRegion = nullptr;
      const int key = static_cast<int>(std::lround(note.pitch));
      const hub::HubInstrument* matchedInstrument = nullptr;
      for (const hub::HubInstrument& instrument : schedule_.instruments) {
        if (instrument.id != note.instrumentId) continue;
        matchedInstrument = &instrument;
        for (const hub::HubRegion& region : instrument.regions) {
          if (key < region.lowKey || key > region.highKey) continue;
          matchedRegion = &region;
          if (const std::optional<int> ordinal = resolveSampleIndex(region.sample);
              ordinal.has_value() && *ordinal >= 0 &&
              static_cast<std::size_t>(*ordinal) < samples_.size()) {
            on.sampleIndex = *ordinal;
          }
          break;
        }
        break;
      }
      // THE INSTRUMENT'S OWN VIBRATO (docs/246 §246.2): the Rare compact families state an LFO on the
      // instrument record, not a track command. Copy it onto the note (the engine applies it per voice,
      // restarting at each note-on after its own delay). Zero for every other family.
      if (matchedInstrument != nullptr) {
        on.instrumentVibratoRateHz = matchedInstrument->vibratoRateHz;
        on.instrumentVibratoDepthCents = matchedInstrument->vibratoDepthCents;
        on.instrumentVibratoDelaySeconds = matchedInstrument->vibratoDelaySeconds;
      }
      // JAudio CLAMPS A KEY OUTSIDE EVERY REGION TO THE NEAREST REGION; it does not go silent (oracle
      // 2026-11-14: 11.4% of TP notes were silent from exactly this). Counted so a report can name it.
      if (on.sampleIndex < 0 && matchedInstrument != nullptr && !matchedInstrument->regions.empty()) {
        const auto& regions = matchedInstrument->regions;
        const hub::HubRegion& nearest = key < regions.front().lowKey ? regions.front() : regions.back();
        matchedRegion = &nearest;
        if (const std::optional<int> ordinal = resolveSampleIndex(nearest.sample);
            ordinal.has_value() && *ordinal >= 0 && static_cast<std::size_t>(*ordinal) < samples_.size()) {
          on.sampleIndex = *ordinal;
          ++status_.notesKeyClamped;
        }
      }
      // A KEY-MAPPED PERCUSSION KIT (JAS/GC or GM bank 128 SF2, where `note.pitch` selects WHICH drum piece in
      // a multi-region/key-split kit or carries an explicit `pitchRatio`): sound the selected wave at
      // `sample.rootKey` times any region `pitchRatio` rather than transposing by `note.pitch - sample.rootKey`.
      // Single-region SNES / PS1 AKAO drum rows (`gmBank < 0`, one `0..127` region, `pitchRatio == 1.0`) express
      // their hardware key/pitch directly through `(note.pitch - sample.rootKey) + tuneCents` (Lufia `$1F6D`,
      // N-SPC drum pitch word, CT/RD `[SRCN, key]` and `$C0` percussion transpose, Suzuki `entry.unityKey`, and
      // PS1 `relUnityKey`).
      const bool keySelectedDrum =
          note.percussion &&
          ((matchedInstrument != nullptr &&
            (matchedInstrument->gmBank >= 0 || matchedInstrument->regions.size() > 1)) ||
           (matchedRegion != nullptr &&
            (matchedRegion->lowKey > 0 || matchedRegion->highKey < 127 ||
             matchedRegion->pitchRatio != 1.0)));
      if (matchedRegion != nullptr) {
        on.gain *= std::clamp(matchedRegion->volume, 0.0, 2.0);
        if (matchedRegion->pan.has_value()) {
          on.pan = std::clamp(*matchedRegion->pan, -1.0, 1.0);
          sdspPanGains(on.pan, schedule_.sourceDriver, &on.panLeft, &on.panRight);
        }
      }
      if (on.sampleIndex >= 0 && keySelectedDrum) {
        on.pitch = static_cast<double>(samples_[static_cast<std::size_t>(on.sampleIndex)].rootKey);
      }
      // A REGION'S PITCH RATIO APPLIES TO EVERY NOTE, NOT ONLY TO A DRUM (2026-11-21). JAS multiplies the note's
      // pitch by the velocity region's ratio (`basePitch = map->_0C * ...`, docs/194 §194.25), and a source may state
      // a tuning far outside an octave: Wind Waker's bank 0 program 13 (sea.bms's snare) is 3.563595/3.174802 - about
      // two octaves up - and program 14 (the timpani) is 0.125, three octaves down. The melodic path ignored the ratio
      // entirely, which is exactly the owner's "the snare is playing very low pitched, the timpani is playing very
      // high pitched, likely a couple of octaves below and a couple of octaves above". Drums already carried it, so
      // this branch is the only change and they do not get it twice.
      if (matchedRegion != nullptr && matchedRegion->pitchRatio != 1.0) {
        on.pitch += 12.0 * std::log2(std::clamp(matchedRegion->pitchRatio, 1.0 / 64.0, 64.0));
      }
      // THE ENGINE'S OWN DEFAULT INSTRUMENT (the schedule's own contract): a note that states NO PROGRAM has no
      // instrument id, and the target engine sounds its DEFAULT — the caller's sample 0 — instead of dropping the
      // note or borrowing another lane's instrument. Counted, never silent. A note that DOES state a program but
      // whose bank has no instrument for it is NOT this case: it stays missing and counted, because sounding
      // sample 0 there is a wrong note, not a default (measured 2026-11-14 on the Wii Shop Channel BRSAR, where a
      // wrongly-chosen bank left track 11's program 11 unresolved and 39 notes played sample 0 silently).
      if (on.sampleIndex < 0 && note.instrumentId.empty() && note.program < 0 && !config_.samples.empty()) {
        on.sampleIndex = 0;
        on.defaultInstrument = true;
      }
      if (on.sampleIndex >= 0 &&
          samples_[static_cast<std::size_t>(on.sampleIndex)].nativeEnvelope.has_value()) {
        hub::HubAdsrLane eff = *samples_[static_cast<std::size_t>(on.sampleIndex)].nativeEnvelope;
        if (quantizeTarget) {
          eff = hub::quantizeHubEnvelopeForTarget(eff, config_.targetDriver);
        }
        on.attackSeconds = std::max(0.0, eff.attackSeconds);
        on.exponentialAttack = eff.exponentialAttack;
        on.decaySeconds = std::max(0.0, eff.decaySeconds);
        on.sustainLevel = std::clamp(eff.sustainLevel, 0.0, 1.0);
        on.sustainDecaySeconds = std::max(0.0, eff.sustainDecaySeconds);
        on.linearRelease = eff.linearRelease;
        on.releaseSeconds = std::max(0.0, eff.releaseSeconds * config_.releaseScale);
      }
      // (a note that DOES name an instrument whose sample the caller did not supply stays missing and counted)
      ++plannedNotes_;
      if (on.sampleIndex >= 0) ++plannedNotesWithSample_;
      noteOns_.push_back(on);
      noteOffs_.push_back(NoteOff{frameAtTick(note.startTick + std::max<std::int32_t>(1, note.durationTicks)),
                                  on.noteId});
    }
  }
  std::stable_sort(noteOns_.begin(), noteOns_.end(),
                   [](const NoteOn& a, const NoteOn& b) { return a.frame < b.frame; });
  std::stable_sort(noteOffs_.begin(), noteOffs_.end(),
                   [](const NoteOff& a, const NoteOff& b) { return a.frame < b.frame; });
  voices_.assign(static_cast<std::size_t>(config_.maxVoices), Voice{});
  priorityEvents_.clear();
  nextPriority_ = 0;
  trackPriorities_.fill(config_.defaultNotePriority);
  trackReleasePriorities_.fill(config_.defaultReleasePriority);
  // THE PLAN'S PRIORITY LANE (docs/200 §200.17): each point states the source channel's sounding and
  // released priorities from its tick on. Converted to the engine's frame-domain priority events here; the
  // renderer's optional `setPriorityEvents` (Conker's CC16 side channel) still replaces them when it is used.
  for (const ScheduleTrack& track : schedule_.tracks) {
    if (track.id < 0 || track.id >= 64) continue;
    for (const hub::HubPriorityPoint& point : track.priorities) {
      PriorityEvent event;
      event.frame = frameAtTick(point.tick);
      event.track = track.id;
      event.priority = point.priority;
      event.releasePriority = point.releasePriority;
      priorityEvents_.push_back(event);
    }
  }
  std::stable_sort(priorityEvents_.begin(), priorityEvents_.end(),
                   [](const PriorityEvent& a, const PriorityEvent& b) { return a.frame < b.frame; });
  if (error != nullptr) error->clear();
  return true;
}

void SdspEngine::reset() noexcept {
  for (Voice& voice : voices_) voice = Voice{};
  noiseMask_ = initialNoiseMask_;
  noise_.reset();
  noise_.configure(initialNoiseClock_);
  noiseClock_ = 0.0;
  nextNoiseMask_ = 0;
  nextNoiseClock_ = 0;
  pitchModMask_ = initialPitchModMask_;
  nextPitchModMask_ = 0;
  nextNoteOn_ = 0;
  nextNoteOff_ = 0;
  nextControl_ = 0;
  nextEchoVolume_ = 0;
  nextPitchSlide_ = 0;
  trackEchoSend_ = initialTrackEchoSend_;
  std::fill(trackPitchDelta_.begin(), trackPitchDelta_.end(), 0.0);
  // THE FILTER LANE IS STATE, AND A SEEK REPLAYS IT FROM ZERO. `sdspSeekToFrame` calls reset() and then
  // pre-rolls silence up to the target frame, which is how every other lane rebuilds the state a jump lands
  // in. The filter cursor and the per-track filter state were NOT reset here, so the pre-roll started from
  // the old cursor with the old state: a jump could skip the Z8x/Zxx events that switch the filter on and
  // set its resonance, leaving the filter disabled or at the previous corner until the next event - the
  // user's "problem with activating states or setting resonance values when someone jumps ahead". Reset
  // them with the other lanes so the pre-roll rebuilds cutoff, resonance and enable exactly as a play from
  // the start would.
  nextFilter_ = 0;
  for (TrackFilterState& state : trackFilters_) state = TrackFilterState{};
  nextPriority_ = 0;
  trackPriorities_.fill(config_.defaultNotePriority);
  trackReleasePriorities_.fill(config_.defaultReleasePriority);
  muteMaskApplied_ = mutedTracks_.load(std::memory_order_relaxed);
  for (VibratoState& state : vibratoStates_) state = VibratoState{};
  for (std::size_t& cursor : nextVibrato_) cursor = 0;
  for (TremoloState& state : tremoloStates_) state = TremoloState{};
  for (std::size_t& cursor : nextTremolo_) cursor = 0;
  for (PanLfoState& state : panLfoStates_) state = PanLfoState{};
  for (std::size_t& cursor : nextPanLfo_) cursor = 0;
  renderedFrames_ = 0;
  status_ = SdspEngineStatus{};
  echoWetEnergy_ = 0.0;
  if (echoConfigured_) echo_.reset();
}

void SdspEngine::seekToFrame(std::uint64_t targetFrame) noexcept {
  reset();
  if (targetFrame == 0) return;
  // THE SETTLE TAIL: filters, the 2 ms volume ramps and `status_.activeVoices` are per-sample state, so the last
  // kWarmupFrames frames go through the ordinary render path. Every earlier span is advanced silently, which is
  // where the jump's cost saving lives.
  constexpr std::uint64_t kWarmupFrames = 512;
  const std::uint64_t fastEnd = targetFrame > kWarmupFrames ? targetFrame - kWarmupFrames : 0;
  const double gainRampAlpha = 1.0 - std::exp(-1.0 / (0.002 * static_cast<double>(config_.sampleRate)));
  // The lane cursors are scanned once: a non-empty track lane is a possible span boundary.
  std::vector<std::size_t> vibratoLanes;
  vibratoLanes.reserve(vibratoFrames_.size());
  for (std::size_t t = 0; t < vibratoFrames_.size(); ++t) {
    if (!vibratoFrames_[t].empty()) vibratoLanes.push_back(t);
  }
    std::vector<std::size_t> tremoloLanes;
    tremoloLanes.reserve(tremoloFrames_.size());
    for (std::size_t t = 0; t < tremoloFrames_.size(); ++t) {
      if (!tremoloFrames_[t].empty()) tremoloLanes.push_back(t);
    }
  std::vector<std::size_t> panLanes;
  panLanes.reserve(panLfoFrames_.size());
  for (std::size_t t = 0; t < panLfoFrames_.size(); ++t) {
    if (!panLfoFrames_[t].empty()) panLanes.push_back(t);
  }
  while (renderedFrames_ < fastEnd) {
    applyEvents(renderedFrames_);
    std::uint64_t nextFrame = fastEnd;
    if (nextNoteOn_ < noteOns_.size()) nextFrame = std::min(nextFrame, noteOns_[nextNoteOn_].frame);
    if (nextNoteOff_ < noteOffs_.size()) nextFrame = std::min(nextFrame, noteOffs_[nextNoteOff_].frame);
    if (nextControl_ < controlEvents_.size()) nextFrame = std::min(nextFrame, controlEvents_[nextControl_].frame);
    if (nextFilter_ < filterEvents_.size()) nextFrame = std::min(nextFrame, filterEvents_[nextFilter_].frame);
    if (nextPriority_ < priorityEvents_.size()) nextFrame = std::min(nextFrame, priorityEvents_[nextPriority_].frame);
    if (nextPitchSlide_ < pitchSlideEvents_.size()) {
      nextFrame = std::min(nextFrame, pitchSlideEvents_[nextPitchSlide_].frame);
    }
    for (const std::size_t t : vibratoLanes) {
      if (nextVibrato_[t] < vibratoFrames_[t].size()) {
        nextFrame = std::min(nextFrame, vibratoFrames_[t][nextVibrato_[t]]);
      }
    }
      for (const std::size_t t : tremoloLanes) {
        if (nextTremolo_[t] < tremoloFrames_[t].size()) {
          nextFrame = std::min(nextFrame, tremoloFrames_[t][nextTremolo_[t]]);
        }
      }
    for (const std::size_t t : panLanes) {
      if (nextPanLfo_[t] < panLfoFrames_[t].size()) {
        nextFrame = std::min(nextFrame, panLfoFrames_[t][nextPanLfo_[t]]);
      }
    }
    if (nextFrame <= renderedFrames_) nextFrame = renderedFrames_ + 1;  // defensive: always make progress
    const std::uint64_t span = nextFrame - renderedFrames_;
    // The shared noise clock runs on the host clock whatever produced the audio; its phase is the state.
    noiseClock_ = std::fmod(
        noiseClock_ + static_cast<double>(span) * (32000.0 / static_cast<double>(config_.sampleRate)), 1.0);
    for (Voice& voice : voices_) {
      if (voice.active) advanceVoiceSilent(voice, span, gainRampAlpha);
    }
    renderedFrames_ = nextFrame;
  }
  // The tail is at most kWarmupFrames frames, so the scratch stays on the stack.
  const std::uint64_t tail = targetFrame - renderedFrames_;
  std::array<float, kWarmupFrames> discardLeft{};
  std::array<float, kWarmupFrames> discardRight{};
  render(discardLeft.data(), discardRight.data(), static_cast<std::size_t>(tail));
}

void SdspEngine::releaseAll() noexcept {
  for (Voice& voice : voices_) {
    if (!voice.active) continue;
    if (voice.stage == Voice::Stage::Release || voice.stage == Voice::Stage::Done) continue;
    voice.stage = Voice::Stage::Release;
    voice.stageSeconds = 0.0;
  }
}

std::size_t SdspEngine::soundingVoiceCount() const noexcept {
  std::size_t active = 0;
  for (const Voice& voice : voices_) {
    if (voice.active) ++active;
  }
  return active;
}

void SdspEngine::startNote(const NoteOn& note) noexcept {
  if (note.sampleIndex < 0) {
    ++status_.missingSamples;
    return;
  }
  // A SLUR IS A RETUNE OF THE TRACK'S SOUNDING VOICE, NOT A NEW ATTACK: no key-on, no envelope reset and
  // no sample jump. Only a note that actually has a sounding voice to bend takes this path (the first
  // note after SlurOn, or one after the previous note ended, attacks normally).
  if (note.slurred && slurRetune(note)) return;
  // PMON NEEDS VOICE NUMBERS, SO A NOTE PREFERS THE SLOT OF ITS OWN PLAN TRACK (an S-DSP source's eight tracks ARE
  // its eight voices, docs/189 P3c-6); a dynamic target still falls back to any free slot, and then to the steal rule.
  Voice* target = nullptr;
  if (note.track >= 0 && static_cast<std::size_t>(note.track) < voices_.size()) {
    Voice& preferred = voices_[static_cast<std::size_t>(note.track)];
    // ONLY THE FIXED-SLOT S-DSP TARGET MAY RECLAIM ITS TRACK'S OWN RELEASING VOICE (the user's 2026-11-13
    // "release ADSR on the same channel clicks" report, docs/190 §190.1). On the 8-voice S-DSP hardware each
    // track IS one DSP voice, so a retrigger has nowhere else to go. A dynamic-pool target - N64's 16/24/44
    // note pool, IT's 256, the software mixers - has free voices and MUST allocate one: overwriting the
    // track's releasing slot reset the envelope to 0 mid-release, cutting the tail at whatever level it had
    // reached (a step, the audible click) and making the next same-channel note cancel the release.
    const bool fixedTrackSlots = !config_.weightedAuxSend && config_.maxVoices <= 8;
    if (!preferred.active ||
        (fixedTrackSlots && preferred.track == note.track && preferred.stage == Voice::Stage::Release)) {
      target = &preferred;
    }
  }
  if (target == nullptr) {
    for (Voice& voice : voices_) {
      if (!voice.active) {
        target = &voice;
        break;
      }
    }
  }
  const int notePriority = (note.track >= 0 && note.track < 64)
                               ? trackPriorities_[static_cast<std::size_t>(note.track)]
                               : config_.defaultNotePriority;
  if (target == nullptr) {
    if (!config_.weightedAuxSend && config_.maxVoices <= 8 && note.track >= 0 &&
        static_cast<std::size_t>(note.track) < voices_.size() &&
        voices_[static_cast<std::size_t>(note.track)].track == note.track) {
      // On 8-voice S-DSP hardware, each sequence track owns its DSP voice slot; replace its own active note
      // rather than spilling into or stealing another track's sounding voice.
      target = &voices_[static_cast<std::size_t>(note.track)];
    } else if (config_.sourcePriorityStealing) {
      // THE N64 NOTE-POOL ALLOCATION LAW (docs/200 §200.17; decomp playback.c Audio_AllocNote):
      //   1. a released/decaying voice is the recycling pool and is reused regardless of priority;
      //   2. otherwise an active voice is stolen ONLY if its priority is strictly lower than the incoming
      //      note's; among eligible voices the lowest priority wins (tie: quietest envelope, then oldest);
      //   3. if every active voice is at least as important, the incoming note is dropped (as on hardware).
      // The tie-break is the quietest / oldest tail, so the audible step of a reuse is as small as the pool
      // allows; the priority ordering is the SOURCE's own, not an invented channel rule.
      const auto better = [](const Voice& a, const Voice& b) {
        if (a.priority != b.priority) return a.priority < b.priority;
        if (a.envelope != b.envelope) return a.envelope < b.envelope;
        return a.startFrame < b.startFrame;
      };
      Voice* released = nullptr;
      for (Voice& voice : voices_) {
        if (!voice.active || voice.stage != Voice::Stage::Release) continue;
        if (released == nullptr || better(voice, *released)) released = &voice;
      }
      if (released != nullptr) {
        target = released;
      } else {
        Voice* active = nullptr;
        for (Voice& voice : voices_) {
          if (!voice.active || voice.stage == Voice::Stage::Release) continue;
          if (voice.priority >= notePriority) continue;
          if (active == nullptr || better(voice, *active)) active = &voice;
        }
        if (active == nullptr) {
          ++status_.notesStolen;
          ++status_.notesDropped;
          return;
        }
        target = active;
      }
    } else {
      // Dynamic stealing: pick the lowest-priority voice first (Conker CC16), breaking ties by lowest
      // live envelope (S-DSP ENVX / PS1 rule). If priority events are active and every sounding voice
      // outranks the incoming note, drop the incoming note instead of stealing a higher-priority voice.
      for (Voice& voice : voices_) {
        if (target == nullptr || voice.priority < target->priority ||
            (voice.priority == target->priority && voice.envelope < target->envelope)) {
          target = &voice;
        }
      }
      if (!priorityEvents_.empty() && target != nullptr && target->priority > notePriority) {
        ++status_.notesStolen;
        return;
      }
    }
    ++status_.notesStolen;
  }
  const DecodedSample& sample = samples_[static_cast<std::size_t>(note.sampleIndex)];
  *target = Voice{};
  target->filter.configure(static_cast<double>(config_.sampleRate));
  if (schedule_.sourceDriver == "it" || config_.targetDriver == "it") {
    target->filter.setMode(ResonantFilter::Mode::ImpulseTracker);
  }
  target->active = true;
  target->noteId = note.noteId;
  target->sampleIndex = note.sampleIndex;
  target->track = note.track;
  target->priority = notePriority;
  target->gain = note.gain;
  target->volume = note.volume;
  target->targetVolume = note.volume;
  target->expression = note.expression;
  target->targetExpression = note.expression;
  target->pan = note.pan;
  target->panLeft = note.panLeft;
  target->panRight = note.panRight;
  target->reverbSend = note.reverbSend;
  // THE INSTRUMENT'S OWN VIBRATO (docs/246 §246.2): per voice, restarted at this note-on, on its own delay.
  target->instrumentVibratoRateHz = note.instrumentVibratoRateHz;
  target->instrumentVibratoDepthCents = note.instrumentVibratoDepthCents;
  target->instrumentVibratoDelaySeconds = note.instrumentVibratoDelaySeconds;
  // THE NOTE'S OWN FREQUENCY, for a KEY-TRACKED filter cutoff (Conker: CC34 = 64 puts the corner on the note).
  // MIDI 69 = A4 = 440 Hz, and the plan's pitch already carries the source's cents.
  // THE CUTOFF'S REFERENCE POINT (2026-11-28): Conker's law is `440 * 2^((key - keyBase + CC34 - 64)/12)`, so 440 Hz
  // belongs to a note AT ITS SAMPLE'S BASE KEY, not to A4. Resolving it from the note's absolute pitch put the
  // corner (69 - keyBase) semitones sharp - up to two octaves on a sample based at C4 (docs/220 section 6d).
  const double rateUnfoldSemitones =
      (sample.filterRateHz > 0.0 && sample.sourceRate > 0.0)
          ? 12.0 * std::log2(sample.filterRateHz / sample.sourceRate)
          : 0.0;
  const double effectiveRootKey =
      static_cast<double>(sample.rootKey) - static_cast<double>(sample.tuneCents) / 100.0 +
      rateUnfoldSemitones;
  target->noteHz = ResonantFilter::keyTrackedCutoffHz(note.pitch, effectiveRootKey, 0);
  // AND THE TRACK'S CURRENT FILTER STATE, so a note that starts after a filter move begins filtered instead of
  // waiting for the next move (a source's filter is channel state, not note state).
  if (note.track >= 0 && note.track < 64) {
    const TrackFilterState& filterState = trackFilters_[static_cast<std::size_t>(note.track)];
    if (filterState.valid) {
      const double cutoff = filterState.cutoffHz > 0.0
                                ? filterState.cutoffHz
                                : target->noteHz * std::pow(2.0, filterState.cutoffSemitones / 12.0);
      target->filter.setFromEngineAmount(cutoff, filterState.amount);
      target->filter.setEnabled(filterState.enabled);
    }
  }
  target->attackSeconds = note.attackSeconds;
  target->exponentialAttack = note.exponentialAttack;
  target->decaySeconds = note.decaySeconds;
  target->sustainLevel = note.sustainLevel;
  target->sustainDecaySeconds = note.sustainDecaySeconds;
  target->sustainFactor =
      note.sustainDecaySeconds > 0.0
          ? releaseFactorFor(note.sustainDecaySeconds, static_cast<double>(config_.sampleRate))
          : 1.0;
  target->releaseSeconds = note.releaseSeconds;
  target->linearRelease = note.linearRelease;
  if (target->linearRelease) {
    // N64 linear release: constant-slope decrement from `effectiveBase` down to 0 over `releaseSeconds`.
    // Matches `adsr->current -= fadeOutVel` at 60 Hz (OoT) and `24 * releaseRate` at 240 Hz (SM64).
    const double effectiveBase = target->sustainLevel > 0.05 ? target->sustainLevel : 1.0;
    target->releaseStep = target->releaseSeconds > 1e-6
                              ? (effectiveBase / target->releaseSeconds) / static_cast<double>(config_.sampleRate)
                              : 2.0;
    target->releaseFactor = 0.0;
  } else {
    target->releaseStep = 0.0;
    target->releaseFactor = releaseFactorFor(note.releaseSeconds, static_cast<double>(config_.sampleRate));
  }
  target->stage = Voice::Stage::Attack;
  target->stageSeconds = 0.0;
  target->startFrame = renderedFrames_;
  target->envelope = 0.0;
  target->position = 0.0;
  target->loopWrapped = false;
  applyNotePitchToVoice(*target, note);
  target->slot = static_cast<int>(target - voices_.data());
  ++status_.notesStarted;
  if (note.defaultInstrument) ++status_.notesDefaultInstrument;
}

void SdspEngine::applyNotePitchToVoice(Voice& voice, const NoteOn& note) noexcept {
  if (voice.sampleIndex < 0 || static_cast<std::size_t>(voice.sampleIndex) >= samples_.size()) return;
  const DecodedSample& sample = samples_[static_cast<std::size_t>(voice.sampleIndex)];
  // PITCH = the source-rate ratio x the key ratio x the row's own fine tuning (the Player's pitchFor parity: the tuning
  // was previously dropped, so a detuned row sounded wrong on the native engine even after the rate fix).
  double step = (sample.sourceRate / static_cast<double>(config_.sampleRate)) *
                std::pow(2.0, (note.pitch - static_cast<double>(sample.rootKey)) / 12.0) *
                std::pow(2.0, static_cast<double>(sample.tuneCents) / 1200.0);
  // For Capcom SNES (MMX2), defer 14-bit wrap & $0D64 quantization until render() after vibrato and slides
  // modulate the unwrapped pitch, matching hardware $0CE6..$0D7E. Other S-DSP HARDWARE drivers retain the
  // 14-bit register range [1/4096, $3FD0/4096]. A software engine (N64 RSP, the IT/GC/PS2/NDS mixers) has no
  // S-DSP pitch register: clamping it at 4x flattened N64's high keys (tests/n64_playback [9] failed at
  // 0x3FD0/4096 with key 84 at only 2.9x) and ignored the engine's own `maxPitchStep` (512x for IT).
  const bool mmx2 = isCapcomSnesDriver(config_.targetDriver) ||
                    isCapcomSnesDriver(schedule_.sourceDriver);
  const bool konamiNinSpc = config_.targetDriver == "konaminspc" ||
                            schedule_.sourceDriver == "konaminspc";
  const bool sdspHardware = isSdspHardwareDriverId(config_.targetDriver) ||
                            isSdspHardwareDriverId(schedule_.sourceDriver);
  double baseStep32k = step * (config_.sampleRate / 32000.0);
  if (mmx2) {
    baseStep32k = std::max(1.0 / 4096.0, baseStep32k);
  } else if (konamiNinSpc) {
    // SCIV/TMNT4 $06F1..$070B: octave >= 7 shifts right to 0; octave 6 wraps 14-bit VxPITCH mod $4000.
    if (baseStep32k >= 8.0) {
      baseStep32k = 0.0;
    } else if (baseStep32k >= 4.0) {
      baseStep32k = std::fmod(baseStep32k, 4.0);
      if (baseStep32k < 1.0 / 4096.0) baseStep32k = 1.0 / 4096.0;
    } else {
      baseStep32k = std::max(1.0 / 4096.0, baseStep32k);
    }
  } else if (sdspHardware) {
    constexpr double kMaxPitchRegister = 0x3FD0 / 4096.0;
    constexpr double kMinPitchRegister = 1.0 / 4096.0;
    baseStep32k = std::clamp(baseStep32k, kMinPitchRegister, kMaxPitchRegister);
  } else {
    // THE SOFTWARE MIXER'S OWN STEP CEILING (the pre-181b23aa law): source samples per output frame.
    const double maxStep = config_.maxPitchStep > 1.0 ? config_.maxPitchStep : 64.0;
    step = std::clamp(step, 1.0 / 64.0, maxStep);
    baseStep32k = step * (config_.sampleRate / 32000.0);
  }
  voice.baseStep32k = baseStep32k;
  voice.step = baseStep32k * (32000.0 / config_.sampleRate);
  const double rateUnfoldSemitones =
      (sample.filterRateHz > 0.0 && sample.sourceRate > 0.0)
          ? 12.0 * std::log2(sample.filterRateHz / sample.sourceRate)
          : 0.0;
  const double effectiveRootKey =
      static_cast<double>(sample.rootKey) - static_cast<double>(sample.tuneCents) / 100.0 +
      rateUnfoldSemitones;
  voice.noteHz = ResonantFilter::keyTrackedCutoffHz(note.pitch, effectiveRootKey, 0);
}

bool SdspEngine::slurRetune(const NoteOn& note) noexcept {
  if (note.track < 0) return false;
  // The voice a slur can continue: the track's sounding voice, or one whose key-off landed on THIS frame
  // (the previous note's end equals the slurred note's start - the ordinary back-to-back slur).
  auto eligible = [&](const Voice& candidate) {
    if (!candidate.active || candidate.track != note.track || candidate.sampleIndex < 0) return false;
    return candidate.stage != Voice::Stage::Release || candidate.releaseFrame == renderedFrames_;
  };
  Voice* voice = nullptr;
  if (static_cast<std::size_t>(note.track) < voices_.size() &&
      eligible(voices_[static_cast<std::size_t>(note.track)])) {
    voice = &voices_[static_cast<std::size_t>(note.track)];
  }
  if (voice == nullptr) {
    for (Voice& candidate : voices_) {
      if (!eligible(candidate)) continue;
      if (voice == nullptr || candidate.startFrame >= voice->startFrame) voice = &candidate;
    }
  }
  if (voice == nullptr) return false;
  if (voice->stage == Voice::Stage::Release && voice->releaseFrame == renderedFrames_) {
    // The key-off is cancelled: the driver never released the voice, it retuned it. Restore the stage
    // (and the loop-switch state releaseNote changed) so the envelope continues without a re-attack.
    voice->stage = voice->stageBeforeRelease == Voice::Stage::Release
                       ? Voice::Stage::Sustain
                       : voice->stageBeforeRelease;
    if (voice->stage == Voice::Stage::Done) voice->stage = Voice::Stage::Sustain;
    voice->stageSeconds = voice->stageSecondsBeforeRelease;
    voice->loopReleased = false;
    voice->loopWrapped = voice->loopWrappedBeforeRelease;
  }
  voice->noteId = note.noteId;
  applyNotePitchToVoice(*voice, note);
  // The Player restarts the LFO phase on a slur; the vibrato/tremolo lanes anchor at the voice's startFrame.
  voice->startFrame = renderedFrames_;
  return true;
}

void SdspEngine::releaseNote(std::uint64_t noteId) noexcept {
  for (Voice& voice : voices_) {
    if (!voice.active || voice.noteId != noteId) continue;
    if (voice.stage == Voice::Stage::Release) return;
    voice.stageBeforeRelease = voice.stage;
    voice.stageSecondsBeforeRelease = voice.stageSeconds;
    voice.releaseFrame = renderedFrames_;
    voice.loopWrappedBeforeRelease = voice.loopWrapped;
    voice.stage = Voice::Stage::Release;
    voice.stageSeconds = 0.0;
    // THE RELEASED NOTE'S OWN PRIORITY (docs/200 §200.17): the OoT driver swaps the channel's
    // `notePriority` for `someOtherPriority` when a note is keyed off (decomp playback.c:532), making the
    // release tail the pool's recycling candidate. For every other engine the release priority defaults to
    // the same value as the active one, so this is bit-identical to leaving the priority alone.
    if (voice.track >= 0 && voice.track < 64) {
      voice.priority = trackReleasePriorities_[static_cast<std::size_t>(voice.track)];
    }
    // IT'S KEY-OFF LOOP SWITCH: a released voice uses the normal loop (or the sample's tail when there is none).
    voice.loopReleased = true;
    // The loop REGION may change here (sustain -> normal). The resampler's wrap history belongs to the region it
    // was reading, so a switched voice starts a fresh region at the normal loop's head samples.
    if (voice.sampleIndex >= 0 && static_cast<std::size_t>(voice.sampleIndex) < samples_.size() &&
        samples_[static_cast<std::size_t>(voice.sampleIndex)].sustainLooped) {
      voice.loopWrapped = false;
    }
    return;
  }
}

void SdspEngine::applyEvents(std::uint64_t frameLimit) noexcept {
  // A MASK CHANGE RELEASES THE TRACKS THAT JUST BECAME MUTED, once. Muting during a held note must stop it; an
  // unmute must not restart it (the next note does that), which is the Player's own rule.
  const std::uint64_t muteMask = mutedTracks_.load(std::memory_order_relaxed);
  if (muteMask != muteMaskApplied_) {
    for (Voice& voice : voices_) {
      if (voice.active && voice.track >= 0 && voice.track < 64 &&
          (muteMask & (std::uint64_t{1} << voice.track)) != 0) {
        releaseNote(voice.noteId);
      }
    }
    muteMaskApplied_ = muteMask;
  }
  while (nextNoteOff_ < noteOffs_.size() && noteOffs_[nextNoteOff_].frame <= frameLimit) {
    releaseNote(noteOffs_[nextNoteOff_].noteId);
    ++nextNoteOff_;
  }
  while (nextPriority_ < priorityEvents_.size() && priorityEvents_[nextPriority_].frame <= frameLimit) {
    const PriorityEvent& event = priorityEvents_[nextPriority_];
    if (event.track >= 0 && event.track < 64) {
      trackPriorities_[static_cast<std::size_t>(event.track)] = event.priority;
      trackReleasePriorities_[static_cast<std::size_t>(event.track)] =
          event.releasePriority >= 0 ? event.releasePriority : event.priority;
    }
    if (!config_.sourcePriorityStealing) {
      for (Voice& voice : voices_) {
        if (voice.active && voice.track == event.track) voice.priority = event.priority;
      }
    }
    ++nextPriority_;
  }
  while (nextNoteOn_ < noteOns_.size() && noteOns_[nextNoteOn_].frame <= frameLimit) {
    if (isTrackMuted(noteOns_[nextNoteOn_].track)) {
      ++nextNoteOn_;  // solo: a muted track spends no voice and starts no note
      continue;
    }
    startNote(noteOns_[nextNoteOn_]);
    ++nextNoteOn_;
  }
  // THE FILTER LANE, LIVE (2026-11-28): a filter move re-tunes every sounding voice of its track AND is
  // remembered, so a note that starts afterwards begins with its channel's current state (a source's filter is
  // channel state, not note state). The cutoff is KEY-TRACKED per voice when the event states semitones -
  // Conker's law, `n_csplayer.c` - which is why it is resolved here, per voice, not once per event.
  while (nextFilter_ < filterEvents_.size() && filterEvents_[nextFilter_].frame <= frameLimit) {
    const FilterEvent& event = filterEvents_[nextFilter_];
    if (event.track >= 0 && event.track < 64) {
      TrackFilterState& state = trackFilters_[static_cast<std::size_t>(event.track)];
      state.valid = true;
      state.enabled = event.enabled;
      state.cutoffSemitones = event.cutoffSemitones;
      state.cutoffHz = event.cutoffHz;
      state.amount = event.amount;
    }
    for (Voice& voice : voices_) {
      if (!voice.active || voice.track != event.track) continue;
      const double cutoff = event.cutoffHz > 0.0
                                ? event.cutoffHz
                                : voice.noteHz * std::pow(2.0, event.cutoffSemitones / 12.0);
      voice.filter.setFromEngineAmount(cutoff, event.amount);
      voice.filterBaseHz = cutoff;
      voice.filter.setEnabled(event.enabled);
    }
    ++nextFilter_;
  }
  // THE LEVEL LANES, LIVE: a Volume/Expression/Pan point re-levels every sounding voice of its track (the
  // pre-note values each note started with are replaced from here on - the lane is the authority).
  while (nextControl_ < controlEvents_.size() && controlEvents_[nextControl_].frame <= frameLimit) {
    const ControlEvent& event = controlEvents_[nextControl_];
    for (Voice& voice : voices_) {
      if (!voice.active || voice.track != event.track) continue;
      if (event.param == hub::HubLevelParam::Volume) {
        voice.targetVolume = std::clamp(event.value, 0.0, 1.0);
      } else if (event.param == hub::HubLevelParam::Expression) {
        voice.targetExpression = std::clamp(event.value, 0.0, 1.0);
      } else if (event.param == hub::HubLevelParam::Pan) {
        voice.pan = std::clamp(event.value, -1.0, 1.0);
        sdspPanGains(voice.pan, schedule_.sourceDriver, &voice.panLeft, &voice.panRight);
      } else if (event.param == hub::HubLevelParam::ReverbSend) {
        voice.reverbSend = std::clamp(event.value, 0.0, 1.0);
      }
    }
    if (event.param == hub::HubLevelParam::ReverbSend && event.track >= 0 && event.track < 64) {
      // DYNAMIC ECHO ROUTING: a ReverbSend lane point is the song's 0xC2/0xC3 (0xD4/0xD5) echo on/off for
      // this track. The hardware EON bit follows it; a lane point of 0 switches the voice's send off.
      trackEchoSend_[static_cast<std::size_t>(event.track)] = event.value > 0.0 ? 1 : 0;
    }
    ++nextControl_;
  }
  // THE ECHO VOLUME LANE: each point sets the S-DSP EVOL register (the inverse of the converter's
  // `EVOL * 10240 / 127` depth scaling), the same quantity the Player's `setVolumeFromDepth` sets.
  while (nextEchoVolume_ < echoVolumeEvents_.size() &&
         echoVolumeEvents_[nextEchoVolume_].frame <= frameLimit) {
    const double scaled = std::clamp(echoVolumeEvents_[nextEchoVolume_].volume * 10240.0, 0.0, 10240.0);
    echo_.setVolumeFromDepth(static_cast<std::uint16_t>(std::llround(scaled)));
    ++nextEchoVolume_;
  }
  // THE NOISE ROUTING LANE (docs/254): NON's per-voice mask and FLG.NCK's one shared clock.  The mask is
  // read per voice in the render loop; the clock reconfigures the one generator, which is the hardware's
  // chip-wide register (changing it while a noise voice sounds takes effect on the next sample).
  while (nextNoiseMask_ < noiseMaskEvents_.size() &&
         noiseMaskEvents_[nextNoiseMask_].frame <= frameLimit) {
    noiseMask_ = noiseMaskEvents_[nextNoiseMask_].mask;
    ++nextNoiseMask_;
  }
  while (nextNoiseClock_ < noiseClockEvents_.size() &&
         noiseClockEvents_[nextNoiseClock_].frame <= frameLimit) {
    noise_.configure(noiseClockEvents_[nextNoiseClock_].clock);
    ++nextNoiseClock_;
  }
  while (nextPitchModMask_ < pitchModMaskEvents_.size() &&
         pitchModMaskEvents_[nextPitchModMask_].frame <= frameLimit) {
    pitchModMask_ = pitchModMaskEvents_[nextPitchModMask_].mask;
    ++nextPitchModMask_;
  }
  // THE PITCH-SLIDE LANE: a lane point sets the semitone delta for every sounding voice of its track (and every
  // note that starts later inherits it through `trackPitchDelta_` in render).
  while (nextPitchSlide_ < pitchSlideEvents_.size() &&
         pitchSlideEvents_[nextPitchSlide_].frame <= frameLimit) {
    const PitchSlideEvent& event = pitchSlideEvents_[nextPitchSlide_];
    if (event.track >= 0 && static_cast<std::size_t>(event.track) < trackPitchDelta_.size()) {
      trackPitchDelta_[static_cast<std::size_t>(event.track)] = event.semitones;
    }
    ++nextPitchSlide_;
  }
  // THE VIBRATO LANE, per track: a lane point activates/retunes that track's oscillator for its sounding
  // voices (the Lufia II LFO the projection carries; the phase anchors at the point's frame).
  for (std::size_t t = 0; t < vibratoStates_.size() && t < vibratoFrames_.size(); ++t) {
    auto& state = vibratoStates_[t];
    auto& frames = vibratoFrames_[t];
    auto& cursor = nextVibrato_[t];
    // Find the LAST point at or before frameLimit (a lane re-tune replaces the running state wholesale).
    std::size_t applied = cursor;
    while (applied < frames.size() && frames[applied] <= frameLimit) ++applied;
    if (applied > cursor) {
      const ScheduleTrack* track = nullptr;
      for (const ScheduleTrack& candidate : schedule_.tracks) {
        if (candidate.id >= 0 && static_cast<std::size_t>(candidate.id) == t) track = &candidate;
      }
      const std::size_t pointIdx = applied - 1;
      if (track != nullptr && pointIdx < track->vibratos.size()) {
        const hub::HubVibrato& point = track->vibratos[pointIdx];
        const bool keepFreePhase = state.active && state.freeRunning && point.freeRunning &&
                                   std::abs(state.rateHz - point.rateHz) < 1e-6;
        state.active = point.depthCents > 0.0 && point.rateHz > 0.0;
        state.rateHz = point.rateHz;
        state.depthCents = point.depthCents;
        state.shape = point.shape;
        state.freeRunning = point.freeRunning;
        const std::uint64_t delayEndFrame =
            frameAtTick(point.tick + std::max(0, point.delayTicks));
        const std::uint64_t fadeEndFrame =
            frameAtTick(point.tick + std::max(0, point.delayTicks) + std::max(0, point.fadeTicks));
        state.delaySeconds =
            delayEndFrame > frames[pointIdx]
                ? static_cast<double>(delayEndFrame - frames[pointIdx]) /
                      static_cast<double>(config_.sampleRate)
                : 0.0;
        state.fadeSeconds =
            fadeEndFrame > delayEndFrame
                ? static_cast<double>(fadeEndFrame - delayEndFrame) /
                      static_cast<double>(config_.sampleRate)
                : 0.0;
        if (!keepFreePhase) state.sinceFrame = frames[pointIdx];
      }
      cursor = applied;
    }
  }
  for (std::size_t t = 0; t < tremoloStates_.size() && t < tremoloFrames_.size(); ++t) {
    auto& state = tremoloStates_[t];
    auto& frames = tremoloFrames_[t];
    auto& cursor = nextTremolo_[t];
    std::size_t applied = cursor;
    while (applied < frames.size() && frames[applied] <= frameLimit) ++applied;
    if (applied > cursor) {
      const ScheduleTrack* track = nullptr;
      for (const ScheduleTrack& candidate : schedule_.tracks) {
        if (candidate.id >= 0 && static_cast<std::size_t>(candidate.id) == t) track = &candidate;
      }
      const std::size_t pointIdx = applied - 1;
      if (track != nullptr && pointIdx < track->tremolos.size()) {
        const hub::HubTremolo& point = track->tremolos[pointIdx];
        const bool keepFreePhase = state.active && state.freeRunning && point.freeRunning &&
                                   std::abs(state.rateHz - point.rateHz) < 1e-6;
        state.active = point.depthDb > 0.0 && point.rateHz > 0.0;
        state.rateHz = point.rateHz;
        state.depthDb = point.depthDb;
        state.shape = point.shape;
        state.freeRunning = point.freeRunning;
        if (!keepFreePhase) state.sinceFrame = frames[pointIdx];
      }
      cursor = applied;
    }
  }
  for (std::size_t t = 0; t < panLfoStates_.size() && t < panLfoFrames_.size(); ++t) {
    auto& state = panLfoStates_[t];
    auto& frames = panLfoFrames_[t];
    auto& cursor = nextPanLfo_[t];
    std::size_t applied = cursor;
    while (applied < frames.size() && frames[applied] <= frameLimit) ++applied;
    if (applied > cursor) {
      const ScheduleTrack* track = nullptr;
      for (const ScheduleTrack& candidate : schedule_.tracks) {
        if (candidate.id >= 0 && static_cast<std::size_t>(candidate.id) == t) track = &candidate;
      }
      const std::size_t pointIdx = applied - 1;
      if (track != nullptr && pointIdx < track->panLfos.size()) {
        const hub::HubPanLfo& point = track->panLfos[pointIdx];
        state.active = point.depth > 0.0 && point.rateHz > 0.0;
        state.rateHz = point.rateHz;
        state.depth = point.depth;
        state.shape = point.shape;
        state.sinceFrame = frames[pointIdx];
      }
      cursor = applied;
    }
  }
}

void SdspEngine::updateEnvelope(Voice& voice) noexcept {
  const double dt = 1.0 / static_cast<double>(config_.sampleRate);
  switch (voice.stage) {
    case Voice::Stage::Attack:
      if (voice.attackSeconds <= 0.0) {
        voice.envelope = 1.0;
      } else if (voice.exponentialAttack) {
        // THE SOURCE'S EXPONENTIAL-INCREASE ATTACK (docs/200 §200.12). The plan states which attack SHAPE the register
        // uses, and a linear ramp of the same total length is far quieter early on: on 12 Inside the Deku Tree the
        // projected attack is 0.297 s while the mean note lasts 0.156 s, so a linear note never gets past half its peak
        // - the measured 10 dB "quiet on sparse songs" gap. `1 - (1-p)^2` is the exponential-increase shape: fast at
        // first, quartering as it approaches full scale, which is what the AKAO register's attack mode encodes.
        const double progress =
            std::min(1.0, voice.stageSeconds / voice.attackSeconds);
        voice.envelope = 1.0 - (1.0 - progress) * (1.0 - progress);
        voice.stageSeconds += dt;
      } else {
        voice.envelope = std::min(1.0, voice.envelope + dt / voice.attackSeconds);
      }
      if (voice.envelope >= 1.0) {
        voice.stage = Voice::Stage::Decay;
        voice.stageSeconds = 0.0;
      }
      break;
    case Voice::Stage::Decay: {
      const double span = std::max(1e-4, voice.decaySeconds);
      voice.envelope =
          std::max(voice.sustainLevel, 1.0 - (1.0 - voice.sustainLevel) * (voice.stageSeconds / span));
      voice.stageSeconds += dt;
      if (voice.stageSeconds >= span) voice.stage = Voice::Stage::Sustain;
      break;
    }
    case Voice::Stage::Sustain:
      if (voice.sustainDecaySeconds > 0.0) {
        voice.envelope *= voice.sustainFactor;
        if (voice.envelope <= 0.001) {
          voice.active = false;
          ++status_.notesEnded;
        }
      } else {
        voice.envelope = voice.sustainLevel;
      }
      break;
    case Voice::Stage::Release:
      if (voice.linearRelease) {
        voice.envelope = std::max(0.0, voice.envelope - voice.releaseStep);
      } else {
        // THE MEASURED GAIN EXPONENTIAL-DECREASE LAW: one multiplier per host sample, chosen from docs/45's
        // measured rate table (not a free-form seconds formula).
        voice.envelope *= voice.releaseFactor;
      }
      if (voice.envelope <= 0.001) {
        voice.active = false;
        ++status_.notesEnded;
      }
      break;
    default:
      voice.active = false;
      ++status_.notesEnded;
      break;
  }
}

// THE SILENT ADVANCE. The same envelope, sample-cursor and smoother laws `renderWithSend` applies per frame, but
// over a whole span at once. Every branch that would leave the voice sounding at the span's end reproduces the
// per-frame result; a branch that ends the voice returns, because nothing after it can be observed.
void SdspEngine::advanceVoiceSilent(Voice& voice, std::uint64_t span, double gainRampAlpha) noexcept {
  if (span == 0 || !voice.active) return;
  const double dt = 1.0 / static_cast<double>(config_.sampleRate);
  std::uint64_t remaining = span;
  while (remaining > 0 && voice.active) {
    switch (voice.stage) {
      case Voice::Stage::Attack: {
        if (voice.attackSeconds <= 0.0) {
          voice.envelope = 1.0;
          voice.stage = Voice::Stage::Decay;
          voice.stageSeconds = 0.0;
          --remaining;
        } else if (voice.exponentialAttack) {
          const std::uint64_t toEnd =
              voice.stageSeconds >= voice.attackSeconds
                  ? 1
                  : static_cast<std::uint64_t>(
                        std::ceil((voice.attackSeconds - voice.stageSeconds) / dt)) + 1;
          if (remaining >= toEnd) {
            remaining -= toEnd;
            voice.envelope = 1.0;
            voice.stage = Voice::Stage::Decay;
            voice.stageSeconds = 0.0;
          } else {
            voice.stageSeconds += static_cast<double>(remaining) * dt;
            const double p = std::min(1.0, (voice.stageSeconds - dt) / voice.attackSeconds);
            voice.envelope = 1.0 - (1.0 - p) * (1.0 - p);
            remaining = 0;
          }
        } else {
          const double inc = dt / voice.attackSeconds;
          const std::uint64_t toEnd =
              voice.envelope >= 1.0
                  ? 1
                  : static_cast<std::uint64_t>(
                        std::ceil(std::max(0.0, 1.0 - voice.envelope) / inc));
          if (remaining >= toEnd) {
            remaining -= toEnd;
            voice.envelope = 1.0;
            voice.stage = Voice::Stage::Decay;
            voice.stageSeconds = 0.0;
          } else {
            voice.envelope = std::min(1.0, voice.envelope + static_cast<double>(remaining) * inc);
            remaining = 0;
          }
        }
        break;
      }
      case Voice::Stage::Decay: {
        const double decaySpan = std::max(1e-4, voice.decaySeconds);
        const std::uint64_t toEnd =
            voice.stageSeconds >= decaySpan
                ? 1
                : static_cast<std::uint64_t>(std::ceil((decaySpan - voice.stageSeconds) / dt));
        if (remaining >= toEnd) {
          remaining -= toEnd;
          voice.envelope = voice.sustainLevel;
          voice.stage = Voice::Stage::Sustain;
          voice.stageSeconds = 0.0;
        } else {
          voice.stageSeconds += static_cast<double>(remaining) * dt;
          voice.envelope = std::max(
              voice.sustainLevel,
              1.0 - (1.0 - voice.sustainLevel) * ((voice.stageSeconds - dt) / decaySpan));
          remaining = 0;
        }
        break;
      }
      case Voice::Stage::Sustain:
        if (voice.sustainDecaySeconds <= 0.0) {
          voice.envelope = voice.sustainLevel;
          remaining = 0;
        } else {
          voice.envelope *= std::pow(voice.sustainFactor, static_cast<double>(remaining));
          remaining = 0;
          if (voice.envelope <= 0.001) {
            voice.active = false;
            ++status_.notesEnded;
            return;
          }
        }
        break;
      case Voice::Stage::Release:
        if (voice.linearRelease) {
          voice.envelope =
              std::max(0.0, voice.envelope - static_cast<double>(remaining) * voice.releaseStep);
        } else {
          voice.envelope *= std::pow(voice.releaseFactor, static_cast<double>(remaining));
        }
        remaining = 0;
        if (voice.envelope <= 0.001) {
          voice.active = false;
          ++status_.notesEnded;
          return;
        }
        break;
      default:
        voice.active = false;
        ++status_.notesEnded;
        return;
    }
  }
  if (voice.sampleIndex < 0 || static_cast<std::size_t>(voice.sampleIndex) >= samples_.size()) {
    voice.active = false;
    ++status_.notesEnded;
    return;
  }
  const DecodedSample& sample = samples_[static_cast<std::size_t>(voice.sampleIndex)];
  if (sample.pcm.size() < 2) {
    voice.active = false;
    ++status_.notesEnded;
    return;
  }
  double step = voice.step;
  if (voice.track >= 0 && static_cast<std::size_t>(voice.track) < trackPitchDelta_.size()) {
    step *= std::pow(2.0, trackPitchDelta_[static_cast<std::size_t>(voice.track)] / 12.0);
  }
  // THE SAME TWO-PHASE LOOP RULE renderSample applies: the sustain region while the key is held, the normal loop
  // (or the tail) after key-off.
  const bool useSustainLoop = sample.sustainLooped && !voice.loopReleased;
  const bool looping = useSustainLoop || sample.looping;
  const std::size_t loopStart = useSustainLoop ? sample.sustainStart : sample.loopStart;
  const std::size_t loopEnd = useSustainLoop ? sample.sustainEnd : sample.loopEnd;
  const double end = looping ? static_cast<double>(loopEnd) : static_cast<double>(sample.pcm.size());
  if (!looping) {
    // The voice is active on a frame only while its position is still inside the sample, so the LAST frame of
    // the span decides whether the source ends inside it.
    if (voice.position + static_cast<double>(span - 1) * step >= end) {
      voice.active = false;
      ++status_.notesEnded;
      return;
    }
    voice.position += static_cast<double>(span) * step;
  } else {
    voice.position += static_cast<double>(span) * step;
    if (voice.position >= static_cast<double>(loopEnd)) {
      const double start = static_cast<double>(loopStart);
      const double length = static_cast<double>(loopEnd - loopStart);
      if (length <= 0.0) {
        voice.active = false;
        ++status_.notesEnded;
        return;
      }
      voice.position = start + std::fmod(voice.position - start, length);
      if (voice.position < start) voice.position = start;
      voice.loopWrapped = true;
    }
  }
  // THE LEVEL RAMPS ARE EXACT GEOMETRIC STEPS: applying the per-frame recurrence `v += (target - v) * alpha`
  // `span` times is `target + (v - target) * (1 - alpha)^span`.
  const double rampDecay = std::pow(1.0 - gainRampAlpha, static_cast<double>(span));
  voice.volume = voice.targetVolume + (voice.volume - voice.targetVolume) * rampDecay;
  voice.expression = voice.targetExpression + (voice.expression - voice.targetExpression) * rampDecay;
  // A filter's parameter ramp is stepped inside `process`, which a silent span never calls. Once a span is long
  // enough for the ramp to have finished (about 2 ms), snap it so the tail renders with the stated coefficients.
  if (voice.filter.enabled() && span >= static_cast<std::uint64_t>(0.010 * config_.sampleRate)) {
    voice.filter.snapSmoothing();
  }
}

bool SdspEngine::renderSample(Voice& voice, float* value) noexcept {
  const DecodedSample& sample = samples_[static_cast<std::size_t>(voice.sampleIndex)];
  if (sample.pcm.size() < 2) {
    voice.active = false;
    ++status_.notesEnded;
    return false;
  }
  if (voice.position < 0.0) voice.position = 0.0;
  // IT'S TWO-PHASE LOOP (the official driver's `GetLoopInformation`): while the key is held the SUSTAIN loop is
  // the region when the sample has one; on key-off the voice uses the NORMAL loop, or - with no normal loop -
  // stops looping and plays the rest of the sample. A sample with only a normal loop uses it in both phases.
  const bool useSustainLoop = sample.sustainLooped && !voice.loopReleased;
  const bool looping = useSustainLoop || sample.looping;
  const std::size_t loopStart = useSustainLoop ? sample.sustainStart : sample.loopStart;
  const std::size_t loopEnd = useSustainLoop ? sample.sustainEnd : sample.loopEnd;
  // A LOOPING SAMPLE PLAYS ITS ATTACK FIRST (measured 2026-11-14, the user's "the samples do sound like they
  // have no attacks" / "a lot of notes have silence before they play"). A looped source is a one-shot PREFIX
  // [0, loopStart) followed by the loop [loopStart, loopEnd). The old code wrapped the cursor to loopStart
  // whenever it was BELOW it, so every looped GC/Wii sample began at its loop point: the attack (and any pitch
  // motion recorded in it) was replaced by one frozen loop-point value until the cursor reached loopStart -
  // measured on kakariko.bms track 6, whose first note was silent for 0.25 s and then entered the loop. The
  // voice now runs the prefix and wraps only at loopEnd.
  const double end = looping ? static_cast<double>(loopEnd) : static_cast<double>(sample.pcm.size());
  if (voice.position >= end) {
    if (!looping) {
      voice.active = false;
      ++status_.notesEnded;
      return false;
    }
    const double start = static_cast<double>(loopStart);
    const double length = static_cast<double>(loopEnd - loopStart);
    if (length <= 0.0) {
      voice.active = false;
      ++status_.notesEnded;
      return false;
    }
    // WRAP AND KEEP RENDERING: the earlier version returned on the wrap frame before advancing the position, so a
    // looping voice stuck at the seam and fell silent while staying active — the looped-source assertion caught it.
    voice.position = start + std::fmod(voice.position - start, length);
    if (voice.position < start) voice.position = start;
    voice.loopWrapped = true;
  }
  const std::size_t index = static_cast<std::size_t>(voice.position);
  const double fraction = voice.position - static_cast<double>(index);
  // THE S-DSP'S 4-POINT GAUSSIAN RESAMPLER (docs/189 P3c-5), replacing the stated linear approximation. The four
  // most recent samples are (oldest, older, old, newest) = [i-2, i-1, i, i+1] - the chip applies the kernel to the
  // sample it is about to leave and the one arriving, with a one-sample group delay - read through the loop wrap
  // (or clamped at the ends of a one-shot / the sample's start). The phase is the fractional position;
  // SdspGaussian performs the hardware's exact per-term shifted arithmetic.
  const bool afterWrap = looping && voice.loopWrapped;
  const auto sampleAt = [&sample, looping, loopStart, loopEnd, afterWrap](std::ptrdiff_t at) -> double {
    if (sample.pcm.empty()) return 0.0;
    std::ptrdiff_t indexAt = at;
    if (looping) {
      const std::ptrdiff_t regionStart = static_cast<std::ptrdiff_t>(loopStart);
      const std::ptrdiff_t regionLength = static_cast<std::ptrdiff_t>(loopEnd - loopStart);
      if (regionLength <= 0) return static_cast<double>(sample.pcm[0]);
      if (indexAt >= static_cast<std::ptrdiff_t>(loopEnd)) {
        const std::ptrdiff_t offset = (indexAt - regionStart) % regionLength;
        indexAt = regionStart + (offset < 0 ? offset + regionLength : offset);
      } else if (indexAt < 0) {
        indexAt = 0;  // the resampler's two look-behind taps at the very start
      } else if (afterWrap && indexAt < regionStart) {
        // AFTER A WRAP the taps before the loop start are the loop region's END samples: the hardware jumps to
        // the loop start with the interpolator's history holding the samples it just decoded.
        indexAt += regionLength;
      }
    } else {
      indexAt = std::clamp<std::ptrdiff_t>(indexAt, 0, static_cast<std::ptrdiff_t>(sample.pcm.size()) - 1);
    }
    return static_cast<double>(sample.pcm[static_cast<std::size_t>(indexAt)]);
  };
  const std::ptrdiff_t at = static_cast<std::ptrdiff_t>(index);
  // Decoded BRR samples in `sample.pcm` are shifted << 1 into int16_t (`[-32768, 32767]`),
  // while `SdspGaussian::interpolate` models the 15-bit S-DSP ring buffer (`[-16384, 16383]`).
  const double interpolated = akseq::chip::snes::SdspGaussian::interpolate(
      0.5 * sampleAt(at - 2), 0.5 * sampleAt(at - 1), 0.5 * sampleAt(at), 0.5 * sampleAt(at + 1),
      fraction);
  *value = static_cast<float>(interpolated / 16384.0);
  return true;
}

void SdspEngine::render(float* left, float* right, std::size_t frames) noexcept {
  renderWithSend(left, right, nullptr, nullptr, frames);
}

void SdspEngine::renderWithSend(float* left, float* right, float* sendLeftOut, float* sendRightOut,
                                std::size_t frames) noexcept {
  if (left == nullptr || right == nullptr) return;
  const bool tapSend = sendLeftOut != nullptr && sendRightOut != nullptr;
  const std::uint8_t routing = echoRoutingMask_;
  // THE TRANSPORT'S REVERB BUTTONS, READ ONCE PER CALL (the Player reads its atomics once per render chunk,
  // player.cpp — a press lands on the next block, not the next frame). Solo forces the unit on for the block
  // and sounds the wet return only; bypass silences the unit so the tail freezes rather than sounding; with
  // neither, the unit keeps the plan's own FLG enable. Solo wins when both are held.
  const bool reverbSolo = reverbSoloed_.load(std::memory_order_relaxed);
  const bool reverbBypass = reverbBypassed_.load(std::memory_order_relaxed);
  echo_.setEnabled(echoConfigured_ && (reverbSolo || (!reverbBypass && planEchoEnabled_)));
  const bool isNinSpc =
      schedule_.sourceDriver == "ninspc" || schedule_.sourceDriver == "n-spc" ||
      schedule_.sourceDriver == "actraiser" ||
      schedule_.sourceDriver == "actraiser2" || schedule_.sourceDriver == "smw" ||
      schedule_.sourceDriver == "smas" || schedule_.sourceDriver == "alttp" ||
      schedule_.sourceDriver == "supermetroid";
  const bool isBsGameGlobal =
      schedule_.sourceDriver == "rd" || schedule_.sourceDriver == "ct";
  const bool isMmx2 = isCapcomSnesDriver(config_.targetDriver) ||
                      isCapcomSnesDriver(schedule_.sourceDriver);
  const bool sdspHardware = isSdspHardwareDriverId(config_.targetDriver) ||
                            isSdspHardwareDriverId(schedule_.sourceDriver);
  const double bsGameSongGain = isBsGameGlobal ? config_.songMasterGain : 1.0;
  // A LANE STEP IS NOT A GAIN STEP. The IT import bakes its volume envelope into a 0xA3 event on almost
  // every tick; assigning `voice.volume` directly made every one of those a discontinuity in the waveform,
  // which is the owner's "every note is clicky" on all channels. The live level now ramps to the lane's
  // target over about 2 ms, while a note's start value is already the target (no fade on attack).
  const double gainRampAlpha = 1.0 - std::exp(-1.0 / (0.002 * config_.sampleRate));

  for (std::size_t frame = 0; frame < frames; ++frame) {
    applyEvents(renderedFrames_);
    float dryLeft = 0.0f;
    float dryRight = 0.0f;
    float sendLeft = 0.0f;
    float sendRight = 0.0f;
    // THE SHARED NOISE CLOCK (docs/189 P3c-7): stepped on the host clock at 32 kHz, one generator for all voices.
    noiseClock_ += 32000.0 / config_.sampleRate;
    while (noiseClock_ >= 1.0) {
      noise_.step();
      noiseClock_ -= 1.0;
    }
    // THE EIGHT VOICE OUTPUTS OF THIS FRAME, for PMON's OUTX(x-1) input (documents: fullsnes "Pitch Modulation"):
    // voice v (PMON bit v) is pitched by voice v-1's output. Slots are processed in hardware voice order.
    // THE POOL IS NOT EIGHT VOICES (2026-11-15): the shared engine renders EVERY configured voice. The GC/Wii
    // renderer configures up to 320; the old `slot < outx.size()` cap rendered only the first eight, so at most
    // eight notes sounded at once - the user's "sequence corrupted" and the 9.4 dB density deficit against the
    // in-game capture. PMON's OUTX array stays eight entries (it is the S-DSP's signal path); the GC config sets no
    // PMON bits, and every other voice renders without it.
    std::array<float, 8> outx{};
    for (std::size_t slot = 0; slot < voices_.size(); ++slot) {
      Voice& voice = voices_[slot];
      if (!voice.active) continue;
      updateEnvelope(voice);
      if (!voice.active) continue;
      // PMON: Step' = (Step * ((OUTX(x-1) SAR 4) + 0x400)) SAR 10, with Step in the chip's 14-bit pitch domain.
      // The previous voice's OUTX is this frame's already-rendered output, as the hardware's signal path shows.
      double step = voice.step;
      if (slot > 0 && slot < outx.size() && (pitchModMask_ & (1u << slot)) != 0u) {
        const int outxPrev = static_cast<int>(std::clamp(outx[slot - 1], -1.0f, 1.0f) * 16384.0f);
        // SAR 4 on a signed value floors toward negative infinity, which is what an arithmetic shift does.
        const int shifted = outxPrev >= 0 ? (outxPrev >> 4) : -(((-outxPrev) + 15) >> 4);
        const int factor = std::clamp(shifted + 0x400, 0, 0x7FF);  // 0.00 .. 1.99
        // The S-DSP's 14-bit pitch register has unity at 0x1000, not 0x4000: P = step32k * 4096.
        // This branch scaled by 16384 and clamped at 0x3FFF, so every note above the sample's root
        // key (baseStep32k > 1) collapsed to root pitch whenever PMON was enabled.  That made
        // Continue Earned's PMON tracks play one tone at C5 instead of their written melody.
        const int pitchRegister = std::clamp(
            static_cast<int>(std::llround(voice.baseStep32k * 4096.0)), 0, 0x3FFF);
        const int modulated = (pitchRegister * factor) >> 10;
        step = (static_cast<double>(modulated) / 4096.0) * (32000.0 / config_.sampleRate);
      }
      // THE TRACK'S VIBRATO (the hub vibrato lane - the projected Lufia II LFO): the sounding voice's pitch
      // swings depth/2 cents either side of its base step at rate Hz, sine-shaped, phase continuous from the
      // lane point's frame. (The driver's own LFO waveform is a half-sine; shape 0 names that approximation.)
      voice.vibratoCents = 0.0;
      if (voice.track >= 0 && static_cast<std::size_t>(voice.track) < vibratoStates_.size()) {
        const VibratoState& vibrato = vibratoStates_[static_cast<std::size_t>(voice.track)];
        const std::uint64_t vibBase =
            vibrato.freeRunning ? vibrato.sinceFrame : std::max(vibrato.sinceFrame, voice.startFrame);
        const std::uint64_t vibStart =
            vibBase + static_cast<std::uint64_t>(std::llround(vibrato.delaySeconds * config_.sampleRate));
        if (vibrato.active && renderedFrames_ >= vibStart) {
          const double seconds =
              static_cast<double>(renderedFrames_ - vibStart) / static_cast<double>(config_.sampleRate);
          const double cyc = std::fmod(vibrato.rateHz * seconds, 1.0);
          double wave = 0.0;
          if (vibrato.shape == 1) {
            if (cyc < 0.25) {
              wave = 4.0 * cyc;
            } else if (cyc < 0.75) {
              wave = 2.0 - 4.0 * cyc;
            } else {
              wave = 4.0 * cyc - 4.0;
            }
          } else {
            wave = std::sin(2.0 * 3.14159265358979323846 * cyc);
          }
          const double fadeGain =
              vibrato.fadeSeconds > 1e-6 ? std::clamp(seconds / vibrato.fadeSeconds, 0.0, 1.0) : 1.0;
          const double swing = wave * (vibrato.depthCents * 0.5) * fadeGain;
          voice.vibratoCents = swing;
          step *= std::pow(2.0, swing / 1200.0);
        }
      }
      // THE INSTRUMENT'S OWN VIBRATO (docs/246 §246.2): the Rare compact families' ALInstrument oscillator.
      // Per voice and per note: a sine at `vibratoRateHz` (period = 259-vibRate frames at 60 Hz) whose
      // peak-to-peak swing is `vibratoDepthCents` cents, starting `vibratoDelaySeconds` after this note-on.
      // (The source's osc_update: sin(2*pi*count/period) * _depth2Cents(depth), applied as a pitch ratio.)
      voice.instrumentVibratoCents = 0.0;
      if (voice.instrumentVibratoRateHz > 0.0 && voice.instrumentVibratoDepthCents > 0.0) {
        const std::uint64_t instrumentStart =
            voice.startFrame + static_cast<std::uint64_t>(std::llround(
                                   std::max(0.0, voice.instrumentVibratoDelaySeconds) * config_.sampleRate));
        if (renderedFrames_ >= instrumentStart) {
          const double seconds =
              static_cast<double>(renderedFrames_ - instrumentStart) / static_cast<double>(config_.sampleRate);
          const double wave =
              std::sin(2.0 * 3.14159265358979323846 * voice.instrumentVibratoRateHz * seconds);
          const double swing = wave * (voice.instrumentVibratoDepthCents * 0.5);
          voice.instrumentVibratoCents = swing;
          step *= std::pow(2.0, swing / 1200.0);
        }
      }
      // THE TRACK'S PITCH-SLIDE DELTA (JAS/gc pitch bends; the hub slide lane the engine ignored before).
      if (voice.track >= 0 && static_cast<std::size_t>(voice.track) < trackPitchDelta_.size()) {
        step *= std::pow(2.0, trackPitchDelta_[static_cast<std::size_t>(voice.track)] / 12.0);
      }
      // Hardware MMX2 $0D64 (`AND #$F0`) and S-DSP 14-bit VxPITCH wrap (`P & 0x3FFF`) happen AFTER vibrato & slides.
      if (isMmx2) {
        const double step32k = step * (static_cast<double>(config_.sampleRate) / 32000.0);
        const std::uint32_t rawReg =
            step32k > 0.0 ? static_cast<std::uint32_t>(std::floor(step32k * 4096.0 + 1e-6)) : 0u;
        const std::uint16_t reg14 = static_cast<std::uint16_t>(rawReg & 0x3FF0u);
        step = (std::max(1.0, static_cast<double>(reg14)) / 4096.0) *
               (32000.0 / static_cast<double>(config_.sampleRate));
      }
      // THE S-DSP DECODES AT MOST ONE BRR GROUP (4 SOURCE SAMPLES) PER 32 kHz TICK.  PMON
      // multiplies the carrier's pitch by up to 1.99, so a high note plus a loud modulator can
      // otherwise exceed the 14-bit register's 4x-unity ceiling.  The hardware does not advance
      // past 4 samples/tick; clamp there on S-DSP hardware sessions only (software mixers keep
      // their own maxPitchStep).
      if (sdspHardware) {
        const double maxStep = 4.0 * (32000.0 / config_.sampleRate);
        if (step > maxStep) step = maxStep;
      }
      float value = 0.0f;
      if (!renderSample(voice, &value)) continue;
      // NON: the voice still keeps its BRR cursor running (so an End+Mute block still ends it, as the hardware note
      // says), but the sample going into the envelope is the shared noise generator's 15-bit level instead.
      if (slot < 32 && (noiseMask_ & (1u << slot)) != 0u) {
        value = static_cast<float>(noise_.level() / 16384.0);
      }
      // THE CUTOFF IS NOT RE-DERIVED PER SAMPLE, because the driver does not: `__n_cspRefreshFilter` recomputes
      // `filterPitch` only when a CC33/CC34/CC35 or bend arrives (the decomp's `n_cspctrl.c`), and the RSP holds
      // that coefficient table until the next one. A per-frame multiply here was MY invention and it also fought
      // the reference: `step / baseStep32k` is not a pure bend factor, so it drifted the corner and made the
      // filter nearly inaudible (measured -1.8 dB where the event-driven law gives -11 dB).
      // THE VOICE'S RESONANT LOW-PASS (2026-11-28): applied to the voice's own signal, BEFORE the envelope and
      // pan - where a source's per-voice filter sits (Conker's AL filter runs on the voice's mixer input). A
      // bypassed filter returns its input unchanged, so a family that drives none stays bit-identical.
      if (voice.filter.enabled()) value = voice.filter.process(value);
      voice.volume += (voice.targetVolume - voice.volume) * gainRampAlpha;
      voice.expression += (voice.targetExpression - voice.expression) * gainRampAlpha;
      // THE ARRANGEMENT MIXER'S FADER REPLACES THE TRACK LEVEL (Player::restoreTrackLevels / note-on path):
      // -1 leaves the song's own volume x expression in force; 0..127 replaces that combined track level.
      const int mixerGain = trackGainOverride(voice.track);
      const double trackLevel = mixerGain >= 0
                                    ? static_cast<double>(std::clamp(mixerGain, 0, 127)) / 127.0
                                    : voice.volume * voice.expression;
      const double chanGain = voice.gain * trackLevel;
      const double shapedGain = isNinSpc ? (chanGain * chanGain) : chanGain;
      double tremoloGain = 1.0;
      if (voice.track >= 0 && static_cast<std::size_t>(voice.track) < tremoloStates_.size()) {
        const TremoloState& tremolo = tremoloStates_[static_cast<std::size_t>(voice.track)];
        const std::uint64_t tremBase =
            tremolo.freeRunning ? tremolo.sinceFrame : std::max(tremolo.sinceFrame, voice.startFrame);
        if (tremolo.active && renderedFrames_ >= tremBase) {
          const double seconds = static_cast<double>(renderedFrames_ - tremBase) /
                                 static_cast<double>(config_.sampleRate);
          if (tremolo.shape == 1) {
            const double cyc = std::fmod(tremolo.rateHz * seconds, 1.0);
            const double tri = cyc < 0.5 ? (2.0 * cyc) : (2.0 * (1.0 - cyc));
            tremoloGain = std::pow(10.0, -tremolo.depthDb * tri / 20.0);
          } else {
            const double wave = std::sin(2.0 * 3.14159265358979323846 * tremolo.rateHz * seconds);
            tremoloGain = std::pow(10.0, -tremolo.depthDb * (1.0 - wave) * 0.5 / 20.0);
          }
        }
      }
      const float level = static_cast<float>(voice.envelope * shapedGain * tremoloGain * bsGameSongGain);
      // PMON reads the voice's envelope-stage output BEFORE VxVOL/EXPRESSION.  That is why a
      // modulator can be inaudible (S92 mute sets its volume to zero) and still pitch-modulate the
      // next voice (S05 on that carrier).  Feeding the post-volume `level` here silenced the
      // modulation whenever the modulator was muted — the 12 Continue Earned failure.
      if (slot < outx.size()) outx[slot] = static_cast<float>(value * voice.envelope * bsGameSongGain);
      const int mixerPan = trackPanOverride(voice.track);
      const double mixerPanNorm = mixerPan >= 0
                                      ? (static_cast<double>(std::clamp(mixerPan, 0, 127)) - 64.0) / 64.0
                                      : voice.pan;
      double panLeft = voice.panLeft;
      double panRight = voice.panRight;
      if (mixerPan >= 0) {
        sdspPanGains(mixerPanNorm, schedule_.sourceDriver, &panLeft, &panRight);
      }
      if (voice.track >= 0 && static_cast<std::size_t>(voice.track) < panLfoStates_.size()) {
        const PanLfoState& panLfo = panLfoStates_[static_cast<std::size_t>(voice.track)];
        if (panLfo.active && renderedFrames_ >= panLfo.sinceFrame) {
          const double seconds =
              static_cast<double>(renderedFrames_ - panLfo.sinceFrame) / static_cast<double>(config_.sampleRate);
          double panWave = 0.0;
          const LfoForm* panForm = lfoForm(static_cast<unsigned>(panLfo.shape));
          if (panForm != nullptr && panForm->count > 3 && panForm->count - 3 > panForm->loopStart) {
            const double loopLength = static_cast<double>(panForm->count - 3 - panForm->loopStart);
            const double phase = std::min(seconds * panLfo.rateHz * loopLength, 4.0e9);
            panWave = static_cast<double>(panForm->value(static_cast<std::uint32_t>(phase))) / 32768.0;
          } else {
            panWave = std::sin(2.0 * 3.14159265358979323846 * panLfo.rateHz * seconds);
          }
          sdspPanGains(mixerPanNorm + panLfo.depth * panWave, schedule_.sourceDriver, &panLeft, &panRight);
        }
      }
      const float leftValue = value * level * static_cast<float>(panLeft);
      const float rightValue = value * level * static_cast<float>(panRight);
      // THE GAME'S EQUAL-POWER SEND (`libultrare/audio/env.c`): the envmixer does NOT crossfade linearly -
      //     e->dryamt = eqpower[fxMix];
      //     e->wetamt = eqpower[EQPOWER_LENGTH - fxMix - 1];      // = eqpower[127 - fxMix]
      // with `eqpower[i] = round(32767 * cos(i * pi / 254))` (the table's own first entries are 32767, 32764,
      // 32757, 32744, 32727, 32704, which is that curve exactly). Our `dry = 1 - send, wet = send` was both too
      // quiet and the wrong shape: at fx = 70 the game sends 0.71 dry and 0.87 wet, where we sent 0.45 and 0.55 -
      // measured, our full mix came out BELOW the dry-only mix (RMS 1854 vs 1861) and the wet alone was -24 dB
      // under the dry, which is the user's "there's no release on them" (2026-11-28).
      float dryLeftValue = leftValue;
      float dryRightValue = rightValue;
      double sendGain = 1.0;
      if (config_.auxSendCrossfade && config_.weightedAuxSend) {
        const double fxValue = voice.reverbSend > 0.0 ? std::clamp(voice.reverbSend, 0.0, 1.0)
                                                      : std::clamp(config_.auxStandInSend, 0.0, 1.0);
        const int fx = std::clamp(static_cast<int>(std::lround(fxValue * 127.0)), 0, 127);
        const double dryGain = std::cos(static_cast<double>(fx) * 3.14159265358979323846 / 254.0);
        sendGain = std::cos(static_cast<double>(127 - fx) * 3.14159265358979323846 / 254.0);
        dryLeftValue = static_cast<float>(leftValue * dryGain);
        dryRightValue = static_cast<float>(rightValue * dryGain);
      }
      dryLeft += dryLeftValue;
      dryRight += dryRightValue;
      const int echoChannel = voice.track >= 0 ? voice.track : static_cast<int>(slot);
      const bool trackEchoOn =
          echoConfigured_ && echoChannel >= 0 && echoChannel < 8 &&
          (trackEchoLane_[static_cast<std::size_t>(echoChannel)] != 0
               ? trackEchoSend_[static_cast<std::size_t>(echoChannel)] != 0
               : ((routing >> static_cast<unsigned>(echoChannel)) & 1u) != 0u);
      if (tapSend || trackEchoOn) {
        // The echo send is tapped from the voice sum BEFORE the main volume (the hardware's order, docs/175 WP-G).
        // The GameCube/Wii AUX bus weights each voice by its track's source send; every other target sends 1.0.
        const double sendWeight =
            config_.weightedAuxSend
                ? (voice.reverbSend > 0.0 ? std::clamp(voice.reverbSend, 0.0, 1.0)
                                          : std::clamp(config_.auxStandInSend, 0.0, 1.0))
                : 1.0;
        // THE SEND CARRIES THE GAME'S `wetamt` when the bus is the crossfading AL aux bus (Conker/GoldenEye); the
        // plain weighted send keeps its own weight for the families that describe a send depth instead.
        const double tapWeight =
            (config_.auxSendCrossfade && config_.weightedAuxSend) ? sendGain : sendWeight;
        sendLeft += leftValue * static_cast<float>(tapWeight);
        sendRight += rightValue * static_cast<float>(tapWeight);
      }
      voice.position += step;
    }
    if (tapSend) {
      sendLeftOut[frame] = sendLeft;
      sendRightOut[frame] = sendRight;
    }
    // THE OUTPUT STAGE (docs/189 P3c-3): the voice sum passes the main-volume gain (the engine's MVOL stand-in)
    // and the S-DSP's output SATURATES at full scale; the echo return is added after the main volume, as the
    // hardware does, and the summed output clips. Without this the real eight-voice SMRPG plan peaked at 3.79.
    const float mainVolLeft = static_cast<float>(config_.useStereoMasterVolume ? config_.masterVolumeLeft : config_.masterVolume);
    const float mainVolRight = static_cast<float>(config_.useStereoMasterVolume ? config_.masterVolumeRight : config_.masterVolume);
    float outLeft = dryLeft * static_cast<float>(dryGain_) * mainVolLeft;
    float outRight = dryRight * static_cast<float>(dryGain_) * mainVolRight;
    if (echoConfigured_) {
      float wetLeft = 0.0f;
      float wetRight = 0.0f;
      echo_.process(sendLeft, sendRight, &wetLeft, &wetRight);
      echoWetEnergy_ += static_cast<double>(std::abs(wetLeft)) + static_cast<double>(std::abs(wetRight));
      // SOLO IS THE WET ONLY (the Player's mix law, `soloed ? wetL : dryL*dryGain + wetL`): the dry voices
      // are muted for as long as the button is held, so the user hears exactly the song's echo return.
      // Bypass hears only the dry, because the unit was disabled for this block above.
      if (reverbSolo) {
        outLeft = wetLeft;
        outRight = wetRight;
      } else {
        outLeft += wetLeft;
        outRight += wetRight;
      }
    }
    left[frame] += std::clamp(outLeft, -1.0f, 1.0f);
    right[frame] += std::clamp(outRight, -1.0f, 1.0f);
    ++renderedFrames_;
  }
  std::size_t active = 0;
  for (const Voice& voice : voices_) {
    if (voice.active) ++active;
  }
  status_.activeVoices = active;
}

}  // namespace akseq::play

// Akao Sequencer — the shared S-DSP material builder lives here rather than in a new translation unit so the change does
// not depend on the shared CMakeLists (another agent's in-flight entries are in that file). See spc_material.h.
#include "akseq/play/spc_material.h"

#include <optional>

namespace akseq::play {

namespace {

bool isBsGameAram(std::span<const std::uint8_t> aram) noexcept {
  // BSGAME's 60-byte command-length table at ARAM $1864 (verified 24/24 in RDSNES, 0 across CT/FF4/FF5/FF6/SD2/SD3).
  static constexpr std::array<std::uint8_t, 60> kBsGameCmdLengths = {
      1, 2, 1, 2, 2, 3, 0, 3, 0, 2, 0, 1, 0, 0, 0, 0, 0, 0, 1, 0, 0, 1, 1, 1, 1, 1, 1, 1, 1, 0,
      1, 0, 0, 0, 0, 0, 1, 1, 1, 1, 0, 0, 0, 0, 1, 2, 1, 2, 1, 3, 2, 1, 1, 1, 3, 0, 0, 1, 0, 0};
  if (aram.size() < 0x1864 + kBsGameCmdLengths.size()) return false;
  for (std::size_t i = 0; i < kBsGameCmdLengths.size(); ++i) {
    if (aram[0x1864 + i] != kBsGameCmdLengths[i]) return false;
  }
  return true;
}

}  // namespace

SpcSdspMaterial buildSpcSdspMaterial(std::span<const std::uint8_t> aram, int directoryPage,
                                     const AkaoBank* bank,
                                     std::span<const std::uint8_t> dspRegisters) {
  SpcSdspMaterial material;
  if (dspRegisters.size() > 0x2D) {
    material.pitchModulationMask = static_cast<std::uint8_t>(dspRegisters[0x2D] & 0xFE);
  }
  if (dspRegisters.size() > 0x3D) material.noiseMask = dspRegisters[0x3D];
  if (dspRegisters.size() > 0x6C) material.noiseRate = static_cast<int>(dspRegisters[0x6C] & 0x1F);
  if (dspRegisters.size() > 0x1C && (dspRegisters[0x0C] != 0 || dspRegisters[0x1C] != 0)) {
    material.hasMasterVolume = true;
    int mvolL = static_cast<int>(static_cast<std::int8_t>(dspRegisters[0x0C]));
    int mvolR = static_cast<int>(static_cast<std::int8_t>(dspRegisters[0x1C]));
    if (((mvolL < 0 && mvolR > 0) || (mvolL > 0 && mvolR < 0)) && std::abs(mvolL) != std::abs(mvolR)) {
      const double avgMag = 0.5 * (static_cast<double>(std::abs(mvolL)) + static_cast<double>(std::abs(mvolR)));
      material.masterVolumeLeft = (mvolL < 0 ? -avgMag : avgMag) / 127.0;
      material.masterVolumeRight = (mvolR < 0 ? -avgMag : avgMag) / 127.0;
    } else {
      material.masterVolumeLeft = static_cast<double>(mvolL) / 127.0;
      material.masterVolumeRight = static_cast<double>(mvolR) / 127.0;
    }
  }
  if (isBsGameAram(aram)) {
    // BSGAME ($0CAC: MOV A,$90 -> $4D; $0A8C: MUL $A9, with fade target at $F167 when captured at 0).
    const std::uint8_t masterByte = aram[0x90] != 0 ? aram[0x90] : aram[0x4D];
    const std::uint8_t fadeTarget = (aram.size() > 0xF167 && aram[0xF167] != 0) ? aram[0xF167] : 255u;
    const std::uint8_t fadeByte = aram[0xA9] != 0 ? aram[0xA9] : fadeTarget;
    if (masterByte != 0) {
      material.songMasterGain =
          (static_cast<double>(masterByte) / 255.0) * (static_cast<double>(fadeByte) / 255.0);
    }
  } else if (aram.size() > 0x4D && aram[0x4D] != 0) {
    material.songMasterGain = static_cast<double>(aram[0x4D]) / 255.0;
  }
  material.rows = (bank != nullptr && !bank->articulations.empty()) ? bank->articulations.size() : 256u;
  material.samples.resize(material.rows);
  for (std::size_t row = 0; row < material.rows; ++row) {
    std::optional<SdspSampleSource> source;
    bool namedSlot = false;
    if (bank != nullptr && !bank->articulations.empty()) {
      const AkaoArticulation& articulation = bank->articulations[row];
      if (articulation.sourceDirSlot != 0xFFFF) {
        namedSlot = true;
        source = sdspSampleFromAram(aram, directoryPage, static_cast<int>(articulation.sourceDirSlot));
      }
    }
    if (!source && !namedSlot && row < 256) {
      // THE LEGACY ORDINAL applies ONLY to a row that NAMES NO SLOT (the Suzuki/N-SPC builds, whose rows are
      // program order and whose own number IS the DIR entry it means).
      //
      // A ROW THAT NAMES A SLOT AND FAILED TO DECODE MUST STAY EMPTY (measured 2026-11-15, the SMRPG drum
      // report). The fallback used to fire there too, so a row whose named DIR entry is undecodable silently
      // sounded whatever sample occupied the row's ORDINAL: for a drum row that is an arbitrary melodic or wave
      // sample at the drum's key - a pitched, buzzy hit with NO counter saying a sample was missing, which is
      // the exact shape of the user's "a ton of sawtooth waves instead of drums". The corpus measurement says
      // the path is latent, not active, on SMRPG (2506 named rows across 103 snapshots, named-failed 0,
      // ordinal-rescued 0 - scratch/smrpg/kit_probe.exe), so this change is a guard against the wrong sample,
      // not the cause of the reported symptom; it keeps the rule this file states (a row that cannot be
      // resolved is COUNTED missing, never guessed) and makes it true.
      source = sdspSampleFromAram(aram, directoryPage, static_cast<int>(row));
    }
    if (source.has_value()) {
      material.samples[row] = *source;
      ++material.resolved;
    }
  }
  return material;
}

}  // namespace akseq::play
