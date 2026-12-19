// Akao Sequencer — the ONE session plan + native S-DSP session engine build. See session_build.h.

#include "akseq/play/session_build.h"

#include "akseq/codec/akao/akao_seq.h"
#include "akseq/hub/document.h"
#include "akseq/hub/hub_score.h"
#include "akseq/play/spc_material.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace akseq::play {
namespace {

// The plan's first sounding tick, for the build summary: -1 when no track has a note. A caller reads it to tell
// "the plan is right but the song starts late" from "the plan lost its notes", which two rounds of SNES reports
// needed to separate.
std::int32_t firstNoteTick(const HubSchedule& plan) {
  std::int32_t first = -1;
  for (const ScheduleTrack& track : plan.tracks) {
    if (track.notes.empty()) continue;
    if (first < 0 || track.notes.front().startTick < first) first = track.notes.front().startTick;
  }
  return first;
}

double planBpm(const HubSchedule& plan) {
  return (plan.tempoMap.empty() || !(plan.tempoMap.front().bpm > 0.0)) ? 0.0 : plan.tempoMap.front().bpm;
}

}  // namespace

std::string sdspEchoLabel(bool present, bool enabled) {
  if (!present) return " snesEcho[absent]";
  return enabled ? " snesEcho[present,enabled]" : " snesEcho[present,disabled]";
}

SessionPlan buildSessionPlan(const SessionPlanRequest& request) {
  SessionPlan out;
  // THE AUTHORITATIVE CARRIER WINS (docs/158 D158-4): when the shell has declared the session's hub carrier
  // authoritative because it DIVERGES from the document, the plan is the carrier's, not a fresh projection of the
  // stale native document. The report line names which source was used so a surface can say so.
  if (request.hubCarrier != nullptr) {
    out.source = "session hub carrier (HUB0 authoritative)";
    out.echoPresent = request.hubCarrier->echo.has_value();
    out.echoEnabled = request.hubCarrier->echo.has_value() && request.hubCarrier->echo->enabled;
    out.plan = scheduleFromHub(*request.hubCarrier);
  } else if (request.document != nullptr) {
    akseq::hub::DocumentProjectionOptions options;
    options.sourceDriver = request.sourceDriverId;
    options.sourceContainer = request.sourceContainer;
    options.velocities = request.velocities;
    options.decodedAt.clear();  // deterministic: no clock in a check, and two builds of one song are comparable
    options.nativeAnchor = true;
    const akseq::hub::DocumentProjectionResult projection =
        akseq::hub::projectDocument(*request.document, request.bank, options);
    if (!projection.projected) {
      out.refusal = "the document has no hub projection: " + projection.reason;
      return out;
    }
    out.source = "document projection";
    out.echoPresent = projection.score.echo.has_value();
    out.echoEnabled = projection.score.echo.has_value() && projection.score.echo->enabled;
    out.plan = scheduleFromHub(projection.score);
  } else {
    out.refusal = "no document and no hub carrier were given to the plan build";
    return out;
  }
  std::string validationError;
  if (!validateHubSchedule(out.plan, &validationError)) {
    out.refusal = "the plan failed validation: " + validationError;
    return out;
  }
  // A PLAN WITH NO TEMPO CANNOT BE AUDITIONED HONESTLY THROUGH THE ENGINE. The preview keeps the documented Player
  // fallback rather than sounding the engine's default rate (docs/189 189.24); the loaded session's transport owns
  // its rate and is allowed to build, so this refusal is the ONE caller-specific rule in the module.
  if (request.requireTempo && planBpm(out.plan) <= 0.0) {
    out.refusal = "the plan states no tempo (bpm 0), so the engine would audition its default rate";
    return out;
  }
  return out;
}

