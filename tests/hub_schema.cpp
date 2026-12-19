// Tests for the neutral hub schema v0 and its JSON serialisation (docs/154, docs/156 increment 3).
//
// Pinned here: a fully-populated score round-trips through the deterministic writer and the strict reader
// with byte-identical re-encoding; large tick counts stay exact (no double rounding); nullable fields keep
// null vs a value; and malformed documents fail with a path-bearing sentence instead of half-reading.

#include "akseq/hub/hub_score.h"

#include <cstdlib>
#include <cstdint>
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

HubScore makeScore() {
  HubScore score;
  score.provenance.sourceDriver = "ff7";
  score.provenance.sourceName = "105 Tifa's Theme";
  score.provenance.sourceContainer = "ff7.psflib";
  score.provenance.decodedAt = "2026-11-03T14:30:00-08:00";
  score.provenance.nativeAnchor = true;

  score.timing.ticksPerQuarter = 48;
  score.timing.lengthTicks = 123456789;  // larger than a float can hold: must stay exact
  score.timing.tempoMap = {{0, 120.0}, {480, 95.5}};
  score.timing.meterMap = {{0, 4, 4}, {960, 6, 8}};
  score.timing.loop = HubLoop{HubLoopKind::Counted, 480, 5760, 2};
  score.velocitySquared = true;

  HubTrack track;
  track.id = 0;
  track.name = "lead";
  track.endTick = 5760;
  track.notes = {{0, 24, 60.5, 0.75}, {48, 96, 67.25, 1.0}};
  // SCHEMA V1 (docs/189 P2): the program timeline is what tells a hub-driven renderer which instrument a note
  // uses. A tick, a source program number and the namespaced instrument id the projection resolved.
  track.programs = {{0, 12, "ff7:art:12"}, {480, 13, "ff7:art:13"}};
  track.controls = {{0, HubLevelParam::Volume, 0.8, 0}, {96, HubLevelParam::Pan, -0.25, 48}};
  track.vibratos = {{96, 24, 6.25, 39.5, 6}};
  track.slides = {{48, 96, 72.5}};
  track.envelopes = {{0, 2.6, 0.3, 0.25, 0.5, true}};
  track.priorities = {{0, 10, 1}, {480, 2, 1}};
  score.tracks.push_back(track);

  HubInstrument instrument;
  instrument.id = "ff7:art:12";
  instrument.name = "pidgeon";
  instrument.kind = HubInstrument::Kind::Melodic;
  instrument.gmBank = 0;
  instrument.gmPatch = 12;
  instrument.regions = {
      HubRegion{0, 63, "ff7:smp:12", 1.0, 1.0, std::nullopt, std::nullopt},
      HubRegion{64, 127, "ff7:smp:13", 0.75, 1.0, -0.5, 1},
  };
  score.instruments.push_back(instrument);
  HubInstrument kit;
  kit.id = "ff7:kit:0";
  kit.name = "kit";
  kit.kind = HubInstrument::Kind::Drum;
  kit.drumRecords = {HubDrumRecord{36, "ff7:smp:40", 60, 100, 0.25, 1}};
  score.instruments.push_back(kit);

  score.samples = {HubSample{"ff7:smp:12", "pidgeon", "psx_adpcm", 44100, 60, -5, 6144,
                             HubSampleLoop{0, 12288, true}, "embedded:0"}};
  score.fidelity = {
      HubFidelityEntry{"ff8", "vibrato", "rate_hz", "approximated", "LFO table row 4"},
      HubFidelityEntry{"ff5", "vibrato", "depth", "dropped", "V3 has no cents law"},
  };
  HubEchoState echo;
  echo.enabled = true;
  echo.delayUnits16Ms = 3;
  echo.feedbackSigned = -90;  // the S-DSP's signed EFB; masking it to 0..127 grows the echo
  echo.volume = 100.0 / 127.0;
  echo.fir = {1, -2, 3, -4, 5, -6, 7, -8};
  echo.routingMask = 0x05;
  echo.source = "fixture registers";
  score.echo = echo;
  return score;
}

