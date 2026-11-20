// Akao Sequencer — effect-tab editing for source-byte documents (docs/158; see the header for the ruling).

#include "akseq/edit/source_effects.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace akseq::edit {
namespace {

using codec::akao::Category;
using codec::akao::Event;
using codec::akao::Sequence;
using codec::akao::SourceDriver;
using codec::akao::Track;

bool isSourceDriver(SourceDriver driver) noexcept {
  return driver == SourceDriver::NinSnes || driver == SourceDriver::SuzukiSnes;
}

std::string_view mnemonicOf(const Event& event) noexcept {
  return event.mnemonic != nullptr ? std::string_view(event.mnemonic) : std::string_view();
}


// THE DELETE FAMILY MUST BE THE LANE'S IN-USE FAMILY, byte for byte. `deriveNinSpcLanes` sets the Volume tab's
// `inUse` from Volume, VolumeFade, MasterVolume and MasterVolumeFade; this list used to omit the two master
// commands, so a track whose volume came from master-volume commands kept its tab no matter how often it was
// deleted. The same rule applies to every family below.
constexpr std::array<std::string_view, 5> kVolumeCommands = {"Volume", "VolumeFade", "VolumeRel",
                                                             "MasterVolume", "MasterVolumeFade"};
constexpr std::array<std::string_view, 5> kPanCommands = {"Pan", "PanFade", "PanLfoOn", "PanLfoOff",
                                                          "PanLfoRestart"};
constexpr std::array<std::string_view, 4> kVibratoCommands = {"VibratoOn", "VibratoOff", "VibratoFade",
                                                              "VibratoOnDelay"};
constexpr std::array<std::string_view, 2> kTremoloCommands = {"TremoloOn", "TremoloOff"};
constexpr std::array<std::string_view, 4> kPitchCommands = {"PitchSlide", "PitchEnvelopeTo",
                                                            "PitchEnvelopeFrom", "PitchEnvelopeOff"};

template <std::size_t N>
bool inFamily(std::string_view mnemonic, const std::array<std::string_view, N>& family) noexcept {
  return std::find(family.begin(), family.end(), mnemonic) != family.end();
}

bool isEchoCommand(std::string_view mnemonic) noexcept {
  return mnemonic == "EchoOn" || mnemonic == "EchoOff" || mnemonic == "EchoVolumeFade";
}

// The stream's echo-on commands carry the EON mask as their first operand in the N-SPC dialects; the Suzuki
// enable has no operand (the captured registers are the routing). Rewriting the operand keeps the bridge/writer
// from re-applying a stale route after a tab edit.
void rewriteEchoMask(Sequence& sequence, std::uint8_t mask) {
  for (Track& track : sequence.tracks) {
    for (Event& event : track.events) {
      if (event.category != Category::Control || mnemonicOf(event) != "EchoOn") continue;
      if (event.operandBytes < 1 || event.raw[0] == mask) continue;
      event.raw[0] = mask;
      event.operand = mask;
    }
  }
}

// Insert at absolute tick and remap branch-target indices for the shifted positions. Returns the index the
// command landed at, so an insert-with-value caller can write its operand in the same gesture.
std::size_t insertCommand(Track& track, Event event) {
  std::size_t position = track.events.size();
  for (std::size_t i = 0; i < track.events.size(); ++i) {
    if (track.events[i].tick > event.tick) {
      position = i;
      break;
    }
  }
  for (Event& other : track.events) {
    if (other.category != Category::Loop && other.category != Category::Jump) continue;
    if (other.target >= position) other.target += 1;
  }
  track.events.insert(track.events.begin() + static_cast<std::ptrdiff_t>(position), event);
  return position;
}

std::uint8_t volumeOpcode(const Sequence& sequence) noexcept {
  if (sequence.driver == SourceDriver::SuzukiSnes) return 0xE2;
  return ninSpcDialectOf(sequence) == NinSpcDialect::Earlier ? 0xE7 : 0xED;
}

std::uint8_t panOpcode(const Sequence& sequence) noexcept {
  if (sequence.driver == SourceDriver::SuzukiSnes) return 0xE7;
  return ninSpcDialectOf(sequence) == NinSpcDialect::Earlier ? 0xDB : 0xE1;
}

// A helper command of the same family from ANY track of the song: the added effect then carries the song's own
// measured operands (rate/depth/slide target) instead of a value this layer would have to invent.
template <std::size_t N>
const Event* findTemplate(const Sequence& sequence, const std::array<std::string_view, N>& family) {
  for (const Track& track : sequence.tracks) {
    for (const Event& event : track.events) {
      if (event.category != Category::Control) continue;
      if (inFamily(mnemonicOf(event), family)) return &event;
    }
  }
  return nullptr;
}

std::string driverRefusal(SourceDriver driver) {
  return "this document's driver (id " + std::to_string(static_cast<int>(driver)) +
         ") has no wired effect-command table yet; the N-SPC and Suzuki dialects are the ones that are";
}

}  // namespace

