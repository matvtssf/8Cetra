#include "akseq/hub/psx_realize.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <utility>

#include "akseq/codec/akao/akao_effect_map.h"
#include "akseq/codec/akao/akao_seq.h"

namespace akseq::hub {
namespace {

using codec::akao::Category;
using codec::akao::Event;
using codec::akao::Sequence;
using codec::akao::Track;

Event makeControl(std::int32_t tick, std::uint8_t opcode, const char* mnemonic, std::uint8_t value) {
  Event event;
  event.category = Category::Control;
  event.opcode = opcode;
  event.mnemonic = mnemonic;
  event.tick = tick;
  event.operandBytes = 1;
  event.raw = {value, 0, 0};
  event.operand = value;
  return event;
}

// The hub's namespaced instrument id is "<namespace>:art:<N>"; the realized ProgramChange needs N. A non-numeric id is
// named by the caller rather than guessed.
bool articulationOf(const std::string& instrumentId, std::uint8_t* out) {
  const std::string prefix = ":art:";
  const std::size_t at = instrumentId.rfind(prefix);
  if (at == std::string::npos) return false;
  const std::string digits = instrumentId.substr(at + prefix.size());
  if (digits.empty()) return false;
  int value = 0;
  for (const char digit : digits) {
    if (digit < '0' || digit > '9') return false;
    value = value * 10 + (digit - '0');
    if (value > 255) return false;
  }
  *out = static_cast<std::uint8_t>(value);
  return true;
}

}  // namespace

PsxRealizeResult realizePsxSequence(const HubScore& score, const PsxRealizeOptions& options) {
  PsxRealizeResult result;
  Sequence& sequence = result.sequence;
  sequence.driver = codec::akao::SourceDriver::Akao;
  sequence.ppqn = std::max(1, score.timing.ticksPerQuarter);

  // ---- tempo (the FF7 law: BPM = tempo / 214.998204, so the operand is the inverse, clamped to its 16 bits) --------
  // The tempo events go on the FIRST realized track, not on a separate master track: a synthetic extra track would
  // change the track numbering a projection sees back.
  std::vector<Event> tempoEvents;
  for (const HubTempoPoint& point : score.timing.tempoMap) {
    if (!(point.bpm > 0.0)) continue;
    const double raw = point.bpm * codec::akao::kFf7TempoDivisor;
    const std::uint16_t operand =
        static_cast<std::uint16_t>(std::clamp<long long>(static_cast<long long>(std::llround(raw)), 1, 65535));
    Event event;
    event.category = Category::Tempo;
    event.opcode = 0xE8;
    event.mnemonic = "Tempo";
    event.tick = point.tick;
    event.operandBytes = 2;
    event.raw = {static_cast<std::uint8_t>(operand & 0xFF), static_cast<std::uint8_t>((operand >> 8) & 0xFF), 0};
    event.operand = operand;
    tempoEvents.push_back(event);
    ++result.tempoPoints;
  }
  if (score.timing.ticksPerQuarter != sequence.ppqn) {
    result.report.push_back("psx realize: the hub's ticks-per-quarter was clamped to " + std::to_string(sequence.ppqn));
  }

  std::size_t fractionalPitches = 0;
  // ---- tracks: notes + program changes (control/effect lanes are COUNTED and NAMED, never invented) ---------------
  for (const HubTrack& hubTrack : score.tracks) {
    Track& track = sequence.tracks.emplace_back();
    track.voiceKind = hubTrack.voiceKind == "percussion" ? codec::akao::VoiceKind::Percussion
                                                         : codec::akao::VoiceKind::Melodic;
    std::uint8_t lastArticulation = 0;
    bool hasArticulation = false;
    std::size_t articulationDropped = 0;
    for (const HubProgramChange& change : hubTrack.programs) {
      std::uint8_t articulation = 0;
      if (!articulationOf(change.instrumentId, &articulation)) {
        ++articulationDropped;
        continue;
      }
      track.events.push_back(makeControl(change.tick, 0xA1, "ProgramChange", articulation));
      ++result.programChanges;
      lastArticulation = articulation;
      hasArticulation = true;
    }
    if (articulationDropped > 0) {
      result.report.push_back("psx realize: " + std::to_string(articulationDropped) +
                              " program change(s) dropped on track " + std::to_string(hubTrack.id) +
                              ": the hub instrument id was not in the 'psx:art:<N>' form");
    }
    for (const HubNote& hubNote : hubTrack.notes) {
      Event event;
      event.category = Category::Note;
      event.opcode = 0;  // the model's players read category/key/duration, not this byte
      event.mnemonic = "Note";
      event.tick = std::max<std::int32_t>(0, hubNote.startTick);
      event.key = static_cast<int>(std::lround(hubNote.pitch));
      if (static_cast<double>(event.key) != hubNote.pitch) ++fractionalPitches;
      event.duration = std::max<std::int32_t>(1, hubNote.durationTicks);
      event.deltaTime = event.duration;
      track.events.push_back(event);
      ++result.notes;
    }
    std::sort(track.events.begin(), track.events.end(),
              [](const Event& a, const Event& b) { return a.tick < b.tick; });
    track.endTick = static_cast<std::int32_t>(hubTrack.endTick);
    track.reachedEnd = true;
    Event end;
    end.category = Category::End;
    end.opcode = 0xFF;
    end.mnemonic = "End";
    end.tick = hubTrack.endTick;
    end.offset = 0;
    track.events.push_back(end);
    (void)lastArticulation;
    (void)hasArticulation;
    result.controlPointsDropped += hubTrack.controls.size() + hubTrack.vibratos.size() +
                                   hubTrack.slides.size() + hubTrack.envelopes.size();
  }
  if (sequence.tracks.empty()) sequence.tracks.emplace_back();  // a tempo-only score still needs a track
  {
    Track& first = sequence.tracks.front();
    first.events.insert(first.events.end(), tempoEvents.begin(), tempoEvents.end());
    std::sort(first.events.begin(), first.events.end(),
              [](const Event& a, const Event& b) { return a.tick < b.tick; });
  }
  sequence.noteCount = result.notes;

  // ---- named gaps ------------------------------------------------------------------------------------------------
  if (fractionalPitches > 0) {
    result.report.push_back(
        "psx realize: " + std::to_string(fractionalPitches) +
        " note pitch(es) carried cents and were quantized to the nearest key (the AKAO note byte is a key; the "
        "residual would have to ride in the articulation's fine tune)");
  }
  if (result.controlPointsDropped > 0) {
    result.report.push_back("psx realize: NOT realized (named): control/effect lane points (" +
                            std::to_string(result.controlPointsDropped) +
                            "), the S-DSP echo state and the loop structure have no measured inverse in this "
                            "projection yet");
  }
  if (score.echo.has_value()) {
    result.report.push_back("psx realize: NOT realized (named): the hub carries an S-DSP echo state; the PS1 model's "
                            "song-level effect is the SPU reverb preset, not this state");
  }
  if (score.timing.loop.kind != HubLoopKind::None) {
    result.report.push_back("psx realize: NOT realized (named): the hub's loop structure (kind " +
                            std::string(hubLoopKindName(score.timing.loop.kind)) + ", ticks " +
                            std::to_string(score.timing.loop.startTick) + ".." +
                            std::to_string(score.timing.loop.endTick) + ")");
  }
  result.report.push_back("psx realize: " + std::to_string(sequence.tracks.size()) + " track(s), " +
                          std::to_string(result.notes) + " note(s), " +
                          std::to_string(result.programChanges) + " program change(s), " +
                          std::to_string(result.tempoPoints) + " tempo point(s); the " +
                          std::to_string(options.sourceDriverId.size()) + "-byte source id is stamped for provenance");
  result.ok = !sequence.tracks.empty();
  return result;
}

}  // namespace akseq::hub
