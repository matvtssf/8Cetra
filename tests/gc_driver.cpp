// Akao Sequencer — the GameCube/Wii JAudio INPUT DRIVER contract test (docs/194/195).
//
// WHAT THIS PROVES. The `gc` driver is registered in the public registry, claims exactly a `GCJ1` set image
// (structural magic, and nothing else — not every SetImage), publishes the browsable catalogue from the set's
// own document names, and its `read()` returns a HUB-FIRST ImportedSong: `hubProjectionProvided` set, a
// non-empty `hubScore` whose samples keep the source `gc_adpcm4` encoding, and a canonical AKAO model that is
// deliberately empty (the report says so). `attachHubProjection` must ADOPT that score instead of
// re-projecting. The last section is fixture-gated on AKSEQ_GC_SET_DIR (an extracted GameCube tree) and exits
// 3 = SKIP without it, exactly like the gc_codec test.

#include "akseq/codec/gc/gc_set.h"
#include "akseq/driver/driver.h"
#include "akseq/driver/import_hub.h"
#include "akseq/driver/registry.h"
#include "akseq/hub/hub_score.h"

#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

namespace {

int failures = 0;

void check(bool condition, const char* what) {
  std::printf("%s  %s\n", condition ? "PASS" : "FAIL", what);
  if (!condition) ++failures;
}

bool readEnv(const char* name, std::string& value) {
  char* raw = nullptr;
  std::size_t length = 0;
  if (_dupenv_s(&raw, &length, name) != 0 || raw == nullptr || length == 0) return false;
  value.assign(raw);
  std::free(raw);
  return !value.empty();
}

}  // namespace

