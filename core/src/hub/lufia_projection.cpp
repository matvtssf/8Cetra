// Akao Sequencer — the Lufia (Neverland SPC700) hub projection implementation. See the header for the contract.

#include "akseq/hub/lufia_projection.h"

#include "akseq/codec/akao/akao_seq.h"
#include "akseq/codec/snes/lufia_to_akao.h"
#include "akseq/edit/effect_lanes.h"
#include "akseq/play/akao_bank.h"

#include <algorithm>
#include <cstddef>
#include <string>

namespace akseq::hub {
namespace {

using codec::akao::Category;
using codec::akao::Event;
using codec::akao::Sequence;
using codec::akao::SourceDriver;

bool bankAvailable(const play::AkaoBank* bank) noexcept { return bank != nullptr && !bank->empty(); }

// THE TEMPO LAW, copied from the AKAO projection (the bridge emits the Lufia timer reload through
// `lufiaTempoPeriodFor` as an AKAO period, so both adapters must read it the same way).
constexpr double kFreqV1 = 0x43D1;
constexpr double kClockPer8 = 33868800.0 / 8.0;
double bpmFromAkaoPeriod(std::uint16_t period, std::int32_t ppqn) {
  if (period == 0 || ppqn <= 0) return 0.0;
  const double periodUnits = static_cast<double>(ppqn) * 65536.0 * (kFreqV1 / kClockPer8);
  return static_cast<double>(period) * 60.0 / periodUnits;
}

std::string sampleIdOf(std::size_t index) { return "psx:smp:" + std::to_string(index); }

// The lane values are the editor's own (`edit::effectLanes`' Lufia branch), and the hub parameters follow the bridge:
// `$F1` becomes model 0xA8 Expression, `$F2` becomes model 0xAA Pan with 64 as the centre, and the per-track echo send
// is the press/release of the EON bit.
void projectLevelLanes(const Sequence& sequence, std::size_t trackIndex, HubTrack& track,
                       std::size_t* levelPoints, std::size_t* echoPoints, std::size_t* namedLfoPoints) {
  const std::vector<edit::EffectLane> lanes =
      edit::effectLanes(sequence, static_cast<std::uint8_t>(trackIndex));
  for (const edit::EffectLane& lane : lanes) {
    switch (lane.kind) {
      case edit::EffectKind::Volume:
        for (const edit::EffectPoint& point : lane.points) {
          HubControlPoint control;
          control.tick = point.tick;
          control.param = HubLevelParam::Expression;
          control.value = std::clamp(static_cast<double>(point.rawValue) / 127.0, 0.0, 1.0);
          track.controls.push_back(control);
          ++*levelPoints;
        }
        break;
      case edit::EffectKind::Pan:
        for (const edit::EffectPoint& point : lane.points) {
          HubControlPoint control;
          control.tick = point.tick;
          control.param = HubLevelParam::Pan;
          control.value = std::clamp((static_cast<double>(point.rawValue) - 64.0) / 64.0, -1.0, 1.0);
          track.controls.push_back(control);
          ++*levelPoints;
        }
        break;
      case edit::EffectKind::ReverbDepth:
        for (const edit::EffectPoint& point : lane.points) {
          HubControlPoint control;
          control.tick = point.tick;
          control.param = HubLevelParam::ReverbSend;
          control.value = point.rawValue != 0 ? 1.0 : 0.0;
          track.controls.push_back(control);
          ++*echoPoints;
        }
        break;
      default:
        // NAMED: every other lane (pitch detune, Lufia II vibrato/tremolo, ADSR) has no measured inverse into the hub
        // units here; counted so the report can say how many points were not carried.
        *namedLfoPoints += lane.points.size();
        break;
    }
  }
}

}  // namespace

LufiaProjectionResult projectLufiaSequence(const Sequence& sequence, const play::AkaoBank* bank,
                                           const LufiaProjectionOptions& options) {
  LufiaProjectionResult result;
  if (sequence.driver != SourceDriver::LufiaSnes) {
    result.reason = "not a Lufia (Neverland SPC700) document";
    return result;
  }
  HubScore score;
  score.provenance.sourceDriver = "lufia";
  score.provenance.sourceName = options.sourceName;
  score.provenance.sourceContainer = options.sourceContainer;
  score.provenance.decodedAt = options.decodedAt;
  score.provenance.nativeAnchor = options.nativeAnchor;
  score.timing.ticksPerQuarter = sequence.ppqn > 0 ? sequence.ppqn : codec::akao::kPpqn;

  std::size_t notes = 0;
  std::size_t ties = 0;
  std::size_t tempoPoints = 0;
  std::size_t programChanges = 0;
  std::size_t levelPoints = 0;
  std::size_t echoPoints = 0;
  std::size_t namedLfoPoints = 0;
  std::int32_t lengthTicks = 0;

  for (std::size_t trackIndex = 0; trackIndex < sequence.tracks.size(); ++trackIndex) {
    const codec::akao::Track& source = sequence.tracks[trackIndex];
    HubTrack track;
    track.id = static_cast<int>(trackIndex);
    track.voiceKind = source.voiceKind == codec::akao::VoiceKind::Percussion ? "percussion" : "melodic";
    track.endTick = source.endTick;
    lengthTicks = std::max(lengthTicks, source.endTick);
    for (const Event& event : source.events) {
      lengthTicks = std::max(lengthTicks, event.tick + std::max(0, event.duration));
      switch (event.category) {
        case Category::Note: {
          if (event.key < 0) break;
          HubNote note;
          note.startTick = event.tick;
          note.durationTicks = std::max<std::int32_t>(1, event.duration);
          note.pitch = static_cast<double>(event.key);
          note.velocity = 1.0;  // the Neverland stream has no per-note velocity in this model; stated in the report
          track.notes.push_back(note);
          ++notes;
          break;
        }
        case Category::Tie:
          ++ties;
          break;
        case Category::Tempo: {
          if (event.opcode == 0xF4 && event.raw[1] != 0) {
            const std::uint16_t period = codec::snes::lufiaTempoPeriodFor(event.raw[1]);
            const double bpm = bpmFromAkaoPeriod(period, score.timing.ticksPerQuarter);
            if (bpm > 0.0) {
              score.timing.tempoMap.push_back(HubTempoPoint{event.tick, bpm});
              ++tempoPoints;
            }
          }
          break;
        }
        case Category::Control: {
          if (event.mnemonic != nullptr && std::string(event.mnemonic) == "prog") {
            HubProgramChange change;
            change.tick = event.tick;
            change.program = static_cast<int>(event.raw[0]);
            change.instrumentId =
                bankAvailable(bank)
                    ? "psx:art:" + std::to_string(bank->articulationForProgram(change.program))
                    : "psx:art:" + std::to_string(change.program);
            track.programs.push_back(std::move(change));
            ++programChanges;
          }
          break;
        }
        default:
          break;
      }
    }
    projectLevelLanes(sequence, trackIndex, track, &levelPoints, &echoPoints, &namedLfoPoints);
    std::stable_sort(track.controls.begin(), track.controls.end(),
                     [](const HubControlPoint& a, const HubControlPoint& b) { return a.tick < b.tick; });
    score.tracks.push_back(std::move(track));
  }
  std::stable_sort(score.timing.tempoMap.begin(), score.timing.tempoMap.end(),
                   [](const HubTempoPoint& a, const HubTempoPoint& b) { return a.tick < b.tick; });
  score.timing.lengthTicks = lengthTicks;

  if (options.loopStartTick.has_value() && options.loopEndTick.has_value() &&
      *options.loopEndTick > *options.loopStartTick) {
    score.timing.loop.kind = options.loopKind;
    score.timing.loop.startTick = *options.loopStartTick;
    score.timing.loop.endTick = *options.loopEndTick;
    score.timing.loop.executions = std::max(1, options.loopExecutions);
  }

  if (sequence.snesEcho.present) {
    HubEchoState echo;
    echo.enabled = sequence.snesEcho.enabled;
    echo.delayUnits16Ms = sequence.snesEcho.delay;
    echo.feedbackSigned = static_cast<int>(static_cast<std::int8_t>(sequence.snesEcho.feedback));
    echo.volume = static_cast<double>(sequence.snesEcho.volume) / 127.0;
    for (std::size_t i = 0; i < echo.fir.size(); ++i) {
      echo.fir[i] = static_cast<int>(static_cast<std::int8_t>(sequence.snesEcho.fir[i]));
    }
    echo.routingMask = sequence.snesEcho.routingMask;
    echo.source = sequence.snesEcho.source;
    score.echo = echo;
  }

  // The bank, through the SAME articulation map the player uses.
  std::size_t projectedArticulations = 0;
  if (bankAvailable(bank)) {
    for (std::size_t i = 0; i < bank->articulations.size(); ++i) {
      const play::AkaoArticulation& articulation = bank->articulations[i];
      HubInstrument instrument;
      instrument.id = "psx:art:" + std::to_string(i);
      if (i < bank->articulationNames.size()) instrument.name = bank->articulationNames[i];
      const bool drum = articulation.percussionIndex >= 0 || articulation.drumUnityKey >= 0;
      instrument.kind = drum ? HubInstrument::Kind::Drum : HubInstrument::Kind::Melodic;
      HubRegion region;
      region.lowKey = 0;
      region.highKey = 127;
      region.sample = sampleIdOf(i);
      region.volume = 1.0;
      if (articulation.percussionPan >= 0) {
        region.pan = (static_cast<double>(articulation.percussionPan) - 64.0) / 64.0;
      }
      instrument.regions.push_back(region);
      if (drum) {
        HubDrumRecord record;
        record.key = articulation.drumUnityKey >= 0 ? articulation.drumUnityKey : 60;
        record.sample = sampleIdOf(i);
        record.relUnityKey = record.key;
        record.volume = 100;
        instrument.drumRecords.push_back(record);
      }
      score.instruments.push_back(std::move(instrument));

      HubSample sample;
      sample.id = sampleIdOf(i);
      if (i < bank->articulationNames.size()) sample.name = bank->articulationNames[i];
      sample.encoding = "brr";
      sample.sampleRate = articulation.storedRateHz;
      sample.rootKey = articulation.unityKey;
      sample.tuneCents = articulation.fineTuneCents;
      score.samples.push_back(std::move(sample));
      ++projectedArticulations;
    }
  }

  result.score = std::move(score);
  result.projected = true;
  result.report.push_back("lufia projection: " + std::to_string(result.score.tracks.size()) + " track(s), " +
                          std::to_string(notes) + " note(s), " + std::to_string(tempoPoints) +
                          " tempo point(s), " + std::to_string(programChanges) + " program change(s)");
  result.report.push_back("lufia projection: " + std::to_string(levelPoints) +
                          " level lane point(s) (Expression from $F1, Pan from $F2) and " +
                          std::to_string(echoPoints) + " echo-send point(s) projected; " +
                          std::to_string(projectedArticulations) + " bank articulation(s)");
  if (ties > 0) {
    result.report.push_back("lufia projection: " + std::to_string(ties) +
                            " tie(s) folded into the preceding note's length");
  }
  result.report.push_back("lufia projection: the Neverland source has no per-note velocity; every hub note carries 1.0");
  result.report.push_back(
      "lufia projection: NOT projected in this increment (named): the ADSR commands (the bridge converts none), the $F6 "
      "detune law as a level lane, and " + std::to_string(namedLfoPoints) +
      " Lufia II LFO lane point(s) (vibrato/tremolo have no measured hub-unit inverse here); the Lufia re-encoder "
      "writes edited exports from this projection's model (docs/189)");
  return result;
}

}  // namespace akseq::hub