SdspSessionBuild buildSdspSession(const SdspSessionRequest& request) {
  SdspSessionBuild out;
  SessionPlan planned = buildSessionPlan(request.plan);
  out.plan = std::move(planned.plan);
  out.planSource = planned.source;
  out.echoPresent = planned.echoPresent;
  out.echoEnabled = planned.echoEnabled;
  if (!planned.refusal.empty()) {
    out.refusal = std::move(planned.refusal);
    return out;
  }
  // THE MATERIAL: the snapshot's own ARAM through the DIR page, joined to the bank's rows by the SHARED reader
  // (`buildSpcSdspMaterial`). The preview and the session both reach this line with the same bytes, so a row can
  // never mean one DIR entry to a preview and another to the song.
  const SpcSdspMaterial material =
      buildSpcSdspMaterial(request.material.aram, request.material.directoryPage, request.plan.bank,
                           request.material.dspRegisters);
  out.bankRows = request.plan.bank != nullptr ? request.plan.bank->articulations.size() : 0;
  out.sampleRows = material.samples.size();
  out.dirSamples = material.resolved;
  if (material.resolved == 0) {
    out.refusal = "no DIR sample could be read from the snapshot";
    return out;
  }
  akseq::play::SdspEngineConfig config;
  config.sampleRate =
      request.sampleRate > 0.0 ? static_cast<unsigned>(std::lround(request.sampleRate)) : 44100u;
  config.masterVolume = 0.5;  // fallback MVOL stand-in when the snapshot carries no $0C/$1C register pair
  config.useStereoMasterVolume = material.hasMasterVolume;
  config.masterVolumeLeft = material.masterVolumeLeft;
  config.masterVolumeRight = material.masterVolumeRight;
  config.songMasterGain = material.songMasterGain;
  config.pitchModulationMask = material.pitchModulationMask;  // the snapshot's own PMON routing
  config.noiseMask = material.noiseMask;                      // NON: which voices output the shared noise generator
  config.noiseRate = material.noiseRate;                      // FLG bits 0..4: the one noise clock
  config.targetDriver = request.targetDriverId;
  config.samples = material.samples;
  auto renderer = std::make_unique<SdspRenderer>(config);
  std::string engineError;
  if (!renderer->configureFromPlan(out.plan, &engineError)) {
    out.refusal = engineError;
    return out;
  }
  out.planNotes = renderer->plannedNotes();
  out.planNotesWithSample = renderer->plannedNotesWithSample();
  // A FAMILY WHOSE HUB SAMPLE ORDINALS ARE NOT DIR SLOTS MUST BE REFUSED BY NAME (docs/189 P4). Starting zero notes
  // and counting them "missing" is a silent failure, so no engine is handed back and the reason names the gap.
  if (out.planNotes > 0 && out.planNotesWithSample == 0) {
    std::size_t knownSlots = 0;
    if (request.plan.bank != nullptr) {
      for (const AkaoArticulation& articulation : request.plan.bank->articulations) {
        if (articulation.sourceDirSlot != 0xFFFF) ++knownSlots;
      }
    }
    out.refusal = "the plan's sample identities do not resolve to the snapshot's DIR entries for this family "
                  "(measured: " +
                  std::to_string(out.planNotes) + " planned note(s), none resolve; sample rows " +
                  std::to_string(out.sampleRows) + ", resolved " + std::to_string(out.dirSamples) + ", bank rows " +
                  std::to_string(out.bankRows) + ", known DIR slots " + std::to_string(knownSlots) + ")";
    return out;
  }
  // WHAT THE ENGINE TOOK FROM THE SNAPSHOT (docs/189 P3c-3 part 3): the resolved rows' BRR bytes plus the echo delay
  // line the plan's own echo state needs (EDL x 16 ms units x 2048 bytes). The ARAM pane prints these when this
  // engine is the running unit, instead of the PS1 SPU's 512 KiB.
  // THE BUDGET IS THE UNION OF THE ARAM SPANS, NOT THE SUM OF ROW LENGTHS. Two bank rows can name the
  // same DIR sample (MMX2's stereo pairs, shared percussion rows), and the old sum counted those bytes
  // twice: Weather Wizard read 92K/64K "143%" while the engine's own material was inside the 64 KiB.
  // Rows that do not carry an ARAM span (IT/GC PCM) keep their byte length.
  std::vector<std::pair<std::uint32_t, std::uint32_t>> spans;
  std::size_t unspannedBytes = 0;
  for (const SdspSampleSource& sample : material.samples) {
    if (sample.brr.empty()) continue;
    if (sample.aramEnd > sample.aramStart) {
      spans.emplace_back(sample.aramStart, sample.aramEnd);
    } else {
      unspannedBytes += sample.brr.size();
    }
  }
  std::sort(spans.begin(), spans.end());
  std::size_t unionBytes = 0;
  std::uint32_t runStart = 0;
  std::uint32_t runEnd = 0;
  bool runOpen = false;
  for (const auto& span : spans) {
    if (!runOpen) {
      runStart = span.first;
      runEnd = span.second;
      runOpen = true;
    } else if (span.first <= runEnd) {
      runEnd = std::max(runEnd, span.second);
    } else {
      unionBytes += runEnd - runStart;
      runStart = span.first;
      runEnd = span.second;
    }
  }
  if (runOpen) unionBytes += runEnd - runStart;
  out.brrBytes = unionBytes + unspannedBytes;
  if (out.echoPresent && out.echoEnabled && out.plan.echo.has_value()) {
    const std::size_t units = std::min<std::size_t>(out.plan.echo->delayUnits16Ms, 15);
    out.echoBytes = units * 2048u;
  }
  // THE SUMMARY every surface prints, in the shape the session probe and the preview label have used since docs/189
  // P3c-3, so a check never has to learn a second vocabulary to compare the two routes.
  out.summary = "plan source: " + out.planSource + "; plan " + std::to_string(out.planNotes) + " note(s), " +
                std::to_string(out.planNotesWithSample) + " with a resolved sample, first note tick " +
                std::to_string(firstNoteTick(out.plan)) + ", length " + std::to_string(out.plan.lengthTicks) +
                ", bpm " + std::to_string(planBpm(out.plan)) + "; " + std::to_string(out.sampleRows) +
                " sample row(s), " + std::to_string(out.dirSamples) + " resolved; bank " +
                std::to_string(out.bankRows) + " row(s); audioRate " + std::to_string(config.sampleRate) +
                // THE ECHO STATE BELONGS TO THE SUMMARY, not to a caller's private label: the session and the preview
                // must be comparable on it, and the user's SMRPG report ("the echo is not working") is exactly the
                // question "does the plan the engine got carry the song's echo?".
                ";" + sdspEchoLabel(out.echoPresent, out.echoEnabled);
  out.renderer = std::move(renderer);
  return out;
}

}  // namespace akseq::play
