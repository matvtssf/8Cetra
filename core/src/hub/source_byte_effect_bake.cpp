// Akao Sequencer — the same-driver effect bake (docs/158 Phase 2, docs/159 §159.3.2).
//
// See the header for the contract. Read this implementation as three reconciliation rules:
//   1. a volume/pan lane the hub no longer has loses the native commands that created it (per-track only -
//      the master volume commands are song-level and stay);
//   2. a track whose reverb-send lane is gone loses its EON routing bit, and the stream's `EchoOn` operands
//      follow the mask so the bridge/writer cannot put the old route back;
//   3. the hub's echo-enable state follows the captured registers' enable flag.
// Everything else (notes, instruments, the typed lanes the hub does not project yet) is left exactly as it is;
// the test pins that an unedited projection bakes to zero changes.

#include "akseq/hub/source_byte_effect_bake.h"

#include "akseq/codec/akao/akao_seq.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace akseq::hub {
namespace {

using codec::akao::Category;
using codec::akao::Sequence;
using codec::akao::SourceDriver;
using codec::akao::Track;

constexpr std::array<std::string_view, 3> kVolumeMnemonics = {"Volume", "VolumeFade", "VolumeRel"};
constexpr std::array<std::string_view, 5> kPanMnemonics = {"Pan", "PanFade", "PanLfoOn", "PanLfoOff",
                                                           "PanLfoRestart"};

bool isOneOf(std::string_view mnemonic, const std::array<std::string_view, 3>& values) {
  return std::find(values.begin(), values.end(), mnemonic) != values.end();
}

bool isOneOf(std::string_view mnemonic, const std::array<std::string_view, 5>& values) {
  return std::find(values.begin(), values.end(), mnemonic) != values.end();
}

std::string_view mnemonicOf(const codec::akao::Event& event) noexcept {
  return event.mnemonic != nullptr ? std::string_view(event.mnemonic) : std::string_view();
}

bool hasParam(const HubTrack& track, HubLevelParam param) {
  for (const HubControlPoint& control : track.controls) {
    if (control.param == param) return true;
  }
  return false;
}

// The final state of a reverb-send lane. The bake only acts on the DELETION direction (desired off); a lane
// asking for a route the sequence does not have needs command insertion, which this increment names as not
// implemented rather than faking.
bool finalReverbSend(const HubTrack& track) {
  bool value = false;
  for (const HubControlPoint& control : track.controls) {
    if (control.param == HubLevelParam::ReverbSend) value = control.value > 0.5;
  }
  return value;
}

}  // namespace

