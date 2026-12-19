// Akao Sequencer — the AKAO-model level-lane bake implementation. See the header for the contract.

#include "akseq/hub/akao_effect_bake.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

namespace akseq::hub {
namespace {

using codec::akao::Category;
using codec::akao::Event;
using codec::akao::Sequence;
using codec::akao::SourceDriver;
using codec::akao::Track;

bool isLevelOpcode(std::uint8_t opcode) noexcept {
  switch (opcode) {
    case 0xA3:  // Volume
    case 0xA8:  // Expression
    case 0xA9:  // ExpressionFade / VolumeFade in this project's mnemonics
    case 0xAA:  // Pan
    case 0xAB:  // PanFade
    case 0xC2:  // ReverbOn
    case 0xC3:  // ReverbOff
      return true;
    default:
      return false;
  }
}

// Does `projectCommon` unroll this sequence's tracks onto an expanded timeline? The bake matches hub points by
// TICK, so a loop-expanded projection's ticks are not the model's ticks: reconciling them would delete the
// events inside loop bodies and insert duplicates at the expanded positions. Refuse those and let the native
// editor path handle the edit. Mirrors `needsPerTrackExpansion` in akakao_projection.cpp.
bool needsPerTrackExpansion(const Sequence& sequence) noexcept {
  bool hasAnyInfinite = false;
  bool hasLoopSig = false;
  std::int32_t globalC8 = -1;
  std::int32_t globalC9 = -1;
  int globalCount = -1;
  std::int32_t maxNonLoopEndTick = 0;
  for (const Track& track : sequence.tracks) {
    int c9Count = 0;
    bool trackHasInfinite = false;
    std::vector<std::int32_t> stackC8;
    std::int32_t trackLastC9 = -1;
    for (const Event& event : track.events) {
      if (event.category == Category::Note || event.category == Category::Control ||
          event.category == Category::Tempo) {
        maxNonLoopEndTick = std::max(maxNonLoopEndTick, event.tick + std::max(0, event.duration));
        if (trackLastC9 >= 0 && event.tick >= trackLastC9) return true;
      }
      if (event.opcode == 0xF0) return true;
      if (event.opcode == 0xC8) {
        stackC8.push_back(event.tick);
      } else if (event.opcode == 0xC9) {
        ++c9Count;
        if (c9Count > 1) return true;
        const std::int32_t start = stackC8.empty() ? 0 : stackC8.back();
        if (!stackC8.empty()) stackC8.pop_back();
        const int count = (event.operand & 0xFF) == 0 ? 256 : (event.operand & 0xFF);
        if (!hasLoopSig) {
          hasLoopSig = true;
          globalC8 = start;
          globalC9 = event.tick;
          globalCount = count;
        } else if (start != globalC8 || event.tick != globalC9 || count != globalCount) {
          return true;
        }
        trackLastC9 = event.tick;
      } else if (event.opcode == 0xCA) {
        trackHasInfinite = true;
        hasAnyInfinite = true;
        if (!stackC8.empty()) stackC8.pop_back();
      }
    }
    if (c9Count > 0 && trackHasInfinite) return true;
  }
  if (hasLoopSig && maxNonLoopEndTick > globalC9) return true;
  if (hasAnyInfinite) {
    for (const Track& track : sequence.tracks) {
      std::int32_t caTick = -1;
      for (const Event& event : track.events) {
        if (event.opcode == 0xCA) caTick = event.tick;
      }
      if (caTick >= 0 && caTick < maxNonLoopEndTick) return true;
    }
  }
  return false;
}

int eventSortPriority(const Event& event) noexcept {
  switch (event.category) {
    case Category::Tempo: return 0;
    case Category::Meter: return 1;
    case Category::Control: return 2;
    case Category::Loop: return 3;
    case Category::Jump: return 4;
    case Category::Note: return 5;
    case Category::Tie: return 6;
    case Category::Rest: return 7;
    case Category::End: return 9;
    default: return 8;
  }
}

Event makeLevelEvent(HubLevelParam param, std::uint8_t opcode, const char* mnemonic, std::int32_t tick,
                     std::uint8_t first, std::uint8_t second, std::uint8_t operandBytes) {
  Event event;
  event.category = Category::Control;
  event.opcode = opcode;
  event.mnemonic = mnemonic;
  event.tick = tick;
  event.operandBytes = operandBytes;
  event.raw[0] = first;
  event.raw[1] = second;
  event.operand = first;
  (void)param;
  return event;
}

std::uint8_t levelUnit(double value) {
  return static_cast<std::uint8_t>(
      std::clamp<long long>(static_cast<long long>(std::llround(value * 127.0)), 0, 127));
}

std::uint8_t panUnit(double value) {
  return static_cast<std::uint8_t>(std::clamp<long long>(
      static_cast<long long>(std::llround((std::clamp(value, -1.0, 1.0) + 1.0) * 63.5)), 0, 127));
}

// The opcode a hub point wants at its tick.
struct Wanted {
  HubLevelParam param = HubLevelParam::Volume;
  std::int32_t tick = 0;
  double value = 0.0;
  int fadeTicks = 0;
};

// MATCHING IS BY THE OPCODE THE REALIZATION WOULD WRITE, not by a loose family: `0xA9` is ExpressionFade, and a
// volume fade is APPROXIMATED with it, so a family that admitted both 0xA3 and 0xA9 would let a volume point claim an
// expression command (and then insert a duplicate on the next bake). The encoded opcode is the identity.
bool sameFamily(const Event& event, const Wanted& wanted) noexcept {
  switch (wanted.param) {
    case HubLevelParam::Volume:
      return wanted.fadeTicks > 0 ? event.opcode == 0xA9 : event.opcode == 0xA3;
    case HubLevelParam::Expression:
      return wanted.fadeTicks > 0 ? event.opcode == 0xA9 : event.opcode == 0xA8;
    case HubLevelParam::Pan:
      return wanted.fadeTicks > 0 ? event.opcode == 0xAB : event.opcode == 0xAA;
    case HubLevelParam::ReverbSend:
      return event.opcode == 0xC2 || event.opcode == 0xC3;
  }
  return false;
}

Event encodeLevel(const Wanted& wanted) {
  switch (wanted.param) {
    case HubLevelParam::Volume: {
      const bool fade = wanted.fadeTicks > 0;
      if (fade) {
        // AKAO has no volume fade: 0xA9 ExpressionFade is the same multiplicative level path (named by the caller).
        return makeLevelEvent(wanted.param, 0xA9, "ExpressionFade", wanted.tick,
                              static_cast<std::uint8_t>(std::min(wanted.fadeTicks, 255)),
                              levelUnit(wanted.value), 2);
      }
      return makeLevelEvent(wanted.param, 0xA3, "Volume", wanted.tick, levelUnit(wanted.value), 0, 1);
    }
    case HubLevelParam::Expression:
      if (wanted.fadeTicks > 0) {
        return makeLevelEvent(wanted.param, 0xA9, "ExpressionFade", wanted.tick,
                              static_cast<std::uint8_t>(std::min(wanted.fadeTicks, 255)),
                              levelUnit(wanted.value), 2);
      }
      return makeLevelEvent(wanted.param, 0xA8, "Expression", wanted.tick, levelUnit(wanted.value), 0, 1);
    case HubLevelParam::Pan: {
      const bool fade = wanted.fadeTicks > 0;
      if (fade) {
        return makeLevelEvent(wanted.param, 0xAB, "PanFade", wanted.tick,
                              static_cast<std::uint8_t>(std::min(wanted.fadeTicks, 255)),
                              panUnit(wanted.value), 2);
      }
      return makeLevelEvent(wanted.param, 0xAA, "Pan", wanted.tick, panUnit(wanted.value), 0, 1);
    }
    case HubLevelParam::ReverbSend:
      return makeLevelEvent(wanted.param, wanted.value > 0.5 ? 0xC2 : 0xC3,
                            wanted.value > 0.5 ? "ReverbOn" : "ReverbOff", wanted.tick, 0, 0, 0);
  }
  return {};
}

}  // namespace

AkaoEffectBakeResult bakeAkaoLevelLanes(Sequence& sequence, const HubScore& score) {
  AkaoEffectBakeResult result;
  if (sequence.driver != SourceDriver::Akao) {
    result.detail = "REFUSED: the AKAO level-lane bake covers AKAO-model documents only (driver " +
                    std::to_string(static_cast<int>(sequence.driver)) + ")";
    return result;
  }
  if (sequence.length != 0 || sequence.size != 0) {
    result.detail = "REFUSED: the AKAO level-lane bake rewrites the event list and cannot splice a byte-stream "
                    "document (length > 0); the native edit path writes this in place";
    return result;
  }
  if (needsPerTrackExpansion(sequence)) {
    result.detail = "REFUSED: this AKAO document is loop-expanded by the hub projection, so hub ticks are "
                    "unrolled-timeline ticks rather than the model's own ticks; use the native edit path";
    return result;
  }
  if (sequence.tracks.size() != score.tracks.size()) {
    result.detail = "REFUSED: the sequence has " + std::to_string(sequence.tracks.size()) +
                    " track(s) but the hub score has " + std::to_string(score.tracks.size()) +
                    "; the hub state is not a projection of this document";
    return result;
  }

  for (std::size_t trackIndex = 0; trackIndex < sequence.tracks.size(); ++trackIndex) {
    Track& track = sequence.tracks[trackIndex];
    const HubTrack& hubTrack = score.tracks[trackIndex];
    ++result.tracksReconciled;

    std::vector<Wanted> wanted;
    wanted.reserve(hubTrack.controls.size());
    for (const HubControlPoint& control : hubTrack.controls) {
      Wanted point;
      point.param = control.param;
      point.tick = std::max<std::int32_t>(0, control.tick);
      point.value = control.value;
      point.fadeTicks = std::max(0, control.fadeTicks);
      wanted.push_back(point);
    }
    bool hasReverbPoint = false;
    for (const Wanted& point : wanted) {
      if (point.param == HubLevelParam::ReverbSend) hasReverbPoint = true;
    }

    // REMOVE the events whose hub point is gone, and KEEP the ones a wanted point still claims (they are updated
    // below; matching is by family and tick, the same identity the projection used).
    std::vector<bool> claimed(wanted.size(), false);
    std::vector<Event> kept;
    kept.reserve(track.events.size());
    for (const Event& event : track.events) {
      if (event.category != Category::Control || !isLevelOpcode(event.opcode)) {
        kept.push_back(event);
        continue;
      }
      bool matched = false;
      for (std::size_t w = 0; w < wanted.size(); ++w) {
        if (claimed[w] || wanted[w].tick != event.tick || !sameFamily(event, wanted[w])) continue;
        claimed[w] = true;
        matched = true;
        break;
      }
      if (matched) {
        kept.push_back(event);
      } else {
        ++result.removedEvents;
      }
    }
    // THE REVERB SEND IS A PER-TRACK STATE, NOT A POINT LIST: if the hub has no reverb point the track keeps
    // whatever route it had (deletion of the send command is the source-byte bake's job for N-SPC/Suzuki; this
    // model's route is per-track and removing a hub point must not silently change the mix). Only an explicit
    // point adds/updates a command.
    (void)hasReverbPoint;

    // UPDATE the matched events, INSERT the missing ones.
    for (std::size_t w = 0; w < wanted.size(); ++w) {
      const Wanted& point = wanted[w];
      // A reverb-send point whose family is already matched still needs its value applied (On vs Off).
      Event encoded = encodeLevel(point);
      bool updated = false;
      bool changed = false;
      for (Event& event : kept) {
        if (event.category != Category::Control || !isLevelOpcode(event.opcode)) continue;
        if (event.tick != point.tick || !sameFamily(event, point)) continue;
        // Keep the family's existing opcode when it is the same shape; apply the value/length.
        const bool same = event.opcode == encoded.opcode && event.raw[0] == encoded.raw[0] &&
                          event.raw[1] == encoded.raw[1] &&
                          event.operandBytes == encoded.operandBytes;
        if (!same) {
          event.opcode = encoded.opcode;
          event.mnemonic = encoded.mnemonic;
          event.raw[0] = encoded.raw[0];
          event.raw[1] = encoded.raw[1];
          event.operandBytes = encoded.operandBytes;
          event.operand = encoded.operand;
          changed = true;
        }
        updated = true;
        break;
      }
      if (!updated) {
        std::uint32_t highest = 0;
        for (const Event& existing : kept) highest = std::max(highest, existing.offset);
        encoded.offset = highest == 0xFFFFFFFFu ? highest : highest + 1u;
        kept.push_back(encoded);
        ++result.insertedEvents;
      } else if (changed) {
        ++result.updatedEvents;
      }
    }

    std::stable_sort(kept.begin(), kept.end(), [](const Event& a, const Event& b) {
      if (a.tick != b.tick) return a.tick < b.tick;
      return eventSortPriority(a) < eventSortPriority(b);
    });
    track.events = std::move(kept);
  }

  result.ok = true;
  result.detail = "AKAO level lanes baked: " + std::to_string(result.insertedEvents) + " inserted, " +
                  std::to_string(result.updatedEvents) + " updated, " + std::to_string(result.removedEvents) +
                  " removed across " + std::to_string(result.tracksReconciled) + " track(s)";
  return result;
}

}  // namespace akseq::hub