void testRoundTrip() {
  const HubScore original = makeScore();
  std::string error;
  const auto json = hubScoreToJson(original, &error);
  check(json.has_value(), "encode: a full hub score serialises: " + error);
  if (!json.has_value()) return;

  const auto decoded = hubScoreFromJson(*json, &error);
  check(decoded.has_value(), "decode: the serialised hub score parses: " + error);
  if (!decoded.has_value()) return;

  const auto again = hubScoreToJson(*decoded, &error);
  check(again.has_value() && *again == *json, "round-trip: re-encoding is byte-identical");

  check(decoded->timing.lengthTicks == 123456789,
        "round-trip: a large tick count stays exact (integer token, not a double)");
  check(decoded->provenance.nativeAnchor, "round-trip: the native-anchor flag survives");
  check(decoded->timing.loop.kind == HubLoopKind::Counted && decoded->timing.loop.executions == 2,
        "round-trip: the counted loop and its pass count survive");
  check(decoded->velocitySquared, "round-trip: the squared velocity law survives on the hub");
  check(decoded->timing.meterMap.size() == 2 && decoded->timing.meterMap[1].denominator == 8,
        "round-trip: the meter map keeps numerator/denominator");
  check(decoded->tracks.size() == 1 && decoded->tracks[0].notes.size() == 2 &&
            decoded->tracks[0].notes[0].pitch == 60.5,
        "round-trip: notes keep MIDI-note+cents pitch");
  check(decoded->tracks[0].programs.size() == 2 && decoded->tracks[0].programs[0].tick == 0 &&
            decoded->tracks[0].programs[0].program == 12 &&
            decoded->tracks[0].programs[0].instrumentId == "ff7:art:12",
        "round-trip: the schema-v1 program timeline (tick, program, instrument id) survives");
  check(decoded->tracks[0].vibratos.size() == 1 && decoded->tracks[0].vibratos[0].rateHz == 6.25,
        "round-trip: the vibrato lane survives");
  check(decoded->tracks[0].envelopes.size() == 1 &&
            decoded->tracks[0].envelopes[0].attackSeconds == 2.6,
        "round-trip: the ADSR seconds lane survives");
  check(decoded->tracks[0].priorities.size() == 2 &&
            decoded->tracks[0].priorities[0].priority == 10 &&
            decoded->tracks[0].priorities[0].releasePriority == 1 &&
            decoded->tracks[0].priorities[1].tick == 480,
        "round-trip: the N64 note-allocation priority lane survives");
  check(decoded->instruments.size() == 2 &&
            decoded->instruments[0].regions[0].pan == std::nullopt &&
            decoded->instruments[0].regions[1].pan == -0.5,
        "round-trip: region pan keeps null vs a value");
  check(decoded->instruments[1].drumRecords.size() == 1 &&
            decoded->instruments[1].drumRecords[0].key == 36,
        "round-trip: the drum records survive");
  check(decoded->samples.size() == 1 && decoded->samples[0].loop.repeat &&
            decoded->samples[0].encoding == "psx_adpcm" && decoded->samples[0].encodedBytes == 6144,
        "round-trip: the sample library entry, including its encoded size, survives");
  check(decoded->fidelity.size() == 2 && decoded->fidelity[1].support == "dropped",
        "round-trip: the fidelity ledger survives");
  check(decoded->echo.has_value() && decoded->echo->enabled && decoded->echo->delayUnits16Ms == 3 &&
            decoded->echo->feedbackSigned == -90 && decoded->echo->routingMask == 0x05,
        "round-trip: the S-DSP echo keeps its signed feedback and routing");
  check(decoded->echo.has_value() && decoded->echo->fir[1] == -2 && decoded->echo->fir[7] == -8,
        "round-trip: the eight FIR coefficients survive");

  // A document whose source has NO echo still writes the key (null) and reads back absent.
  {
    HubScore dry = makeScore();
    dry.echo.reset();
    const auto dryJson = hubScoreToJson(dry, &error);
    check(dryJson.has_value(), "echo: a score without echo serialises");
    if (dryJson.has_value()) {
      check(dryJson->find("\"echo\": null") != std::string::npos,
            "echo: an absent echo is an explicit null, not a missing key");
      const auto dryDecoded = hubScoreFromJson(*dryJson, &error);
      check(dryDecoded.has_value() && !dryDecoded->echo.has_value(),
            "echo: null reads back as absent");
    }
  }

  const auto second = hubScoreToJson(makeScore(), &error);
  check(second.has_value() && *second == *json, "determinism: encoding the same score twice is identical");
}

