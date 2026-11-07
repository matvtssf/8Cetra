// Tests for the hub edit primitives (docs/158 Phase 2, docs/159 §159.3.1).
//
// What is pinned: every edit's bounds (nothing clamps silently), canonical ordering after a move, the
// lane-family removal that is the editor half of "delete this effect tab", the echo object's separate
// identity from a track's reverb-send lane, the native-anchor staleness rule (docs/120 §120.4.3), the
// schema round-trip after edits, and the planner's ledger remaining complete when a lane is removed.
//
// Fixture-free: the hub score is built in the test.

#include "akseq/hub/editor.h"

#include "akseq/hub/hub_score.h"
#include "akseq/hub/planner.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>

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

std::size_t countParam(const HubScore& score, HubLevelParam param) {
  std::size_t count = 0;
  for (const HubTrack& track : score.tracks) {
    for (const HubControlPoint& control : track.controls) {
      if (control.param == param) ++count;
    }
  }
  return count;
}

HubScore makeScore() {
  HubScore score;
  score.timing.ticksPerQuarter = 48;
  score.timing.lengthTicks = 96;
  score.timing.tempoMap.push_back(HubTempoPoint{0, 120.0});
  score.timing.meterMap.push_back(HubMeterPoint{0, 4, 4});

  HubTrack track;
  track.id = 0;
  track.endTick = 96;
  HubNote first;
  first.startTick = 0;
  first.durationTicks = 24;
  first.pitch = 60.0;
  first.velocity = 1.0;
  HubNote second = first;
  second.startTick = 48;
  second.pitch = 64.0;
  track.notes = {first, second};

  HubControlPoint volume;
  volume.tick = 0;
  volume.param = HubLevelParam::Volume;
  volume.value = 0.79;
  HubControlPoint pan;
  pan.tick = 0;
  pan.param = HubLevelParam::Pan;
  pan.value = 0.0;
  HubControlPoint reverb;
  reverb.tick = 0;
  reverb.param = HubLevelParam::ReverbSend;
  reverb.value = 1.0;
  track.controls = {volume, pan, reverb};

  HubVibrato vibrato;
  vibrato.rateHz = 6.25;
  vibrato.depthCents = 40.0;
  track.vibratos.push_back(vibrato);
  HubPitchSlide slide;
  slide.durationTicks = 24;
  slide.endPitch = 64.0;
  track.slides.push_back(slide);
  HubAdsrLane envelope;
  envelope.attackSeconds = 0.01;
  track.envelopes.push_back(envelope);
  score.tracks.push_back(track);

  HubEchoState echo;
  echo.enabled = true;
  echo.delayUnits16Ms = 3;
  echo.feedbackSigned = -90;
  echo.volume = 0.5;
  echo.routingMask = 0x01;
  echo.source = "fixture";
  score.echo = echo;

  HubInstrument instrument;
  instrument.id = "test:art:0";
  HubRegion region;
  region.lowKey = 0;
  region.highKey = 127;
  region.sample = "test:smp:0";
  instrument.regions.push_back(region);
  score.instruments.push_back(instrument);
  HubSample sample;
  sample.id = "test:smp:0";
  sample.sampleRate = 44100;
  sample.rootKey = 60;
  score.samples.push_back(sample);
  return score;
}

}  // namespace

