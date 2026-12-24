// Akao Sequencer — hub planner core and fidelity ledger (docs/156 increment 6).

#include "akseq/hub/planner.h"
#include "akseq/hub/bank_budget.h"
#include "akseq/hub/structure.h"

#include <algorithm>
#include <cstddef>
#include <string>
#include <vector>

namespace akseq::hub {
namespace {

using config::EffectSupport;
using config::MidiEffectFamily;

struct Decision {
  const char* support = "baked";
  std::string reason;
  bool keep = false;
};

bool isSnesTarget(std::string_view driverId) {
  return driverId == "ff4" || driverId == "ff5" || driverId == "ff6" || driverId == "ct" ||
         driverId == "rd" || driverId == "lufia1" || driverId == "lufia2" || driverId == "smw" ||
         driverId == "smas" || driverId == "alttp" || driverId == "actraiser" || driverId == "actraiser2" ||
         driverId == "sd2" || driverId == "sd3" || driverId == "smrpg";
}

Decision decide(const config::TargetEffectCapabilities* capabilities, MidiEffectFamily family) {
  if (capabilities == nullptr) {
    // The capability header's own fallback: an unknown target may carry nothing we can prove.
    return Decision{"baked", "unknown target: the hub cannot prove a native form, so everything is baked",
                    false};
  }
  const EffectSupport support = config::supportFor(*capabilities, family);
  // An LFO family — native OR translated — needs a derivable physical rate law: the hub stores Hz, and the
  // capability row's own `akaoRateLaw=false` says the target's formula is different, so filling its rate
  // operand from the hub would be a fabrication. The baked form is the honest offer for either support level.
  if ((family == MidiEffectFamily::Vibrato || family == MidiEffectFamily::Tremolo ||
       family == MidiEffectFamily::PanLfo) &&
      !capabilities->vibrato.akaoRateLaw &&
      (support == EffectSupport::Native || support == EffectSupport::Translated)) {
    return Decision{"baked", "the target's LFO rate law is not derivable (capability row says "
                             "akaoRateLaw=false), so the hub cannot fill its rate operand",
                    false};
  }
  switch (support) {
    case EffectSupport::Native:
      return Decision{"native", "the target carries the model's own form (capability table)", true};
    case EffectSupport::Translated:
      return Decision{"translated", "the target writer translates the model command (capability table)",
                      true};
    case EffectSupport::Baked:
      return Decision{"baked", "the target has no command for this family; a writer must bake it into "
                               "levels/notes/programs",
                      false};
    case EffectSupport::Dropped:
      return Decision{"dropped", "no representation and no honest bake on this target", false};
  }
  return Decision{"baked", "unrecognised capability row", false};
}

std::size_t controlCount(const HubScore& score, HubLevelParam param) {
  std::size_t total = 0;
  for (const HubTrack& track : score.tracks) {
    for (const HubControlPoint& control : track.controls) {
      if (control.param == param) ++total;
    }
  }
  return total;
}

std::size_t vibratoCount(const HubScore& score) {
  std::size_t total = 0;
  for (const HubTrack& track : score.tracks) total += track.vibratos.size();
  return total;
}

std::size_t slideCount(const HubScore& score) {
  std::size_t total = 0;
  for (const HubTrack& track : score.tracks) total += track.slides.size();
  return total;
}

std::size_t envelopeCount(const HubScore& score) {
  std::size_t total = 0;
  for (const HubTrack& track : score.tracks) total += track.envelopes.size();
  return total;
}

MidiEffectFamily familyOfParam(HubLevelParam param) {
  switch (param) {
    case HubLevelParam::Volume: return MidiEffectFamily::Levels;
    case HubLevelParam::Expression: return MidiEffectFamily::Expression;
    case HubLevelParam::Pan: return MidiEffectFamily::Pan;
    case HubLevelParam::ReverbSend: return MidiEffectFamily::ReverbSend;
  }
  return MidiEffectFamily::Levels;
}

void removeControls(HubScore* score, HubLevelParam param) {
  for (HubTrack& track : score->tracks) {
    track.controls.erase(std::remove_if(track.controls.begin(), track.controls.end(),
                                        [param](const HubControlPoint& control) {
                                          return control.param == param;
                                        }),
                         track.controls.end());
  }
}

void addEntry(PlannedScore* planned, std::string_view target, MidiEffectFamily family,
              std::string field, const Decision& decision, std::string sourceValue) {
  PlannerEntry entry;
  entry.target = std::string(target);
  entry.family = family;
  entry.field = std::move(field);
  entry.support = decision.support;
  entry.reason = decision.reason;
  entry.sourceValue = std::move(sourceValue);
  planned->ledger.push_back(std::move(entry));
}

std::vector<HubControlPoint> paramPoints(const std::vector<HubControlPoint>& controls,
                                         HubLevelParam param) {
  std::vector<HubControlPoint> points;
  for (const HubControlPoint& control : controls) {
    if (control.param == param) points.push_back(control);
  }
  return points;
}
// Does a point-level lane survive unchanged between source and projection?
bool samePoints(const std::vector<HubControlPoint>& a, const std::vector<HubControlPoint>& b) {
  if (a.size() != b.size()) return false;
  for (std::size_t i = 0; i < a.size(); ++i) {
    if (a[i].tick != b[i].tick || a[i].param != b[i].param || a[i].value != b[i].value ||
        a[i].fadeTicks != b[i].fadeTicks) {
      return false;
    }
  }
  return true;
}

const PlannerEntry* findEntry(const PlannedScore& planned, MidiEffectFamily family,
                              const std::string& field) {
  for (const PlannerEntry& entry : planned.ledger) {
    if (entry.family == family && entry.field == field) return &entry;
  }
  return nullptr;
}

bool isLossClaim(const std::string& support) {
  return support == "baked" || support == "dropped" || support == "approximated";
}

bool keepsClaim(const std::string& support) {
  return support == "native" || support == "translated";
}

int familyCount(const HubScore& score, MidiEffectFamily family, const std::string& field) {
  switch (family) {
    case MidiEffectFamily::Levels:
      return static_cast<int>(field == "volume" ? controlCount(score, HubLevelParam::Volume) : 0);
    case MidiEffectFamily::Expression:
      return static_cast<int>(controlCount(score, HubLevelParam::Expression));
    case MidiEffectFamily::Pan:
      return static_cast<int>(controlCount(score, HubLevelParam::Pan));
    case MidiEffectFamily::ReverbSend:
      return field == "echo" ? (score.echo.has_value() ? 1 : 0)
                             : static_cast<int>(controlCount(score, HubLevelParam::ReverbSend));
    case MidiEffectFamily::Vibrato: return static_cast<int>(vibratoCount(score));
    case MidiEffectFamily::PitchSlide: return static_cast<int>(slideCount(score));
    case MidiEffectFamily::Adsr: return static_cast<int>(envelopeCount(score));
    default: return -1;  // a family the planner never removes (carried for the writer)
  }
}

}  // namespace

PlannedScore planHubScore(const HubScore& source, std::string_view targetDriverId) {
  PlannedScore planned;
  planned.score = source;
  planned.score.provenance.sourceDriver = source.provenance.sourceDriver;  // provenance unchanged
  const config::TargetEffectCapabilities* capabilities =
      config::targetEffectCapabilities(targetDriverId);

  std::size_t removed = 0;

  // ---- level lanes (H3a seed) ----------------------------------------------------------------
  for (const HubLevelParam param :
       {HubLevelParam::Volume, HubLevelParam::Expression, HubLevelParam::Pan, HubLevelParam::ReverbSend}) {
    const std::size_t count = controlCount(source, param);
    if (count == 0) continue;
    const MidiEffectFamily family = familyOfParam(param);
    const Decision decision = decide(capabilities, family);
    addEntry(&planned, targetDriverId, family, hubLevelParamName(param), decision,
             std::to_string(count) + " point(s)");
    if (!decision.keep) {
      removeControls(&planned.score, param);
      ++removed;
    }
  }

  // ---- pitch/effect lanes (H3b seed) ---------------------------------------------------------
  {
    const std::size_t count = vibratoCount(source);
    if (count > 0) {
      const Decision decision = decide(capabilities, MidiEffectFamily::Vibrato);
      addEntry(&planned, targetDriverId, MidiEffectFamily::Vibrato, "lane", decision,
               std::to_string(count) + " gesture(s)");
      if (!decision.keep) {
        for (HubTrack& track : planned.score.tracks) track.vibratos.clear();
        ++removed;
      }
    }
    const std::size_t slides = slideCount(source);
    if (slides > 0) {
      const Decision decision = decide(capabilities, MidiEffectFamily::PitchSlide);
      addEntry(&planned, targetDriverId, MidiEffectFamily::PitchSlide, "lane", decision,
               std::to_string(slides) + " slide(s)");
      if (!decision.keep) {
        for (HubTrack& track : planned.score.tracks) track.slides.clear();
        ++removed;
      }
    }
    const std::size_t envelopes = envelopeCount(source);
    if (envelopes > 0) {
      const Decision decision = decide(capabilities, MidiEffectFamily::Adsr);
      addEntry(&planned, targetDriverId, MidiEffectFamily::Adsr, "lane", decision,
               std::to_string(envelopes) + " envelope(s)");
      if (!decision.keep) {
        for (HubTrack& track : planned.score.tracks) track.envelopes.clear();
        ++removed;
      }
    }
  }

  // ---- the S-DSP echo (SNES source state) ----------------------------------------------------
  if (source.echo.has_value()) {
    const bool snesTarget = isSnesTarget(targetDriverId);
    PlannerEntry entry;
    entry.target = std::string(targetDriverId);
    entry.family = MidiEffectFamily::ReverbSend;
    entry.field = "echo";
    entry.sourceValue = "S-DSP echo state (EDL/EFB/EVOL/FIR/EON)";
    if (snesTarget) {
      entry.support = "native";
      entry.reason = "the target is an S-DSP family driver and carries the echo state";
    } else {
      entry.support = "approximated";
      entry.reason = "the target has a reverb send but no S-DSP echo parameters; the send is approximated "
                     "by the target's reverb preset";
      planned.score.echo.reset();
      ++removed;
    }
    planned.ledger.push_back(std::move(entry));
  }

  // ---- families the planner carries for the WRITER (no lane to filter) -------------------------
  auto carry = [&](MidiEffectFamily family, const char* field, std::string sourceValue) {
    const Decision decision = decide(capabilities, family);
    addEntry(&planned, targetDriverId, family, field, decision, std::move(sourceValue));
  };
  {
    bool anyVelocity = false;
    bool anyFractionalPitch = false;
    for (const HubTrack& track : source.tracks) {
      for (const HubNote& note : track.notes) {
        if (note.velocity != 1.0) anyVelocity = true;
        if (note.pitch != static_cast<double>(static_cast<int>(note.pitch))) anyFractionalPitch = true;
      }
    }
    if (anyVelocity) carry(MidiEffectFamily::Velocity, "notes", "per-note velocity present");
    if (anyFractionalPitch) carry(MidiEffectFamily::Tuning, "notes", "cents residual on note pitches");
  }
  if (source.timing.loop.kind == HubLoopKind::Counted) {
    carry(MidiEffectFamily::CountedLoop, "loop", "counted loop with " +
                                                     std::to_string(source.timing.loop.executions) +
                                                     " execution(s)");
  } else if (source.timing.loop.kind == HubLoopKind::Infinite) {
    carry(MidiEffectFamily::SongLoop, "loop", "whole-song loop");
  }
  if (!source.timing.tempoMap.empty()) {
    carry(MidiEffectFamily::Tempo, "map", std::to_string(source.timing.tempoMap.size()) + " tempo point(s)");
  }
  if (!source.timing.meterMap.empty()) {
    carry(MidiEffectFamily::Meter, "map", std::to_string(source.timing.meterMap.size()) + " meter point(s)");
  }
  if (!source.instruments.empty()) {
    carry(MidiEffectFamily::ProgramChange, "instruments",
          std::to_string(source.instruments.size()) + " instrument(s)");
    bool anyDrum = false;
    bool anySplit = false;
    for (const HubInstrument& instrument : source.instruments) {
      if (instrument.kind == HubInstrument::Kind::Drum) anyDrum = true;
      if (instrument.regions.size() > 1) anySplit = true;
    }
    if (anyDrum) carry(MidiEffectFamily::DrumKit, "instruments", "drum instruments present");
    if (anySplit) carry(MidiEffectFamily::KeySplit, "instruments", "multisample regions present");
  }
  if (!source.samples.empty()) {
    carry(MidiEffectFamily::BankSelect, "samples",
          std::to_string(source.samples.size()) + " sample(s)");
    // H3d seed: the target's memory budget is checked against the transcoded estimate. An overflow is a real
    // loss the projection must name; an incomplete estimate is named as unknown, never reported as a fit.
    const BankBudgetEstimate estimate = estimateBankBudget(source, targetDriverId);
    if (!estimate.known) {
      planned.report.push_back("planner: bank budget unknown: " + estimate.notes.front());
    } else if (!estimate.complete) {
      planned.report.push_back("planner: bank budget INCOMPLETE for target '" +
                               std::string(targetDriverId) + "': " +
                               std::to_string(estimate.unknownSamples) +
                               " sample(s) have no source size/encoding law");
    } else {
      planned.report.push_back("planner: bank budget for target '" + std::string(targetDriverId) +
                               "': " + estimate.notes.front());
      if (!estimate.fits) {
        PlannerEntry budgetEntry;
        budgetEntry.target = std::string(targetDriverId);
        budgetEntry.family = MidiEffectFamily::BankSelect;
        budgetEntry.field = "budget";
        budgetEntry.support = "dropped";
        budgetEntry.sourceValue = std::to_string(estimate.estimatedTargetBytes) + " bytes estimated";
        budgetEntry.reason = "the sample library does not fit the target's memory budget (" +
                             std::to_string(estimate.budgetBytes) + " bytes); a writer must drop or "
                             "re-encode samples";
        planned.ledger.push_back(std::move(budgetEntry));
      }
    }
  }

  // ---- structure (H3e seed) -----------------------------------------------------------------
  {
    const StructureCheck structure = checkStructure(source, targetDriverId);
    std::string line = "planner structure: " + std::to_string(structure.modelTracks) +
                       " part(s) vs target ceiling " +
                       (structure.targetMaxTracks > 0 ? std::to_string(structure.targetMaxTracks)
                                                      : std::string("none"));
    line += "; peak " + std::to_string(structure.peakNotes) + " simultaneous note(s) vs " +
            (structure.targetVoices > 0 ? std::to_string(structure.targetVoices) + " voice(s)"
                                        : std::string("an unknown voice count"));
    if (!structure.budgetKnown) line += " (target budget unknown)";
    planned.report.push_back(line);
    for (const std::string& loss : structure.losses) {
      planned.report.push_back("planner structure loss: " + loss);
    }
    for (const std::string& note : structure.notes) {
      planned.report.push_back("planner: " + note);
    }
  }

  std::size_t nonNative = 0;
  for (const PlannerEntry& entry : planned.ledger) {
    if (entry.support != "native" && entry.support != "translated") ++nonNative;
  }
  planned.report.push_back("planner: target '" + std::string(targetDriverId) + "': " +
                           std::to_string(planned.ledger.size()) + " family decision(s), " +
                           std::to_string(removed) + " lane(s) removed, " +
                           std::to_string(nonNative) + " loss(es) named");
  for (const PlannerEntry& entry : planned.ledger) {
    if (entry.support == "native" || entry.support == "translated") continue;
    planned.report.push_back("planner loss: " +
                             std::string(config::midiEffectFamilyName(entry.family)) + "/" +
                             entry.field + " -> " + entry.support + " (" + entry.reason + ")");
  }
  return planned;
}

LedgerAudit auditFidelityLedger(const HubScore& source, const PlannedScore& planned) {
  LedgerAudit audit;
  const HubScore& out = planned.score;

  if (source.timing.ticksPerQuarter != out.timing.ticksPerQuarter ||
      source.timing.lengthTicks != out.timing.lengthTicks ||
      source.timing.tempoMap.size() != out.timing.tempoMap.size() ||
      source.timing.meterMap.size() != out.timing.meterMap.size() ||
      source.timing.loop.kind != out.timing.loop.kind) {
    audit.missing.push_back("timing: the projection changed timing without a ledger entry");
  }
  if (source.tracks.size() != out.tracks.size()) {
    audit.missing.push_back("tracks: the track count changed");
  }
  const std::size_t trackCount = std::min(source.tracks.size(), out.tracks.size());
  for (std::size_t t = 0; t < trackCount; ++t) {
    const HubTrack& a = source.tracks[t];
    const HubTrack& b = out.tracks[t];
    if (a.notes.size() != b.notes.size()) {
      audit.missing.push_back("notes: track " + std::to_string(t) + " note count changed");
    }
    for (std::size_t i = 0; i < std::min(a.notes.size(), b.notes.size()); ++i) {
      if (a.notes[i].startTick != b.notes[i].startTick || a.notes[i].pitch != b.notes[i].pitch ||
          a.notes[i].durationTicks != b.notes[i].durationTicks ||
          a.notes[i].velocity != b.notes[i].velocity) {
        audit.missing.push_back("notes: track " + std::to_string(t) + " note " + std::to_string(i) +
                                " changed");
        break;
      }
    }
  }

  // Level lanes: every changed/removed control group needs a non-native ledger entry naming it.
  for (const HubLevelParam param :
       {HubLevelParam::Volume, HubLevelParam::Expression, HubLevelParam::Pan, HubLevelParam::ReverbSend}) {
    const std::vector<HubControlPoint> empty;
    const std::size_t sourceCount = controlCount(source, param);
    const std::size_t outCount = controlCount(out, param);
    bool changed = sourceCount != outCount;
    if (!changed) {
      // Compare THIS parameter's points through the tracks: comparing whole control vectors would report a
      // difference for parameters the fixture does not carry at all.
      for (std::size_t t = 0; t < trackCount && !changed; ++t) {
        changed = !samePoints(paramPoints(source.tracks[t].controls, param),
                              paramPoints(out.tracks[t].controls, param));
      }
    }
    if (!changed) continue;
    const MidiEffectFamily family = familyOfParam(param);
    const PlannerEntry* entry = findEntry(planned, family, hubLevelParamName(param));
    if (entry == nullptr) {
      audit.missing.push_back(std::string("levels/") + hubLevelParamName(param) +
                              ": changed with no ledger entry");
    } else if (keepsClaim(entry->support)) {
      audit.falseClaims.push_back(std::string("levels/") + hubLevelParamName(param) +
                                  ": ledger says " + entry->support + " but the lane changed");
    }
  }

  // Pitch/effect lanes.
  const struct {
    MidiEffectFamily family;
    const char* field;
    std::size_t sourceCount;
    std::size_t outCount;
  } lanes[] = {
      {MidiEffectFamily::Vibrato, "lane", vibratoCount(source), vibratoCount(out)},
      {MidiEffectFamily::PitchSlide, "lane", slideCount(source), slideCount(out)},
      {MidiEffectFamily::Adsr, "lane", envelopeCount(source), envelopeCount(out)},
  };
  for (const auto& lane : lanes) {
    if (lane.sourceCount == lane.outCount) continue;
    const PlannerEntry* entry = findEntry(planned, lane.family, lane.field);
    if (entry == nullptr) {
      audit.missing.push_back(std::string(config::midiEffectFamilyName(lane.family)) +
                              "/lane: changed with no ledger entry");
    } else if (keepsClaim(entry->support)) {
      audit.falseClaims.push_back(std::string(config::midiEffectFamilyName(lane.family)) +
                                  "/lane: ledger says " + entry->support + " but the lane changed");
    }
  }

  // Echo presence.
  if (source.echo.has_value() != out.echo.has_value()) {
    const PlannerEntry* entry = findEntry(planned, MidiEffectFamily::ReverbSend, "echo");
    if (entry == nullptr) {
      audit.missing.push_back("echo: presence changed with no ledger entry");
    } else if (keepsClaim(entry->support)) {
      audit.falseClaims.push_back("echo: ledger says " + entry->support +
                                  " but the echo lane changed");
    }
  }

  // A ledger entry that claims a loss must be visible in the projection. Only the families the planner
  // actually FILTERS can be checked this way; the writer-realized families (velocity, tuning, programs,
  // sampler, loops, tempo/meter) are carried into the projection for the writer to bake, so a "baked" entry
  // there is not contradicted by the lane still being present.
  for (const PlannerEntry& entry : planned.ledger) {
    if (entry.support != "baked" && entry.support != "dropped" && entry.support != "approximated") {
      continue;
    }
    switch (entry.family) {
      case MidiEffectFamily::Levels:
      case MidiEffectFamily::Expression:
      case MidiEffectFamily::Pan:
      case MidiEffectFamily::ReverbSend:
      case MidiEffectFamily::Vibrato:
      case MidiEffectFamily::PitchSlide:
      case MidiEffectFamily::Adsr:
        break;
      default:
        continue;
    }
    const int count = familyCount(source, entry.family, entry.field);
    if (count <= 0) {
      audit.falseClaims.push_back(std::string(config::midiEffectFamilyName(entry.family)) + "/" +
                                  entry.field + ": ledger claims '" + entry.support +
                                  "' but the source carries no such lane");
      continue;
    }
    const int outCount = familyCount(out, entry.family, entry.field);
    if (outCount == count) {
      audit.falseClaims.push_back(std::string(config::midiEffectFamilyName(entry.family)) + "/" +
                                  entry.field + ": ledger claims '" + entry.support +
                                  "' but the projection kept the lane");
    }
  }

  audit.complete = audit.missing.empty() && audit.falseClaims.empty();
  return audit;
}

}  // namespace akseq::hub
