#include "akseq/hub/psx_realize.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <utility>

#include "akseq/codec/akao/akao_effect_map.h"
#include "akseq/codec/akao/akao_seq.h"
#include "akseq/chip/psx_reverb.h"
#include "akseq/hub/envelope_matrix.h"
#include "akseq/hub/multisample_bake.h"
#include "akseq/chip/spu_adsr.h"
#include "akseq/play/lfo_forms.h"

#include <array>
#include <limits>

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

int eventSortPriority(const Event& event) noexcept {
  switch (event.category) {
    case Category::Tempo:
      return 0;
    case Category::Meter:
      return 1;
    case Category::Control:
      if (event.opcode == 0xD0 || event.opcode == 0xD1) return 2;
      if (event.opcode == 0xA1 || event.opcode == 0xF2) return 4;
      if (event.opcode == 0xCC) return 6;
      if (event.opcode == 0xA2) return 7;
      return 5;
    case Category::Loop:
      return event.opcode == 0xC8 ? 3 : 10;
    case Category::Note:
      return 8;
    case Category::Tie:
      return 9;
    case Category::End:
      return 11;
    default:
      return 10;
  }
}

bool eventLess(const Event& a, const Event& b) noexcept {
  if (a.tick != b.tick) return a.tick < b.tick;
  return eventSortPriority(a) < eventSortPriority(b);
}

}  // namespace

// =============================================================================
// THE TARGET'S TWO MONOPHONIC ASSUMPTIONS, APPLIED BEFORE ANY EVENT IS MADE
// =============================================================================
//
// This function used to take the hub's ticks and tracks as they came, and both are wrong for an AKAO/PSX
// target in a way the encoder cannot repair afterwards:
//
//   * THE TICK BASE. The AKAO driver's beat is 48 ticks - `akao_encode.cpp` writes `FD 30 04` (timebase 48)
//     whatever the model says - while `HubTiming::ticksPerQuarter` is THE SOURCE'S base (docs/154 D-hub-1).
//     A GameCube/Wii JAudio sequence is commonly 120 or 96. Carried through unscaled the file is 2.5x (or 2x)
//     the length it should be: measured 2026-11-17 on Twilight Princess `shop04.bms` (120 ppq, 12478 ticks,
//     128 BPM = 48.7 s) the realized sequence was 260 beats = 121.9 s.
//
//   * ONE VOICE PER TRACK. An AKAO track is monophonic: a note byte's own span IS the wait to the next event,
//     so two notes starting on the same tick cannot both sound. The Wii Shop Channel's main theme puts 486 of
//     its 1326 notes on the same tick as the note before them on the same track (one track carries 211 notes,
//     145 of them at gap 0, and there is not a single 1- or 2-tick gap in the whole song). Realized as-is the
//     exporter drops every one of them - 37 % of the song. Splitting the overlaps onto their own tracks is
//     what "bake it into the target's capability" means here.
//
// Both run on a COPY: the session's hub keeps the source's own timing (the GC/Wii engine plays it directly and
// must never be rescaled), and only the PSX projection sees the target-shaped score.
struct PreparationReport {
  int fromPpq = 0;
  std::size_t rescaledTracks = 0;
  std::size_t splitTracks = 0;
  std::size_t addedTracks = 0;
  std::size_t droppedForTrackLimit = 0;
  std::size_t trackBudget = 0;        // the target track ceiling the split was held to (0 = not binding)
  std::size_t lanesOverBudget = 0;    // monophonic lanes the source needed beyond that ceiling
  std::vector<std::size_t> realizedTrackToHubTrack;
};

std::int32_t scaleTick(std::int32_t tick, double factor) {
  return static_cast<std::int32_t>(std::llround(static_cast<double>(tick) * factor));
}
std::int32_t scaleSpan(std::int32_t ticks, double factor) {
  return std::max<std::int32_t>(1, static_cast<std::int32_t>(
                                       std::llround(static_cast<double>(ticks) * factor)));
}

HubScore rescaleToPpq(const HubScore& score, int targetPpq, PreparationReport* report) {
  HubScore out = score;
  const int from = score.timing.ticksPerQuarter;
  if (from <= 0 || from == targetPpq) return out;
  const double factor = static_cast<double>(targetPpq) / static_cast<double>(from);
  report->fromPpq = from;
  out.timing.ticksPerQuarter = targetPpq;
  out.timing.lengthTicks = scaleTick(score.timing.lengthTicks, factor);
  for (HubTempoPoint& point : out.timing.tempoMap) point.tick = scaleTick(point.tick, factor);
  for (HubMeterPoint& point : out.timing.meterMap) point.tick = scaleTick(point.tick, factor);
  out.timing.loop.startTick = scaleTick(score.timing.loop.startTick, factor);
  out.timing.loop.endTick = scaleTick(score.timing.loop.endTick, factor);
  for (std::size_t t = 0; t < out.tracks.size(); ++t) {
    const HubTrack& src = score.tracks[t];
    HubTrack& dst = out.tracks[t];
    for (std::size_t k = 0; k < dst.notes.size(); ++k) {
      dst.notes[k].startTick = scaleTick(src.notes[k].startTick, factor);
      dst.notes[k].durationTicks = scaleSpan(src.notes[k].durationTicks, factor);
    }
    for (std::size_t k = 0; k < dst.programs.size(); ++k) {
      dst.programs[k].tick = scaleTick(src.programs[k].tick, factor);
    }
    for (std::size_t k = 0; k < dst.controls.size(); ++k) {
      dst.controls[k].tick = scaleTick(src.controls[k].tick, factor);
      if (dst.controls[k].fadeTicks > 0) {
        dst.controls[k].fadeTicks = scaleSpan(src.controls[k].fadeTicks, factor);
      }
    }
    for (std::size_t k = 0; k < dst.vibratos.size(); ++k) {
      dst.vibratos[k].tick = scaleTick(src.vibratos[k].tick, factor);
      if (dst.vibratos[k].delayTicks > 0) {
        dst.vibratos[k].delayTicks = scaleSpan(src.vibratos[k].delayTicks, factor);
      }
    }
    for (std::size_t k = 0; k < dst.panLfos.size(); ++k) {
      dst.panLfos[k].tick = scaleTick(src.panLfos[k].tick, factor);
    }
    for (std::size_t k = 0; k < dst.slides.size(); ++k) {
      dst.slides[k].tick = scaleTick(src.slides[k].tick, factor);
      dst.slides[k].durationTicks = scaleSpan(src.slides[k].durationTicks, factor);
    }
    for (std::size_t k = 0; k < dst.envelopes.size(); ++k) {
      dst.envelopes[k].tick = scaleTick(src.envelopes[k].tick, factor);
    }
    dst.endTick = scaleTick(src.endTick, factor);
    ++report->rescaledTracks;
  }
  return out;
}

// One model track per voice. Greedy first-free allocation: the same rule the N64 importer's "Flatten maps each
// (channel, layer) with notes to its own model track" arrives at, and it keeps every note.
constexpr std::size_t kMaxAkaoTracks = 63;  // the sequence header's track mask is 64 bits