int main() {
  std::printf("== hub editor: validation and note edits ==\n");
  HubScore score = makeScore();
  std::string error;
  check(validateHubScore(score, &error), "validation: the fixture is a valid hub score: " + error);

  check(moveNote(score, 0, 1, 12).ok, "notes: a note can be moved");
  check(score.tracks[0].notes[1].startTick == 12 &&
            score.tracks[0].notes[1].pitch == 64.0,
        "notes: the moved note keeps its identity and lands on the requested tick");
  check(moveNote(score, 0, 0, 72).ok && score.tracks[0].notes[1].startTick == 72,
        "notes: a move re-sorts the note list (the 72-tick note is last)");
  check(!moveNote(score, 7, 0, 0).ok, "notes: a missing track is refused, not clamped");
  check(!moveNote(score, 0, 9, 0).ok, "notes: a missing note index is refused");
  check(!moveNote(score, 0, 0, -4).ok, "notes: a negative tick is refused");

  check(setNotePitch(score, 0, 0, 60.5).ok, "notes: a pitch with cents is accepted");
  check(!setNotePitch(score, 0, 0, 192.0).ok, "notes: a pitch beyond the model's 0..191 key range is refused");
  check(!setNotePitch(score, 0, 0, std::nan("")).ok, "notes: a NaN pitch is refused");
  check(setNoteDuration(score, 0, 0, 32).ok, "notes: a positive duration is accepted");
  check(!setNoteDuration(score, 0, 0, 0).ok, "notes: a zero duration is refused");
  check(setNoteVelocity(score, 0, 0, 0.5).ok, "notes: a 0..1 velocity is accepted");
  check(!setNoteVelocity(score, 0, 0, 1.5).ok, "notes: a velocity beyond 1 is refused");

  std::printf("== hub editor: level lanes, typed lanes, echo ==\n");
  check(setControl(score, 0, HubLevelParam::Volume, 48, 0.5).ok &&
            countParam(score, HubLevelParam::Volume) == 2,
        "controls: a new breakpoint is inserted");
  check(setControl(score, 0, HubLevelParam::Volume, 48, 0.25).ok &&
            countParam(score, HubLevelParam::Volume) == 2,
        "controls: a breakpoint at an existing tick is replaced, not duplicated");
  check(!setControl(score, 0, HubLevelParam::Volume, 48, 1.5).ok,
        "controls: a volume beyond 1 is refused");
  check(!setControl(score, 0, HubLevelParam::Pan, 0, 2.0).ok,
        "controls: a pan beyond -1..1 is refused");
  check(!setControl(score, 0, HubLevelParam::Volume, -1, 0.5).ok,
        "controls: a negative tick is refused");
  check(removeControlAt(score, 0, HubLevelParam::Pan, 0).ok &&
            countParam(score, HubLevelParam::Pan) == 0,
        "controls: one point can be removed by tick");
  check(!removeControlAt(score, 0, HubLevelParam::Pan, 0).ok,
        "controls: removing a missing point is refused with a reason");
  check(removeControlFamily(score, 0, HubLevelParam::Volume) == 2 &&
            countParam(score, HubLevelParam::Volume) == 0,
        "controls: removing a family is the delete-this-lane operation");
  check(removeVibratoLane(score, 0) == 1 && score.tracks[0].vibratos.empty(),
        "typed lanes: the vibrato lane can be removed");
  check(removeSlideLane(score, 0) == 1 && score.tracks[0].slides.empty(),
        "typed lanes: the slide lane can be removed");
  check(removeEnvelopeLane(score, 0) == 1 && score.tracks[0].envelopes.empty(),
        "typed lanes: the envelope lane can be removed");
  check(setEchoEnabled(score, false).ok && score.echo.has_value() && !score.echo->enabled,
        "echo: disabling keeps the captured registers for a later re-enable");
  check(setEchoEnabled(score, true).ok && score.echo->enabled,
        "echo: re-enabling restores the object");
  check(clearEcho(score) == 1 && !score.echo.has_value(), "echo: clear forgets the object");
  check(clearEcho(score) == 0, "echo: clearing an absent echo is a no-op");
  check(setEchoEnabled(score, true).ok && score.echo.has_value() && score.echo->enabled,
        "echo: enabling an absent echo creates an editable default object");

  std::printf("== hub editor: staleness rule and round-trip ==\n");
  HubDocumentState document;
  document.score = score;
  document.hasNativeAnchor = true;
  document.nativeFormatId = "actraiser";
  check(document.canExportNativeByteExact(), "document: an unedited anchored document is byte-exact");
  document.markEdited();
  check(document.nativeStale && !document.canExportNativeByteExact(),
        "document: a hub edit makes the native anchor stale");
  HubDocumentState anchorless;
  anchorless.score = score;
  anchorless.markEdited();
  check(!anchorless.nativeStale && !anchorless.canExportNativeByteExact(),
        "document: without a native anchor nothing claims byte-exactness");

  check(moveNote(score, 0, 0, 24).ok, "round-trip: an edit is applied before serialising");
  const std::optional<std::string> json = hubScoreToJson(score);
  check(json.has_value(), "round-trip: the edited score serialises");
  if (json.has_value()) {
    const std::optional<HubScore> reparsed = hubScoreFromJson(*json);
    check(reparsed.has_value(), "round-trip: the edited score reads back");
    if (reparsed.has_value()) {
      check(reparsed->tracks.size() == 1 && reparsed->tracks[0].notes.size() == 2 &&
                std::abs(reparsed->tracks[0].notes[0].pitch - 60.5) < 1e-9,
            "round-trip: the edited pitch survives the JSON round trip");
      check(reparsed->echo.has_value() && reparsed->echo->enabled,
            "round-trip: the edited echo state survives");
      check(countParam(*reparsed, HubLevelParam::Volume) == 0,
            "round-trip: a removed lane is absent after the round trip");
    }
  }

  HubScore laneRemoved = makeScore();
  removeControlFamily(laneRemoved, 0, HubLevelParam::ReverbSend);
  const PlannedScore planned = planHubScore(laneRemoved, "ff7");
  check(auditFidelityLedger(laneRemoved, planned).complete,
        "planner: the ledger still accounts for every difference after the reverb lane is removed");
  check(validateHubScore(laneRemoved, &error),
        "validation: the score is still valid after a lane removal: " + error);

  std::printf("hub editor: %d check(s), %d failure(s)\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