void testFailures() {
  std::string error;
  const auto json = hubScoreToJson(makeScore(), &error);
  if (!json.has_value()) {
    check(false, "failures: fixture encoding failed");
    return;
  }

  const auto expectFailure = [&](std::string text, const std::string& needle, const std::string& what) {
    std::string failure;
    const auto decoded = hubScoreFromJson(text, &failure);
    check(!decoded.has_value(), what);
    check(failure.find(needle) != std::string::npos,
          what + " (error names '" + needle + "', got '" + failure + "')");
  };

  {
    std::string sanityError;
    const auto sane = hubScoreFromJson(*json, &sanityError);
    check(sane.has_value(), "fixture: the fixture itself parses: " + sanityError);
  }
  {
    std::string bad = *json;
    const std::string from = "\"hub_version\": 1";
    const std::size_t at = bad.find(from);
    check(at != std::string::npos, "corrupt: the version field is where the writer put it");
    if (at != std::string::npos) {
      bad.replace(at, from.size(), "\"hub_version\": 2");
      expectFailure(bad, "unsupported schema version", "corrupt: an unknown schema version is refused");
    }
  }
  {
    // SCHEMA-v0 COMPATIBILITY (docs/189 P2 bumped the writer to v1): a `.8CT` file written before the bump has
    // no program lists and must still open. The readable floor is kHubOldestReadableSchemaVersion = 0.
    std::string old = *json;
    const std::string from = "\"hub_version\": 1";
    const std::size_t at = old.find(from);
    check(at != std::string::npos, "compat: the version field is where the writer put it");
    if (at != std::string::npos) {
      old.replace(at, from.size(), "\"hub_version\": 0");
      std::string compatError;
      const auto decoded = hubScoreFromJson(old, &compatError);
      check(decoded.has_value() && decoded->schemaVersion == 0,
            "compat: a schema-v0 document still loads (v0 is the readable floor): " + compatError);
    }
  }
  {
    std::string bad = *json;
    const std::string from = "\"provenance\":";
    const std::size_t at = bad.find(from);
    check(at != std::string::npos, "corrupt: the provenance field is where the writer put it");
    if (at != std::string::npos) {
      // Replace the key name so the required member is missing.
      bad.replace(at, from.size(), "\"missing\":");
      expectFailure(bad, "provenance", "corrupt: a missing required object is refused");
    }
  }
  {
    std::string bad = *json;
    const std::string from = "\"tracks\": [";
    const std::size_t at = bad.find(from);
    if (at != std::string::npos) {
      bad.replace(at, from.size(), "\"tracks\": 5, \"ignored\": [");
      expectFailure(bad, "tracks", "corrupt: a wrong type for a required array is refused");
    }
  }
  {
    const std::string truncated = json->substr(0, json->size() / 2);
    expectFailure(truncated, "JSON:", "corrupt: a truncated document is refused");
  }
  {
    std::string trailing = *json + "garbage";
    expectFailure(trailing, "trailing", "corrupt: trailing garbage is refused");
  }
  {
    std::string bad = *json;
    const std::string from = "\"kind\": \"counted\"";
    const std::size_t at = bad.find(from);
    if (at != std::string::npos) {
      bad.replace(at, from.size(), "\"kind\": \"forever\"");
      expectFailure(bad, "loop kind", "corrupt: an unknown loop kind is refused");
    }
  }
  {
    std::string bad = *json;
    const std::string from = "\"support\": \"approximated\"";
    const std::size_t at = bad.find(from);
    if (at != std::string::npos) {
      bad.replace(at, from.size(), "\"support\": \"maybe\"");
      expectFailure(bad, "support", "corrupt: an unknown fidelity support level is refused");
    }
  }
}

}  // namespace

int main() {
  std::printf("== hub schema: JSON round-trip ==\n");
  testRoundTrip();
  std::printf("== hub schema: strict failure cases ==\n");
  testFailures();
  std::printf("\nchecks: %d passed, %d failed\n", g_checks - g_failures, g_failures);
  return g_failures == 0 ? 0 : 1;
}