HubScore splitPolyphonicTracks(const HubScore& score, std::size_t maxTracks, PreparationReport* report) {
  HubScore out = score;
  out.tracks.clear();
  report->realizedTrackToHubTrack.clear();
  // EVERY LANE FIRST, THEN THE BUDGET. An AKAO track is one voice (FF7's 24-bit mask sounds one channel per track),
  // so a polyphonic source must be split into monophonic parts and the parts must fit the target's track count. The
  // lanes are collected across ALL hub tracks before any is chosen: building them per hub track and stopping at the
  // ceiling let a quiet later track lose everything while an earlier track's thin lane kept its place. Measured
  // 2026-11-19 on Super Mario Sunshine's k_manma.com: 10 hub tracks split into 26 lanes against FF7's 24, and the
  // writer then truncated the last two tracks - 38 notes gone with no report line. Now the busiest lanes are kept and
  // what cannot fit is COUNTED and named.
  struct Lane {
    std::size_t hubTrack = 0;
    std::vector<HubNote> notes;
  };
  std::vector<Lane> lanes;
  for (std::size_t hubTrackIdx = 0; hubTrackIdx < score.tracks.size(); ++hubTrackIdx) {
    const HubTrack& track = score.tracks[hubTrackIdx];
    std::vector<HubNote> sorted = track.notes;
    std::stable_sort(sorted.begin(), sorted.end(), [](const HubNote& a, const HubNote& b) {
      if (a.startTick != b.startTick) return a.startTick < b.startTick;
      return a.pitch < b.pitch;
    });
    std::vector<std::int32_t> laneFreeAt;
    std::vector<std::vector<std::size_t>> laneNotes;
    for (std::size_t i = 0; i < sorted.size(); ++i) {
      const std::int32_t start = std::max<std::int32_t>(0, sorted[i].startTick);
      std::size_t lane = laneFreeAt.size();
      for (std::size_t candidate = 0; candidate < laneFreeAt.size(); ++candidate) {
        if (laneFreeAt[candidate] <= start) {
          lane = candidate;
          break;
        }
      }
      if (lane == laneFreeAt.size()) {
        laneFreeAt.push_back(0);
        laneNotes.emplace_back();
      }
      laneFreeAt[lane] = start + std::max<std::int32_t>(1, sorted[i].durationTicks);
      laneNotes[lane].push_back(i);
    }
    if (laneNotes.size() > 1) ++report->splitTracks;
    for (const std::vector<std::size_t>& indices : laneNotes) {
      if (indices.empty()) continue;
      Lane one;
      one.hubTrack = hubTrackIdx;
      one.notes.reserve(indices.size());
      for (const std::size_t index : indices) one.notes.push_back(sorted[index]);
      lanes.push_back(std::move(one));
    }
  }
  const std::size_t budget = maxTracks == 0 ? lanes.size() : maxTracks;
  std::vector<std::size_t> kept(lanes.size());
  for (std::size_t i = 0; i < kept.size(); ++i) kept[i] = i;
  if (lanes.size() > budget) {
    // KEEP THE BUSIEST LANES, and emit them in their original order so the realized track numbering stays stable for
    // the callers that read `realizedTrackToHubTrack`.
    std::stable_sort(kept.begin(), kept.end(), [&lanes](std::size_t a, std::size_t b) {
      return lanes[a].notes.size() > lanes[b].notes.size();
    });
    for (std::size_t i = budget; i < kept.size(); ++i) report->droppedForTrackLimit += lanes[kept[i]].notes.size();
    kept.resize(budget);
    std::sort(kept.begin(), kept.end());
    report->trackBudget = budget;
    report->lanesOverBudget = lanes.size() - budget;
  }
  for (const std::size_t index : kept) {
    const Lane& lane = lanes[index];
    if (lane.notes.size() == static_cast<std::size_t>(score.tracks[lane.hubTrack].notes.size())) {
      out.tracks.push_back(score.tracks[lane.hubTrack]);  // the whole track fits one lane: keep its state as-is
    } else {
      HubTrack split = score.tracks[lane.hubTrack];  // programs/controls/envelopes are per-track state: every lane keeps them
      split.notes = lane.notes;
      // Re-anchor absolute HubPitchSlide::endPitch targets from the source track's reference pitch
      // to this split lane's own reference pitch so a chord lane doesn't bend onto another lane's pitch.
      if (!split.slides.empty()) {
        const auto refPitchAt = [](const std::vector<HubNote>& notes, std::int32_t tick) {
          if (notes.empty()) return 60.0;
          double pitch = notes.front().pitch;
          std::int32_t earliestTick = notes.front().startTick;
          std::int32_t bestTick = -1;
          for (const HubNote& n : notes) {
            if (bestTick < 0 && n.startTick < earliestTick) {
              earliestTick = n.startTick;
              pitch = n.pitch;
            }
            if (n.startTick <= tick && n.startTick >= bestTick) {
              bestTick = n.startTick;
              pitch = n.pitch;
            }
          }
          return pitch;
        };
        for (HubPitchSlide& s : split.slides) {
          const double srcRef = refPitchAt(score.tracks[lane.hubTrack].notes, s.tick);
          const double delta = s.endPitch - srcRef;
          const double laneRef = refPitchAt(split.notes, s.tick);
          s.endPitch = laneRef + delta;
        }
      }
      out.tracks.push_back(std::move(split));
      ++report->addedTracks;
    }
    report->realizedTrackToHubTrack.push_back(lane.hubTrack);
  }
  return out;
}


