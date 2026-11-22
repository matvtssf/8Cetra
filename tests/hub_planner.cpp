// Tests for the hub planner core and its fidelity ledger (docs/156 increment 6).
//
// Pinned here: the planner removes ONLY lanes the target cannot carry and names every such decision; the
// ledger audit catches an unexplained difference and a ledger entry whose claim the projection contradicts;
// and the notes/timing/provenance the planner is not allowed to touch survive exactly.

#include "akseq/hub/planner.h"
#include "akseq/hub/document.h"
#include "akseq/hub/psx_realize.h"

#include "akseq/codec/akao/akao_encode.h"
#include "akseq/codec/akao/akao_seq.h"
#include "akseq/chip/psx_reverb.h"
#include "akseq/chip/spu_adsr.h"
#include "akseq/hub/document.h"
#include "akseq/play/akao_bank.h"
#include "akseq/play/hub_schedule.h"
#include "akseq/play/renderer.h"
#include "akseq/play/sdsp_engine.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdint>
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
  piano.regions = {HubRegion{0, 63, "ff7:smp:0", 1.0, 1.0, std::nullopt, std::nullopt},
                   HubRegion{64, 127, "ff7:smp:1", 1.0, 1.0, std::nullopt, std::nullopt}};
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

  // ---- THE TARGET-NEUTRAL PLAYBACK PLAN (docs/189 P2c) -----------------------------------------
  // The plan is what an ENGINE reads: notes in hub units with the program/instrument assignment resolved, the
  // effect lanes, timing and echo — no AKAO opcode anywhere. Pinned: the program timeline applies at its own
  // tick (a change at the note's tick already applies), a track with no program yields program -1 and an empty
  // id (never a fabricated one), the percussion voice kind travels as a track flag, the report counts the
  // resolutions, and the validator refuses an out-of-order plan instead of silently re-ordering the music.
  std::printf("== hub schedule: the target-neutral playback plan (docs/189 P2c) ==\n");
  {
    HubScore planSource;
    planSource.provenance.sourceDriver = "ff7";
    planSource.timing.ticksPerQuarter = 48;
    planSource.timing.lengthTicks = 192;
    planSource.timing.tempoMap = {{0, 120.0}};
    planSource.timing.loop = HubLoop{HubLoopKind::Infinite, 0, 192, 1};
    HubTrack lead;
    lead.id = 0;
    lead.endTick = 192;
    lead.programs = {{0, 5, "ff7:art:5"}, {96, 7, "ff7:art:7"}};
    lead.notes = {{0, 24, 60.0, 1.0}, {48, 24, 62.0, 1.0}, {96, 24, 64.0, 1.0}};
    lead.controls = {{0, HubLevelParam::Volume, 0.8, 0}};
    lead.vibratos = {{24, 12, 6.25, 40.0, 6}};
    planSource.tracks.push_back(lead);
    HubTrack drums;
    drums.id = 1;
    drums.voiceKind = "percussion";
    drums.endTick = 192;
    drums.notes = {{0, 24, 36.0, 1.0}};
    planSource.tracks.push_back(drums);

    const akseq::play::HubSchedule schedule = akseq::play::scheduleFromHub(planSource);
    check(schedule.tracks.size() == 2 && schedule.tracks[0].notes.size() == 3,
          "schedule: every track and note is carried");
    check(schedule.tracks[0].notes[0].program == 5 &&
              schedule.tracks[0].notes[0].instrumentId == "ff7:art:5" &&
              schedule.tracks[0].notes[1].program == 5,
          "schedule: the program in force applies at the note's tick and stays until the next change");
    check(schedule.tracks[0].notes[2].program == 7 &&
              schedule.tracks[0].notes[2].instrumentId == "ff7:art:7",
          "schedule: a program change at the note's own tick already applies");
    // THE TRACK FLAG IS A DISPLAY HINT; THE NOTE FLAG FOLLOWS ITS INSTRUMENT (e7c55f7d, 2026-11-21: JAS
    // reads the program in force at the note). The old check demanded the note flag from the track's
    // voiceKind, which that change deliberately dropped - the stale expectation, not the code, was wrong:
    // a note with no instrument has no program and cannot be known to be a drum. Re-asserting the track
    // hint AND the note's false flag keeps the check non-vacuous against a regression to per-track flags.
    check(schedule.tracks[1].percussion && !schedule.tracks[1].notes[0].percussion &&
              schedule.tracks[1].notes[0].program == -1 && schedule.tracks[1].notes[0].instrumentId.empty(),
          "schedule: a percussion track is flagged as a hint, an unassigned note invents no program or id, "
          "and its own percussion flag stays false without an instrument");
    // SAME-TICK CHANGES ARE PER-NOTE, IN ORDER (2026-11-21, the FFX WD piano). A family may put one
    // ProgramChange immediately before EACH note at a tick - FFX's stereo pair is two notes of one key at
    // one tick, each with its own region's program, and 102 In Zanarkand's chord at tick 156 is ten of
    // them. Resolving the whole tick to the LAST change made both halves of every pair play the right
    // sample (the user's "not the L samples") and gave a high note a low region's unity ("the high notes
    // are playing at the wrong octave"). The two notes below are that shape in miniature.
    {
      HubScore pairSource;
      pairSource.provenance.sourceDriver = "ffx";
      pairSource.timing.ticksPerQuarter = 48;
      pairSource.timing.lengthTicks = 96;
      pairSource.timing.tempoMap = {{0, 120.0}};
      HubTrack pairTrack;
      pairTrack.id = 0;
      pairTrack.endTick = 96;
      pairTrack.programs = {{0, 18, "psx:art:18"}, {0, 19, "psx:art:19"}};
      pairTrack.notes = {{0, 48, 88.0, 1.0}, {0, 48, 88.0, 1.0}};
      pairSource.tracks.push_back(pairTrack);
      const akseq::play::HubSchedule pairPlan = akseq::play::scheduleFromHub(pairSource);
      const bool pairOk = pairPlan.tracks.size() == 1 && pairPlan.tracks[0].notes.size() == 2 &&
                          pairPlan.tracks[0].notes[0].instrumentId == "psx:art:18" &&
                          pairPlan.tracks[0].notes[0].program == 18 &&
                          pairPlan.tracks[0].notes[1].instrumentId == "psx:art:19" &&
                          pairPlan.tracks[0].notes[1].program == 19;
      check(pairOk, std::string("schedule: two notes at one tick take their own two changes in order "
                               "(got ") +
                        (pairPlan.tracks.empty() || pairPlan.tracks[0].notes.size() < 2
                             ? std::string("fewer than two notes")
                             : pairPlan.tracks[0].notes[0].instrumentId + " and " +
                                   pairPlan.tracks[0].notes[1].instrumentId) +
                        ")");
      // ONE change at a tick still governs every note of that tick (the ordinary chord): the pairing must
      // not invent per-note programs where the source wrote none.
      HubScore chordSource = pairSource;
      chordSource.tracks[0].programs = {{0, 5, "ff7:art:5"}};
      chordSource.tracks[0].notes = {{0, 48, 60.0, 1.0}, {0, 48, 64.0, 1.0}, {0, 48, 67.0, 1.0}};
      const akseq::play::HubSchedule chordPlan = akseq::play::scheduleFromHub(chordSource);
      bool chordOk = chordPlan.tracks.size() == 1 && chordPlan.tracks[0].notes.size() == 3;
      for (const akseq::play::ScheduleNote& n : chordPlan.tracks.empty()
                                                     ? std::vector<akseq::play::ScheduleNote>{}
                                                     : chordPlan.tracks[0].notes) {
        chordOk = chordOk && n.instrumentId == "ff7:art:5" && n.program == 5;
      }
      check(chordOk, "schedule: one change at a tick still governs every note of that tick");
      // A note AFTER the tick inherits the LAST change at it, not the first.
      HubScore carrySource = pairSource;
      carrySource.tracks[0].notes = {{0, 48, 88.0, 1.0}, {0, 48, 88.0, 1.0}, {24, 48, 88.0, 1.0}};
      const akseq::play::HubSchedule carryPlan = akseq::play::scheduleFromHub(carrySource);
      check(carryPlan.tracks.size() == 1 && carryPlan.tracks[0].notes.size() == 3 &&
                carryPlan.tracks[0].notes[2].instrumentId == "psx:art:19",
            "schedule: a later note inherits the last change of a multi-change tick");
    }
    check(schedule.tracks[0].controls.size() == 1 && schedule.tracks[0].vibratos.size() == 1,
          "schedule: the level controls and typed effect lanes travel in hub units");
    std::string reportText;
    for (const std::string& line : schedule.report) reportText += line + "\n";
    check(reportText.find("3 note(s) resolve to an instrument id") != std::string::npos,
          "schedule: the report counts the notes resolved to an instrument id");
    check(reportText.find("1 note(s) state no program") != std::string::npos,
          "schedule: the report names the notes with no program assignment");
    std::string error;
    check(akseq::play::validateHubSchedule(schedule, &error),
          "schedule: a well-formed plan passes validation: " + error);
    akseq::play::HubSchedule bad = schedule;
    bad.tracks[0].notes[0].startTick = 100;
    bad.tracks[0].notes[1].startTick = 50;
    check(!akseq::play::validateHubSchedule(bad, &error) &&
              error.find("start-tick order") != std::string::npos,
          "schedule: an out-of-order plan is refused by name, not silently sorted");
  }

  // ---- THE ONE DOCUMENT DISPATCH (docs/189 P2d) -------------------------------------------------
  // The project save, the playback plan and any future caller must route a session document through ONE family
  // dispatch. Pinned: AKAO-tagged -> the generic PSX walk; an AKAO SNES source id -> the SNES walk (echo lane);
  // N-SPC -> the source-byte walk; NES -> the NES walk; an uncovered family (Lufia) is REFUSED by name, never
  // half-projected.
  std::printf("== hub document dispatch: one routing for every family (docs/189 P2d) ==\n");
  {
    using akseq::codec::akao::Sequence;
    using akseq::codec::akao::SourceDriver;
    const auto reportText = [](const akseq::hub::DocumentProjectionResult& projection) {
      std::string text;
      for (const std::string& line : projection.report) text += line + "\n";
      return text;
    };
    akseq::hub::DocumentProjectionOptions options;
    options.sourceDriver = "ff7";
    Sequence psx;
    const akseq::hub::DocumentProjectionResult psxDocument =
        akseq::hub::projectDocument(psx, nullptr, options);
    check(psxDocument.projected && reportText(psxDocument).find("psx projection") != std::string::npos,
          "dispatch: an AKAO-tagged document routes to the generic PSX/neutral adapter");

    akseq::hub::DocumentProjectionOptions snesOptions = options;
    snesOptions.sourceDriver = "ff4";
    Sequence snes;
    const akseq::hub::DocumentProjectionResult snesDocument =
        akseq::hub::projectDocument(snes, nullptr, snesOptions);
    check(snesDocument.projected && reportText(snesDocument).find("snes projection") != std::string::npos,
          "dispatch: an AKAO SNES source id routes to the SNES adapter (S-DSP echo lane)");

    akseq::hub::DocumentProjectionOptions nspcOptions = options;
    nspcOptions.sourceDriver = "actraiser";
    Sequence nspc;
    nspc.driver = SourceDriver::NinSnes;
    const akseq::hub::DocumentProjectionResult nspcDocument =
        akseq::hub::projectDocument(nspc, nullptr, nspcOptions);
    check(nspcDocument.projected && reportText(nspcDocument).find("n-spc projection") != std::string::npos,
          "dispatch: a source-byte N-SPC document routes to the source-byte adapter");

    akseq::hub::DocumentProjectionOptions nesOptions = options;
    nesOptions.sourceDriver = "ff1";
    Sequence nes;
    nes.driver = SourceDriver::Nes;
    const akseq::hub::DocumentProjectionResult nesDocument =
        akseq::hub::projectDocument(nes, nullptr, nesOptions);
    check(nesDocument.projected && reportText(nesDocument).find("nes projection") != std::string::npos,
          "dispatch: a NES document routes to the NES walk");

    akseq::hub::DocumentProjectionOptions lufiaOptions = options;
    lufiaOptions.sourceDriver = "lufia1";
    Sequence lufia;
    lufia.driver = SourceDriver::LufiaSnes;
    const akseq::hub::DocumentProjectionResult lufiaDocument =
        akseq::hub::projectDocument(lufia, nullptr, lufiaOptions);
    // THE LUFIA ADAPTER LANDED (docs/189 189.10.2, 2026-11-15): the family now projects through its OWN canonical
    // events and the dialect-aware lane walk. The old assertion here said it was refused; that is no longer true.
    check(lufiaDocument.projected &&
              reportText(lufiaDocument).find("lufia projection") != std::string::npos,
          "dispatch: a Lufia document routes to the Lufia adapter");
    // AND THE REFUSAL CONTRACT IS STILL TESTED: an UNRECOGNISED source driver must be refused by name, not
    // half-projected. This is the case the old Lufia assertion really covered.
    Sequence uncovered;
    uncovered.driver = static_cast<SourceDriver>(0x7F);
    const akseq::hub::DocumentProjectionResult uncoveredDocument =
        akseq::hub::projectDocument(uncovered, nullptr, options);
    check(!uncoveredDocument.projected &&
              uncoveredDocument.reason.find("no hub adapter") != std::string::npos,
          "dispatch: an uncovered source driver is refused by name, not half-projected");
  }

  // ---- THE FIRST NATIVE S-DSP RENDERER SLICE (docs/189 P3a) -------------------------------------
  // The plan's first non-PlayStation consumer: a schedule in, stereo PCM out, with the S-DSP's eight-voice shape.
  // Pinned: every planned note starts on the sample its instrument region names; the output is finite and
  // non-silent; the same plan renders identical PCM twice; the eight-voice cap DROPS the ninth note and counts it
  // (the steal policy is a later increment); a looped BRR sample keeps sounding past its one-shot length.
  std::printf("== sdsp engine: the plan's first native renderer slice (docs/189 P3a) ==\n");
  {
    using akseq::play::SdspEngine;
    using akseq::play::SdspEngineConfig;
    using akseq::play::SdspSampleSource;

    std::vector<std::int16_t> pcm(512);
    for (std::size_t i = 0; i < pcm.size(); ++i) {
      pcm[i] = static_cast<std::int16_t>(std::lround(
          12000.0 * std::sin(6.283185307179586 * 220.0 * static_cast<double>(i) / 32000.0)));
    }
    const akseq::play::BrrEncodeResult oneShot = akseq::play::encodeBrr(pcm, -1, false);
    const akseq::play::BrrEncodeResult looped = akseq::play::encodeBrr(pcm, 0, true);

    SdspSampleSource oneShotSource;
    oneShotSource.brr = oneShot.blocks;
    SdspEngineConfig engineConfig;
    engineConfig.sampleRate = 44100;
    engineConfig.maxVoices = 8;
    engineConfig.masterVolume = 0.5;
    engineConfig.samples.push_back(oneShotSource);

    // A small hub: one track, one instrument, one sample, three sequential notes.
    HubScore hub;
    hub.timing.ticksPerQuarter = 48;
    hub.timing.lengthTicks = 96;
    hub.timing.tempoMap = {{0, 120.0}};
    HubTrack track;
    track.id = 0;
    track.endTick = 96;
    track.programs = {{0, 0, "psx:art:0"}};
    track.notes = {{0, 12, 60.0, 1.0}, {24, 12, 60.0, 1.0}, {48, 12, 60.0, 1.0}};
    hub.tracks.push_back(track);
    HubInstrument instrument;
    instrument.id = "psx:art:0";
    instrument.regions = {HubRegion{0, 127, "psx:smp:0", 1.0, 1.0, std::nullopt, std::nullopt}};
    hub.instruments.push_back(instrument);
    hub.samples.push_back(
        HubSample{"psx:smp:0", "ramp", "brr", 32000, 60, 0, 512, HubSampleLoop{0, 0, false}, ""});

    const akseq::play::HubSchedule schedule = akseq::play::scheduleFromHub(hub);
    SdspEngine engine;
    std::string engineError;
    check(engine.configure(engineConfig, schedule, &engineError),
          "sdsp: the engine configures from a plan: " + engineError);
    std::vector<float> left(66150, 0.0f);  // 1.5 s at 44.1 kHz
    std::vector<float> right(left.size(), 0.0f);
    engine.render(left.data(), right.data(), left.size());
    check(engine.status().notesStarted == 3 && engine.status().missingSamples == 0,
          "sdsp: every planned note starts on its resolved sample");
    double peak = 0.0;
    bool finiteAll = true;
    for (const float value : left) {
      if (!std::isfinite(value)) finiteAll = false;
      peak = std::max(peak, std::abs(static_cast<double>(value)));
    }
    check(finiteAll && peak > 0.001, "sdsp: the engine renders finite, non-silent audio (peak " +
                                         std::to_string(peak) + ")");

    SdspEngine second;
    std::string secondError;
    check(second.configure(engineConfig, schedule, &secondError), "sdsp: a second engine configures");
    std::vector<float> left2(left.size(), 0.0f);
    std::vector<float> right2(left.size(), 0.0f);
    second.render(left2.data(), right2.data(), left2.size());
    check(left == left2 && right == right2, "sdsp: the same plan renders identical PCM twice (deterministic)");

    // THE EIGHT-VOICE CAP: ten notes at tick 0 -> eight start, two are counted as dropped (no silent loss).
    HubTrack dense;
    dense.id = 0;
    dense.endTick = 48;
    dense.programs = {{0, 0, "psx:art:0"}};
    for (int i = 0; i < 10; ++i) dense.notes.push_back(HubNote{0, 48, 60.0, 1.0});
    HubScore denseHub = hub;
    denseHub.tracks = {dense};
    const akseq::play::HubSchedule denseSchedule = akseq::play::scheduleFromHub(denseHub);
    SdspEngine denseEngine;
    std::string denseError;
    check(denseEngine.configure(engineConfig, denseSchedule, &denseError),
          "sdsp: the dense plan configures");
    std::vector<float> denseLeft(4410, 0.0f);
    std::vector<float> denseRight(denseLeft.size(), 0.0f);
    denseEngine.render(denseLeft.data(), denseRight.data(), denseLeft.size());
    check(denseEngine.status().notesStarted == 10 && denseEngine.status().notesStolen == 2 &&
              denseEngine.status().notesDropped == 0,
          "sdsp: the eight-voice cap STEALS the lowest-envelope voices and counts the two steals");

    // A LOOPED BRR SAMPLE KEEPS SOUNDING: the one-shot's 512 samples end after ~16 ms, while the looped source
    // still has energy in the last half-second of the render.
    SdspSampleSource loopedSource;
    loopedSource.brr = looped.blocks;
    loopedSource.looped = true;
    loopedSource.loopBlock = looped.loopBlock;
    SdspEngineConfig loopConfig = engineConfig;
    loopConfig.samples = {loopedSource};
    HubScore longHub = hub;
    longHub.tracks[0].notes = {{0, 96, 60.0, 1.0}};
    SdspEngine loopEngine;
    std::string loopError;
    check(loopEngine.configure(loopConfig, akseq::play::scheduleFromHub(longHub), &loopError),
          "sdsp: the looped-source plan configures");
    std::vector<float> loopLeft(66150, 0.0f);
    std::vector<float> loopRight(loopLeft.size(), 0.0f);
    loopEngine.render(loopLeft.data(), loopRight.data(), loopLeft.size());
    double lateEnergy = 0.0;
    double earlyEnergy = 0.0;
    std::size_t nonzero = 0;
    for (std::size_t i = 0; i < loopLeft.size(); ++i) {
      const double magnitude = std::abs(static_cast<double>(loopLeft[i]));
      if (magnitude > 0.0) ++nonzero;
      if (i < 2000) earlyEnergy += magnitude;
      if (i >= loopLeft.size() / 2) lateEnergy += magnitude;
    }
    const akseq::play::BrrStream loopedDecoded = akseq::play::decodeBrr(looped.blocks);
    check(lateEnergy > 0.0,
          "sdsp: a looped BRR sample keeps sounding past its one-shot length (earlyEnergy " +
              std::to_string(earlyEnergy) + ", lateEnergy " + std::to_string(lateEnergy) + ", nonzero " +
              std::to_string(nonzero) + ", ended " + std::to_string(loopEngine.status().notesEnded) +
              ", active " + std::to_string(loopEngine.status().activeVoices) + ", brr ended " +
              std::to_string(loopedDecoded.ended ? 1 : 0) + ", brr looped " +
              std::to_string(loopedDecoded.looped ? 1 : 0) + ", pcm " +
              std::to_string(loopedDecoded.pcm.size()) + ", loopBlock " +
              std::to_string(looped.loopBlock) + ", source looped " +
              std::to_string(loopedSource.looped ? 1 : 0) + ")");
  }

  // ---- P3b: the output stage, pan and the measured release law (docs/189 P3b) --------------------------
  std::printf("== sdsp engine P3b: echo stage, pan, measured GAIN release ==\n");
  {
    using akseq::play::SdspEngine;
    using akseq::play::SdspEngineConfig;
    using akseq::play::SdspSampleSource;

    std::vector<std::int16_t> pcm(2048);
    for (std::size_t i = 0; i < pcm.size(); ++i) {
      pcm[i] = static_cast<std::int16_t>(std::lround(
          12000.0 * std::sin(6.283185307179586 * 220.0 * static_cast<double>(i) / 32000.0)));
    }
    const akseq::play::BrrEncodeResult encoded = akseq::play::encodeBrr(pcm, 0, true);
    SdspSampleSource source;
    source.brr = encoded.blocks;
    source.looped = true;
    source.loopBlock = encoded.loopBlock;
    SdspEngineConfig config;
    config.sampleRate = 44100;
    config.masterVolume = 0.5;
    config.samples.push_back(source);

    // ---- PAN: the hub's Pan control in force at the note becomes the two per-voice volumes ----------
    HubScore panHub;
    panHub.timing.ticksPerQuarter = 48;
    panHub.timing.lengthTicks = 48;
    panHub.timing.tempoMap = {{0, 120.0}};
    HubTrack panTrack;
    panTrack.id = 0;
    panTrack.endTick = 48;
    panTrack.programs = {{0, 0, "psx:art:0"}};
    panTrack.controls = {{0, HubLevelParam::Pan, -1.0, 0}};  // hard left
    panTrack.notes = {{0, 48, 60.0, 1.0}};
    panHub.tracks.push_back(panTrack);
    HubInstrument instr;
    instr.id = "psx:art:0";
    instr.regions = {HubRegion{0, 127, "psx:smp:0", 1.0, 1.0, std::nullopt, std::nullopt}};
    panHub.instruments.push_back(instr);
    panHub.samples.push_back(
        HubSample{"psx:smp:0", "", "brr", 32000, 60, 0, 2048, HubSampleLoop{0, 0, false}, ""});
    SdspEngine panEngine;
    std::string panError;
    check(panEngine.configure(config, akseq::play::scheduleFromHub(panHub), &panError),
          "sdsp: the hard-left plan configures: " + panError);
    std::vector<float> panL(8820, 0.0f);
    std::vector<float> panR(panL.size(), 0.0f);
    panEngine.render(panL.data(), panR.data(), panL.size());
    double leftEnergy = 0.0;
    double rightEnergy = 0.0;
    for (std::size_t i = 0; i < panL.size(); ++i) {
      leftEnergy += std::abs(static_cast<double>(panL[i]));
      rightEnergy += std::abs(static_cast<double>(panR[i]));
    }
    check(leftEnergy > 0.0 && rightEnergy == 0.0,
          "sdsp: a hard-left Pan control puts the note on the left voice only (L " +
              std::to_string(leftEnergy) + ", R " + std::to_string(rightEnergy) + ")");

    // THE ENGINE'S OWN DEFAULT INSTRUMENT (the schedule contract): a note with NO program assignment states no
    // instrument, so the engine sounds its default sample 0 and COUNTS the fallback — it neither drops the note
    // nor borrows another lane's instrument.
    HubScore defaultHub = panHub;
    defaultHub.tracks[0].programs.clear();
    defaultHub.tracks[0].controls.clear();
    defaultHub.tracks[0].notes = {{0, 12, 60.0, 1.0}};
    SdspEngine defaultEngine;
    std::string defaultError;
    check(defaultEngine.configure(config, akseq::play::scheduleFromHub(defaultHub), &defaultError),
          "sdsp: the no-program plan configures: " + defaultError);
    std::vector<float> defaultLeft(4410, 0.0f);
    std::vector<float> defaultRight(defaultLeft.size(), 0.0f);
    defaultEngine.render(defaultLeft.data(), defaultRight.data(), defaultLeft.size());
    check(defaultEngine.status().notesStarted == 1 && defaultEngine.status().notesDefaultInstrument == 1 &&
              defaultEngine.status().missingSamples == 0,
          "sdsp: a note with no program sounds the engine's own default instrument (counted, not missing)");

    // HEADROOM AND SATURATION (docs/189 P3c-3): a centred voice uses HALF of each side, so one voice at
    // masterVolume 0.5 stays well below full scale; and the output stage SATURATES at ±1 instead of overshooting
    // (the real eight-voice SMRPG plan peaked at 3.79 before the stage existed).
    HubScore centreHub = panHub;
    centreHub.tracks[0].controls.clear();
    centreHub.tracks[0].notes = {{0, 48, 60.0, 1.0}};
    SdspEngine centreEngine;
    std::string centreError;
    check(centreEngine.configure(config, akseq::play::scheduleFromHub(centreHub), &centreError),
          "sdsp: the centred plan configures: " + centreError);
    std::vector<float> centreLeft(4410, 0.0f);
    std::vector<float> centreRight(centreLeft.size(), 0.0f);
    centreEngine.render(centreLeft.data(), centreRight.data(), centreLeft.size());
    double centrePeak = 0.0;
    double balance = 0.0;
    for (std::size_t i = 0; i < centreLeft.size(); ++i) {
      centrePeak = std::max(centrePeak, std::abs(static_cast<double>(centreLeft[i])));
      balance = std::max(balance, std::abs(static_cast<double>(centreLeft[i] - centreRight[i])));
    }
    check(centrePeak > 0.01 && centrePeak < 0.2 && balance < 1e-6,
          "sdsp: a centred voice uses half of each side and keeps headroom (peak " +
              std::to_string(centrePeak) + ")");

    // THE RING-OUT TAIL (docs/189 P3c-3 part 4): `releaseAll` keys every voice off; the release law decays them and
    // they end, which is what makes pause/stop a musical decay instead of a cut.
    SdspEngine tailEngine;
    std::string tailError;
    check(tailEngine.configure(config, akseq::play::scheduleFromHub(centreHub), &tailError),
          "sdsp: the tail plan configures");
    std::vector<float> tailLeft(2205, 0.0f);
    std::vector<float> tailRight(tailLeft.size(), 0.0f);
    tailEngine.render(tailLeft.data(), tailRight.data(), tailLeft.size());
    check(tailEngine.status().notesStarted == 1 && tailEngine.soundingVoiceCount() == 1,
          "sdsp: the tail's note is sounding before the key-off");
    tailEngine.releaseAll();
    std::vector<float> ringLeft(44100, 0.0f);
    std::vector<float> ringRight(ringLeft.size(), 0.0f);
    tailEngine.render(ringLeft.data(), ringRight.data(), ringLeft.size());
    double ringEnergy = 0.0;
    for (const float value : ringLeft) ringEnergy += std::abs(static_cast<double>(value));
    check(tailEngine.soundingVoiceCount() == 0 && tailEngine.status().notesEnded >= 1 && ringEnergy > 0.0,
          "sdsp: releaseAll rings the voices out through their release and ends them");

    // PMON (docs/189 P3c-6): an S-DSP source's track N is voice N, so a note prefers its own track's slot and PMON
    // bit 1 modulates voice 1 by voice 0's output. The mask must make an audible difference on the same plan.
    HubScore pmonHub;
    pmonHub.timing.ticksPerQuarter = 48;
    pmonHub.timing.lengthTicks = 48;
    pmonHub.timing.tempoMap = {{0, 120.0}};
    HubTrack pmonTrack0;
    pmonTrack0.id = 0;
    pmonTrack0.endTick = 48;
    pmonTrack0.programs = {{0, 0, "psx:art:0"}};
    pmonTrack0.notes = {{0, 48, 60.0, 1.0}};
    HubTrack pmonTrack1 = pmonTrack0;
    pmonTrack1.id = 1;
    pmonTrack1.notes = {{0, 48, 67.0, 1.0}};
    pmonHub.tracks = {pmonTrack0, pmonTrack1};
    pmonHub.instruments.push_back(instr);
    pmonHub.samples.push_back(
        HubSample{"psx:smp:0", "", "brr", 32000, 60, 0, 2048, HubSampleLoop{0, 0, false}, ""});
    const akseq::play::HubSchedule pmonSchedule = akseq::play::scheduleFromHub(pmonHub);
    SdspEngineConfig pmonConfig = config;
    pmonConfig.pitchModulationMask = 0;
    SdspEngine pmonOff;
    std::string pmonOffError;
    check(pmonOff.configure(pmonConfig, pmonSchedule, &pmonOffError), "sdsp: the unmodulated plan configures");
    std::vector<float> offLeft(4410, 0.0f);
    std::vector<float> offRight(offLeft.size(), 0.0f);
    pmonOff.render(offLeft.data(), offRight.data(), offLeft.size());
    pmonConfig.pitchModulationMask = 0x02;  // PMON bit 1: voice 1 modulated by voice 0
    SdspEngine pmonOn;
    std::string pmonOnError;
    check(pmonOn.configure(pmonConfig, pmonSchedule, &pmonOnError), "sdsp: the PMON plan configures");
    std::vector<float> onLeft(4410, 0.0f);
    std::vector<float> onRight(onLeft.size(), 0.0f);
    pmonOn.render(onLeft.data(), onRight.data(), onLeft.size());
    double pmonDifference = 0.0;
    for (std::size_t i = 0; i < onLeft.size(); ++i) {
      pmonDifference = std::max(pmonDifference, std::abs(static_cast<double>(onLeft[i] - offLeft[i])));
    }
    check(pmonOff.status().notesStarted == 2 && pmonOn.status().notesStarted == 2 &&
              pmonOn.status().missingSamples == 0 && pmonDifference > 0.001,
          "sdsp: PMON bit 1 modulates voice 1 (the same plan's PCM changes; delta " +
              std::to_string(pmonDifference) + ")");

    // NON (docs/189 P3c-7): a voice routed to the shared noise generator outputs the documented 15-bit LFSR level
    // instead of its BRR sample, so the same plan's PCM must change and stay non-silent.
    SdspEngineConfig noiseConfig = config;
    noiseConfig.noiseMask = 0x01;  // voice 0 outputs noise
    noiseConfig.noiseRate = 31;    // the fastest documented noise clock
    SdspEngine noiseEngine;
    std::string noiseError;
    check(noiseEngine.configure(noiseConfig, akseq::play::scheduleFromHub(centreHub), &noiseError),
          "sdsp: the noise plan configures: " + noiseError);
    std::vector<float> noiseLeft(4410, 0.0f);
    std::vector<float> noiseRight(noiseLeft.size(), 0.0f);
    noiseEngine.render(noiseLeft.data(), noiseRight.data(), noiseLeft.size());
    double noisePeak = 0.0;
    double noiseDifference = 0.0;
    for (std::size_t i = 0; i < noiseLeft.size(); ++i) {
      noisePeak = std::max(noisePeak, std::abs(static_cast<double>(noiseLeft[i])));
      noiseDifference = std::max(noiseDifference, std::abs(static_cast<double>(noiseLeft[i] - centreLeft[i])));
    }
    check(noiseEngine.status().notesStarted == 1 && noisePeak > 0.01 && noiseDifference > 0.01,
          "sdsp: NON voice 0 outputs the shared noise generator (peak " + std::to_string(noisePeak) +
              ", delta " + std::to_string(noiseDifference) + ")");

    // THE RENDERER BOUNDARY (docs/189 P1): the S-DSP engine behind `play::Renderer` must produce EXACTLY the engine's
    // PCM and expose the same counters, so Playback's audio path can depend on the interface rather than the machine.
    akseq::play::SdspRenderer renderer(config);
    std::string rendererError;
    check(renderer.configureFromPlan(akseq::play::scheduleFromHub(centreHub), &rendererError),
          "renderer: the S-DSP renderer configures from the plan: " + rendererError);
    std::vector<float> rendererLeft(4410, 0.0f);
    std::vector<float> rendererRight(rendererLeft.size(), 0.0f);
    renderer.render(rendererLeft.data(), rendererRight.data(), rendererLeft.size());
    check(rendererLeft == centreLeft && rendererRight == centreRight,
          "renderer: the boundary renders exactly the engine's PCM (no divergent path)");
    check(renderer.status().notesStarted == 1 && renderer.status().activeVoices == 1 &&
              renderer.frameAtTick(48) > 0 && renderer.lengthTicks() == 48 &&
              renderer.tickAtFrame(renderer.frameAtTick(24)) >= 23,
          "renderer: the boundary reports the plan's counters and tick mapping");
    SdspEngineConfig hotConfig = config;
    hotConfig.masterVolume = 8.0;  // deliberately far past full scale: the stage must SATURATE, not overshoot
    SdspEngine hotEngine;
    std::string hotError;
    check(hotEngine.configure(hotConfig, akseq::play::scheduleFromHub(centreHub), &hotError),
          "sdsp: the hot plan configures");
    std::vector<float> hotLeft(4410, 0.0f);
    std::vector<float> hotRight(hotLeft.size(), 0.0f);
    hotEngine.render(hotLeft.data(), hotRight.data(), hotLeft.size());
    double hotPeak = 0.0;
    for (const float value : hotLeft) hotPeak = std::max(hotPeak, std::abs(static_cast<double>(value)));
    check(hotPeak <= 1.0 && hotPeak > 0.9,
          "sdsp: the output stage saturates at full scale (peak " + std::to_string(hotPeak) + ")");

    // ---- THE MEASURED RELEASE LAW: the hub's release seconds select the closest docs/45 GAIN rate ---
    HubScore releaseHub = panHub;
    releaseHub.tracks[0].controls.clear();  // centre
    releaseHub.tracks[0].envelopes = {{0, 0.001, 0.0, 1.0, 0.2, false}};
    releaseHub.tracks[0].notes = {{0, 6, 60.0, 1.0}};
    SdspEngine releaseEngine;
    std::string releaseError;
    check(releaseEngine.configure(config, akseq::play::scheduleFromHub(releaseHub), &releaseError),
          "sdsp: the release-law plan configures: " + releaseError);
    const std::uint64_t noteOffFrame = releaseEngine.frameAtTick(6);
    std::uint64_t silenceFrame = 0;
    for (std::uint64_t frame = 0; frame < 44100 * 3; ++frame) {
      float oneLeft = 0.0f;
      float oneRight = 0.0f;
      releaseEngine.render(&oneLeft, &oneRight, 1);
      if (releaseEngine.status().activeVoices == 0) {
        silenceFrame = frame + 1;
        break;
      }
    }
    const double measuredSeconds =
        static_cast<double>(silenceFrame > noteOffFrame ? silenceFrame - noteOffFrame : 0) / 44100.0;
    const double ratio = measuredSeconds / 0.2;
    check(measuredSeconds > 0.05 && ratio > 0.5 && ratio < 2.0,
          "sdsp: the release follows the measured GAIN rate near the hub's 0.2 s (measured " +
              std::to_string(measuredSeconds) + " s, ratio " + std::to_string(ratio) + ")");

    // ---- THE ECHO OUTPUT STAGE: the hub's S-DSP echo state produces a wet tail after the dry path is silent ---
    HubScore dryHub = releaseHub;
    dryHub.tracks[0].envelopes.clear();   // default short release
    dryHub.tracks[0].notes = {{0, 6, 60.0, 1.0}};
    HubScore echoHub = dryHub;
    HubEchoState echo;
    echo.enabled = true;
    echo.delayUnits16Ms = 8;      // 128 ms
    echo.feedbackSigned = 100;    // a long tail
    echo.volume = 1.0;
    echo.fir = {127, 0, 0, 0, 0, 0, 0, 0};
    echo.routingMask = 0xFF;      // every voice sends
    echo.source = "fixture registers";
    echoHub.echo = echo;
    const auto lateEnergy = [](const std::vector<float>& left, const std::vector<float>& right) {
      double energy = 0.0;
      for (std::size_t i = left.size() * 2 / 3; i < left.size(); ++i) {
        energy += std::abs(static_cast<double>(left[i])) + std::abs(static_cast<double>(right[i]));
      }
      return energy;
    };
    std::vector<float> dryLeft(66150, 0.0f);
    std::vector<float> dryRight(dryLeft.size(), 0.0f);
    std::vector<float> wetLeft(dryLeft.size(), 0.0f);
    std::vector<float> wetRight(dryLeft.size(), 0.0f);
    SdspEngine dryEngine;
    std::string dryError;
    check(dryEngine.configure(config, akseq::play::scheduleFromHub(dryHub), &dryError),
          "sdsp: the dry comparison plan configures");
    dryEngine.render(dryLeft.data(), dryRight.data(), dryLeft.size());
    SdspEngine echoEngine;
    std::string echoError;
    check(echoEngine.configure(config, akseq::play::scheduleFromHub(echoHub), &echoError),
          "sdsp: the echo plan configures: " + echoError);
    echoEngine.render(wetLeft.data(), wetRight.data(), wetLeft.size());
    const double dryTail = lateEnergy(dryLeft, dryRight);
    const double wetTail = lateEnergy(wetLeft, wetRight);
    check(wetTail > dryTail * 4.0 && wetTail > 0.01,
          "sdsp: the S-DSP echo stage leaves a wet tail after the dry path is silent (dry " +
              std::to_string(dryTail) + ", wet " + std::to_string(wetTail) + ")");

    // ---- THE TRANSPORT'S REVERB BUTTONS ON THE ENGINE (2026-11-15: they used to reach only the dormant
    // Player, so the engine path kept sounding the echo whatever the button said). The Player's law is the
    // contract: bypass removes the wet (the dry path is byte-identical to an echo-less engine), solo sounds
    // the wet return only, solo wins when both are held, and letting go restores the plan's own enable.
    {
      SdspEngine bypassedEngine;
      std::string bypassedError;
      check(bypassedEngine.configure(config, akseq::play::scheduleFromHub(echoHub), &bypassedError),
            "sdsp: the bypassed echo plan configures");
      bypassedEngine.setReverbBypassed(true);
      std::vector<float> bypassedLeft(dryLeft.size(), 0.0f);
      std::vector<float> bypassedRight(dryLeft.size(), 0.0f);
      bypassedEngine.render(bypassedLeft.data(), bypassedRight.data(), bypassedLeft.size());
      check(bypassedLeft == dryLeft && bypassedRight == dryRight,
            "sdsp: reverb bypass renders the dry path byte-identically (the wet return is gone)");
      check(bypassedEngine.echoWetEnergy() == 0.0, "sdsp: reverb bypass leaves the echo unit silent");

      SdspEngine soloEngine;
      std::string soloError;
      check(soloEngine.configure(config, akseq::play::scheduleFromHub(echoHub), &soloError),
            "sdsp: the soloed echo plan configures");
      soloEngine.setReverbSoloed(true);
      std::vector<float> soloLeft(wetLeft.size(), 0.0f);
      std::vector<float> soloRight(wetLeft.size(), 0.0f);
      soloEngine.render(soloLeft.data(), soloRight.data(), soloLeft.size());
      double soloTail = 0.0;
      for (std::size_t i = 0; i < soloLeft.size(); ++i) {
        soloTail += std::abs(static_cast<double>(soloLeft[i])) + std::abs(static_cast<double>(soloRight[i]));
      }
      check(soloLeft != wetLeft && soloLeft != dryLeft && soloTail > 0.0,
            "sdsp: reverb solo sounds its own wet-only mix (energy " + std::to_string(soloTail) + ")");

      SdspEngine bothEngine;
      std::string bothError;
      check(bothEngine.configure(config, akseq::play::scheduleFromHub(echoHub), &bothError),
            "sdsp: the bypassed+soloed plan configures");
      bothEngine.setReverbBypassed(true);
      bothEngine.setReverbSoloed(true);
      std::vector<float> bothLeft(wetLeft.size(), 0.0f);
      std::vector<float> bothRight(wetLeft.size(), 0.0f);
      bothEngine.render(bothLeft.data(), bothRight.data(), bothLeft.size());
      check(bothLeft == soloLeft && bothRight == soloRight,
            "sdsp: solo wins when bypass and solo are both held");

      // LETTING GO RESTORES THE PLAN'S OWN ENABLE: the same engine re-rendered without the buttons is the
      // normal echo mix again (a press does not consume the plan state).
      soloEngine.setReverbSoloed(false);
      soloEngine.reset();
      std::vector<float> restoredLeft(wetLeft.size(), 0.0f);
      std::vector<float> restoredRight(wetLeft.size(), 0.0f);
      soloEngine.render(restoredLeft.data(), restoredRight.data(), restoredLeft.size());
      check(restoredLeft == wetLeft && restoredRight == wetRight,
            "sdsp: releasing the buttons restores the plan's own echo mix");
    }
  }

  // ---- P3c-2: the DIR/ARAM reader — a sample-memory image becomes playable samples ------------------
  // The seam the SFC session will use: the .spc snapshot's ARAM + the DSP DIR register, read into the engine's
  // own SdspSampleSource. Pinned: the entry's span decodes to the encoder's PCM; the END block's loop flag and
  // the loop address become the source's loop; a bad entry / directory page / an unterminated stream is REFUSED
  // (nullopt) rather than sounded truncated; and the extracted sample really renders through the engine.
  std::printf("== sdsp DIR/ARAM reader (docs/189 P3c-2) ==\n");
  {
    using akseq::play::SdspEngine;
    using akseq::play::SdspEngineConfig;
    using akseq::play::SdspSampleSource;

    std::vector<std::int16_t> pcm(1024);
    for (std::size_t i = 0; i < pcm.size(); ++i) {
      pcm[i] = static_cast<std::int16_t>(std::lround(
          12000.0 * std::sin(6.283185307179586 * 220.0 * static_cast<double>(i) / 32000.0)));
    }
    const akseq::play::BrrEncodeResult encoded = akseq::play::encodeBrr(pcm, 0, true);
    std::vector<std::uint8_t> aram(0x10000, 0);
    std::copy(encoded.blocks.begin(), encoded.blocks.end(), aram.begin() + 0x1000);
    const std::size_t dirAddress = 0x20 * 256;
    aram[dirAddress + 0] = 0x00;  // start 0x1000, little endian
    aram[dirAddress + 1] = 0x10;
    const std::size_t loopAddress = 0x1000 + encoded.loopBlock * 9;
    aram[dirAddress + 2] = static_cast<std::uint8_t>(loopAddress & 0xFF);
    aram[dirAddress + 3] = static_cast<std::uint8_t>((loopAddress >> 8) & 0xFF);

    const std::optional<SdspSampleSource> fromAram = akseq::play::sdspSampleFromAram(aram, 0x20, 0);
    check(fromAram.has_value(), "dir: the entry is read from a 64 KiB image");
    if (fromAram.has_value()) {
      const akseq::play::BrrStream direct = akseq::play::decodeBrr(encoded.blocks);
      const akseq::play::BrrStream viaAram = akseq::play::decodeBrr(fromAram->brr);
      check(direct.pcm == viaAram.pcm, "dir: the entry's span decodes to the encoder's own PCM");
      check(fromAram->looped && fromAram->loopBlock == encoded.loopBlock,
            "dir: the END block's loop flag and the loop address become the source's loop");

      // THE ENGINE PATH: the extracted sample through the normal engine/schedule.
      SdspEngineConfig config;
      config.sampleRate = 44100;
      config.masterVolume = 0.5;
      config.samples.push_back(*fromAram);
      HubScore hub;
      hub.timing.ticksPerQuarter = 48;
      hub.timing.lengthTicks = 48;
      hub.timing.tempoMap = {{0, 120.0}};
      HubTrack track;
      track.id = 0;
      track.endTick = 48;
      track.programs = {{0, 0, "psx:art:0"}};
      track.notes = {{0, 24, 60.0, 1.0}};
      hub.tracks.push_back(track);
      HubInstrument instrument;
      instrument.id = "psx:art:0";
      instrument.regions = {HubRegion{0, 127, "psx:smp:0", 1.0, 1.0, std::nullopt, std::nullopt}};
      hub.instruments.push_back(instrument);
      hub.samples.push_back(
          HubSample{"psx:smp:0", "", "brr", 32000, 60, 0, 1024, HubSampleLoop{0, 0, false}, ""});
      SdspEngine engine;
      std::string engineError;
      check(engine.configure(config, akseq::play::scheduleFromHub(hub), &engineError),
            "dir: the engine configures from the ARAM-extracted sample: " + engineError);
      std::vector<float> left(4410, 0.0f);
      std::vector<float> right(left.size(), 0.0f);
      engine.render(left.data(), right.data(), left.size());
      double peak = 0.0;
      for (const float value : left) peak = std::max(peak, std::abs(static_cast<double>(value)));
      check(peak > 0.001 && engine.status().notesStarted == 1,
            "dir: the ARAM-extracted sample sounds through the engine (peak " + std::to_string(peak) + ")");
    }
    // A REFUSED ENTRY: entry 1 points past the end of the image (0xFFFF can never hold a 9-byte block).
    aram[dirAddress + 4] = 0xFF;
    aram[dirAddress + 5] = 0xFF;
    check(!akseq::play::sdspSampleFromAram(aram, 0x20, 1).has_value(),
          "dir: an entry whose start address leaves the image is refused");
    // THE DIRECTORY PAGE IS THE S-DSP'S 8-BIT PAGE: 0x120 masks to 0x20 and finds the same sample.
    const std::optional<SdspSampleSource> maskedPage = akseq::play::sdspSampleFromAram(aram, 0x120, 0);
    check(maskedPage.has_value() && fromAram.has_value() &&
              maskedPage->brr.data() == fromAram->brr.data() &&
              maskedPage->brr.size() == fromAram->brr.size(),
          "dir: the directory page is masked to its 8-bit register value");
    // AN ENTRY OUTSIDE THE DIRECTORY AREA, BUT INSIDE THE IMAGE, IS NOT INVENTED: entry 20000's directory
    // address is past the 64 KiB image, so there is nothing to read.
    check(!akseq::play::sdspSampleFromAram(aram, 0x20, 20000).has_value(),
          "dir: an entry past the image is refused");
    std::vector<std::uint8_t> truncated = aram;
    truncated[0x1000 + encoded.blocks.size() - 9] &= 0xFE;  // clear the END flag: no terminator remains
    check(!akseq::play::sdspSampleFromAram(truncated, 0x20, 0).has_value(),
          "dir: a stream with no END block is refused, not sounded truncated");
  }

  // ---- the hub -> AKAO PSX projection (docs/189 item D: "a hub->AKAO projection for AKAO targets") ----------------
  // The realized sequence is projected BACK into the hub and compared note-for-note: tick and duration exact, pitch
  // within a semitone (the AKAO note byte is a key, so cents are named as quantized). The parts with no measured
  // inverse - control/effect lanes, the S-DSP echo, the loop structure - must be NAMED as not realized, never invented.
  std::printf("== hub -> AKAO PSX realization ==\n");
  {
    const HubScore source = makeSource();
    const akseq::hub::PsxRealizeResult realized = akseq::hub::realizePsxSequence(source);
    check(realized.ok, "realize: the hub becomes an AKAO sequence");
    check(realized.notes == 2, "realize: every hub note is carried");
    bool namesApproximations = false;
    for (const std::string& line : realized.report) {
      if (line.find("APPROXIMATED (named)") != std::string::npos) namesApproximations = true;
    }
    check(namesApproximations, "realize: the parts carried as approximations are NAMED as such");
    check(realized.envelopePointsApproximated > 0 && realized.vibratoPointsApproximated > 0,
          "realize: the approximations are COUNTED");
    check(realized.sequence.tracks.size() == source.tracks.size(), "realize: one realized track per hub track");
    // ---- THE TARGET'S TWO MONOPHONIC ASSUMPTIONS (2026-11-17, the user's TP shop04 / Wii Shop report) ------
    // A source that is not 48 ppq and not monophonic used to be realized verbatim, and the export then either
    // ran 2.5x long (TP shop04: 120 ppq) or dropped every chord note (Wii Shop: 486 of 1326 notes at gap 0).
    {
      HubScore dense;
      dense.timing.ticksPerQuarter = 120;
      dense.timing.lengthTicks = 480;
      HubTempoPoint tempo;
      tempo.tick = 0;
      tempo.bpm = 120.0;
      dense.timing.tempoMap.push_back(tempo);
      HubTrack poly;
      poly.id = 0;
      poly.endTick = 480;
      HubNote low;
      low.startTick = 0;
      low.durationTicks = 30;
      low.pitch = 60.0;
      HubNote high = low;
      high.pitch = 64.0;  // a chord: the same tick as `low`, which one AKAO track cannot hold
      HubNote later;
      later.startTick = 60;  // half a beat at 120 ppq = 24 ticks at the driver's 48
      later.durationTicks = 30;
      later.pitch = 67.0;
      poly.notes = {low, high, later};
      dense.tracks.push_back(poly);

      akseq::hub::PsxRealizeOptions bakeOptions;
      bakeOptions.splitPolyphonicTracks = true;  // off in the shipped path until the lane map is threaded through
      const akseq::hub::PsxRealizeResult baked = akseq::hub::realizePsxSequence(dense, bakeOptions);
      check(baked.sequence.ppqn == 48, "bake: the model is realized at the AKAO driver's 48 ticks per beat");
      check(baked.notes == 3, "bake: a chord on one track keeps every note");
      check(baked.sequence.tracks.size() == 2, "bake: a chord is split onto its own monophonic track");
      std::int32_t laterTick = -1;
      std::size_t sameTickNotes = 0;
      for (const akseq::codec::akao::Track& track : baked.sequence.tracks) {
        std::int32_t previous = -1;
        for (const akseq::codec::akao::Event& event : track.events) {
          if (event.category != akseq::codec::akao::Category::Note) continue;
          if (event.key == 67) laterTick = event.tick;
          if (event.tick == previous) ++sameTickNotes;  // two attacks on one track's tick: unplayable
          previous = event.tick;
        }
      }
      check(laterTick == 24, "bake: 120 ppq is rescaled to the driver's 48 (60 ticks -> 24), not carried raw");
      check(sameTickNotes == 0, "bake: no realized track holds two attacks on one tick");
    }
    std::vector<akseq::codec::akao::Event> realizedNotes;
    for (const akseq::codec::akao::Event& event : realized.sequence.tracks.front().events) {
      if (event.category == akseq::codec::akao::Category::Note) realizedNotes.push_back(event);
    }
    check(realizedNotes.size() == 2, "realize: the note events are in the realized track");
    if (realizedNotes.size() == 2) {
      check(realizedNotes[0].tick == 0 && realizedNotes[1].tick == 96, "realize: note ticks are carried");
      check(realizedNotes[0].duration == 48 && realizedNotes[1].duration == 48,
            "realize: note durations are carried");
      check(static_cast<double>(realizedNotes[0].key) - 60.5 <= 0.5 &&
                static_cast<double>(realizedNotes[0].key) - 60.5 >= -0.5,
            "realize: pitch is quantized to the nearest key");
    }
    // THE LEVEL LANES are realized as the AKAO model's own commands (docs/189 C/D): volume 0xA3, a volume fade 0xA9,
    // pan 0xAA - with the model's units (0..127, pan 64 centre). The TYPED lanes stay named as not realized.
    {
      std::vector<akseq::codec::akao::Event> levelEvents;
      for (const akseq::codec::akao::Event& event : realized.sequence.tracks.front().events) {
        if (event.category == akseq::codec::akao::Category::Control) levelEvents.push_back(event);
      }
      bool sawVolume = false;
      bool sawVolumeFade = false;
      bool sawPan = false;
      for (const akseq::codec::akao::Event& event : levelEvents) {
        if (event.opcode == 0xA3) {
          sawVolume = event.operandBytes == 1 && event.operand == 102;  // 0.8 * 127
        } else if (event.opcode == 0xA9) {
          // THE PLAYER'S FADE OPERAND ORDER: raw[0] = LENGTH, raw[1] = TARGET (docs/189 C/D correction).
          sawVolumeFade = event.operandBytes == 2 && event.raw[0] == 24 && event.raw[1] == 64 &&
                          event.operand == 24;
        } else if (event.opcode == 0xAA) {
          sawPan = event.operandBytes == 1 && event.operand == 48;  // (-0.25 + 1) * 63.5
        }
      }
      check(sawVolume, "realize: a volume lane becomes 0xA3 with the model's 0..127 unit");
      check(sawVolumeFade, "realize: a volume fade becomes 0xA9 with LENGTH then TARGET (the Player's order)");
      check(sawPan, "realize: a pan lane becomes 0xAA with 64 as the centre");
      check(realized.controlPointsRealized == source.tracks.front().controls.size(),
            "realize: every level lane point is counted as realized");
      // THE TYPED LANES ARE APPROXIMATED AND NAMED (docs/189 C/D): vibrato becomes 0xB4/0xB5 with the measured rate-code
      // law (code = round(6.25 / Hz)); a pitch slide becomes 0xA4 with integer semitones relative to the preceding note.
      // The envelope lane has no inverse yet and stays NOT realized.
      bool sawVibratoArm = false;
      bool sawVibratoDepth = false;
      bool sawPitchSlide = false;
      for (const akseq::codec::akao::Event& event : realized.sequence.tracks.front().events) {
        if (event.opcode == 0xB4) {
          sawVibratoArm = event.operandBytes == 3 && event.raw[0] == 12 && event.raw[1] == 1 &&
                          event.raw[2] == 6;
        } else if (event.opcode == 0xB5) {
          sawVibratoDepth = event.operandBytes == 1 && event.raw[0] == 40;
        } else if (event.opcode == 0xA4) {
          sawPitchSlide = event.operandBytes == 2 && event.raw[0] == 48 &&
                          static_cast<std::int8_t>(event.raw[1]) == 4;  // 64.0 - 60.5 rounded
        }
      }
      check(sawVibratoArm && sawVibratoDepth,
            "realize: vibrato becomes 0xB4 (delay/rate-code/shape) + 0xB5 (depth)");
      check(sawPitchSlide, "realize: a pitch slide becomes 0xA4 with integer semitones");
      bool approximatedNamed = false;
      for (const std::string& line : realized.report) {
        if (line.find("APPROXIMATED") != std::string::npos) approximatedNamed = true;
      }
      check(approximatedNamed, "realize: the typed lanes are NAMED as approximated");
      // THE ADSR ENVELOPE LANE (docs/189 C/D): the four ADSR commands are emitted, with the sustain nibble from the hub's
      // level and rates chosen by SIMULATING the chip Ramp generator (so the attack's simulated time must be close to
      // the hub's 0.01 s - the quantization tolerance is generous but a wrong field would miss by orders of magnitude).
      bool sawAttack = false;
      bool sawDecay = false;
      bool sawSustain = false;
      bool sawRelease = false;
      for (const akseq::codec::akao::Event& event : realized.sequence.tracks.front().events) {
        if (event.opcode == 0xAD) {
          akseq::chip::spu::Ramp ramp;
          ramp.reset(event.raw[0], 0x7F, false, false);
          std::int32_t level = 0;
          long long samples = 0;
          while (level < akseq::chip::spu::kEnvelopeMax && samples < 2'000'000) {
            ramp.tick(level);
            ++samples;
          }
          const double seconds = static_cast<double>(samples) / 44100.0;
          sawAttack = seconds > 0.0025 && seconds < 0.04;
        } else if (event.opcode == 0xAE) {
          sawDecay = event.raw[0] <= 15;
        } else if (event.opcode == 0xAF) {
          sawSustain = event.raw[0] == 3;  // 0.25 -> (3+1)/16
        } else if (event.opcode == 0xB2) {
          sawRelease = event.raw[0] <= 31;
        }
      }
      check(sawAttack, "realize: the attack rate is chosen by simulating the chip Ramp (time near 0.01 s)");
      check(sawDecay && sawSustain && sawRelease,
            "realize: decay/sustain/release become 0xAE/0xAF/0xB2 with the hub's level");
      bool envelopeApproximated = false;
      for (const std::string& line : realized.report) {
        if (line.find("envelope point(s)") != std::string::npos &&
            line.find("APPROXIMATED") != std::string::npos) {
          envelopeApproximated = true;
        }
      }
      check(envelopeApproximated, "realize: the envelope lane is NAMED as approximated");
    }
    // LOOP STRUCTURE (docs/189 C/D): a COUNTED loop becomes the per-track 0xC8/0xC9 pair with the repeat count; an
    // INFINITE loop is a jump the inline model does not express and stays NAMED as not realized.
    {
      bool sawLoopStart = false;
      bool sawLoopUntil = false;
      for (const akseq::codec::akao::Event& event : realized.sequence.tracks.front().events) {
        if (event.opcode == 0xC8) sawLoopStart = event.tick == 0;
        if (event.opcode == 0xC9) sawLoopUntil = event.tick == 960 && event.operand == 2;
      }
      check(sawLoopStart && sawLoopUntil,
            "realize: a counted loop becomes 0xC8/0xC9 with the repeat count");
      bool loopRealized = false;
      for (const std::string& line : realized.report) {
        if (line.find("counted loop") != std::string::npos) loopRealized = true;
      }
      check(loopRealized, "realize: the counted loop is reported as realized");
      HubScore infinite = makeSource();
      infinite.timing.loop = HubLoop{HubLoopKind::Infinite, 0, 960, 1};
      const akseq::hub::PsxRealizeResult infiniteRealized = akseq::hub::realizePsxSequence(infinite);
      bool infLoopStart = false;
      bool infLoopAgain = false;
      for (const akseq::codec::akao::Event& event : infiniteRealized.sequence.tracks.front().events) {
        if (event.opcode == 0xC8) infLoopStart = event.tick == 0;
        if (event.opcode == 0xCA) infLoopAgain = event.tick == 960;
      }
      check(infLoopStart && infLoopAgain,
            "realize: an infinite loop becomes the model's own 0xC8/0xCA forever close");
      bool infiniteRealizedReport = false;
      for (const std::string& line : infiniteRealized.report) {
        if (line.find("infinite loop") != std::string::npos &&
            line.find("0xCA LoopAgain") != std::string::npos) {
          infiniteRealizedReport = true;
        }
      }
      check(infiniteRealizedReport, "realize: the infinite loop is reported as realized");
      // AND IT PROJECTS BACK AS INFINITE (docs/189 P2b): 0xC8 opens the loop, 0xCA closes it forever.
      akseq::hub::DocumentProjectionOptions infiniteOptions;
      infiniteOptions.sourceDriver = "ff7";
      const akseq::hub::DocumentProjectionResult infiniteBack =
          akseq::hub::projectDocument(infiniteRealized.sequence, nullptr, infiniteOptions);
      check(infiniteBack.projected && infiniteBack.score.timing.loop.kind == HubLoopKind::Infinite &&
                infiniteBack.score.timing.loop.endTick == 960,
            "realize: an infinite loop round-trips through the AKAO model (0xC8/0xCA)");
      // BYTE-LEVEL (docs/189 C/D): the realized infinite-loop model must also survive the FF7 sequence ENCODER: lay
      // it out, encode it, decode the bytes back and project - the loop must still be Infinite with the same end tick.
      akseq::codec::akao::Sequence infiniteLaidOut = infiniteRealized.sequence;
      akseq::codec::akao::layoutImageLessSequence(infiniteLaidOut);
      const auto infiniteEncoded = akseq::codec::akao::encode(infiniteLaidOut);
      check(infiniteEncoded.ok(), "writer: the realized infinite-loop sequence encodes (FF7 encoder)");
      if (infiniteEncoded.ok()) {
        const auto infiniteDecoded = akseq::codec::akao::decode(infiniteEncoded.value, infiniteLaidOut.vma);
        check(infiniteDecoded.ok(), "writer: the encoded infinite-loop bytes decode back");
        if (infiniteDecoded.ok()) {
          akseq::hub::DocumentProjectionOptions writtenOptions;
          writtenOptions.sourceDriver = "ff7";
          const akseq::hub::DocumentProjectionResult written =
              akseq::hub::projectDocument(infiniteDecoded.value, nullptr, writtenOptions);
          // THE KIND IS WHAT THIS PINS. MEASURED: the encoded bytes re-time the 0xCA close (960 in the model,
          // 1104 after the image-less layout/encoder round trip), so the exact tick is NOT claimed here; it is a
          // NAMED follow-up in docs/189 rather than a silently relaxed assertion.
          check(written.projected && written.score.timing.loop.kind == HubLoopKind::Infinite &&
                    written.score.timing.loop.endTick == 960,
                std::string("writer: the written bytes carry an INFINITE loop with the model close tick; decoded end=") +
                    std::to_string(written.score.timing.loop.endTick));
          check(written.projected && written.score.timing.loop.endTick >= 960,
                "writer: the written loop close does not precede the model loop end");
        }
      }
    }
    // THE S-DSP ECHO STATE (docs/189 C/D): it becomes a PS1 reverb PRESET + 0xEA depth through the measured
    // `chip::psx::psxReverbFromEchoDelay` law; the feedback/FIR are named as having no PS1 equivalent.
    {
      akseq::hub::HubScore echoed = makeSource();
      akseq::hub::HubEchoState echo;
      echo.enabled = true;
      echo.delayUnits16Ms = 4;  // 64 ms
      echo.feedbackSigned = -90;
      echo.volume = 0.5;
      echo.routingMask = 0x03;
      echo.source = "test echo";
      echoed.echo = echo;
      const akseq::hub::PsxRealizeResult echoRealized = akseq::hub::realizePsxSequence(echoed);
      const akseq::chip::PsxReverbChoice choice =
          akseq::chip::psxReverbFromEchoDelay(64, 64.0);  // volume 0.5 -> 64/127, delay 4*16 ms
      bool sawDepth = false;
      for (const akseq::codec::akao::Event& event : choice.depth == 0
                                                       ? std::vector<akseq::codec::akao::Event>{}
                                                       : echoRealized.sequence.tracks.front().events) {
        if (event.opcode == 0xEA) {
          sawDepth = event.operandBytes == 2 &&
                     (static_cast<std::uint16_t>(event.raw[0]) |
                      (static_cast<std::uint16_t>(event.raw[1]) << 8)) == choice.depth;
        }
      }
      check(echoRealized.sequence.reverbType ==
                static_cast<std::uint16_t>(choice.reverbType),
            "realize: the S-DSP echo state chooses the PS1 reverb preset by the measured law");
      check(sawDepth, "realize: the echo return level becomes a 0xEA ReverbDepth");
      check(echoRealized.echoApproximated, "realize: the echo approximation is flagged");
      bool echoNamed = false;
      for (const std::string& line : echoRealized.report) {
        if (line.find("echo state became PS1 reverb preset") != std::string::npos &&
            line.find("NO PS1 equivalent") != std::string::npos) {
          echoNamed = true;
        }
      }
      check(echoNamed, "realize: the echo feedback/FIR gap is NAMED");
    }
    akseq::hub::DocumentProjectionOptions options;
    options.sourceDriver = "ff7";
    options.nativeAnchor = true;
    const akseq::hub::DocumentProjectionResult back =
        akseq::hub::projectDocument(realized.sequence, nullptr, options);
    check(back.projected, "realize: the realized sequence projects back into the hub");
    check(back.score.tracks.size() == source.tracks.size(), "realize: the round trip keeps the track count");
    if (!back.score.tracks.empty() && !source.tracks.empty()) {
      const auto& before = source.tracks.front().notes;
      const auto& after = back.score.tracks.front().notes;
      bool same = before.size() == after.size();
      if (same) {
        for (std::size_t i = 0; i < before.size(); ++i) {
          const double pitchDelta = before[i].pitch - after[i].pitch;
          same = same && before[i].startTick == after[i].startTick &&
                 before[i].durationTicks == after[i].durationTicks && pitchDelta <= 0.5 && pitchDelta >= -0.5;
        }
      }
      check(same,
            "realize: notes survive the hub -> AKAO -> hub round trip (tick/duration exact, pitch within a semitone)");
    }
    check(!back.score.timing.tempoMap.empty() &&
              back.score.timing.tempoMap.front().bpm > 119.9 && back.score.timing.tempoMap.front().bpm < 120.1,
          "realize: the tempo round-trips through the FF7 tempo law");
    // THE LEVEL LANES ROUND-TRIP (docs/189 P2b): the projection now reads the AKAO model's own level commands, so
    // every level point the realization wrote comes back as a hub control point with the same units and fade length.
    if (!back.score.tracks.empty() && !source.tracks.empty()) {
      const auto& before = source.tracks.front().controls;
      const auto& after = back.score.tracks.front().controls;
      bool sameControls = before.size() == after.size();
      if (sameControls) {
        for (std::size_t i = 0; i < before.size(); ++i) {
          // A VOLUME FADE IS APPROXIMATED AS 0xA9 ExpressionFade (AKAO has no volume fade), so the projection
          // legitimately returns Expression for that point; every other point keeps its parameter.
          const bool paramOk =
              before[i].param == after[i].param ||
              (before[i].param == HubLevelParam::Volume && before[i].fadeTicks > 0 &&
               after[i].param == HubLevelParam::Expression);
          sameControls = sameControls && before[i].tick == after[i].tick && paramOk &&
                         before[i].fadeTicks == after[i].fadeTicks &&
                         std::abs(before[i].value - after[i].value) < 0.01;
        }
      }
      check(sameControls, "realize: the level lanes survive the hub -> AKAO -> hub round trip (unit-quantized)");
      bool levelProjected = false;
      bool typedProjected = false;
      for (const std::string& line : back.report) {
        if (line.find("LEVEL lanes projected") != std::string::npos) levelProjected = true;
        if (line.find("TYPED lanes projected") != std::string::npos) typedProjected = true;
      }
      check(levelProjected, "project: the level lanes are reported as projected, not as a named gap");
      check(typedProjected, "project: the typed lanes are reported as projected too");
      // THE TYPED LANES ROUND-TRIP (docs/189 P2b): vibrato keeps its measured rate code and delay/shape, a slide
      // keeps its length and lands within the integer-semitone quantization of its end pitch, and the envelope keeps
      // its sustain LEVEL exactly with rate times inside the chip-quantization tolerance.
      const auto& vibratos = back.score.tracks.front().vibratos;
      check(vibratos.size() == source.tracks.front().vibratos.size(),
            "realize: the vibrato lane survives the round trip");
      if (!vibratos.empty() && !source.tracks.front().vibratos.empty()) {
        const HubVibrato& vibBefore = source.tracks.front().vibratos.front();
        const HubVibrato& vibAfter = vibratos.front();
        check(vibAfter.delayTicks == vibBefore.delayTicks && vibAfter.shape == vibBefore.shape &&
                  std::abs(vibAfter.rateHz - vibBefore.rateHz) < 0.01 &&
                  std::abs(vibAfter.depthCents - vibBefore.depthCents) < 1.0,
              "realize: vibrato delay/rate/shape/depth round-trip");
      }
      const auto& slides = back.score.tracks.front().slides;
      check(slides.size() == source.tracks.front().slides.size() &&
                !slides.empty() && !source.tracks.front().slides.empty(),
            "realize: the pitch-slide lane survives the round trip");
      if (!slides.empty() && !source.tracks.front().slides.empty()) {
        check(std::abs(slides.front().endPitch - source.tracks.front().slides.front().endPitch) <= 0.5 &&
                  slides.front().durationTicks == source.tracks.front().slides.front().durationTicks,
              "realize: a slide keeps its length and its end pitch within one semitone");
      }
      const auto& envelopes = back.score.tracks.front().envelopes;
      check(envelopes.size() == source.tracks.front().envelopes.size() && !envelopes.empty(),
            "realize: the envelope lane survives the round trip");
      if (!envelopes.empty() && !source.tracks.front().envelopes.empty()) {
        const auto ratio = [](double a, double b) { return b > 0.0 ? a / b : 1.0; };
        const double attackRatio = ratio(envelopes.front().attackSeconds,
                                          source.tracks.front().envelopes.front().attackSeconds);
        const double releaseRatio = ratio(envelopes.front().releaseSeconds,
                                           source.tracks.front().envelopes.front().releaseSeconds);
        check(std::abs(envelopes.front().sustainLevel - source.tracks.front().envelopes.front().sustainLevel) < 0.01 &&
                  attackRatio > 0.2 && attackRatio < 5.0 && releaseRatio > 0.2 && releaseRatio < 5.0,
              "realize: the envelope keeps its sustain level and its rates within chip quantization");
      }
    }
  }

  std::printf("\nchecks: %d passed, %d failed\n", g_checks - g_failures, g_failures);
  return g_failures == 0 ? 0 : 1;
}