int main() {
  using akseq::driver::InputBytes;
  using akseq::driver::InputKind;

  // THE REGISTRY ROW.
  const akseq::driver::InputDriver* gc = nullptr;
  for (const akseq::driver::InputDriver* driver : akseq::driver::inputDrivers()) {
    if (driver->id() == "gc") gc = driver;
  }
  check(gc != nullptr, "the gc input driver is registered");
  if (gc == nullptr) return 1;
  check(gc->version() == akseq::config::AkaoVersion::JAudio, "the gc driver declares AkaoVersion::JAudio");
  check(gc->kind() == InputKind::SetImage, "the gc driver's input kind is SetImage");
  check(gc->hasCatalogue(), "the gc driver publishes a browsable catalogue");

  // STRUCTURAL CLAIM: exactly the GCJ1 envelope, nothing else.
  const std::vector<std::uint8_t> junk = {'N', 'O', 'P', 'E', 'X', 'X', 'X', 'X', 'X', 'X', 'X', 'X'};
  InputBytes junkBytes;
  junkBytes.kind = InputKind::SetImage;
  junkBytes.image = junk;
  check(!gc->canRead(junkBytes), "the gc driver declines bytes that are not a GCJ1 set image");

  akseq::codec::gc::GcSetImage synthetic;
  synthetic.provenance = "driver-test";
  akseq::codec::gc::GcSequenceDocument document;
  document.name = "synthetic.bms";
  document.bytes = {0x80, 0x10, 0xFF};
  synthetic.sequences.push_back(document);
  const auto syntheticBytes = akseq::codec::gc::serialiseSetImage(synthetic);
  check(syntheticBytes.ok(), "a synthetic GCJ1 set image serialises");
  InputBytes gcBytes;
  gcBytes.kind = InputKind::SetImage;
  if (syntheticBytes.ok()) gcBytes.image = syntheticBytes.value;
  check(!syntheticBytes.ok() || gc->canRead(gcBytes), "the gc driver claims the GCJ1 magic");

  // CATALOGUE: named after the set's documents, not an index.
  if (syntheticBytes.ok()) {
    const auto catalogue = gc->list(gcBytes);
    check(catalogue.ok(), "the gc catalogue lists a synthetic set");
    if (catalogue.ok()) {
      check(catalogue.value.music.size() == 1 && catalogue.value.music[0].title == "synthetic.bms" &&
                catalogue.value.music[0].sourceIndex == 0,
            "the catalogue row carries the document's own name and slot");
      check(!catalogue.value.report.empty(), "the catalogue explains the missing JAudio v2 bank");
    }
    // READ REFUSES A BANK-LESS SET BY NAME (the synthetic set has no .baa): the driver must not invent a bank.
    const auto refused = gc->read(gcBytes, {});
    check(!refused.ok(), "a bank-less set is refused by name");
    if (!refused.ok()) {
      std::printf("     refusal: %s\n", refused.error.detail.c_str());
    }
  }

  // FIXTURE-GATED: the real corpora.
  std::string setDir;
  if (!readEnv("AKSEQ_GC_SET_DIR", setDir)) {
    std::printf("SKIP  fixture-gated driver section (set AKSEQ_GC_SET_DIR to an extracted GameCube tree)\n");
    std::printf("all checks passed (%d failure(s) so far)\n", failures);
    return failures == 0 ? 3 : 1;
  }
  auto set = akseq::codec::gc::buildSetFromDirectory(setDir);
  check(set.ok(), "the fixture tree builds a GCJ1 set");
  if (!set.ok()) return 1;
  const auto bytes = akseq::codec::gc::serialiseSetImage(set.value);
  check(bytes.ok(), "the fixture set serialises");
  if (!bytes.ok()) return 1;
  InputBytes fixtureBytes;
  fixtureBytes.kind = InputKind::SetImage;
  fixtureBytes.image = bytes.value;
  check(gc->canRead(fixtureBytes), "the gc driver claims the fixture set image");

  const auto catalogue = gc->list(fixtureBytes);
  check(catalogue.ok(), "the fixture catalogue lists");
  if (!catalogue.ok()) return 1;
  check(catalogue.value.music.size() == set.value.sequences.size(),
        "the catalogue has one music row per sequence document");
  int songSlot = -1;
  for (std::size_t i = 0; i < catalogue.value.music.size(); ++i) {
    if (catalogue.value.music[i].title == "zeldasong.bms") songSlot = static_cast<int>(i);
  }
  check(songSlot >= 0, "the TP fixture catalogue contains zeldasong.bms");
  if (songSlot < 0) return 1;

  akseq::driver::ImportOptions options;
  options.sourceSlot = songSlot;
  auto imported = gc->read(fixtureBytes, options);
  check(imported.ok(), "zeldasong.bms imports through the driver");
  if (!imported.ok()) {
    std::printf("     import error: %s\n", imported.error.detail.c_str());
    return 1;
  }
  check(imported.value.hubProjectionProvided, "the import marks its hub projection as driver-supplied");
  check(!imported.value.hubScore.tracks.empty(), "the import carries a non-empty hub score");
  check(!imported.value.hubScore.samples.empty(), "the hub score carries the source-encoded samples");
  // THE JAS ENVELOPE REACHES THE HUB (docs/194 §194.11): the bank's volume oscillators become ADSR lane points,
  // so the GC engine's note shape is the source's rather than the engine default. A projection that dropped them
  // would leave every track's `envelopes` empty.
  std::size_t adsrLanes = 0;
  std::size_t lanesWithShape = 0;
  for (const auto& track : imported.value.hubScore.tracks) {
    for (const auto& lane : track.envelopes) {
      ++adsrLanes;
      if (lane.attackSeconds > 0.0 || lane.decaySeconds > 0.0 || lane.sustainLevel < 1.0) ++lanesWithShape;
    }
  }
  check(adsrLanes > 0, "the import carries the JAS envelope as hub ADSR lane(s)");
  check(lanesWithShape > 0, "at least one ADSR lane states a real attack/decay/sustain (not a flat default)");
  check(!imported.value.instrumentModel.samples.empty(),
        "the driver publishes the source samples for the Samples tab (not an empty FF7 fallback)");
  check(imported.value.instrumentModel.samples.size() == imported.value.hubScore.samples.size(),
        "the instrument model's sample count matches the hub score");
  bool modelNamesAreSource = !imported.value.instrumentModel.instruments.empty();
  for (const auto& instrument : imported.value.instrumentModel.instruments) {
    modelNamesAreSource = modelNamesAreSource && instrument.name.find("FF7") == std::string::npos &&
                          (instrument.name.rfind("Wii ", 0) == 0 || instrument.name.rfind("GC ", 0) == 0);
  }
  check(modelNamesAreSource, "the source model names are Wii/GC instruments, not the FF7 catalogue");
  bool sourceEncoding = true;
  for (const auto& sample : imported.value.hubScore.samples) {
    sourceEncoding = sourceEncoding && sample.encoding == "gc_adpcm4";
  }
  check(sourceEncoding, "every hub sample keeps the gc_adpcm4 source encoding");
  check(!imported.value.sequence.tracks.empty(),
        "the display model carries the projected tracks for the editor views");
  check(!imported.value.bank.empty(),
        "the declared-GC-DSP / running-PS1-SPU fallback bank was baked from the source-encoded samples");

  // THE FUNNEL MUST ADOPT, NOT RE-PROJECT.
  const std::size_t tracksBefore = imported.value.hubScore.tracks.size();
  const bool projected = akseq::driver::attachHubProjection(imported.value, "gcj1");
  check(projected, "attachHubProjection accepts the driver-supplied projection");
  check(imported.value.hubProjectionAttempted, "the funnel marks the projection attempted");
  check(imported.value.hubScore.tracks.size() == tracksBefore,
        "the funnel keeps the driver's tracks instead of re-projecting");
  bool adopted = false;
  for (const std::string& line : imported.value.hubReport) {
    if (line.find("adopted the driver-supplied projection") != std::string::npos) adopted = true;
  }
  check(adopted, "the funnel's report says the projection was adopted from the driver");
  std::string error;
  const auto json = akseq::hub::hubScoreToJson(imported.value.hubScore, &error);
  check(json.has_value(), "the driver's adopted hub score serialises to hub JSON");
  if (json.has_value()) {
    check(akseq::hub::hubScoreFromJson(*json, &error).has_value(), "and parses back");
  }
  std::printf("     driver import: %zu note(s), %zu track(s), %zu sample(s)\n",
              imported.value.hubScore.tracks.empty() ? 0 : imported.value.hubScore.tracks[0].notes.size(),
              imported.value.hubScore.tracks.size(), imported.value.hubScore.samples.size());
  std::printf("%s\n", failures == 0 ? "all checks passed" : "FAILURES");
  return failures == 0 ? 0 : 1;
}
