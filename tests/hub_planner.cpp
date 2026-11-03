// Tests for the hub planner core and its fidelity ledger (docs/156 increment 6).
//
// Pinned here: the planner removes ONLY lanes the target cannot carry and names every such decision; the
// ledger audit catches an unexplained difference and a ledger entry whose claim the projection contradicts;
// and the notes/timing/provenance the planner is not allowed to touch survive exactly.

#include "akseq/hub/planner.h"

#include <cstdio>
#include <string>
#include <vector>

namespace {

int g_checks = 0;
int g_failures = 0;

void check(bool condition, const std::string& what) {
  ++g_checks;
  if (!condition) {
    ++g_failures;
    std::printf("  FAIL: %s\n", what.c_str());
  }
}

using namespace akseq::hub;

HubScore makeSource() {
  HubScore score;
  score.provenance.sourceDriver = "ff7";
  score.provenance.sourceName = "planner fixture";
  score.provenance.nativeAnchor = true;
  score.timing.ticksPerQuarter = 48;
  score.timing.lengthTicks = 960;
  score.timing.tempoMap = {{0, 120.0}};
  score.timing.meterMap = {{0, 4, 4}};
  score.timing.loop = HubLoop{HubLoopKind::Counted, 0, 960, 2};

  HubTrack track;
  track.id = 0;
  track.endTick = 960;
  track.notes = {{0, 48, 60.5, 0.75}, {96, 48, 64.0, 1.0}};
  track.controls = {{0, HubLevelParam::Volume, 0.8, 0},
                    {48, HubLevelParam::Volume, 0.5, 24},
                    {96, HubLevelParam::Pan, -0.25, 0}};
  track.vibratos = {{24, 12, 6.25, 40.0, 6}};
  track.slides = {{0, 48, 64.0}};
  track.envelopes = {{0, 0.01, 0.3, 0.25, 0.4, false}};
  score.tracks.push_back(track);

  HubInstrument piano;
  piano.id = "ff7:art:0";
  piano.name = "piano";
  piano.regions = {HubRegion{0, 63, "ff7:smp:0", 1.0, std::nullopt, std::nullopt},
                   HubRegion{64, 127, "ff7:smp:1", 1.0, std::nullopt, std::nullopt}};
  score.instruments.push_back(piano);
  HubInstrument kit;
  kit.id = "ff7:kit:0";
  kit.name = "kit";
  kit.kind = HubInstrument::Kind::Drum;
  kit.drumRecords = {HubDrumRecord{36, "ff7:smp:2", 60, 100, std::nullopt, std::nullopt}};
  score.instruments.push_back(kit);
  score.samples = {HubSample{"ff7:smp:0", "piano", "psx_adpcm", 44100, 60, 0, 1600,
                             HubSampleLoop{0, 1024, true}, ""},
                   HubSample{"ff7:smp:2", "kick", "psx_adpcm", 44100, 36, 0, 800,
                             HubSampleLoop{0, 512, false}, ""}};
  HubEchoState echo;
  echo.enabled = true;
  echo.delayUnits16Ms = 2;
  echo.feedbackSigned = -80;
  echo.volume = 0.6;
  echo.fir = {1, 0, 0, 0, 0, 0, 0, 0};
  echo.routingMask = 0x01;
  echo.source = "fixture";
  score.echo = echo;
  return score;
}

const PlannerEntry* findEntry(const PlannedScore& planned, akseq::config::MidiEffectFamily family,
                              const std::string& field) {
  for (const PlannerEntry& entry : planned.ledger) {
    if (entry.family == family && entry.field == field) return &entry;
  }
  return nullptr;
}

bool validSupport(const std::string& support) {
  return support == "native" || support == "translated" || support == "baked" ||
         support == "approximated" || support == "dropped";
}

void testTarget(const std::string& target) {
  const HubScore source = makeSource();
  const PlannedScore planned = planHubScore(source, target);
  check(!planned.ledger.empty(), target + ": the planner records family decisions");
  for (const PlannerEntry& entry : planned.ledger) {
    check(entry.target == target, target + ": every entry names the target");
    check(validSupport(entry.support), target + ": support vocabulary is valid (" + entry.support + ")");
  }
  // Notes and timing are never the planner's to change.
  check(planned.score.timing.lengthTicks == source.timing.lengthTicks &&
            planned.score.timing.tempoMap.size() == source.timing.tempoMap.size() &&
            planned.score.timing.loop.kind == source.timing.loop.kind,
        target + ": timing is carried through unchanged");
  check(planned.score.tracks.size() == source.tracks.size(), target + ": track count unchanged");
  bool notesEqual = planned.score.tracks.size() == source.tracks.size();
  if (notesEqual) {
    const auto& a = source.tracks[0].notes;
    const auto& b = planned.score.tracks[0].notes;
    notesEqual = a.size() == b.size();
    for (std::size_t i = 0; notesEqual && i < a.size(); ++i) {
      notesEqual = a[i].startTick == b[i].startTick && a[i].pitch == b[i].pitch &&
                   a[i].durationTicks == b[i].durationTicks && a[i].velocity == b[i].velocity;
    }
  }
  check(notesEqual, target + ": every note survives exactly");

  // The effect lanes follow the capability table: a lane is kept iff the table's support keeps it, with the
  // documented exception that an LFO family whose rate law is not derivable is baked.
  const auto* capabilities = akseq::config::targetEffectCapabilities(target);
  const auto expectedKeep = [&](akseq::config::MidiEffectFamily family, bool vibratoFamily) {
    if (capabilities == nullptr) return false;
    const auto support = akseq::config::supportFor(*capabilities, family);
    if (vibratoFamily && !capabilities->vibrato.akaoRateLaw) return false;
    return support == akseq::config::EffectSupport::Native ||
           support == akseq::config::EffectSupport::Translated;
  };
  const auto countParam = [](const HubScore& score, HubLevelParam param) {
    std::size_t total = 0;
    for (const HubTrack& track : score.tracks) {
      for (const HubControlPoint& control : track.controls) {
        if (control.param == param) ++total;
      }
    }
    return total;
  };
  const bool keepVolume = expectedKeep(akseq::config::MidiEffectFamily::Levels, false);
  check(countParam(planned.score, HubLevelParam::Volume) ==
            (keepVolume ? countParam(source, HubLevelParam::Volume) : std::size_t{0}),
        target + ": the volume lane follows the capability table");
  check(planned.score.tracks[0].vibratos.empty() ==
            !expectedKeep(akseq::config::MidiEffectFamily::Vibrato, true),
        target + ": the vibrato lane follows the capability table");
  check(planned.score.tracks[0].slides.empty() ==
            !expectedKeep(akseq::config::MidiEffectFamily::PitchSlide, false),
        target + ": the pitch-slide lane follows the capability table");
  check(planned.score.tracks[0].envelopes.empty() ==
            !expectedKeep(akseq::config::MidiEffectFamily::Adsr, false),
        target + ": the ADSR lane follows the capability table");

  const LedgerAudit audit = auditFidelityLedger(source, planned);
  check(audit.complete, target + ": the ledger accounts for every difference (missing " +
                            std::to_string(audit.missing.size()) + ", false claims " +
                            std::to_string(audit.falseClaims.size()) + ")");

  const auto json = hubScoreToJson(planned.score);
  check(json.has_value(), target + ": the projected score serialises");
  if (json.has_value()) {
    const auto decoded = hubScoreFromJson(*json);
    check(decoded.has_value(), target + ": the projected score parses back");
  }
}

}  // namespace

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);  // an unbuffered run shows where a crash happened
  using akseq::config::MidiEffectFamily;
  std::printf("== planner: known targets follow the capability table ==\n");
  testTarget("ff8");
  testTarget("ff5");
  testTarget("ff7");

  std::printf("== planner: echo is target-specific ==\n");
  {
    const HubScore source = makeSource();
    const PlannedScore psx = planHubScore(source, "ff8");
    check(!psx.score.echo.has_value(), "echo: a PSX target does not keep the S-DSP echo state");
    const PlannerEntry* entry = findEntry(psx, MidiEffectFamily::ReverbSend, "echo");
    check(entry != nullptr && entry->support == "approximated",
          "echo: the PSX approximation is named in the ledger");
    const PlannedScore snes = planHubScore(source, "ff6");
    check(snes.score.echo.has_value(), "echo: an S-DSP target keeps the echo state");
    const PlannerEntry* native = findEntry(snes, MidiEffectFamily::ReverbSend, "echo");
    check(native != nullptr && native->support == "native", "echo: the S-DSP target is native");
  }

  std::printf("== planner: unknown target bakes everything ==\n");
  {
    const HubScore source = makeSource();
    const PlannedScore unknown = planHubScore(source, "mystery-driver");
    const PlannerEntry* vibrato = findEntry(unknown, MidiEffectFamily::Vibrato, "lane");
    check(vibrato != nullptr && vibrato->support == "baked",
          "unknown: the vibrato lane is baked, not silently kept");
    check(unknown.score.tracks[0].vibratos.empty(), "unknown: the unmappable lane is removed");
    check(unknown.score.tracks[0].slides.empty(), "unknown: slides are removed");
    check(unknown.score.tracks[0].envelopes.empty(), "unknown: envelopes are removed");
    check(!unknown.score.echo.has_value(), "unknown: echo is removed");
    const LedgerAudit audit = auditFidelityLedger(source, unknown);
    check(audit.complete, "unknown: the all-baked projection is fully accounted for");
    std::string reportText;
    for (const std::string& line : unknown.report) reportText += line + "\n";
    check(reportText.find("unknown target") != std::string::npos,
          "unknown: the report says the target is not in the table");
  }

  std::printf("== planner: the audit catches tampering ==\n");
  {
    const HubScore source = makeSource();
    const PlannedScore planned = planHubScore(source, "ff8");
    check(planned.score.tracks[0].vibratos.size() == 1, "tamper fixture: ff8 keeps the vibrato lane");

    // Remove the lane but keep the ledger: the checker must report the unexplained difference.
    PlannedScore tampered = planned;
    tampered.score.tracks[0].vibratos.clear();
    const LedgerAudit missingAudit = auditFidelityLedger(source, tampered);
    check(!missingAudit.complete, "audit: an unexplained lane removal is caught");
    std::string auditText;
    for (const std::string& line : missingAudit.missing) auditText += line + "\n";
    for (const std::string& line : missingAudit.falseClaims) auditText += line + "\n";
    check(auditText.find("Vibrato") != std::string::npos || auditText.find("vibrato") != std::string::npos,
          "audit: the complaint names the vibrato family");

    // A ledger entry that claims a loss while the projection kept the lane is a false claim.
    PlannedScore liar = planHubScore(source, "mystery-driver");
    liar.score.tracks[0].vibratos = source.tracks[0].vibratos;
    const LedgerAudit liarAudit = auditFidelityLedger(source, liar);
    check(!liarAudit.complete && !liarAudit.falseClaims.empty(),
          "audit: a ledger claim contradicted by the projection is caught");
  }

  std::printf("\nchecks: %d passed, %d failed\n", g_checks - g_failures, g_failures);
  return g_failures == 0 ? 0 : 1;
}