SourceEffectResult deleteSourceEffect(Sequence& sequence, std::size_t trackIndex, EffectKind kind) {
  SourceEffectResult result;
  if (!isSourceDriver(sequence.driver)) {
    result.detail = driverRefusal(sequence.driver);
    return result;
  }
  if (trackIndex >= sequence.tracks.size()) {
    result.detail = "the track is out of range";
    return result;
  }
  Track& track = sequence.tracks[trackIndex];

  if (kind == EffectKind::ReverbDepth) {
    if (trackIndex >= 8) {
      result.detail = "the S-DSP echo routing mask names only the first eight voices";
      return result;
    }
    const std::uint8_t bit = static_cast<std::uint8_t>(1u << trackIndex);
    if (sequence.snesEcho.present && (sequence.snesEcho.routingMask & bit) != 0) {
      sequence.snesEcho.routingMask = static_cast<std::uint8_t>(sequence.snesEcho.routingMask & ~bit);
      rewriteEchoMask(sequence, sequence.snesEcho.routingMask);
      result.echoChanged = true;
      result.okValue = true;
      result.detail = "the track's echo routing bit is cleared and the stream's EchoOn operand follows";
      return result;
    }
    result.okValue = true;
    result.detail = "the track already sends nothing to the echo";
    return result;
  }

  const auto removeFamily = [&track](const auto& family) {
    const std::size_t before = track.events.size();
    track.events.erase(std::remove_if(track.events.begin(), track.events.end(),
                                      [&family](const Event& event) {
                                        return event.category == Category::Control &&
                                               inFamily(mnemonicOf(event), family);
                                      }),
                       track.events.end());
    return before - track.events.size();
  };

  switch (kind) {
    case EffectKind::Volume: result.removedEvents = removeFamily(kVolumeCommands); break;
    case EffectKind::Pan: result.removedEvents = removeFamily(kPanCommands); break;
    case EffectKind::VibratoDepth: result.removedEvents = removeFamily(kVibratoCommands); break;
    case EffectKind::TremoloDepth: result.removedEvents = removeFamily(kTremoloCommands); break;
    case EffectKind::PitchWheel: result.removedEvents = removeFamily(kPitchCommands); break;
    default:
      result.detail = "that effect tab has no source-dialect command this path can remove";
      return result;
  }
  result.okValue = true;
  result.detail = result.removedEvents == 0
                      ? std::string("the track has no command for this effect")
                      : std::to_string(result.removedEvents) + " effect command(s) removed";
  return result;
}

SourceEffectResult addSourceEffect(Sequence& sequence, std::size_t trackIndex, EffectKind kind,
                                   std::int32_t tick) {
  SourceEffectResult result;
  if (!isSourceDriver(sequence.driver)) {
    result.detail = driverRefusal(sequence.driver);
    return result;
  }
  if (trackIndex >= sequence.tracks.size()) {
    result.detail = "the track is out of range";
    return result;
  }
  Track& track = sequence.tracks[trackIndex];
  const std::int32_t at = std::max<std::int32_t>(0, tick);

  if (kind == EffectKind::ReverbDepth) {
    if (trackIndex >= 8) {
      result.detail = "the S-DSP echo routing mask names only the first eight voices";
      return result;
    }
    if (!sequence.snesEcho.present) {
      result.detail = "the model carries no captured S-DSP echo registers to route a voice to";
      return result;
    }
    sequence.snesEcho.enabled = true;
    sequence.snesEcho.routingMask =
        static_cast<std::uint8_t>(sequence.snesEcho.routingMask | (1u << trackIndex));
    rewriteEchoMask(sequence, sequence.snesEcho.routingMask);
    result.echoChanged = true;
    result.okValue = true;
    result.detail = "the track is routed to the echo and the EchoOn operand follows";
    return result;
  }

  if (kind == EffectKind::Volume || kind == EffectKind::Pan) {
    const bool volume = kind == EffectKind::Volume;
    Event event;
    event.category = Category::Control;
    event.tick = at;
    event.offset = 0;  // synthesized; the writer re-emits by opcode/operand
    if (volume) {
      const Event* templateEvent = findTemplate(sequence, kVolumeCommands);
      event.opcode = templateEvent != nullptr && templateEvent->operandBytes >= 1
                         ? templateEvent->opcode
                         : volumeOpcode(sequence);
      event.mnemonic = "Volume";
      event.operandBytes = 1;
      event.raw = {0xFF, 0, 0};
      event.operand = 0xFF;
      event.signedOperand = -1;
    } else {
      const Event* templateEvent = findTemplate(sequence, kPanCommands);
      event.opcode = templateEvent != nullptr && templateEvent->operandBytes >= 1 ? templateEvent->opcode
                                                                                   : panOpcode(sequence);
      event.mnemonic = "Pan";
      event.operandBytes = 1;
      event.raw = {64, 0, 0};
      event.operand = 64;
    }
    result.insertedIndex = insertCommand(track, event);
    result.okValue = true;
    result.detail = std::string(volume ? "a volume command was added" : "a centre-pan command was added");
    return result;
  }

  const Event* templateEvent = nullptr;
  const char* what = "";
  if (kind == EffectKind::VibratoDepth) {
    templateEvent = findTemplate(sequence, kVibratoCommands);
    what = "vibrato";
  } else if (kind == EffectKind::TremoloDepth) {
    templateEvent = findTemplate(sequence, kTremoloCommands);
    what = "tremolo";
  } else if (kind == EffectKind::PitchWheel) {
    templateEvent = findTemplate(sequence, kPitchCommands);
    what = "pitch slide";
  } else {
    result.detail = "that effect tab has no source-dialect command this path can add";
    return result;
  }
  if (templateEvent == nullptr) {
    result.detail = std::string("this song never uses ") + what +
                    ", so there is no measured command to base one on yet";
    return result;
  }
  Event event = *templateEvent;
  event.tick = at;
  event.offset = 0;
  result.insertedIndex = insertCommand(track, event);
  result.okValue = true;
  result.detail = std::string("a ") + what + " command was added from the song's own measured vocabulary";
  return result;
}

}  // namespace akseq::edit