namespace {
EffectBakeResult bakeImpl(Sequence& sequence, const HubScore& score, const HubScore* base) {
  EffectBakeResult result;
  const SourceDriver driver = sequence.driver;
  if (driver != SourceDriver::NinSnes && driver != SourceDriver::SuzukiSnes) {
    result.detail = "REFUSED: the effect bake covers N-SPC and Suzuki source-byte documents only (driver id " +
                    std::to_string(static_cast<int>(driver)) + ")";
    return result;
  }
  if (sequence.tracks.size() != score.tracks.size()) {
    result.detail = "REFUSED: the sequence has " + std::to_string(sequence.tracks.size()) +
                    " track(s) but the hub score has " + std::to_string(score.tracks.size()) +
                    "; the hub state is not a projection of this document";
    return result;
  }
  if (base != nullptr && base->tracks.size() != score.tracks.size()) {
    result.detail = "REFUSED: the base projection has " + std::to_string(base->tracks.size()) +
                    " track(s) but the edited hub score has " + std::to_string(score.tracks.size());
    return result;
  }

  std::uint8_t routingMask = sequence.snesEcho.routingMask;
  const std::uint8_t routingBefore = routingMask;

  for (std::size_t trackIndex = 0; trackIndex < sequence.tracks.size(); ++trackIndex) {
    Track& track = sequence.tracks[trackIndex];
    const HubTrack& hubTrack = score.tracks[trackIndex];
    ++result.tracksReconciled;

    // ---- rule 1: volume / pan lanes the EDIT deleted (with a base), or the hub lacks (without one) --------
    const HubTrack& baseTrack = base != nullptr ? (*base).tracks[trackIndex] : hubTrack;
    const bool volumeDeleted = base == nullptr
                                   ? !hasParam(hubTrack, HubLevelParam::Volume)
                                   : (hasParam(baseTrack, HubLevelParam::Volume) && !hasParam(hubTrack, HubLevelParam::Volume));
    const bool panDeleted = base == nullptr
                                ? !hasParam(hubTrack, HubLevelParam::Pan)
                                : (hasParam(baseTrack, HubLevelParam::Pan) && !hasParam(hubTrack, HubLevelParam::Pan));
    if (volumeDeleted) {
      const std::size_t before = track.events.size();
      track.events.erase(std::remove_if(track.events.begin(), track.events.end(),
                                        [](const codec::akao::Event& event) {
                                          return event.category == Category::Control &&
                                                 isOneOf(mnemonicOf(event), kVolumeMnemonics);
                                        }),
                         track.events.end());
      result.removedEvents += before - track.events.size();
    }
    if (panDeleted) {
      const std::size_t before = track.events.size();
      track.events.erase(std::remove_if(track.events.begin(), track.events.end(),
                                        [](const codec::akao::Event& event) {
                                          return event.category == Category::Control &&
                                                 isOneOf(mnemonicOf(event), kPanMnemonics);
                                        }),
                         track.events.end());
      result.removedEvents += before - track.events.size();
    }

    // ---- rule 2: a reverb-send lane the EDIT deleted loses the track's EON bit ------------------------
    const bool reverbDeleted = base == nullptr
                                   ? !finalReverbSend(hubTrack)
                                   : (finalReverbSend(baseTrack) && !finalReverbSend(hubTrack));
    if (trackIndex < 8 && reverbDeleted) {
      const std::uint8_t bit = static_cast<std::uint8_t>(1u << trackIndex);
      if ((routingMask & bit) != 0) {
        routingMask = static_cast<std::uint8_t>(routingMask & ~bit);
        result.echoChanged = true;
      }
    }
  }

  // ---- rule 2 (continued): the stream's EchoOn operands follow the mask -----------------------------
  for (std::size_t trackIndex = 0; trackIndex < sequence.tracks.size(); ++trackIndex) {
    for (codec::akao::Event& event : sequence.tracks[trackIndex].events) {
      if (event.category != Category::Control || mnemonicOf(event) != "EchoOn") continue;
      if (event.operandBytes < 1) continue;  // a no-operand enable (Suzuki) reads the captured registers
      if (event.raw[0] == routingMask) continue;
      event.raw[0] = routingMask;
      event.operand = routingMask;
      ++result.rewrittenEvents;
      result.echoChanged = true;
    }
  }
  if (sequence.snesEcho.present) sequence.snesEcho.routingMask = routingMask;
  if (routingMask != routingBefore && !sequence.snesEcho.present) {
    result.detail = "the routing mask moved but the model carries no captured S-DSP registers to hold it";
  }

  // ---- rule 3: the hub's echo enable follows the captured registers, but only an EDIT may move it -----
  const bool hubEchoEnabled = score.echo.has_value() && score.echo->enabled;
  if (sequence.snesEcho.present) {
    const bool enableEdited = base == nullptr
                                  ? sequence.snesEcho.enabled != hubEchoEnabled
                                  : ((base->echo.has_value() && base->echo->enabled) != hubEchoEnabled);
    if (enableEdited && sequence.snesEcho.enabled != hubEchoEnabled) {
      sequence.snesEcho.enabled = hubEchoEnabled;
      result.echoChanged = true;
    }
  }

  if (result.removedEvents == 0 && result.rewrittenEvents == 0 && !result.echoChanged) {
    result.detail = "no native effect change was needed: the sequence already agrees with the hub state";
  } else {
    result.detail = "baked the hub effect state into the source-byte document: " +
                    std::to_string(result.removedEvents) + " event(s) removed, " +
                    std::to_string(result.rewrittenEvents) + " command(s) rewritten, echo " +
                    (result.echoChanged ? "changed" : "unchanged");
  }
  result.ok = true;
  return result;
}

}  // namespace

EffectBakeResult bakeSourceByteEffects(Sequence& sequence, const HubScore& score) {
  return bakeImpl(sequence, score, nullptr);
}

EffectBakeResult bakeSourceByteEffects(Sequence& sequence, const HubScore& score, const HubScore& projectedBase) {
  return bakeImpl(sequence, score, &projectedBase);
}

}  // namespace akseq::hub
