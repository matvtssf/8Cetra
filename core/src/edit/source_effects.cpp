// Akao Sequencer — effect-tab editing for source-byte documents (docs/158; see the header for the ruling).

#include "akseq/edit/source_effects.h"

#include "akseq/edit/source_notes.h"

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
  return driver == SourceDriver::NinSnes || driver == SourceDriver::SuzukiSnes ||
         driver == SourceDriver::LufiaSnes || driver == SourceDriver::CapcomSnes ||
         driver == SourceDriver::KonamiSnes ||
         driver == SourceDriver::Nes;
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
  event.offset = nextSyntheticEventOffset(track);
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

  if (sequence.driver == SourceDriver::Nes) {
    if (kind == EffectKind::Volume) {
      const std::size_t before = track.events.size();
      track.events.erase(std::remove_if(track.events.begin(), track.events.end(),
                                        [](const Event& event) {
                                          return event.category == Category::Control &&
                                                 mnemonicOf(event) == "Volume";
                                        }),
                         track.events.end());
      result.removedEvents = before - track.events.size();
      result.okValue = true;
      result.detail = result.removedEvents == 0
                          ? std::string("the track has no NES volume command")
                          : std::to_string(result.removedEvents) + " NES volume command(s) removed";
      return result;
    }
    if (kind == EffectKind::Pan) {
      result.detail = "the NES 2A03 has no per-channel pan command: its mixer is mono";
      return result;
    }
  }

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

  // The two newer SNES tables key their commands by mnemonic too, but with their own names: Lufia `$F1`/`$F2`
  // are decoded as "vol"/"pan", and Capcom's `$07`/`$18` as "Volume"/"Pan". The delete must match the same
  // family the rack's in-use test reads, or the tab stays after the delete.
  const bool lufia = sequence.driver == SourceDriver::LufiaSnes;
  const bool capcom = sequence.driver == SourceDriver::CapcomSnes ||
                      sequence.driver == SourceDriver::KonamiSnes;
  const std::array<std::string_view, 1> lufiaVolume = {"vol"};
  const std::array<std::string_view, 1> lufiaPan = {"pan"};
  const std::array<std::string_view, 1> capcomVolume = {"Volume"};
  const std::array<std::string_view, 1> capcomPan = {"Pan"};

  switch (kind) {
    case EffectKind::Volume:
      if (lufia) {
        result.removedEvents = removeFamily(lufiaVolume);
      } else if (capcom) {
        result.removedEvents = removeFamily(capcomVolume);
      } else {
        result.removedEvents = removeFamily(kVolumeCommands);
      }
      break;
    case EffectKind::Pan:
      if (lufia) {
        result.removedEvents = removeFamily(lufiaPan);
      } else if (capcom) {
        result.removedEvents = removeFamily(capcomPan);
      } else {
        result.removedEvents = removeFamily(kPanCommands);
      }
      break;
    case EffectKind::VibratoDepth: result.removedEvents = removeFamily(kVibratoCommands); break;
    case EffectKind::TremoloDepth: result.removedEvents = removeFamily(kTremoloCommands); break;
    case EffectKind::PitchWheel: result.removedEvents = removeFamily(kPitchCommands); break;
    default:
      result.detail = "that effect tab has no source-dialect command this path can remove";
      return result;
  }
  if ((lufia || capcom) && result.removedEvents == 0) {
    result.okValue = true;
    result.detail = std::string("the track has no ") + (lufia ? "Neverland " : "Capcom ") +
                    (kind == EffectKind::Volume ? "volume" : kind == EffectKind::Pan ? "pan" : "effect") +
                    " command";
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
    event.offset = 0;  // replaced with a fresh unique identity by insertCommand
    if (sequence.driver == SourceDriver::Nes) {
      if (!volume) {
        result.detail = "the NES 2A03 has no per-channel pan command: its mixer is mono";
        return result;
      }
      // NES volume is the 2A03 constant-volume register. The decoders keep it as a `Volume` event
      // (opcode 0 with pre-scaled 0..127 in FF3's landing; other games carry the raw nibble on their own
      // command byte). Clone the song's own command so the writer/projection speaks its game's byte.
      const Event* templateEvent = nullptr;
      for (const Track& candidateTrack : sequence.tracks) {
        for (const Event& candidate : candidateTrack.events) {
          if (candidate.category == Category::Control &&
              mnemonicOf(candidate) == "Volume" && candidate.operandBytes >= 1) {
            templateEvent = &candidate;
            break;
          }
        }
        if (templateEvent != nullptr) break;
      }
      if (templateEvent == nullptr || templateEvent->operandBytes < 1) {
        // A song with no Volume event yet has no game-specific byte to clone. The verified NES landing in
        // this model is opcode 0 with the pre-scaled 0..127 level (`source_byte_projection` reads exactly
        // this convention for FF3's Volume events).
        event.category = Category::Control;
        event.opcode = 0;
        event.mnemonic = "Volume";
        event.operandBytes = 1;
        event.raw = {127, 0, 0};
        event.operand = 127;
        event.signedOperand = 127;
        event.tick = at;
        result.insertedIndex = insertCommand(track, event);
        result.okValue = true;
        result.detail = "an NES volume command was added";
        return result;
      }
      event = *templateEvent;
      event.tick = at;
      const bool prescaled = event.opcode == 0;
      const std::uint8_t full = prescaled ? 127 : 15;
      event.raw[0] = full;
      event.operand = full;
      event.signedOperand = static_cast<std::int8_t>(full);
      result.insertedIndex = insertCommand(track, event);
      result.okValue = true;
      result.detail = "an NES volume command was added";
      return result;
    }
    if (sequence.driver == SourceDriver::LufiaSnes) {
      // Neverland `$F1 dur,vol` / `$F2 dur,pan`: the value is the LAST byte, and source_control.cpp's
      // rawIndexFor maps operand index 0 to it. A duration of 0 is the driver's immediate form.
      event.opcode = volume ? 0xF1 : 0xF2;
      event.mnemonic = volume ? "vol" : "pan";
      event.operandBytes = 2;
      const std::uint8_t value = volume ? 127 : 64;
      event.raw = {0, value, 0};
      event.operand = value;
      event.signedOperand = static_cast<std::int8_t>(value);
      event.duration = 0;
      event.deltaTime = 0;
      result.insertedIndex = insertCommand(track, event);
      result.okValue = true;
      result.detail = volume ? "a Neverland volume command was added" : "a centre-pan Neverland command was added";
      return result;
    }
    if (sequence.driver == SourceDriver::CapcomSnes) {
      // Capcom V3 `$07 Volume` (0..255 through the 17-point curve) / `$18 Pan` (signed byte, 0 = centre).
      event.opcode = volume ? 0x07 : 0x18;
      event.mnemonic = volume ? "Volume" : "Pan";
      event.operandBytes = 1;
      const std::uint8_t value = volume ? 0x7F : 0;
      event.raw = {value, 0, 0};
      event.operand = value;
      event.signedOperand = static_cast<std::int8_t>(value);
      result.insertedIndex = insertCommand(track, event);
      result.okValue = true;
      result.detail = volume ? "a Capcom volume command was added" : "a centre-pan Capcom command was added";
      return result;
    }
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