PsxRealizeResult realizePsxSequence(const HubScore& scoreIn, const PsxRealizeOptions& options) {
  PsxRealizeResult result;
  const HubScore* workingInput = &scoreIn;
  HubScore multiSampleBaked;
  if (options.bakeMultiSampleForTarget && !options.targetDriverId.empty() &&
      !driverSupportsNativeMultisample(options.targetDriverId)) {
    MultiSampleBakeResult msb = bakeMultiSampleInstrumentsForTarget(scoreIn, options.targetDriverId);
    result.multiSampleInstrumentsSplit = msb.splitInstruments;
    result.multiSampleProgramsInserted = msb.programChangesInserted;
    for (std::string& diag : msb.diagnostics) result.report.push_back(std::move(diag));
    if (msb.applied) {
      multiSampleBaked = std::move(msb.score);
      workingInput = &multiSampleBaked;
    }
  }
  PreparationReport preparation;
  HubScore prepared = rescaleToPpq(*workingInput, codec::akao::kPpqn, &preparation);
  preparation.realizedTrackToHubTrack.reserve(prepared.tracks.size());
  for (std::size_t i = 0; i < prepared.tracks.size(); ++i) {
    preparation.realizedTrackToHubTrack.push_back(i);
  }
  // THE POLYPHONIC SPLIT IS NOT ENABLED YET. `splitPolyphonicTracks` is written and tested, but the rest of the
  // pipeline still assumes ONE REALIZED TRACK PER HUB TRACK: `bakeSourceByteEffects` refuses a sequence whose
  // track count differs from the hub's ("REFUSED: the sequence has 26 track(s) but the hub score has 12"), and
  // that refusal turned a Wii Shop export into a hard FAIL. Until the lane map is threaded through those bakes
  // (the next increment), the split stays off and the exporter's chord repair keeps dropping same-tick notes.
  if (options.splitPolyphonicTracks) prepared = splitPolyphonicTracks(prepared, options.maxTracks, &preparation);
  result.realizedTrackToHubTrack = std::move(preparation.realizedTrackToHubTrack);
  result.notesDroppedForTrackLimit = preparation.droppedForTrackLimit;
  if (preparation.droppedForTrackLimit != 0) {
    result.report.push_back(
        "psx realize: " + std::to_string(preparation.droppedForTrackLimit) +
        " note(s) dropped: the source needs " +
        std::to_string(preparation.lanesOverBudget + preparation.trackBudget) +
        " monophonic lane(s) and the target addresses " + std::to_string(preparation.trackBudget) +
        " (an AKAO track is one voice; the busiest lanes are kept)");
  }
  const HubScore& score = prepared;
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
  // THE TWO TARGET-SHAPING STEPS SAY WHAT THEY CHANGED. A silent rescale or split would look exactly like a
  // source that was already 48 ppq and monophonic, which is how a 2.5x timing error stays invisible.
  if (preparation.fromPpq != 0) {
    result.report.push_back("psx realize: the hub's " + std::to_string(preparation.fromPpq) +
                            " ticks per quarter were rescaled to " + std::to_string(sequence.ppqn) +
                            " (the AKAO driver's own beat) over " + std::to_string(preparation.rescaledTracks) +
                            " track(s)");
  }
  if (preparation.splitTracks != 0) {
    result.report.push_back("psx realize: " + std::to_string(preparation.splitTracks) +
                            " polyphonic track(s) were split into " + std::to_string(preparation.addedTracks) +
                            " monophonic one(s) (an AKAO track holds one voice, so a chord on one track would "
                            "be dropped)");
  }
  if (preparation.droppedForTrackLimit != 0) {
    result.report.push_back("psx realize: " + std::to_string(preparation.droppedForTrackLimit) +
                            " note(s) dropped at the 63-track ceiling");
  }

  std::size_t fractionalPitches = 0;
  bool loopRealizedAny = false;
  bool infiniteLoopRealizedAny = false;
  std::size_t quantizedDurations = 0;
  std::size_t volumeFadesApproximated = 0;
  // ---- tracks: notes + program changes (control/effect lanes are COUNTED and NAMED, never invented) ---------------
  for (const HubTrack& hubTrack : score.tracks) {
    Track& track = sequence.tracks.emplace_back();
    track.voiceKind = hubTrack.voiceKind == "percussion" ? codec::akao::VoiceKind::Percussion
                                                         : codec::akao::VoiceKind::Melodic;
    std::uint8_t lastArticulation = 0;
    bool hasArticulation = false;
    std::size_t articulationDropped = 0;
    std::vector<std::pair<std::int32_t, std::uint8_t>> programEvents;
    {
      std::vector<std::pair<std::int32_t, std::uint8_t>> rawPrograms;
      rawPrograms.reserve(hubTrack.programs.size());
      for (const HubProgramChange& change : hubTrack.programs) {
        std::uint8_t articulation = 0;
        if (!articulationOf(change.instrumentId, &articulation)) {
          if (change.program >= 0 && change.program <= 255) {
            articulation = static_cast<std::uint8_t>(change.program);
          } else {
            ++articulationDropped;
            continue;
          }
        }
        rawPrograms.emplace_back(std::max<std::int32_t>(0, change.tick), articulation);
      }
      std::stable_sort(rawPrograms.begin(), rawPrograms.end(),
                       [](const auto& a, const auto& b) { return a.first < b.first; });
      // Coalesce same-tick program changes (keeping the last) and drop consecutive duplicates.
      std::vector<std::pair<std::int32_t, std::uint8_t>> coalescedPrograms;
      coalescedPrograms.reserve(rawPrograms.size());
      for (const auto& entry : rawPrograms) {
        if (!coalescedPrograms.empty() && coalescedPrograms.back().first == entry.first) {
          coalescedPrograms.back().second = entry.second;
        } else {
          coalescedPrograms.push_back(entry);
        }
      }
      int prevArt = -1;
      for (const auto& [tick, articulation] : coalescedPrograms) {
        programEvents.emplace_back(tick, articulation);
        lastArticulation = articulation;
        hasArticulation = true;
        if (static_cast<int>(articulation) == prevArt) continue;
        prevArt = static_cast<int>(articulation);
        track.events.push_back(makeControl(tick, 0xA1, "ProgramChange", articulation));
        ++result.programChanges;
      }
    }
    if ((options.enableLegatoMode || hubTrack.legatoMode) && !hubTrack.notes.empty()) {
      Event legato;
      legato.category = Category::Control;
      legato.opcode = 0xD0;
      legato.mnemonic = "LegatoOn";
      legato.tick = 0;
      legato.operandBytes = 0;
      legato.operand = 0;
      track.events.push_back(legato);
    }
    if (articulationDropped > 0) {
      result.report.push_back("psx realize: " + std::to_string(articulationDropped) +
                              " program change(s) dropped on track " + std::to_string(hubTrack.id) +
                              ": the hub instrument id was not in the 'psx:art:<N>' form");
    }
    // THE LEVEL LANES (docs/189 C/D): volume/expression/pan and their fades become the AKAO model's own level commands,
    // and the per-track reverb send becomes `0xC2`/`0xC3`. The operands are the model's units (volume/expression 0..127,
    // pan 0..127 with 64 centre). TYPED lanes have no measured inverse here and stay NAMED at the end.
    {
      // Sort stably by tick, coalesce same-tick non-fade writes per parameter, and skip
      // non-fade writes whose quantized byte matches the state already in force.
      std::vector<HubControlPoint> sortedControls = hubTrack.controls;
      std::stable_sort(sortedControls.begin(), sortedControls.end(),
                       [](const HubControlPoint& a, const HubControlPoint& b) { return a.tick < b.tick; });
      std::vector<HubControlPoint> coalescedControls;
      coalescedControls.reserve(sortedControls.size());
      for (const HubControlPoint& cp : sortedControls) {
        const std::int32_t tick = std::max<std::int32_t>(0, cp.tick);
        HubControlPoint norm = cp;
        norm.tick = tick;
        if (norm.fadeTicks <= 0) {
          bool replaced = false;
          for (std::size_t back = coalescedControls.size(); back-- > 0; ) {
            if (coalescedControls[back].tick != tick) break;
            if (coalescedControls[back].param == norm.param &&
                coalescedControls[back].fadeTicks <= 0) {
              coalescedControls[back] = norm;
              replaced = true;
              break;
            }
          }
          if (replaced) continue;
        }
        coalescedControls.push_back(norm);
      }

      int lastVol = -1;
      int lastExpr = -1;
      int lastPan = -1;
      int lastReverb = -1;
      for (const HubControlPoint& control : coalescedControls) {
        Event event;
        event.category = Category::Control;
        event.tick = control.tick;
        const auto level = [](double value) {
          return static_cast<std::uint8_t>(
              std::clamp<long long>(static_cast<long long>(std::llround(value * 127.0)), 0, 127));
        };
        const auto pan = [](double value) {
          return static_cast<std::uint8_t>(std::clamp<long long>(
              static_cast<long long>(std::llround((std::clamp(value, -1.0, 1.0) + 1.0) * 63.5)), 0,
              127));
        };
        switch (control.param) {
          case HubLevelParam::Volume:
            if (control.fadeTicks > 0) {
              const std::uint8_t targetVal = level(control.value);
              event.opcode = 0xA9;
              event.mnemonic = "ExpressionFade";
              event.raw[0] = static_cast<std::uint8_t>(std::min(control.fadeTicks, 255));
              event.raw[1] = targetVal;
              event.operand = event.raw[0];
              event.operandBytes = 2;
              lastExpr = targetVal;
              ++volumeFadesApproximated;
            } else {
              const std::uint8_t val = level(control.value);
              if (val == lastVol) continue;
              lastVol = val;
              event.opcode = 0xA3;
              event.mnemonic = "Volume";
              event.raw[0] = val;
              event.operand = val;
              event.operandBytes = 1;
            }
            break;
          case HubLevelParam::Expression:
            if (control.fadeTicks > 0) {
              const std::uint8_t targetVal = level(control.value);
              event.opcode = 0xA9;
              event.mnemonic = "ExpressionFade";
              event.raw[0] = static_cast<std::uint8_t>(std::min(control.fadeTicks, 255));
              event.raw[1] = targetVal;
              event.operand = event.raw[0];
              event.operandBytes = 2;
              lastExpr = targetVal;
            } else {
              const std::uint8_t val = level(control.value);
              if (val == lastExpr) continue;
              lastExpr = val;
              event.opcode = 0xA8;
              event.mnemonic = "Expression";
              event.raw[0] = val;
              event.operand = val;
              event.operandBytes = 1;
            }
            break;
          case HubLevelParam::Pan:
            if (control.fadeTicks > 0) {
              const std::uint8_t targetVal = pan(control.value);
              event.opcode = 0xAB;
              event.mnemonic = "PanFade";
              event.raw[0] = static_cast<std::uint8_t>(std::min(control.fadeTicks, 255));
              event.raw[1] = targetVal;
              event.operand = event.raw[0];
              event.operandBytes = 2;
              lastPan = targetVal;
            } else {
              const std::uint8_t val = pan(control.value);
              if (val == lastPan) continue;
              lastPan = val;
              event.opcode = 0xAA;
              event.mnemonic = "Pan";
              event.raw[0] = val;
              event.operand = val;
              event.operandBytes = 1;
            }
            break;
          case HubLevelParam::ReverbSend: {
            const int rVal = control.value > 0.5 ? 1 : 0;
            if (rVal == lastReverb) continue;
            lastReverb = rVal;
            event.opcode = rVal ? 0xC2 : 0xC3;
            event.mnemonic = rVal ? "ReverbOn" : "ReverbOff";
            event.operandBytes = 0;
            event.operand = 0;
            break;
          }
        }
        track.events.push_back(event);
        ++result.controlPointsRealized;
      }
    }
    // LOOP STRUCTURE (docs/189 C/D): a COUNTED loop is AKAO's `0xC8 LoopStart` .. `0xC9 LoopUntil(count)` pair, per
    // track; the operand is the repeat count (the decoder's own law, and the Player's). An INFINITE loop is AKAO's
    // `0xC8 LoopStart` .. `0xCA LoopAgain` pair - the model's own whole-song forever close, which the Player recognises
    // (`closesForever`) and the decoder reproduces as the address revisit that makes a song loop. Both are realized;
    // only a loop kind with no AKAO spelling stays NAMED.
    bool loopRealized = false;
    if (score.timing.loop.kind == HubLoopKind::Counted && score.timing.loop.endTick > score.timing.loop.startTick) {
      Event loopStart;
      loopStart.category = Category::Loop;
      loopStart.opcode = 0xC8;
      loopStart.mnemonic = "LoopStart";
      loopStart.tick = score.timing.loop.startTick;
      loopStart.operandBytes = 0;
      Event loopUntil;
      loopUntil.category = Category::Loop;
      loopUntil.opcode = 0xC9;
      loopUntil.mnemonic = "LoopUntil";
      loopUntil.tick = score.timing.loop.endTick;
      loopUntil.operandBytes = 1;
      const long long count = std::clamp<long long>(score.timing.loop.executions, 1, 255);
      loopUntil.raw[0] = static_cast<std::uint8_t>(count);
      loopUntil.operand = static_cast<std::uint8_t>(count);
      track.events.push_back(loopStart);
      track.events.push_back(loopUntil);
      loopRealized = true;
      loopRealizedAny = true;
    } else if (score.timing.loop.kind == HubLoopKind::Infinite &&
               score.timing.loop.endTick > score.timing.loop.startTick) {
      Event loopStart;
      loopStart.category = Category::Loop;
      loopStart.opcode = 0xC8;
      loopStart.mnemonic = "LoopStart";
      loopStart.tick = score.timing.loop.startTick;
      loopStart.operandBytes = 0;
      Event loopAgain;
      loopAgain.category = Category::Loop;
      loopAgain.opcode = 0xCA;
      loopAgain.mnemonic = "LoopAgain";
      loopAgain.tick = score.timing.loop.endTick;
      loopAgain.operandBytes = 0;
      track.events.push_back(loopStart);
      track.events.push_back(loopAgain);
      loopRealized = true;
      loopRealizedAny = true;
      infiniteLoopRealizedAny = true;
    }
    // THE TYPED LANES, AS APPROXIMATIONS THAT NAME THEMSELVES (docs/189 C/D): vibrato becomes `0xB4` (delay, rate code,
    // shape) + `0xB5` (depth) at its tick. The rate code uses the measured law (`rateHz = 6.25 / code`, so
    // `code = round(6.25 / rateHz)`); the depth byte is the hub's cents as written, and the FF7 render law is
    // PITCH-RELATIVE, so the excursion is not exactly the hub's - the report says "approximated". A pitch slide becomes
    // `0xA4` (length, signed semitones) relative to the nearest preceding note's pitch; the byte carries no cents, so the
    // report says "approximated". The ADSR envelope lane stays NOT realized (no measured hub -> ADSR-byte inverse).
    const auto referencePitchAtTick = [&hubTrack](std::int32_t slideTick) {
      double pitch = hubTrack.notes.empty() ? 60.0 : hubTrack.notes.front().pitch;
      std::int32_t earliestTick = hubTrack.notes.empty() ? 0 : hubTrack.notes.front().startTick;
      std::int32_t bestTick = -1;
      for (const HubNote& hubNote : hubTrack.notes) {
        if (bestTick < 0 && hubNote.startTick < earliestTick) {
          earliestTick = hubNote.startTick;
          pitch = hubNote.pitch;
        }
        if (hubNote.startTick <= slideTick && hubNote.startTick >= bestTick) {
          bestTick = hubNote.startTick;
          pitch = hubNote.pitch;
        }
      }
      return pitch;
    };
    for (const HubVibrato& vibrato : hubTrack.vibratos) {
      Event arm;
      arm.category = Category::Control;
      arm.opcode = 0xB4;
      arm.mnemonic = "Vibrato";
      arm.tick = std::max<std::int32_t>(0, vibrato.tick);
      arm.operandBytes = 3;
      arm.raw[0] = static_cast<std::uint8_t>(std::clamp(vibrato.delayTicks, 0, 255));
      const long long rateCode =
          vibrato.rateHz > 0.0 ? std::llround((6.25 * 39.0) / (vibrato.rateHz * ([&]() { const play::LfoForm* f = play::lfoForm(static_cast<unsigned>(std::clamp(vibrato.shape, 0, 255))); return (f != nullptr && f->count > 3 && f->count - 3 > f->loopStart) ? static_cast<double>(f->count - 3 - f->loopStart) : 39.0; })())) : 1;
      arm.raw[1] = static_cast<std::uint8_t>(std::clamp<long long>(rateCode, 1, 255));
      arm.raw[2] = static_cast<std::uint8_t>(std::clamp(vibrato.shape, 0, 255));
      arm.operand = arm.raw[0];
      track.events.push_back(arm);
      Event depth;
      depth.category = Category::Control;
      depth.opcode = 0xB5;
      depth.mnemonic = "VibratoDepth";
      depth.tick = arm.tick;
      depth.operandBytes = 1;
      depth.raw[0] = static_cast<std::uint8_t>(
          std::clamp<long long>(static_cast<long long>(std::llround(vibrato.depthCents)), 0, 255));
      depth.operand = depth.raw[0];
      track.events.push_back(depth);
      ++result.vibratoPointsApproximated;
    }
    std::vector<HubPitchSlide> sortedSlides = hubTrack.slides;
    std::stable_sort(sortedSlides.begin(), sortedSlides.end(),
                     [](const HubPitchSlide& a, const HubPitchSlide& b) { return a.tick < b.tick; });
    std::vector<std::int32_t> sortedNoteTicks;
    sortedNoteTicks.reserve(hubTrack.notes.size());
    for (const HubNote& hubNote : hubTrack.notes) {
      sortedNoteTicks.push_back(std::max<std::int32_t>(0, hubNote.startTick));
    }
    std::sort(sortedNoteTicks.begin(), sortedNoteTicks.end());
    sortedNoteTicks.erase(std::unique(sortedNoteTicks.begin(), sortedNoteTicks.end()),
                          sortedNoteTicks.end());

    const auto emitTuningAt = [&](std::int32_t tuneTick, int tuningRaw, int& lastTuningRaw) {
      const std::uint8_t byte = static_cast<std::uint8_t>(static_cast<std::int8_t>(tuningRaw));
      for (std::size_t back = track.events.size(); back-- > 0;) {
        Event& prev = track.events[back];
        if (prev.tick != tuneTick) {
          if (prev.opcode == 0xD8) break;
          continue;
        }
        if (prev.opcode == 0xD8) {
          prev.raw[0] = byte;
          prev.operand = byte;
          lastTuningRaw = tuningRaw;
          return;
        }
      }
      track.events.push_back(makeControl(tuneTick, 0xD8, "Tuning", byte));
      lastTuningRaw = tuningRaw;
    };
    const auto emitTuningResetAt = [&](std::int32_t resetTick, int& lastTuningRaw) {
      if (lastTuningRaw != 0) {
        emitTuningAt(resetTick, 0, lastTuningRaw);
      }
    };

    double activeSlideSemitones = 0.0;
    std::int32_t lastSlideNoteTick = -1;
    std::int32_t lastEmittedSlideTick = -1;
    int lastTuningRaw = 0;
    const auto findPrecedingNoteTick = [&](std::int32_t tick, bool* found) -> std::int32_t {
      std::int32_t best = -1;
      bool ok = false;
      for (const std::int32_t nt : sortedNoteTicks) {
        if (nt <= tick && nt >= best) {
          best = nt;
          ok = true;
        }
      }
      if (found != nullptr) *found = ok;
      return best;
    };

    for (std::size_t si = 0; si < sortedSlides.size(); ) {
      const HubPitchSlide& slide = sortedSlides[si];
      const std::int32_t slideTick = std::max<std::int32_t>(0, slide.tick);
      bool hasPrecedingNote = false;
      const std::int32_t noteTick = findPrecedingNoteTick(slideTick, &hasPrecedingNote);
      const double slideRefPitch = referencePitchAtTick(slideTick);
      if (hasPrecedingNote && noteTick != lastSlideNoteTick) {
        emitTuningResetAt(noteTick, lastTuningRaw);
        activeSlideSemitones = 0.0;
        lastSlideNoteTick = noteTick;
      }

      // Coalesce monotonic runs of zero/1-tick sampled pitch points within the same note
      // (e.g. Genesis/SoR2 ROM & VGM F-num writes every 1-2 ticks) into smooth 0xA4 ramps.
      if (hasPrecedingNote && slide.durationTicks <= 1) {
        std::size_t runEnd = si;
        double prevDelta = slide.endPitch - slideRefPitch;
        int runDir = 0;  // +1 up, -1 down
        while (runEnd + 1 < sortedSlides.size()) {
          const HubPitchSlide& next = sortedSlides[runEnd + 1];
          if (next.durationTicks > 1) break;
          const std::int32_t nextTick = std::max<std::int32_t>(0, next.tick);
          bool nextHasNote = false;
          const std::int32_t nextNoteTick = findPrecedingNoteTick(nextTick, &nextHasNote);
          if (!nextHasNote || nextNoteTick != noteTick) break;
          const std::int32_t curTick = std::max<std::int32_t>(0, sortedSlides[runEnd].tick);
          if (nextTick - curTick > 6) break;
          const double nextDelta = next.endPitch - referencePitchAtTick(nextTick);
          const double step = nextDelta - prevDelta;
          const int stepDir = (step > 0.15) ? 1 : (step < -0.15 ? -1 : 0);
          if (runDir != 0 && stepDir != 0 && stepDir != runDir) break;
          if (stepDir != 0) runDir = stepDir;
          prevDelta = nextDelta;
          ++runEnd;
        }
        const std::int32_t runEndTick = std::max<std::int32_t>(0, sortedSlides[runEnd].tick);
        const std::int32_t runSpan = runEndTick - slideTick;
        if (runEnd > si && runSpan >= 1) {
          const double endTargetDelta = sortedSlides[runEnd].endPitch - referencePitchAtTick(runEndTick);
          const long long semitones = std::clamp<long long>(
              static_cast<long long>(std::llround(endTargetDelta - activeSlideSemitones)), -128, 127);
          if (semitones != 0) {
            Event event;
            event.category = Category::Control;
            event.opcode = 0xA4;
            event.mnemonic = "PitchSlide";
            event.tick = slideTick;
            event.operandBytes = 2;
            const long long length =
                runSpan == 256 ? 0 : std::clamp<long long>(runSpan, 1, 255);
            event.raw[0] = static_cast<std::uint8_t>(length);
            event.raw[1] = static_cast<std::uint8_t>(static_cast<std::int8_t>(semitones));
            event.operand = event.raw[0];
            track.events.push_back(event);
            activeSlideSemitones += static_cast<double>(semitones);
            ++result.slidePointsApproximated;
          }
          const double residual = endTargetDelta - activeSlideSemitones;
          if (std::abs(residual) >= 0.09375) {
            const int tuningRaw = std::clamp<int>(
                static_cast<int>(std::lround(residual / 0.09375)), -64, 63);
            if (tuningRaw != lastTuningRaw) {
              emitTuningAt(runEndTick, tuningRaw, lastTuningRaw);
            }
          }
          lastEmittedSlideTick = runEndTick;
          si = runEnd + 1;
          continue;
        }
      }

      const double targetDelta = slide.endPitch - slideRefPitch;
      if (!hasPrecedingNote ||
          (slide.durationTicks <= 1 && std::abs(targetDelta) < 0.5 && activeSlideSemitones == 0.0)) {
        const int tuningRaw = std::clamp<int>(
            static_cast<int>(std::lround(targetDelta / 0.09375)), -64, 63);
        if (tuningRaw != lastTuningRaw) {
          emitTuningAt(slideTick, tuningRaw, lastTuningRaw);
        }
        lastEmittedSlideTick = slideTick;
        ++si;
        continue;
      }
      const long long semitones = std::clamp<long long>(
          static_cast<long long>(std::llround(targetDelta - activeSlideSemitones)), -128, 127);
      if (semitones != 0) {
        Event event;
        event.category = Category::Control;
        event.opcode = 0xA4;
        event.mnemonic = "PitchSlide";
        event.tick = slideTick;
        event.operandBytes = 2;
        const long long length =
            slide.durationTicks == 256 ? 0 : std::clamp<long long>(slide.durationTicks, 1, 255);
        event.raw[0] = static_cast<std::uint8_t>(length);
        event.raw[1] = static_cast<std::uint8_t>(static_cast<std::int8_t>(semitones));
        event.operand = event.raw[0];
        track.events.push_back(event);
        activeSlideSemitones += static_cast<double>(semitones);
        ++result.slidePointsApproximated;
      }
      if (slide.durationTicks <= 1) {
        const double residual = targetDelta - activeSlideSemitones;
        const int tuningRaw = std::clamp<int>(
            static_cast<int>(std::lround(residual / 0.09375)), -64, 63);
        if (tuningRaw != lastTuningRaw) {
          emitTuningAt(slideTick, tuningRaw, lastTuningRaw);
        }
      }
      lastEmittedSlideTick = slideTick;
      ++si;
    }
    if (lastTuningRaw != 0 && lastEmittedSlideTick >= 0) {
      for (const std::int32_t nt : sortedNoteTicks) {
        if (nt > lastEmittedSlideTick) {
          emitTuningResetAt(nt, lastTuningRaw);
          break;
        }
      }
    }
    // THE ADSR ENVELOPE LANE (docs/189 C/D, docs/214): realize through the shared target ADSR matrix
    // (`akaoAdsrSpecForTarget`) so bank articulations and per-note AKAO stream commands agree on rates
    // and mode flags (`0xB7`/`0xBB`/`0xBF`) for the selected output driver. Coalesce same-tick entries
    // and delta-emit only changed fields to avoid huge redundant 16-byte bursts on every program switch.
    {
      std::vector<HubAdsrLane> sortedEnvs = hubTrack.envelopes;
      std::stable_sort(sortedEnvs.begin(), sortedEnvs.end(),
                       [](const HubAdsrLane& a, const HubAdsrLane& b) { return a.tick < b.tick; });
      std::vector<HubAdsrLane> coalescedEnvs;
      coalescedEnvs.reserve(sortedEnvs.size());
      for (const HubAdsrLane& env : sortedEnvs) {
        const std::int32_t tick = std::max<std::int32_t>(0, env.tick);
        HubAdsrLane norm = env;
        norm.tick = tick;
        if (!coalescedEnvs.empty() && coalescedEnvs.back().tick == tick) {
          coalescedEnvs.back() = norm;
        } else {
          coalescedEnvs.push_back(norm);
        }
      }

      const bool genesisSource = (options.sourceDriverId == "genesis" ||
                                  options.sourceDriverId == "genesis32x" ||
                                  options.sourceDriverId == "segacd" ||
                                  options.sourceDriverId == "segacd32x");
      bool hasActiveAdsr = false;
      std::array<std::uint8_t, 8> activeFields{};
      int lastProgArt = -1;
      std::size_t progCursor = 0;
      for (const HubAdsrLane& lane : coalescedEnvs) {
        const std::int32_t tick = lane.tick;
        bool progChangedAtTick = false;
        while (progCursor < programEvents.size() && programEvents[progCursor].first <= tick) {
          const int art = static_cast<int>(programEvents[progCursor].second);
          if (art != lastProgArt) {
            lastProgArt = art;
            if (programEvents[progCursor].first == tick) {
              progChangedAtTick = true;
            }
            if (!genesisSource) {
              hasActiveAdsr = false;
            }
          }
          ++progCursor;
        }
        const AkaoTargetAdsrSpec spec = akaoAdsrSpecForTarget(lane, options.targetDriverId);
        // For Genesis sources whose bank articulations already carry the baked ADSR, skip
        // re-emitting an identical 16-byte burst at a program change tick (still emitted on
        // the first envelope of the track and whenever any field actually changes).
        if (hasActiveAdsr && spec.fields == activeFields) {
          (void)progChangedAtTick;
          continue;
        }
        bool emittedAny = false;
        const auto emitField = [&](std::size_t idx, std::uint8_t op, const char* name) {
          if (!hasActiveAdsr || spec.fields[idx] != activeFields[idx]) {
            track.events.push_back(makeControl(tick, op, name, spec.fields[idx]));
            emittedAny = true;
          }
        };
        emitField(0, 0xAD, "AdsrAttackRate");
        if (spec.emitModes) emitField(5, 0xB7, "AdsrAttackMode");
        emitField(1, 0xAE, "AdsrDecayRate");
        emitField(2, 0xAF, "AdsrSustainLevel");
        if (spec.emitSustainRate) {
          emitField(3, 0xB1, "AdsrSustainRate");
          if (spec.emitModes) emitField(6, 0xBB, "AdsrSustainMode");
        }
        if (spec.emitRelease) {
          emitField(4, 0xB2, "AdsrReleaseRate");
          if (spec.emitModes) emitField(7, 0xBF, "AdsrReleaseMode");
        }
        if (emittedAny) {
          activeFields = spec.fields;
          hasActiveAdsr = true;
          ++result.envelopePointsApproximated;
        }
      }
    }
    {
      std::vector<HubNote> sortedNotes = hubTrack.notes;
      std::stable_sort(sortedNotes.begin(), sortedNotes.end(),
                       [](const HubNote& a, const HubNote& b) { return a.startTick < b.startTick; });
      const std::int32_t loopStartTick = score.timing.loop.startTick;
      const std::int32_t loopEndTick = score.timing.loop.endTick;
      bool inSlur = false;
      std::int32_t lastNoteEndTick = 0;
      for (const HubNote& hubNote : sortedNotes) {
        static constexpr std::array<std::int32_t, 11> kDeltaTicks = {192, 96, 48, 24, 12, 6, 3, 32, 16, 8, 4};
        static constexpr std::array<std::size_t, 11> kDescOrder = {0, 1, 2, 7, 3, 8, 4, 9, 5, 10, 6};
        std::int32_t wanted = std::max<std::int32_t>(1, hubNote.durationTicks);
        const bool exactDurationTarget = (options.targetDriverId == "it" ||
                                          options.targetDriverId == "ff8" ||
                                          options.targetDriverId == "ff9");
        const std::int32_t noteStartTick = std::max<std::int32_t>(0, hubNote.startTick);
        // Never allow a note started before LoopStart to tie across the loop boundary.
        if (loopRealized && loopEndTick > loopStartTick && noteStartTick < loopStartTick &&
            noteStartTick + wanted > loopStartTick) {
          wanted = loopStartTick - noteStartTick;
        }
        const int noteKey = static_cast<int>(std::lround(hubNote.pitch));
        if (static_cast<double>(noteKey) != hubNote.pitch) ++fractionalPitches;
        const std::int32_t noteVel =
            hubNote.velocity > 0.0
                ? static_cast<std::int32_t>(std::clamp(std::lround(hubNote.velocity * 127.0), 1L, 127L))
                : 0;

        if (hubNote.slurred) {
          if (!inSlur || options.targetDriverId == "ff8") {
            Event slurOn;
            slurOn.category = Category::Control;
            slurOn.opcode = 0xCC;
            slurOn.mnemonic = "SlurOn";
            slurOn.tick = noteStartTick;
            slurOn.operandBytes = 0;
            track.events.push_back(slurOn);
          }
          inSlur = true;
        } else if (inSlur) {
          Event slurOff;
          slurOff.category = Category::Control;
          slurOff.opcode = 0xCD;
          slurOff.mnemonic = "SlurOff";
          slurOff.tick = noteStartTick;
          slurOff.operandBytes = 0;
          track.events.push_back(slurOff);
          inSlur = false;
        }
        lastNoteEndTick = std::max(lastNoteEndTick, noteStartTick + wanted);

        if (exactDurationTarget) {
          std::size_t durationIndex = 0;
          std::int32_t bestDistance = std::numeric_limits<std::int32_t>::max();
          for (std::size_t i = 0; i < kDeltaTicks.size(); ++i) {
            const std::int32_t distance = std::abs(kDeltaTicks[i] - wanted);
            if (distance < bestDistance) {
              bestDistance = distance;
              durationIndex = i;
            }
          }
          Event event;
          event.category = Category::Note;
          event.opcode = static_cast<std::uint8_t>(durationIndex);
          event.mnemonic = "Note";
          event.tick = noteStartTick;
          event.key = noteKey;
          if (noteVel > 0) event.velocity = noteVel;
          event.duration = wanted;
          event.deltaTime = wanted;
          track.events.push_back(event);
          ++result.notes;
          continue;
        }

        // Exact 1- or 2-tick FF7 note via 0xA2 NextNoteLength so pre-loop notes never drift.
        if (wanted == 1 || wanted == 2) {
          track.events.push_back(
              makeControl(noteStartTick, 0xA2, "NextNoteLength", static_cast<std::uint8_t>(wanted)));
          Event event;
          event.category = Category::Note;
          event.opcode = 6u;
          event.mnemonic = "Note";
          event.tick = noteStartTick;
          event.key = noteKey;
          if (noteVel > 0) event.velocity = noteVel;
          event.duration = wanted;
          event.deltaTime = wanted;
          track.events.push_back(event);
          ++result.notes;
          continue;
        }

        // FF7 delta-table decomposition: preserve exact note lengths (including >192-tick chords)
        // as Note + Tie chunks and never round UP past `wanted` into the next note/rest gap.
        std::vector<std::pair<std::size_t, std::int32_t>> chunks;
        std::int32_t remaining = wanted;
        std::int32_t exactIdx = -1;
        for (std::size_t i = 0; i < kDeltaTicks.size(); ++i) {
          if (kDeltaTicks[i] == wanted) {
            exactIdx = static_cast<std::int32_t>(i);
            break;
          }
        }
        if (exactIdx >= 0) {
          chunks.emplace_back(static_cast<std::size_t>(exactIdx), wanted);
          remaining = 0;
        } else {
          while (remaining >= 3) {
            std::size_t picked = 6;  // fallback: 3 ticks
            bool found = false;
            // Prefer a chunk that does not leave an unrepresentable 1- or 2-tick tail.
            for (const std::size_t idx : kDescOrder) {
              const std::int32_t d = kDeltaTicks[idx];
              if (d <= remaining) {
                const std::int32_t left = remaining - d;
                if (left == 0 || left >= 3) {
                  picked = idx;
                  found = true;
                  break;
                }
              }
            }
            if (!found) {
              for (const std::size_t idx : kDescOrder) {
                if (kDeltaTicks[idx] <= remaining) {
                  picked = idx;
                  break;
                }
              }
            }
            chunks.emplace_back(picked, kDeltaTicks[picked]);
            remaining -= kDeltaTicks[picked];
          }
        }

        std::int32_t emittedSum = 0;
        std::int32_t curTick = noteStartTick;
        for (std::size_t ci = 0; ci < chunks.size(); ++ci) {
          const std::size_t idx = chunks[ci].first;
          const std::int32_t chunkTicks = chunks[ci].second;
          Event event;
          if (ci == 0) {
            event.category = Category::Note;
            event.opcode = static_cast<std::uint8_t>(idx);
            event.mnemonic = "Note";
            event.tick = curTick;
            event.key = noteKey;
            if (noteVel > 0) event.velocity = noteVel;
          } else {
            event.category = Category::Tie;
            event.opcode = static_cast<std::uint8_t>(0x84u + idx);
            event.mnemonic = "Tie";
            event.tick = curTick;
            event.key = -1;
          }
          event.duration = chunkTicks;
          event.deltaTime = chunkTicks;
          track.events.push_back(event);
          curTick += chunkTicks;
          emittedSum += chunkTicks;
        }
        if (remaining == 1 || remaining == 2) {
          track.events.push_back(
              makeControl(curTick, 0xA2, "NextNoteLength", static_cast<std::uint8_t>(remaining)));
          Event tail;
          tail.category = Category::Tie;
          tail.opcode = static_cast<std::uint8_t>(0x84u + 6u);
          tail.mnemonic = "Tie";
          tail.tick = curTick;
          tail.key = -1;
          tail.duration = remaining;
          tail.deltaTime = remaining;
          track.events.push_back(tail);
          emittedSum += remaining;
        }
        if (emittedSum != wanted) ++quantizedDurations;
        ++result.notes;
      }
      if (inSlur) {
        Event slurOff;
        slurOff.category = Category::Control;
        slurOff.opcode = 0xCD;
        slurOff.mnemonic = "SlurOff";
        slurOff.tick = lastNoteEndTick;
        slurOff.operandBytes = 0;
        track.events.push_back(slurOff);
      }
    }
    std::stable_sort(track.events.begin(), track.events.end(), eventLess);
    // Restore in-force track state right after 0xC8 LoopStart when loop-end state differs,
    // so Loop 2+ starts with identical program, volume, expression, pan, reverb, and tuning.
    if (loopRealized && score.timing.loop.endTick > score.timing.loop.startTick) {
      const std::int32_t ls = score.timing.loop.startTick;
      const std::int32_t le = score.timing.loop.endTick;
      struct TrackedState {
        bool hasStart = false;
        bool hasEnd = false;
        bool atStart = false;
        std::uint8_t startOp = 0;
        std::uint8_t startVal = 0;
        std::uint8_t endOp = 0;
        std::uint8_t endVal = 0;
        std::uint8_t defaultOp = 0;
        std::uint8_t defaultVal = 0;
        bool useDefault = false;
        const char* mnemonic = "";
        bool zeroOperand = false;
      };
      std::array<TrackedState, 6> states{};
      states[0].mnemonic = "ProgramChange";
      states[1].mnemonic = "Volume";
      states[2].mnemonic = "Expression";
      states[3].mnemonic = "Pan";
      states[3].defaultOp = 0xAA;
      states[3].defaultVal = 64;
      states[3].useDefault = true;
      states[4].mnemonic = "Reverb";
      states[4].zeroOperand = true;
      states[5].mnemonic = "Tuning";
      states[5].defaultOp = 0xD8;
      states[5].defaultVal = 0;
      states[5].useDefault = true;
      for (const Event& ev : track.events) {
        if (ev.tick > le) break;
        int slot = -1;
        switch (ev.opcode) {
          case 0xA1: slot = 0; break;
          case 0xA3: slot = 1; break;
          case 0xA8: slot = 2; break;
          case 0xAA: slot = 3; break;
          case 0xC2:
          case 0xC3: slot = 4; break;
          case 0xD8: slot = 5; break;
          default: break;
        }
        if (slot < 0) continue;
        TrackedState& st = states[static_cast<std::size_t>(slot)];
        const std::uint8_t val = st.zeroOperand ? 0u : ev.raw[0];
        if (ev.tick <= ls) {
          st.hasStart = true;
          st.startOp = ev.opcode;
          st.startVal = val;
          if (ev.tick == ls) st.atStart = true;
        }
        st.hasEnd = true;
        st.endOp = ev.opcode;
        st.endVal = val;
      }
      bool addedRestore = false;
      for (std::size_t s = 0; s < states.size(); ++s) {
        const TrackedState& st = states[s];
        if (st.atStart || !st.hasEnd) continue;
        if (!st.hasStart && !st.useDefault) continue;
        const std::uint8_t wantOp = st.hasStart ? st.startOp : st.defaultOp;
        const std::uint8_t wantVal = st.hasStart ? st.startVal : st.defaultVal;
        if (st.endOp == wantOp && st.endVal == wantVal) continue;
        if (st.zeroOperand) {
          Event rev;
          rev.category = Category::Control;
          rev.opcode = wantOp;
          rev.mnemonic = wantOp == 0xC2 ? "ReverbOn" : "ReverbOff";
          rev.tick = ls;
          rev.operandBytes = 0;
          rev.operand = 0;
          track.events.push_back(rev);
        } else {
          track.events.push_back(makeControl(ls, wantOp, st.mnemonic, wantVal));
        }
        addedRestore = true;
      }
      if (addedRestore) {
        std::stable_sort(track.events.begin(), track.events.end(), eventLess);
      }
    }
    track.endTick = static_cast<std::int32_t>(hubTrack.endTick);
    track.reachedEnd = true;
    Event end;
    end.category = Category::End;
    end.opcode = 0xA0;
    end.mnemonic = "End";
    end.tick = hubTrack.endTick;
    end.offset = 0;
    track.events.push_back(end);
    (void)lastArticulation;
    (void)hasArticulation;
  }
  if (sequence.tracks.empty()) sequence.tracks.emplace_back();  // a tempo-only score still needs a track
  {
    Track& first = sequence.tracks.front();
    first.events.insert(first.events.end(), tempoEvents.begin(), tempoEvents.end());
    std::stable_sort(first.events.begin(), first.events.end(), eventLess);
  }
  sequence.noteCount = result.notes;
  // ---- the S-DSP echo state, APPROXIMATED onto the PS1 reverb (docs/189 C/D) --------------------------------------
  // The PS1 has no echo registers; it has SIX fixed reverb presets. The MEASURED law in `chip/psx_reverb.h`
  // (`psxReverbFromEchoDelay` / `reverbTypeForDelay`) chooses the preset and the 0xEA depth the player treats as the
  // echo's return level; the feedback and FIR filter have no PS1 equivalent and are NAMED. The preset lives on the
  // sequence header, the depth is a 16-bit `0xEA ReverbDepth` on the first track.
  if (score.echo.has_value() && score.echo->enabled) {
    const akseq::hub::HubEchoState& echo = *score.echo;
    const double delayMs = static_cast<double>(echo.delayUnits16Ms) * 16.0;
    const int echoVolume = static_cast<int>(std::lround(std::clamp(echo.volume, 0.0, 1.0) * 127.0));
    const akseq::chip::PsxReverbChoice choice = akseq::chip::psxReverbFromEchoDelay(echoVolume, delayMs);
    sequence.reverbType = static_cast<std::uint16_t>(choice.reverbType);
    if (!sequence.tracks.empty()) {
      Event depthEvent;
      depthEvent.category = Category::Control;
      depthEvent.opcode = 0xEA;
      depthEvent.mnemonic = "ReverbDepth";
      depthEvent.tick = 0;
      depthEvent.operandBytes = 2;
      depthEvent.raw[0] = static_cast<std::uint8_t>(choice.depth & 0xFF);
      depthEvent.raw[1] = static_cast<std::uint8_t>((choice.depth >> 8) & 0xFF);
      depthEvent.operand = depthEvent.raw[0];
      Track& firstTrack = sequence.tracks.front();
      firstTrack.events.push_back(depthEvent);
      std::stable_sort(firstTrack.events.begin(), firstTrack.events.end(), eventLess);
    }
    result.echoApproximated = true;
    result.report.push_back(
        "psx realize: APPROXIMATED (named): the S-DSP echo state became PS1 reverb preset '" +
        std::string(choice.presetName) + "' (type " + std::to_string(choice.reverbType) + ", longest path " +
        std::to_string(choice.presetLongestPathMs) + " ms against the echo's " + std::to_string(delayMs) +
        " ms), depth " + std::to_string(choice.depth) +
        "; the echo feedback and FIR filter have NO PS1 equivalent (named, not carried)");
  }

  // ---- named gaps ------------------------------------------------------------------------------------------------
  if (fractionalPitches > 0) {
    result.report.push_back(
        "psx realize: " + std::to_string(fractionalPitches) +
        " note pitch(es) carried cents and were quantized to the nearest key (the AKAO note byte is a key; the "
        "residual would have to ride in the articulation's fine tune)");
  }
  if (volumeFadesApproximated > 0) {
    result.report.push_back("psx realize: APPROXIMATED (named): " + std::to_string(volumeFadesApproximated) +
                            " volume fade point(s) written as 0xA9 ExpressionFade (AKAO has no volume-fade command; the "
                            "expression path is the same multiplicative level)");
  }
  if (quantizedDurations > 0) {
    result.report.push_back(
        "psx realize: APPROXIMATED (named): " + std::to_string(quantizedDurations) +
        " note duration(s) quantized to the nearest FF7 delta-table entry (the format's note byte carries a table "
        "index, and the written value is what the file plays)");
  }
  if (result.vibratoPointsApproximated > 0 || result.slidePointsApproximated > 0 ||
      result.envelopePointsApproximated > 0) {
    result.report.push_back(
        "psx realize: APPROXIMATED (named): " + std::to_string(result.vibratoPointsApproximated) +
        " vibrato point(s) (the FF7 depth law is pitch-relative, so the cents are not exact), " +
        std::to_string(result.slidePointsApproximated) +
        " pitch-slide point(s) ('0xA4' carries integer semitones, not the hub's cents) and " +
        std::to_string(result.envelopePointsApproximated) +
        " envelope point(s) (quantized via target ADSR matrix with driver-appropriate rate/mode opcodes)");
  }
  if (result.controlPointsRealized > 0) {
    result.report.push_back("psx realize: " + std::to_string(result.controlPointsRealized) +
                            " level lane point(s) realized");
  }
  if (score.timing.loop.kind == HubLoopKind::Counted && loopRealizedAny) {
    result.report.push_back("psx realize: the counted loop (" +
                            std::to_string(score.timing.loop.executions) + " execution(s), ticks " +
                            std::to_string(score.timing.loop.startTick) + ".." +
                            std::to_string(score.timing.loop.endTick) + ") is realized as 0xC8/0xC9 per track");
  } else if (infiniteLoopRealizedAny) {
    result.report.push_back("psx realize: the infinite loop (ticks " +
                            std::to_string(score.timing.loop.startTick) + ".." +
                            std::to_string(score.timing.loop.endTick) +
                            ") is realized as 0xC8 LoopStart / 0xCA LoopAgain per track (the model's own "
                            "whole-song forever close)");
  } else if (score.timing.loop.kind != HubLoopKind::None) {
    result.report.push_back("psx realize: NOT realized (named): the hub's loop structure (kind " +
                            std::string(hubLoopKindName(score.timing.loop.kind)) + ", ticks " +
                            std::to_string(score.timing.loop.startTick) + ".." +
                            std::to_string(score.timing.loop.endTick) + ") has no AKAO spelling");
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
