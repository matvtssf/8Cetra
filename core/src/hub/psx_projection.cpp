// Akao Sequencer — PSX projection into the neutral hub (docs/156 increment 4).

#include "akseq/hub/psx_projection.h"

#include "akseq/codec/akao/akao_seq.h"
#include "akseq/play/akao_bank.h"

#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

namespace akseq::hub {
namespace {

constexpr double kFreqV1 = 0x43D1;
constexpr double kClockPer8 = 33868800.0 / 8.0;

double bpmFromAkaoPeriod(std::uint16_t period, std::int32_t ppqn) {
  if (period == 0 || ppqn <= 0) return 0.0;
  const double periodUnits = static_cast<double>(ppqn) * 65536.0 * (kFreqV1 / kClockPer8);
  return static_cast<double>(period) * 60.0 / periodUnits;
}

bool isBankAvailable(const play::AkaoBank* bank) {
  return bank != nullptr && !bank->articulations.empty();
}

std::string sampleIdOf(std::size_t articulation) {
  return "psx:smp:" + std::to_string(articulation);
}

}  // namespace

PsxProjectionResult projectPsxSequence(const codec::akao::Sequence& sequence,
                                       const play::AkaoBank* bank,
                                       const PsxProjectionOptions& options) {
  PsxProjectionResult result;
  HubScore& score = result.score;
  score.provenance.sourceDriver = options.sourceDriver;
  score.provenance.sourceName = options.sourceName;
  score.provenance.sourceContainer = options.sourceContainer;
  score.provenance.decodedAt = options.decodedAt;
  score.provenance.nativeAnchor = options.nativeAnchor;
  score.timing.ticksPerQuarter = sequence.ppqn > 0 ? sequence.ppqn : codec::akao::kPpqn;

  int notes = 0;
  int ties = 0;
  int controls = 0;
  int pitchEvents = 0;
  int vibratoEvents = 0;
  int adsrEvents = 0;
  std::int32_t lengthTicks = 0;

  for (std::size_t trackIndex = 0; trackIndex < sequence.tracks.size(); ++trackIndex) {
    const codec::akao::Track& source = sequence.tracks[trackIndex];
    HubTrack track;
    track.id = static_cast<int>(trackIndex);
    track.voiceKind = source.voiceKind == codec::akao::VoiceKind::Percussion ? "percussion" : "melodic";
    track.endTick = source.endTick;
    lengthTicks = std::max(lengthTicks, source.endTick);

    for (std::size_t eventIndex = 0; eventIndex < source.events.size(); ++eventIndex) {
      const codec::akao::Event& event = source.events[eventIndex];
      // Every event's end contributes to the song length even when no track end tick was recorded.
      lengthTicks = std::max(lengthTicks, event.tick + std::max(0, event.duration));
      switch (event.category) {
        case codec::akao::Category::Note: {
          if (event.key < 0) break;
          HubNote note;
          note.startTick = event.tick;
          note.durationTicks = codec::akao::audibleTicksOfNote(source, eventIndex);
          note.pitch = static_cast<double>(event.key);
          // The AKAO source carries no per-note velocity: the hub default 1.0 is stated, not invented.
          note.velocity = 1.0;
          track.notes.push_back(note);
          ++notes;
          break;
        }
        case codec::akao::Category::Tie:
          ++ties;
          break;
        case codec::akao::Category::Tempo: {
          if (event.opcode == 0xE8) {
            const std::uint16_t period =
                static_cast<std::uint16_t>(event.operand & 0xFFFF);
            const double bpm = bpmFromAkaoPeriod(period, score.timing.ticksPerQuarter);
            if (bpm > 0.0) score.timing.tempoMap.push_back(HubTempoPoint{event.tick, bpm});
          }
          break;
        }
        case codec::akao::Category::Meter: {
          if (event.opcode == 0xFD && event.raw[0] > 0 && event.raw[1] > 0) {
            const int ticksPerBeat = event.raw[0];
            const int denominator = (score.timing.ticksPerQuarter * 4) / ticksPerBeat;
            score.timing.meterMap.push_back(
                HubMeterPoint{event.tick, event.raw[1], denominator > 0 ? denominator : 4});
          }
          break;
        }
        case codec::akao::Category::Control: {
          ++controls;
          const std::string name = event.mnemonic != nullptr ? event.mnemonic : "";
          if (name.rfind("Vibrato", 0) == 0 || name.rfind("Tremolo", 0) == 0 ||
              name == "VibratoDepth" || name == "VibratoOff") {
            ++vibratoEvents;
          }
          if (name.rfind("Pitch", 0) == 0 || name.rfind("Slide", 0) == 0 ||
              name == "PitchBend" || name == "PitchSlide") {
            ++pitchEvents;
          }
          if (name.rfind("Adsr", 0) == 0 || name.rfind("ADSR", 0) == 0) ++adsrEvents;
          break;
        }
        case codec::akao::Category::Loop: {
          if (event.opcode == 0xC8) {
            score.timing.loop.startTick = event.tick;
            if (score.timing.loop.kind == HubLoopKind::None) score.timing.loop.kind = HubLoopKind::Infinite;
          } else if (event.opcode == 0xC9) {
            score.timing.loop.kind = HubLoopKind::Counted;
            const int count = event.operand & 0xFF;
            score.timing.loop.executions = count == 0 ? 256 : count;
            score.timing.loop.endTick = event.tick;
          }
          break;
        }
        default:
          break;
      }
    }
    score.tracks.push_back(std::move(track));
  }
  // Sort the maps by tick: a sequence's tracks are independent streams, so file order is not tick order.
  std::stable_sort(score.timing.tempoMap.begin(), score.timing.tempoMap.end(),
                   [](const HubTempoPoint& a, const HubTempoPoint& b) { return a.tick < b.tick; });
  std::stable_sort(score.timing.meterMap.begin(), score.timing.meterMap.end(),
                   [](const HubMeterPoint& a, const HubMeterPoint& b) { return a.tick < b.tick; });
  score.timing.lengthTicks = lengthTicks;
  // A clock-free whole-song repeat (C8 with no C9) has no end tick: the length is the end of the loop body.
  if (score.timing.loop.kind == HubLoopKind::Infinite && score.timing.loop.endTick == 0) {
    score.timing.loop.endTick = lengthTicks;
  }

  // ---- the bank: instruments and samples -----------------------------------------------------
  std::size_t projectedArticulations = 0;
  if (isBankAvailable(bank)) {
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
        if (articulation.percussionPan >= 0) {
          record.pan = (static_cast<double>(articulation.percussionPan) - 64.0) / 64.0;
        }
        instrument.drumRecords.push_back(record);
      }
      score.instruments.push_back(std::move(instrument));

      HubSample sample;
      sample.id = sampleIdOf(i);
      if (i < bank->articulationNames.size()) sample.name = bank->articulationNames[i];
      sample.encoding = "psx_adpcm";
      sample.sampleRate = 44100;
      sample.rootKey = articulation.unityKey;
      sample.tuneCents = articulation.fineTuneCents;
      // Loop offsets are relative to the sample section; the per-articulation END is not in the record, so the
      // end is left equal to the start and the report says so (never fabricate a length).
      const std::uint32_t loopOffset = articulation.spuLoop >= bank->spuDest
                                           ? articulation.spuLoop - bank->spuDest
                                           : 0;
      sample.loop.start = loopOffset;
      sample.loop.end = loopOffset;
      score.samples.push_back(std::move(sample));
      ++projectedArticulations;
    }
  }

  // ---- what was projected, and what is named as not projected --------------------------------
  result.report.push_back("psx projection: " + std::to_string(score.tracks.size()) + " track(s), " +
                          std::to_string(notes) + " note(s), " +
                          std::to_string(score.timing.tempoMap.size()) + " tempo point(s), " +
                          std::to_string(score.timing.meterMap.size()) + " meter point(s)");
  if (ties > 0) {
    result.report.push_back("psx projection: " + std::to_string(ties) +
                            " tie(s) are folded into the preceding note's audible length");
  }
  result.report.push_back(
      "psx projection: the AKAO source has no per-note velocity; every note carries the hub default 1.0");
  result.report.push_back("psx projection: " + std::to_string(projectedArticulations) +
                          " bank articulation(s) projected as instruments/samples (PSX ADPCM)");
  if (projectedArticulations > 0) {
    result.report.push_back(
        "psx projection: per-articulation sample lengths are not decoded; each sample's loop end equals its "
        "start, so a target must not treat the loop range as known");
  }
  result.report.push_back(
      "psx projection: NOT projected in this increment (no hub mapping yet, named rather than silently "
      "dropped): control/effect lanes; this document carries " +
      std::to_string(controls) + " control event(s), of which " + std::to_string(pitchEvents) +
      " pitch/slide, " + std::to_string(vibratoEvents) + " vibrato/tremolo and " +
      std::to_string(adsrEvents) + " ADSR");
  if (!isBankAvailable(bank)) {
    result.report.push_back("psx projection: no bank supplied; no instruments or samples projected");
  }
  return result;
}

}  // namespace akseq::hub
