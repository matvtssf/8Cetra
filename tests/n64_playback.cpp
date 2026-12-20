// Akao Sequencer — N64 playback and hub-projection verification (docs/168 N3).
//
// WHAT THIS GATE IS. N3's acceptance (docs/168 section 168.6) is the first AUDIBLE N64 result: a located
// real set imports into the canonical model and renders through the real `play::Player`, and the model's
// projection through the EXISTING hub (the PSX/neutral lane) carries the notes, the tempo and the gaps.
//
// WHAT EACH SECTION WOULD CATCH IF IT WERE ABSENT:
//   [1] Hub projection (fixture-free). A synthetic N64 MML sequence (2 channels, 5 notes, two tempo
//       points) is imported with `importN64SequenceOnly`, then pushed through the exact entry the product
//       uses for the canonical model (`projectPsxSequence`): note count, track count, every note's
//       tick/pitch/audible length, the tempo points (the model's 0xE8 period read back through the hub's
//       inverse law), the ordered report lines (so a gap line cannot silently disappear), the
//       `hubScoreToJson` -> `hubScoreFromJson` -> `hubScoreToJson` byte identity, and the planner ledger
//       (`planHubScore` + `auditFidelityLedger` complete for ff9 and for an unknown target, plus a
//       deliberately tampered projection that MUST show up as a named `missing` entry).
//       WITHOUT THIS: the N64 import could keep landing in the canonical model while the hub saw a
//       different song (wrong note count, lost tempo, silent lane loss) and nothing failed.
//   [2] Synthetic playback control (fixture-free). The imported canonical model is rendered through the
//       real `play::Player`: the model's notes reach the SPU, produce a non-silent peak/RMS, and the
//       count of triggered notes equals the model's. A deliberately empty sequence rendered through the
//       same path is SILENT and fails the same floor (the falsification half: a floor that cannot fail
//       proves nothing). The sample data here is the Player's own synthetic preview bank, NOT the N64
//       bank: the N64 bank's audibility is section [4]'s claim, not this one.
//   [3] HUB0 dispatch (fixture-free). A project carrying the imported canonical model and the N64 source
//       id is asked to regenerate its HUB0 payload. CONTRACT UPDATE (docs/189 P2d, 2026-11-13): the ONE
//       document dispatch now routes the AKAO-tagged N64 model through the generic AKAO walk, so the project
//       REGENERATES with its own source id as provenance; the same model under a PSX source id regenerates
//       identically (provenance and native-anchor round trip, two regenerations byte-identical). The old
//       refusal was the hand-written driver-id list in project_hub.cpp, which the migration removed.
//       WITHOUT THIS: a reopened N64 project could lose its HUB0 chunk with no named reason, and nobody
//       would notice.
//   [4] Real SM64 render (fixture-gated). The user's US ROM (`Mario64N64/Super Mario 64 (USA).z64`,
//       8,388,608 bytes) is probed, normalised, located with `locateSm64Set`, imported with
//       `importN64Set` (sequences 1 and 2), and each song is rendered for 2.0 s through the real
//       `play::Player` with the transcoded N64 bank. Printed: located blob offsets/counts, import
//       counts, peak/RMS dBFS, sample count and a deterministic FNV-1a checksum of the PCM. Asserted:
//       `hasBank`, a non-empty bank, peak > -40 dBFS and RMS > -60 dBFS for sequence 1, a DIFFERENT
//       checksum for sequence 2 (song selection matters), and an empty sequence under the same player
//       path is silent and fails the floor. WITHOUT THIS: "N64 imports and plays" would be an untested
//       claim — exactly the failure mode N3 exists to end.
//   [5] OoT extracted set (fixture-gated, optional). `buildSetFromExtractedFiles` over
//       `scratch/n64/work/census/oot`, then `importN64Set` on the first Sequence blob whose canonical
//       model carries notes and whose name is not a `.prg` engine program (measured: blob 3; blobs 0..2
//       decode to 0 notes): the model is real (tracks/notes). The section follows what the code ACTUALLY
//       does and is not weakened either way: a BUILT Zelda64 bank is asserted non-empty, rendered through
//       the real `play::Player` and pinned by PCM checksum; a DEGRADED one pins the by-name report reason
//       and the empty bank. An empty-bank render is deliberately not used as proof of sound: the Player
//       falls back to its synthetic preview bank there (player.cpp:2405).
//
// EXIT CODES (the n64 family's contract, tests/CMakeLists.txt SKIP_RETURN_CODE 3): every fixture-free
// check runs FIRST; 1 on any failure; 3 when AKSEQ_N64_DIR (the repository root) or the named SM64 fixture
// file is absent, so CTest reports SKIP rather than a vacuous PASS (docs/04 section 4.5); 0 when the real
// measurements above were taken. Fixtures are read read-only; nothing is written.
//
// WHY THE HUB SECTION CALLS `projectPsxSequence` AND NOT AN N64 ADAPTER: docs/167 section 167.3.5 /
// docs/168 section 168.6 name `hub/n64_projection.h` as N3's adapter, and it does not exist in this build
// yet. The N64 import lands in the canonical model (`SourceDriver::Akao`), and the product's existing
// adapter for that model is the PSX/neutral projection, so this gate tests that seam with the real API
// rather than inventing a module the Lead's task scoped out.

#include "akseq/codec/n64/n64_bank.h"
#include "akseq/codec/n64/n64_import.h"
#include "akseq/codec/n64/n64_locate.h"
#include "akseq/codec/n64/n64_rom.h"
#include "akseq/codec/n64/n64_set.h"
#include "akseq/codec/n64/n64_usf.h"
#include "akseq/codec/n64/mml_seq.h"
#include "akseq/driver/driver.h"
#include "akseq/driver/import_hub.h"
#include "akseq/hub/document.h"
#include "akseq/hub/hub_score.h"
#include "akseq/hub/planner.h"
#include "akseq/hub/project_hub.h"
#include "akseq/hub/psx_projection.h"
#include "akseq/play/hub_schedule.h"
#include "akseq/play/n64_renderer.h"
#include "akseq/play/player.h"
#include "akseq/project/project_file.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace {

namespace n64 = akseq::codec::n64;
namespace hub = akseq::hub;
namespace play = akseq::play;
namespace project = akseq::project;

using akseq::codec::akao::Category;
using akseq::codec::akao::Event;
using akseq::codec::akao::Sequence;
using akseq::codec::akao::Track;

int gChecks = 0;
int gFailures = 0;

void check(bool condition, const std::string& what) {
  ++gChecks;
  if (!condition) {
    ++gFailures;
    std::printf("  FAIL: %s\n", what.c_str());
  }
}

void checkEq(long long got, long long want, const std::string& what) {
  ++gChecks;
  if (got == want) return;
  ++gFailures;
  std::printf("  FAIL: %s: expected %lld got %lld\n", what.c_str(), want, got);
}

void checkNear(double got, double want, double tolerance, const std::string& what) {
  ++gChecks;
  if (std::fabs(got - want) <= tolerance) return;
  ++gFailures;
  std::printf("  FAIL: %s: expected %.9f got %.9f\n", what.c_str(), want, got);
}

std::string environmentText(const char* name) {
#ifdef _MSC_VER
  char* value = nullptr;
  std::size_t length = 0;
  if (_dupenv_s(&value, &length, name) != 0 || value == nullptr) return {};
  std::string text(value);
  std::free(value);
  return text;
#else
  const char* value = std::getenv(name);
  return value == nullptr ? std::string() : std::string(value);
#endif
}

// AKSEQ_N64_DIR is the REPOSITORY ROOT (the task's fixture contract): the SM64 ROM lives under
// `Mario64N64/`, the extracted OoT census under `scratch/n64/work/census/oot`. Environment first, the
// CMake define as the same fallback the other N64 gates use.
std::string fixtureRoot() {
  const std::string fromEnvironment = environmentText("AKSEQ_N64_DIR");
  if (!fromEnvironment.empty()) return fromEnvironment;
#ifdef AKSEQ_N64_DIR
  return std::string(AKSEQ_N64_DIR);
#else
  return {};
#endif
}

std::vector<std::uint8_t> readWholeFile(const std::filesystem::path& path) {
  std::ifstream input(path, std::ios::binary | std::ios::ate);
  if (!input) return {};
  const std::streamoff size = input.tellg();
  if (size <= 0 || size > 64 * 1024 * 1024) return {};
  std::vector<std::uint8_t> bytes(static_cast<std::size_t>(size));
  input.seekg(0);
  input.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(size));
  return input ? bytes : std::vector<std::uint8_t>{};
}

// ---- model accessors ------------------------------------------------------------------------------
bool isModelNote(const Event& event) {
  return event.category == Category::Note && event.key >= 0;
}

int countNotes(const Sequence& sequence) {
  int notes = 0;
  for (const Track& track : sequence.tracks) {
    for (const Event& event : track.events) {
      if (isModelNote(event)) ++notes;
    }
  }
  return notes;
}

int countControls(const Sequence& sequence) {
  int controls = 0;
  for (const Track& track : sequence.tracks) {
    for (const Event& event : track.events) {
      if (event.category == Category::Control) ++controls;
    }
  }
  return controls;
}

// The hub's inverse of the importer's FF7 period law (`core/src/hub/akao_projection.cpp:23-30`). Mirrored
// here so the tempo expectation does not share the projection's own arithmetic call.
double bpmFromAkaoPeriod(std::uint16_t period, int ppqn) {
  constexpr double kFreqV1 = 0x43D1;
  constexpr double kClockPer8 = 33868800.0 / 8.0;
  if (period == 0 || ppqn <= 0) return 0.0;
  const double periodUnits = static_cast<double>(ppqn) * 65536.0 * (kFreqV1 / kClockPer8);
  return static_cast<double>(period) * 60.0 / periodUnits;
}

// ---- the synthetic N64 model fixture ---------------------------------------------------------------
// Two channels, one layer each: three notes on channel 0 and two on channel 1 (so Flatten maps them to 2
// model tracks / 5 notes), and the two tempo points the N1 mapping turns into 0xE8 period events. The
// per-note velocity field is left -1 so no 0xA8 velocity bake rides into the hub fixture (the N1 gate
// covers that bake; this gate's subject is the projection).
n64::MmlCommand layerNote(std::int32_t tick, int key, int gateTicks) {
  n64::MmlCommand command;
  command.kind = n64::MmlCommandKind::Note;
  command.tick = tick;
  command.section = n64::kMmlSectionLayer;
  command.key = key;
  command.gateTicks = gateTicks;
  command.velocity = -1;
  return command;
}

n64::MmlSequence buildModelFixture() {
  n64::MmlSequence mml;
  mml.abi = n64::MmlAbiId::Sm64;
  mml.tempo.push_back(n64::MmlTempo{0, 120});
  mml.tempo.push_back(n64::MmlTempo{48, 150});
  mml.endTick = 72;

  n64::MmlChannel channelZero;
  channelZero.index = 0;
  channelZero.present = true;
  channelZero.endTick = 72;
  n64::MmlLayer layerZero;
  layerZero.index = 0;
  layerZero.endTick = 72;
  layerZero.commands.push_back(layerNote(0, 60, 24));
  layerZero.commands.push_back(layerNote(24, 62, 24));
  layerZero.commands.push_back(layerNote(48, 64, 24));
  channelZero.layers.push_back(std::move(layerZero));

  n64::MmlChannel channelOne;
  channelOne.index = 1;
  channelOne.present = true;
  channelOne.endTick = 72;
  n64::MmlLayer layerOne;
  layerOne.index = 0;
  layerOne.endTick = 72;
  layerOne.commands.push_back(layerNote(0, 48, 48));
  layerOne.commands.push_back(layerNote(48, 55, 24));
  channelOne.layers.push_back(std::move(layerOne));

  mml.channels.push_back(std::move(channelZero));
  mml.channels.push_back(std::move(channelOne));
  return mml;
}

n64::MmlAbi abiOf(n64::MmlAbiId id) {
  n64::MmlAbi abi;
  abi.id = id;
  abi.name = {};  // the report's version-text fallback to the id is part of what the N1 gate pins
  return abi;
}

const hub::PlannerEntry* findLedgerEntry(const hub::PlannedScore& planned,
                                         akseq::config::MidiEffectFamily family,
                                         const std::string& field) {
  for (const hub::PlannerEntry& entry : planned.ledger) {
    if (entry.family == family && entry.field == field) return &entry;
  }
  return nullptr;
}

// ---- [1] hub projection ---------------------------------------------------------------------------
void runHubProjectionSection() {
  std::printf("== [1] fixture-free: the N64 canonical model through the PSX/neutral hub projection ==\n");
  const n64::MmlSequence mml = buildModelFixture();
  const akseq::base::Result<n64::N64Import> imported =
      n64::importN64SequenceOnly(mml, abiOf(n64::MmlAbiId::Sm64));
  check(imported.ok(), "import: the synthetic N64 MML sequence imports");
  if (!imported.ok()) {
    std::printf("  (import refused: %s: %s)\n", akseq::base::codeName(imported.error.code),
                imported.error.detail.c_str());
    return;
  }
  const n64::N64Import& import = imported.value;
  const Sequence& model = import.sequence;
  const int modelNotes = countNotes(model);

  check(model.driver == akseq::codec::akao::SourceDriver::Akao,
        "model: the import lands in the canonical model (driver == Akao)");
  checkEq(static_cast<long long>(model.tracks.size()), 2, "model: 2 tracks (Flatten of 2 channels)");
  checkEq(modelNotes, 5, "model: 5 note events");
  checkEq(countControls(model), 0, "model: the fixture carries no Control events");
  check(!import.hasBank, "model: the sequence-only import has no bank (so the projection sees none)");

  hub::PsxProjectionOptions options;
  options.sourceDriver = "n64";
  options.sourceName = "N64 hub fixture";
  options.sourceContainer = "fixture";
  options.nativeAnchor = false;
  const hub::PsxProjectionResult projection = hub::projectPsxSequence(model, nullptr, options);
  const hub::HubScore& score = projection.score;

  check(score.provenance.sourceDriver == "n64", "projection: the caller's source driver is the provenance");
  checkEq(static_cast<long long>(score.tracks.size()), static_cast<long long>(model.tracks.size()),
          "projection: track count equals the model's");
  int projectedNotes = 0;
  for (const hub::HubTrack& track : score.tracks) projectedNotes += static_cast<int>(track.notes.size());
  checkEq(projectedNotes, modelNotes, "projection: note count equals the model's");

  // Every note, exactly: start tick, pitch (= the model's absolute key), AUDIBLE length (ties folded) and
  // the stated hub velocity default (the AKAO model has no per-note velocity).
  bool notesMatch = score.tracks.size() == model.tracks.size();
  for (std::size_t t = 0; notesMatch && t < model.tracks.size(); ++t) {
    const Track& track = model.tracks[t];
    const hub::HubTrack& hubTrack = score.tracks[t];
    std::size_t noteIndex = 0;
    for (std::size_t e = 0; e < track.events.size() && notesMatch; ++e) {
      const Event& event = track.events[e];
      if (!isModelNote(event)) continue;
      if (noteIndex >= hubTrack.notes.size()) {
        notesMatch = false;
        break;
      }
      const hub::HubNote& note = hubTrack.notes[noteIndex];
      const std::int32_t audible = akseq::codec::akao::audibleTicksOfNote(track, e);
      notesMatch = note.startTick == event.tick &&
                   std::fabs(note.pitch - static_cast<double>(event.key)) < 1e-9 &&
                   note.durationTicks == audible && note.velocity == 1.0;
      ++noteIndex;
    }
    if (noteIndex != hubTrack.notes.size()) notesMatch = false;
  }
  check(notesMatch, "projection: every note's tick, pitch, audible length and velocity match the model");

  // The projected tempo point equals the model's own 0xE8 period, read back through the hub's inverse law,
  // and the chain starts at the importer's BPM operand (the FF7 divisor the N1 gate pins separately).
  {
    const Event* firstTempo = nullptr;
    const Event* secondTempo = nullptr;
    for (const Event& event : model.tracks[0].events) {
      if (event.category != Category::Tempo || event.opcode != 0xE8) continue;
      if (firstTempo == nullptr) {
        firstTempo = &event;
      } else if (secondTempo == nullptr) {
        secondTempo = &event;
      }
    }
    check(firstTempo != nullptr && secondTempo != nullptr, "tempo: the model carries two 0xE8 points");
    if (firstTempo != nullptr && secondTempo != nullptr) {
      const int expected120 = static_cast<int>(std::lround(120.0 * 214.998204));
      const int expected150 = static_cast<int>(std::lround(150.0 * 214.998204));
      checkEq(firstTempo->operand, expected120,
              "tempo: 120 BPM is the model's 0xE8 operand round(120 * 214.998204)");
      checkEq(secondTempo->operand, expected150,
              "tempo: 150 BPM is the model's 0xE8 operand round(150 * 214.998204)");
      checkEq(static_cast<long long>(score.timing.tempoMap.size()), 2,
              "tempo: both model tempo points are projected");
      if (score.timing.tempoMap.size() == 2) {
        const double expectedFirst = bpmFromAkaoPeriod(
            static_cast<std::uint16_t>(firstTempo->operand & 0xFFFF), model.ppqn);
        const double expectedSecond = bpmFromAkaoPeriod(
            static_cast<std::uint16_t>(secondTempo->operand & 0xFFFF), model.ppqn);
        checkEq(score.timing.tempoMap[0].tick, firstTempo->tick,
                "tempo: the first point's tick equals the model tempo event's");
        checkNear(score.timing.tempoMap[0].bpm, expectedFirst, 1e-9,
                  "tempo: the first point's BPM is the model's 0xE8 period through the hub law");
        checkEq(score.timing.tempoMap[1].tick, secondTempo->tick,
                "tempo: the second point's tick equals the model tempo event's");
        checkNear(score.timing.tempoMap[1].bpm, expectedSecond, 1e-9,
                  "tempo: the second point's BPM is the model's 0xE8 period through the hub law");
        checkNear(score.timing.tempoMap[0].bpm, 120.0, 0.01, "tempo: the first point reads back as 120 BPM");
        checkNear(score.timing.tempoMap[1].bpm, 150.0, 0.01, "tempo: the second point reads back as 150 BPM");
      }
    }
    checkEq(score.timing.ticksPerQuarter, model.ppqn, "tempo: the projection keeps the model's 48-tick grid");
  }

  // THE ORDERED EXACT REPORT. The API gives an ordered vector, so the whole list is pinned by index: a
  // gap line deleted or reordered fails here by name (docs/168 section 168.6 item 3's accounting rule).
  {
    const std::vector<std::string> expected = {
        "psx projection: 2 track(s), 5 note(s), 2 tempo point(s), 1 meter point(s), 0 program change(s)",
        "psx projection: the AKAO source has no per-note velocity; every note carries the hub default 1.0",
        "psx projection: 0 bank articulation(s) projected as instruments/samples",
        "psx projection: NOT projected in this increment (no hub mapping yet, named rather than silently "
        "dropped): control/effect lanes; this document carries 0 control event(s), of which 0 pitch/slide, "
        "0 vibrato/tremolo and 0 ADSR",
        "psx projection: no bank supplied; no instruments or samples projected",
    };
    checkEq(static_cast<long long>(projection.report.size()), static_cast<long long>(expected.size()),
            "report: the exact line count (an added/removed gap line fails here)");
    const std::size_t common = std::min(projection.report.size(), expected.size());
    for (std::size_t i = 0; i < common; ++i) {
      ++gChecks;
      if (projection.report[i] == expected[i]) continue;
      ++gFailures;
      std::printf("  FAIL: report line %zu\n    expected: %s\n    got:      %s\n", i + 1,
                  expected[i].c_str(), projection.report[i].c_str());
    }
    check(score.instruments.empty() && score.samples.empty(),
          "report: no bank artifacts are invented for a bank-less import");
  }

  // THE SCHEMA ROUND TRIP. `HubScore` has no operator==, so identity is the JSON: one round trip must
  // reproduce the first encoding byte-for-byte (the projection's doubles therefore have to be stable).
  {
    std::string error;
    const std::optional<std::string> json = hub::hubScoreToJson(score, &error);
    check(json.has_value(), "schema: the projection serialises: " + error);
    if (json.has_value()) {
      const std::optional<hub::HubScore> decoded = hub::hubScoreFromJson(*json, &error);
      check(decoded.has_value(), "schema: the payload parses back: " + error);
      if (decoded.has_value()) {
        checkEq(static_cast<long long>(decoded->tracks.size()),
                static_cast<long long>(score.tracks.size()), "schema: the round trip keeps the track count");
        int decodedNotes = 0;
        for (const hub::HubTrack& track : decoded->tracks) {
          decodedNotes += static_cast<int>(track.notes.size());
        }
        checkEq(decodedNotes, modelNotes, "schema: the round trip keeps every note");
        checkEq(static_cast<long long>(decoded->timing.tempoMap.size()), 2,
                "schema: the round trip keeps both tempo points");
        const std::optional<std::string> again = hub::hubScoreToJson(*decoded, &error);
        check(again.has_value() && *again == *json,
              "schema: re-encoding the round trip is byte-identical");
      }
    }
  }

  // ---- the planner ledger -------------------------------------------------------------------------
  const hub::PlannedScore ff9 = hub::planHubScore(score, "ff9");
  const hub::PlannedScore unknown = hub::planHubScore(score, "mystery-driver");
  for (const auto* pair : {&ff9, &unknown}) {
    const hub::PlannedScore& planned = *pair;
    const hub::LedgerAudit audit = hub::auditFidelityLedger(score, planned);
    const std::string target = planned.ledger.empty() ? std::string("?") : planned.ledger[0].target;
    check(audit.complete, "planner " + target + ": the ledger accounts for every difference (missing " +
                              std::to_string(audit.missing.size()) + ", false claims " +
                              std::to_string(audit.falseClaims.size()) + ")");
    for (const std::string& line : audit.missing) {
      std::printf("  (planner %s missing: %s)\n", target.c_str(), line.c_str());
    }
    for (const std::string& line : audit.falseClaims) {
      std::printf("  (planner %s false claim: %s)\n", target.c_str(), line.c_str());
    }
    int plannedNotes = 0;
    for (const hub::HubTrack& track : planned.score.tracks) {
      plannedNotes += static_cast<int>(track.notes.size());
    }
    check(planned.score.tracks.size() == score.tracks.size() && plannedNotes == modelNotes,
          "planner " + target + ": notes and tracks are carried through unchanged");
    const hub::PlannerEntry* tempo =
        findLedgerEntry(planned, akseq::config::MidiEffectFamily::Tempo, "map");
    check(tempo != nullptr, "planner " + target + ": the tempo map has a ledger row");
    if (tempo != nullptr) {
      std::printf("  planner %s: Tempo/map support=%s source=%s\n", target.c_str(), tempo->support.c_str(),
                  tempo->sourceValue.c_str());
    }
  }
  {
    const hub::PlannerEntry* tempo =
        findLedgerEntry(ff9, akseq::config::MidiEffectFamily::Tempo, "map");
    check(tempo != nullptr && tempo->support == "native",
          "planner ff9: the tempo map is native (a PS1 target carries the model's own 0xE8 lane)");
    const hub::PlannerEntry* unknownTempo =
        findLedgerEntry(unknown, akseq::config::MidiEffectFamily::Tempo, "map");
    check(unknownTempo != nullptr && unknownTempo->support == "baked",
          "planner unknown: the fallback bakes everything, and says so by name");
  }

  // THE MISSING-ENTRY PATH, pinned against the REAL ledger. The N64 projection carries no effect lanes,
  // so a lane is added to a COPY of the projected score purely to exercise the audit: the planner keeps it
  // natively for ff9, and then the tampered projection removes the lane AND its ledger row. The audit must
  // report an UNEXPLAINED difference — that is the "a missing lane shows up as a named missing entry" rule
  // (docs/168 section 168.6 item 4), with the message the real auditor produces.
  {
    hub::HubScore laneSource = score;
    laneSource.tracks[0].controls.push_back(
        hub::HubControlPoint{0, hub::HubLevelParam::Volume, 0.75, 0});
    hub::PlannedScore planned = hub::planHubScore(laneSource, "ff9");
    const hub::PlannerEntry* volume =
        findLedgerEntry(planned, akseq::config::MidiEffectFamily::Levels, "volume");
    check(volume != nullptr && volume->support == "native",
          "ledger: the added volume lane is recorded natively for ff9");
    planned.score.tracks[0].controls.clear();
    planned.ledger.erase(
        std::remove_if(planned.ledger.begin(), planned.ledger.end(),
                       [](const hub::PlannerEntry& entry) {
                         return entry.family == akseq::config::MidiEffectFamily::Levels &&
                                entry.field == "volume";
                       }),
        planned.ledger.end());
    const hub::LedgerAudit audit = hub::auditFidelityLedger(laneSource, planned);
    check(!audit.complete, "ledger: a lane removed with no ledger explanation is caught");
    std::printf("  ledger missing (real auditor output): ");
    for (std::size_t i = 0; i < audit.missing.size(); ++i) {
      std::printf("%s%s", i == 0 ? "" : " | ", audit.missing[i].c_str());
    }
    std::printf("\n");
    checkEq(static_cast<long long>(audit.missing.size()), 1,
            "ledger: exactly one missing entry is reported for the removed volume lane");
    if (!audit.missing.empty()) {
      check(audit.missing[0] == "levels/volume: changed with no ledger entry",
            "ledger: the missing entry names the family/field with the real auditor wording (got \"" +
                audit.missing[0] + "\")");
    }
    check(audit.falseClaims.empty(),
          "ledger: the tamper produces a missing entry, not a false claim");
  }

  // ---- HUB0 dispatch ------------------------------------------------------------------------------
  // CONTRACT UPDATE (docs/189 P2d / the rework's item F, 2026-11-13). The old tree refused an N64 project by
  // name because `project_hub.cpp` carried hand-written driver-id lists and "n64" was in neither; docs/168
  // §168.6 item 5 named a bespoke `hub/n64_projection.h` that never existed. The ONE document dispatch
  // (`hub::projectDocument`) now routes every AKAO-tagged document - and the N64 import lands AKAO-tagged
  // (docs/167 Q3) - through the generic AKAO walk, so the N64 project REGENERATES, with its own source id kept
  // as provenance and the evaluated-model gaps named by the dispatch. This gate pins the NEW contract; the
  // same payload under a PSX source id stays byte-identical to the PSX branch below.
  {
    project::Project n64Project;
    n64Project.sequence = model;
    n64Project.sourceDriver = "n64";
    n64Project.sourceName = "N64 hub fixture";
    n64Project.sourceContainer = "fixture";
    n64Project.nativeAnchor = true;
    const hub::HubRegeneration regenerated = hub::regenerateProjectHub(n64Project);
    check(regenerated.ok,
          "hub0: an N64 project regenerates through the ONE document dispatch (docs/189 P2d/F): " +
              regenerated.reason);
    if (regenerated.ok) {
      const std::optional<hub::HubScore> decoded = hub::hubScoreFromJson(regenerated.json);
      check(decoded.has_value(), "hub0: the N64 payload parses through the hub reader");
      if (decoded.has_value()) {
        check(decoded->provenance.sourceDriver == "n64",
              "hub0: the N64 project's own source id is the provenance of its HUB0 payload");
        checkEq(static_cast<long long>(decoded->tracks.size()), 2,
                "hub0: both N64 tracks are in the regenerated payload");
      }
    }

    n64Project.sourceDriver = "ff7";
    const hub::HubRegeneration first = hub::regenerateProjectHub(n64Project);
    check(first.ok, "hub0: the same canonical model regenerates through the existing PSX branch: " +
                        first.reason);
    if (first.ok) {
      const hub::HubRegeneration second = hub::regenerateProjectHub(n64Project);
      check(second.ok && second.json == first.json,
            "hub0: two regenerations are byte-identical (no clock in the payload)");
      const std::optional<hub::HubScore> decoded = hub::hubScoreFromJson(first.json);
      check(decoded.has_value(), "hub0: the regenerated payload parses through the hub reader");
      if (decoded.has_value()) {
        check(decoded->provenance.sourceDriver == "ff7",
              "hub0: the provenance names the dispatch id the PSX branch used");
        check(decoded->provenance.nativeAnchor,
              "hub0: the project's native-anchor claim round-trips into the payload");
        checkEq(static_cast<long long>(decoded->tracks.size()), 2, "hub0: both tracks are in the payload");
        int decodedNotes = 0;
        for (const hub::HubTrack& track : decoded->tracks) {
          decodedNotes += static_cast<int>(track.notes.size());
        }
        checkEq(decodedNotes, modelNotes, "hub0: every model note is in the payload");
      }
    }
  }
}

// ---- the shared "audible" measurement -------------------------------------------------------------
// Peak and RMS are dBFS against the int16 full scale the Player writes. The checksum is 64-bit FNV-1a over
// the rendered PCM in sample order, low byte then high byte per sample: endian-independent, deterministic,
// and sensitive to a single changed sample — the regression pin [4] stores.
struct RenderStats {
  int peak = 0;
  double peakDbfs = -std::numeric_limits<double>::infinity();
  double rmsDbfs = -std::numeric_limits<double>::infinity();
  std::uint64_t frames = 0;
  std::uint64_t samples = 0;
  std::uint64_t checksum = 0;
  std::uint64_t notesTriggered = 0;
};

constexpr double kPeakFloorDbfs = -40.0;
constexpr double kRmsFloorDbfs = -60.0;

// A 16-bit stereo WAV of the rendered PCM, for an A/B against the USF oracle. Test-only diagnostic: written
// only when the caller names a path (the Smash section takes it from AKSEQ_SMASH_WAV), never as a side effect.
void writeRenderWav(const std::string& path, const std::vector<std::int16_t>& pcm, int sampleRate) {
  std::ofstream out(path, std::ios::binary);
  if (!out) return;
  const auto le16 = [&out](std::uint16_t value) {
    out.put(static_cast<char>(value & 0xFFu));
    out.put(static_cast<char>((value >> 8) & 0xFFu));
  };
  const auto le32 = [&out](std::uint32_t value) {
    out.put(static_cast<char>(value & 0xFFu));
    out.put(static_cast<char>((value >> 8) & 0xFFu));
    out.put(static_cast<char>((value >> 16) & 0xFFu));
    out.put(static_cast<char>((value >> 24) & 0xFFu));
  };
  const std::uint32_t dataBytes = static_cast<std::uint32_t>(pcm.size() * 2u);
  out.write("RIFF", 4);
  le32(36u + dataBytes);
  out.write("WAVEfmt ", 8);
  le32(16u);
  le16(1u);
  le16(2u);
  le32(static_cast<std::uint32_t>(sampleRate));
  le32(static_cast<std::uint32_t>(sampleRate) * 4u);
  le16(4u);
  le16(16u);
  out.write("data", 4);
  le32(dataBytes);
  for (const std::int16_t sample : pcm) le16(static_cast<std::uint16_t>(sample));
}

RenderStats renderModel(const Sequence& sequence, const play::PlayerOptions& options, double seconds,
                        const std::string& label, const std::string& wavPath = {}) {
  RenderStats stats;
  const auto frames =
      static_cast<std::size_t>(seconds * static_cast<double>(options.sampleRate) + 0.5);
  stats.frames = frames;
  stats.samples = static_cast<std::uint64_t>(frames) * 2;
  std::vector<std::int16_t> pcm(static_cast<std::size_t>(stats.samples), 0);
  play::Player player(sequence, options);
  constexpr std::size_t kChunkFrames = 512;
  std::size_t done = 0;
  while (done < frames) {
    const std::size_t count = std::min(kChunkFrames, frames - done);
    player.render(pcm.data() + done * 2, count);
    done += count;
  }
  std::uint64_t sumSquares = 0;  // 2 s of int16 needs 3.8e14 at full scale: fits comfortably
  std::uint64_t fnv = 14695981039346656037ull;
  for (const std::int16_t sample : pcm) {
    const int magnitude = sample < 0 ? -static_cast<int>(sample) : static_cast<int>(sample);
    if (magnitude > stats.peak) stats.peak = magnitude;
    const std::int64_t wide = sample;
    sumSquares += static_cast<std::uint64_t>(wide * wide);
    const std::uint16_t bits = static_cast<std::uint16_t>(sample);
    fnv ^= static_cast<std::uint64_t>(bits & 0xFFu);
    fnv *= 1099511628211ull;
    fnv ^= static_cast<std::uint64_t>((bits >> 8) & 0xFFu);
    fnv *= 1099511628211ull;
  }
  stats.checksum = fnv;
  stats.notesTriggered = player.notesTriggered();
  if (!wavPath.empty()) writeRenderWav(wavPath, pcm, options.sampleRate);
  if (stats.peak > 0) {
    stats.peakDbfs = 20.0 * std::log10(static_cast<double>(stats.peak) / 32768.0);
  }
  if (stats.samples > 0 && sumSquares > 0) {
    stats.rmsDbfs = 20.0 * std::log10(
        std::sqrt(static_cast<double>(sumSquares) / static_cast<double>(stats.samples)) / 32768.0);
  }
  std::printf("  render [%s]: %.2f s, %llu frame(s), %llu int16 sample(s), peak %d (%.2f dBFS), "
              "RMS %.2f dBFS, notes triggered %llu, FNV-1a 0x%016llX\n",
              label.c_str(), seconds, static_cast<unsigned long long>(stats.frames),
              static_cast<unsigned long long>(stats.samples), stats.peak, stats.peakDbfs,
              stats.rmsDbfs, static_cast<unsigned long long>(stats.notesTriggered),
              static_cast<unsigned long long>(stats.checksum));
  return stats;
}

// ---- [2] synthetic playback control ---------------------------------------------------------------
void runSyntheticPlaybackSection() {
  std::printf("== [2] fixture-free: the imported model renders through the real play::Player ==\n");
  const akseq::base::Result<n64::N64Import> imported =
      n64::importN64SequenceOnly(buildModelFixture(), abiOf(n64::MmlAbiId::Sm64));
  check(imported.ok(), "playback: the synthetic N64 sequence imports for the render");
  if (!imported.ok()) return;

  // NO BANK IS SET ON PURPOSE: the Player then uploads its own synthetic preview bank (player.cpp:415,
  // :2405), which is why this section can be fixture-free. It proves the imported MODEL's notes and timing
  // reach the SPU engine; the N64 bank's own audibility is section [4]'s real-fixture claim.
  play::PlayerOptions options;
  options.sampleRate = 44100;
  const RenderStats rendered =
      renderModel(imported.value.sequence, options, 1.0, "synthetic model, preview bank");
  check(rendered.peakDbfs > kPeakFloorDbfs,
        "playback: the imported model's render is non-silent (peak above -40 dBFS, got " +
            std::to_string(rendered.peakDbfs) + " dBFS)");
  check(rendered.rmsDbfs > kRmsFloorDbfs,
        "playback: the imported model's render has a real RMS level (above -60 dBFS, got " +
            std::to_string(rendered.rmsDbfs) + " dBFS)");
  checkEq(static_cast<long long>(rendered.notesTriggered), 5,
          "playback: every model note reached the Player (5 note-ons)");

  // THE FALSIFICATION HALF: the same measurement path on a sequence with nothing to play must be silent
  // and must FAIL the same floor. (An EMPTY BANK cannot be used for this: the Player falls back to the
  // synthetic preview bank for an empty bank, so an empty-bank render is audible by design.)
  const Sequence emptySequence;
  const RenderStats silent = renderModel(emptySequence, options, 0.5, "empty sequence (falsification)");
  check(!(silent.peakDbfs > kPeakFloorDbfs),
        "falsification: silence fails the peak floor, so the floor above can fail");
  check(!(silent.rmsDbfs > kRmsFloorDbfs),
        "falsification: silence fails the RMS floor, so the floor above can fail");
  checkEq(static_cast<long long>(silent.notesTriggered), 0, "falsification: no notes are triggered");
}

// ---- [6] the N64 engine's own reverb (fixture-free, docs/167 §167.5.9) -----------------------------
//
// WHAT THIS GATE IS. Section [2] proves the imported model reaches the SPU; the N64 REVERB is a second
// claim: an N64 session routes the wet-send bus through the source engine's own unit (`play::N64Reverb`)
// instead of the PSX preset. This section renders the same tiny model several ways and asserts the
// wiring, not the module (the module has its own n64_reverb gate):
//   * with a 0xC2/0xEA send the N64 render differs from the PSX-preset render and is non-silent;
//   * SM64 and Zelda64 systems give different tails (different presets/algorithms), so the ABI matters;
//   * the same render is bit-identical run to run;
//   * with NO send both engines are exactly dry and identical to the PSX path - the send bus, not a
//     global effect, is the unit's input, so nothing invents wet.
// WITHOUT THIS: the reverb could be configured and never routed (the "mechanism works when driven
// directly" trap AGENTS §5 names), or the source ABI could be silently ignored.
Sequence buildReverbFixture(bool withSend) {
  Sequence sequence;
  sequence.ppqn = 48;
  Track track;
  track.endTick = 96;
  const auto control = [](std::uint8_t opcode, std::uint8_t a, std::uint8_t b,
                          std::int32_t tick) {
    Event event{};
    event.opcode = opcode;
    event.operandBytes = 2;
    event.raw[0] = a;
    event.raw[1] = b;
    event.category = Category::Control;
    event.tick = tick;
    event.operand = static_cast<std::int32_t>(a) | (static_cast<std::int32_t>(b) << 8);
    return event;
  };
  const auto note = [](std::int32_t tick, std::int32_t key) {
    Event event{};
    event.opcode = 0x00;
    event.category = Category::Note;
    event.tick = tick;
    event.key = key;
    event.duration = 48;
    event.deltaTime = 48;
    return event;
  };
  if (withSend) {
    track.events.push_back(control(0xC2, 1, 0, 0));        // ReverbOn (the track's EON bit)
    track.events.push_back(control(0xEA, 0x00, 0x28, 0));  // depth 0x2800 = 10240, full wet
  }
  track.events.push_back(note(0, 60));
  track.events.push_back(note(48, 64));
  sequence.tracks.push_back(std::move(track));
  return sequence;
}

void runN64ReverbSection() {
  std::printf("== [6] fixture-free: the N64 engine's own reverb bus is wired (docs/167 §167.5.9) ==\n");
  play::PlayerOptions psx;
  psx.sampleRate = 44100;
  play::PlayerOptions sm64 = psx;
  sm64.useN64Reverb = true;
  sm64.n64ReverbSystem = 0;   // SM64 session presets
  sm64.n64ReverbPreset = -1;  // engine default
  play::PlayerOptions zelda = psx;
  zelda.useN64Reverb = true;
  zelda.n64ReverbSystem = 1;   // Zelda64 sReverbSettings rows
  zelda.n64ReverbPreset = -1;

  const Sequence wet = buildReverbFixture(true);
  const RenderStats psxWet = renderModel(wet, psx, 1.0, "send -> PSX preset (control)");
  const RenderStats sm64Wet = renderModel(wet, sm64, 1.0, "send -> N64 SM64 unit");
  const RenderStats sm64WetAgain = renderModel(wet, sm64, 1.0, "send -> N64 SM64 unit (repeat)");
  const RenderStats zeldaWet = renderModel(wet, zelda, 1.0, "send -> N64 Zelda64 unit");
  check(sm64Wet.peakDbfs > kPeakFloorDbfs,
        "reverb: the SM64 unit render is non-silent (peak above -40 dBFS, got " +
            std::to_string(sm64Wet.peakDbfs) + " dBFS)");
  checkEq(static_cast<long long>(sm64Wet.notesTriggered), 2,
          "reverb: both notes still sound through the N64 unit");
  check(sm64Wet.checksum != psxWet.checksum,
        "reverb: the N64 SM64 bus is ROUTED - the mix differs from the PSX-preset render");
  check(sm64Wet.checksum != zeldaWet.checksum,
        "reverb: the source ABI selects the unit (SM64 vs Zelda64 tails differ)");
  check(sm64Wet.checksum == sm64WetAgain.checksum, "reverb: the N64 unit is deterministic");

  // THE FALSIFICATION HALF: no 0xC2 means no send, and then the N64 unit must be exactly as dry as the
  // PSX path. A unit that made sound without a send would be a global effect wearing a send bus's name.
  const Sequence noSend = buildReverbFixture(false);
  const RenderStats psxDry = renderModel(noSend, psx, 1.0, "no send -> PSX (control)");
  const RenderStats sm64Dry = renderModel(noSend, sm64, 1.0, "no send -> N64 SM64");
  check(sm64Dry.checksum == psxDry.checksum,
        "reverb: without a 0xC2 send the N64 unit adds no wet (the send bus is its input)");
}

// ---- [8] the N64 target's release-speed law (fixture-free, docs/199) --------------------------------
//
// WHAT THIS GATE IS. The user, listening to N64 playback on 2026-11-14: "the release speed might be a bit too
// long, maybe 2x slower than it should be? can you half the speed?" The plan's ADSR lane states the SOURCE's
// release seconds; the N64 target plays them at `N64RendererConfig::releaseScale` (0.5 by default). This section
// MEASURES the difference through the shipped engine instead of trusting the multiplication: it renders the same
// one-note plan twice, at scale 1.0 and 0.5, and times each note's release with the engine's own published voice
// envelope (`N64Renderer::voiceView`), i.e. the number that ends the sound.
//
// WHY THE CHECK IS SENSITIVE. The engine maps a wanted release time onto the measured S-DSP GAIN rate ladder
// (`releaseFactorFor`, -60 dB per rate), so a 1.0 s lane is played at 1.105 s and a 0.5 s lane at 0.553 s - an
// exact 2x in the ladder's own terms. If `releaseScale` were not applied (the pre-change behaviour), BOTH renders
// would measure 1.105 s and the ratio check below fails at 1.0; if it were applied twice, the ratio would be 4.0.
// The check also pins the absolute full-scale time, so it cannot pass by two equally-wrong numbers.
// The fixture's one note: 48 ticks at 120 BPM / 48 PPQN = 0.5 s held, then released. The measurement times the
// release FROM that note-off, using the renderer's own `frameAtTick`, so the two cannot disagree about the clock.
constexpr std::int32_t kReleaseFixtureNoteTicks = 48;

play::HubSchedule buildReleaseFixture(double laneReleaseSeconds) {
  play::HubSchedule schedule;
  schedule.ticksPerQuarter = 48;
  schedule.lengthTicks = 96;
  schedule.tempoMap.push_back(hub::HubTempoPoint{0, 120.0});
  play::ScheduleTrack track;
  track.id = 0;
  track.endTick = 96;
  play::ScheduleNote note;
  note.track = 0;
  note.startTick = 0;
  note.durationTicks = kReleaseFixtureNoteTicks;  // 0.5 s at 120 BPM / 48 PPQN
  note.pitch = 60.0;
  note.velocity = 1.0;
  note.program = 0;
  note.instrumentId = "psx:smp:0";
  track.notes.push_back(note);
  hub::HubAdsrLane lane;
  lane.tick = 0;
  lane.attackSeconds = 0.0001;  // instant, so the release starts from full level
  lane.decaySeconds = 0.0;
  lane.sustainLevel = 1.0;      // hold: the voice is at 1.0 when the note-off arrives
  lane.releaseSeconds = laneReleaseSeconds;
  track.envelopes.push_back(lane);
  schedule.tracks.push_back(std::move(track));
  hub::HubInstrument instrument;
  instrument.id = "psx:smp:0";
  hub::HubRegion region;
  region.lowKey = 0;
  region.highKey = 127;
  region.sample = "psx:smp:0";
  instrument.regions.push_back(region);
  schedule.instruments.push_back(std::move(instrument));
  hub::HubSample sample;
  sample.id = "psx:smp:0";
  sample.encoding = "pcm_s16";
  sample.sampleRate = 44100;
  schedule.samples.push_back(std::move(sample));
  return schedule;
}

// A one-cycle sine, looped over its whole body: the voice must not run out of material before the release ends,
// or `renderSample` would end it for the wrong reason and the measurement would be of the sample, not the law.
std::shared_ptr<const n64::N64NativeBank> buildReleaseMaterial() {
  auto bank = std::make_shared<n64::N64NativeBank>();
  n64::N64NativeSample sample;
  sample.pcm.resize(441);
  for (std::size_t i = 0; i < sample.pcm.size(); ++i) {
    const double phase = 2.0 * 3.14159265358979323846 * static_cast<double>(i) / 441.0;
    sample.pcm[i] = static_cast<std::int16_t>(std::sin(phase) * 12000.0);
  }
  sample.looped = true;
  sample.loopStartSamples = 0;
  sample.loopEndSamples = 441;
  sample.sourceRateHz = 44100.0;
  sample.rootKey = 60;
  bank->samples.push_back(std::move(sample));
  return bank;
}

// THE MEASUREMENT: frames from the note-off to the frame the engine's voice goes inactive (its release reaches its
// own 0.001 floor), divided by the output rate. Polled every 16 frames, so the answer is within 0.4 ms of the
// engine's own frame. The note-off instant comes from the renderer's `frameAtTick`, not from arithmetic here.
double measureN64ReleaseSeconds(double laneReleaseSeconds, double releaseScale, std::string* reportOut,
                                double* midpointEnvelopeOut = nullptr) {
  const play::HubSchedule schedule = buildReleaseFixture(laneReleaseSeconds);
  play::N64RendererConfig config;
  config.sampleRate = 44100;
  config.maxVoices = 8;
  config.releaseScale = releaseScale;
  config.material = buildReleaseMaterial();
  config.reverbSendGain = 0.0f;  // dry: the envelope is read from the voice, the reverb has nothing to say
  play::N64Renderer renderer(config);
  std::string error;
  if (!renderer.configureFromPlan(schedule, &error)) {
    std::printf("  release: the renderer refused the fixture plan: %s\n", error.c_str());
    return -1.0;
  }
  if (reportOut != nullptr) {
    *reportOut = renderer.report().empty() ? std::string() : renderer.report().back();
  }
  constexpr std::size_t kBlockFrames = 16;
  constexpr std::size_t kMaxFrames = 44100 * 4;
  const double noteOffSeconds =
      static_cast<double>(renderer.frameAtTick(kReleaseFixtureNoteTicks)) / 44100.0;
  const std::size_t midpointFrame =
      renderer.frameAtTick(kReleaseFixtureNoteTicks) +
      static_cast<std::size_t>(std::llround(0.5 * laneReleaseSeconds * releaseScale * 44100.0));
  std::vector<float> left(kBlockFrames, 0.0f);
  std::vector<float> right(kBlockFrames, 0.0f);
  std::size_t rendered = 0;
  bool sawVoice = false;
  bool capturedMidpoint = false;
  while (rendered < kMaxFrames) {
    std::fill(left.begin(), left.end(), 0.0f);  // the renderer ADDS; the audio is not the measurement here
    std::fill(right.begin(), right.end(), 0.0f);
    renderer.render(left.data(), right.data(), kBlockFrames);
    rendered += kBlockFrames;
    const play::SdspVoiceView voice = renderer.voiceView(0);
    if (!capturedMidpoint && rendered >= midpointFrame) {
      capturedMidpoint = true;
      if (midpointEnvelopeOut != nullptr) *midpointEnvelopeOut = voice.envelope;
    }
    if (voice.active) {
      sawVoice = true;
    } else if (sawVoice) {
      return static_cast<double>(rendered) / 44100.0 - noteOffSeconds;
    }
  }
  std::printf("  release: the voice never released inside 4.0 s (scale %.2f)\n", releaseScale);
  return -1.0;
}

// THE NOTE'S OWN LENGTH, measured the same way: the voice must stay active for the note's whole gate and go
// inactive right after it. `buildReleaseFixture` holds the note 48 ticks (0.5 s at 120 BPM / 48 PPQN) and the
// envelope's release is 1.0 s, so the voice lives from 0 to 0.5 s and then fades - the gate, not the envelope,
// decides when the note starts ending.
double measureN64HoldSeconds() {
  const play::HubSchedule schedule = buildReleaseFixture(1.0);
  play::N64RendererConfig config;
  config.sampleRate = 44100;
  config.maxVoices = 8;
  config.material = buildReleaseMaterial();
  config.reverbSendGain = 0.0f;
  play::N64Renderer renderer(config);
  std::string error;
  if (!renderer.configureFromPlan(schedule, &error)) return -1.0;
  constexpr std::size_t kBlock = 16;
  constexpr std::size_t kMaxFrames = 44100 * 2;
  std::vector<float> left(kBlock, 0.0f);
  std::vector<float> right(kBlock, 0.0f);
  std::size_t rendered = 0;
  // THE GATE IS THE LAST FRAME AT FULL ENVELOPE: the release then adds its own seconds to the voice's LIFE
  // (0.5 s gate + 1.0 s release = 1.5 s active, which is a different number and not the one the report is about).
  std::size_t lastFull = 0;
  while (rendered < kMaxFrames) {
    std::fill(left.begin(), left.end(), 0.0f);
    std::fill(right.begin(), right.end(), 0.0f);
    renderer.render(left.data(), right.data(), kBlock);
    rendered += kBlock;
    const play::SdspVoiceView view = renderer.voiceView(0);
    if (view.active && view.envelope > 0.99) lastFull = rendered;
  }
  return static_cast<double>(lastFull) / 44100.0;
}

void runN64ReleaseSection() {
  std::printf("== [8] fixture-free: the N64 target's linear release-speed law ==\n");
  // THE SHIPPING DEFAULT IS 1.0x LINEAR N64 RELEASE (replaces old docs/199 0.5x GAIN-exponential workaround).
  checkNear(play::N64RendererConfig{}.releaseScale, 1.0, 1e-9,
            "release: the N64 target ships 1.0x releaseScale with true linear N64 release");
  std::string defaultReport;
  double midpointEnv = -1.0;
  const double full = measureN64ReleaseSeconds(1.0, 1.0, &defaultReport, &midpointEnv);
  const double half = measureN64ReleaseSeconds(1.0, 0.5, nullptr);
  const double fastDrum = measureN64ReleaseSeconds(0.25 / 60.0, 1.0, nullptr);  // OoT decayIndex 255 = 4.17 ms
  std::printf("  release: linear 1.000 s -> scale 1.0 measures %.4f s (mid %.3f), scale 0.5 measures %.4f s, fast drum %.4f s\n",
              full, midpointEnv, half, fastDrum);
  checkNear(full, 1.000, 0.005, "release: 1.0 s linear N64 lane finishes in 1.000 s (+/- 5 ms, not GAIN 1.105 s)");
  checkNear(midpointEnv, 0.500, 0.02, "release: envelope at 0.5*T is ~0.50 (linear -6 dB, not GAIN exponential ~0.03)");
  check(half > 0.0 && std::fabs(full / half - 2.0) <= 0.05,
        "release: releaseScale 0.5 still halves linear duration cleanly (got ratio " +
            std::to_string(half > 0.0 ? full / half : 0.0) + ", want 2.0 +/- 0.05)");
  check(fastDrum > 0.0 && fastDrum < 0.008,
        "release: fast OoT decayIndex 255 (4.17 ms) finishes under 8 ms (not stalled on GAIN 55.3 ms floor)");
  check(defaultReport.find("100%") != std::string::npos && defaultReport.find("linear") != std::string::npos,
        "release: the engine report names 100% linear release (got \"" + defaultReport + "\")");
  // THE GATE IS THE AUTHORITY ON THE NOTE'S LENGTH (2026-11-28, the user's note-length report). A 0.5 s gate must
  // hold the voice for 0.5 s whatever the envelope's release does; a note that ends earlier is the defect the
  // report names, and a note that ends later is a gate that never fired.
  const double hold = measureN64HoldSeconds();
  std::printf("  hold: a 0.5 s gate keeps the voice active %.4f s\n", hold);
  checkNear(hold, 0.500, 0.02, "gate: a 0.5 s note is held 0.500 s (+/- 20 ms) and then released");
}

// ---- [9b] THE N64 VIBRATO LANE IN THE N64 ENGINE (docs/200 §200.19) ---------------------------------
// A one-note sine through N64Renderer: a HubVibrato lane point carrying the measured source law
// (5.609375 Hz, 20.23 cents peak-to-peak from vibdepth 3) must swing the sounding pitch by that depth, and
// the same plan without the lane point must not swing. Before this lane existed the N64 import counted the
// 32 vibrato commands of Gerudo Valley and emitted no lane, so the N64 engine played a flat note.
void runN64VibratoSection() {
  std::printf("== [9b] fixture-free: the N64 vibrato lane reaches the N64 engine and swings the pitch ==\n");
  constexpr double kPi = 3.14159265358979323846;
  auto bank = std::make_shared<n64::N64NativeBank>();
  n64::N64NativeSample sample;
  sample.pcm.resize(100);
  for (std::size_t i = 0; i < sample.pcm.size(); ++i) {
    sample.pcm[i] = static_cast<std::int16_t>(
        std::sin(2.0 * kPi * static_cast<double>(i) / 100.0) * 16000.0);
  }
  sample.looped = true;
  sample.loopStartSamples = 0;
  sample.loopEndSamples = 100;
  sample.sourceRateHz = 44100.0;
  sample.rootKey = 69;
  sample.rootKeyFull = 69.0;
  bank->samples.push_back(std::move(sample));

  auto measureCentsSwing = [&](bool withVibrato) {
    Sequence seq;
    seq.ppqn = 48;
    Track tr;
    Event pc;
    pc.category = Category::Control;
    pc.opcode = 0xA1;
    pc.tick = 0;
    pc.operand = 0;
    tr.events.push_back(pc);
    Event note;
    note.category = Category::Note;
    note.opcode = 0x00;
    note.tick = 0;
    note.duration = 96;
    note.key = 69;
    note.operand = 0;
    tr.events.push_back(note);
    tr.endTick = 96;
    seq.tracks.push_back(std::move(tr));
    play::AkaoBank akaoBank;
    akseq::play::AkaoArticulation art;
    art.unityKey = 60;
    akaoBank.articulations.push_back(art);
    hub::PsxProjectionOptions projOpts;
    projOpts.sourceDriver = "n64";
    hub::PsxProjectionResult proj = hub::projectPsxSequence(seq, &akaoBank, projOpts);
    if (withVibrato && !proj.score.tracks.empty()) {
      hub::HubVibrato vibrato;
      vibrato.tick = 0;
      vibrato.rateHz = 2048.0 * 179.5 / 65536.0;              // the 0x800 default rate (OoT/MM)
      vibrato.depthCents = 2400.0 * std::log2(1.0 + 3.0 / 512.0);  // vibdepth 3
      vibrato.shape = 0;
      vibrato.freeRunning = false;
      proj.score.tracks[0].vibratos.push_back(vibrato);
    }
    const play::HubSchedule plan = play::scheduleFromHub(proj.score);
    play::N64RendererConfig cfg;
    cfg.sampleRate = 48000;
    cfg.targetDriver = "n64";
    cfg.maxVoices = 8;
    cfg.reverbSendGain = 0.0f;
    cfg.material = bank;
    play::N64Renderer renderer(cfg);
    std::string err;
    check(renderer.configureFromPlan(plan, &err), "vibrato: N64Renderer configures cleanly: " + err);
    const std::size_t frames = 48000;  // 1.0 s: the note's 96 ticks at 120 BPM
    // Sample the engine's own vibrato offset (SdspVoiceView::vibratoCents) every 64 frames: the swing is the
    // pitch-LFO lane's actual effect, not an estimate from the PCM's zero crossings (whose interpolator noise
    // was 15 cents on its own).
    std::vector<float> chunkLeft(64, 0.0f), chunkRight(64, 0.0f);
    double lo = 1e9, hi = -1e9;
    std::size_t sampled = 0;
    for (std::size_t done = 0; done + 64 <= frames; done += 64) {
      std::fill(chunkLeft.begin(), chunkLeft.end(), 0.0f);
      std::fill(chunkRight.begin(), chunkRight.end(), 0.0f);
      renderer.render(chunkLeft.data(), chunkRight.data(), 64);
      double value = 0.0;
      for (std::size_t slot = 0; slot < 8; ++slot) {
        const play::SdspVoiceView view = renderer.voiceView(slot);
        if (view.active) {
          value = view.vibratoCents;
          break;
        }
      }
      if (done >= 4800) {  // skip the first 0.1 s (attack)
        lo = std::min(lo, value);
        hi = std::max(hi, value);
        ++sampled;
      }
    }
    if (sampled == 0) return 0.0;
    return hi - lo;
  };

  const double swingWith = measureCentsSwing(true);
  const double swingWithout = measureCentsSwing(false);
  std::printf("  vibrato: engine pitch-offset cents swing with lane = %.2f (expected %.2f p-p), without = %.2f\n",
              swingWith, 2400.0 * std::log2(1.0 + 3.0 / 512.0), swingWithout);
  check(swingWith > 15.0 && swingWith < 27.0,
        "vibrato: the N64 engine swings the pitch by the source's vibdepth-3 peak-to-peak (~20.2 cents)");
  check(swingWithout < 1.0, "vibrato: the same plan with no vibrato lane stays flat (< 1 cent)");
}

// ---- [9c] THE INSTRUMENT'S OWN VIBRATO (docs/246 §246.2) ---------------------------------------------
// The Rare compact-sequence families (Conker, GoldenEye, Banjo-Kazooie/Tooie, DK64) state vibrato on the
// INSTRUMENT record (vibType 0x80/vibRate/vibDepth/vibDelay), not as a track command. The hub instrument
// now carries it (rate Hz, peak-to-peak cents, delay seconds) and the SdspEngine applies it per VOICE,
// restarting at each note-on after the delay. This gate pins the projection copy and the audit trail:
// the engine's own instrumentVibratoCents swing must be the source's 2*1.0309929847717^depth cents.
void runN64InstrumentVibratoSection() {
  std::printf("== [9c] fixture-free: an instrument's own vibrato (Rare ALInstrument oscillator) ==\n");
  constexpr double kPi = 3.14159265358979323846;
  auto bank = std::make_shared<n64::N64NativeBank>();
  n64::N64NativeSample sample;
  sample.pcm.resize(100);
  for (std::size_t i = 0; i < sample.pcm.size(); ++i) {
    sample.pcm[i] = static_cast<std::int16_t>(
        std::sin(2.0 * kPi * static_cast<double>(i) / 100.0) * 16000.0);
  }
  sample.looped = true;
  sample.loopStartSamples = 0;
  sample.loopEndSamples = 100;
  sample.sourceRateHz = 44100.0;
  sample.rootKey = 69;
  sample.rootKeyFull = 69.0;
  bank->samples.push_back(std::move(sample));

  play::AkaoBank akaoBank;
  play::AkaoArticulation art;
  art.unityKey = 60;
  // GoldenEye instrument 20's bytes: vibType 0x80, vibRate 240 (period 259-240=19 frames -> 60/19 Hz),
  // vibDepth 80 (2 * 1.0309929847717^80 cents p-p), vibDelay 10 (10 << 14 us).
  art.instrumentVibratoRateHz = 60.0 / 19.0;
  art.instrumentVibratoDepthCents = 2.0 * std::pow(1.0309929847717, 80.0);
  art.instrumentVibratoDelaySeconds = 10.0 * 0.016384;
  akaoBank.articulations.push_back(art);

  Sequence seq;
  seq.ppqn = 48;
  Track tr;
  Event pc;
  pc.category = Category::Control;
  pc.opcode = 0xA1;
  pc.tick = 0;
  pc.operand = 0;
  tr.events.push_back(pc);
  Event note;
  note.category = Category::Note;
  note.opcode = 0x00;
  note.tick = 0;
  note.duration = 96;
  note.key = 69;
  note.operand = 0;
  tr.events.push_back(note);
  tr.endTick = 96;
  seq.tracks.push_back(std::move(tr));
  hub::PsxProjectionOptions projOpts;
  projOpts.sourceDriver = "n64";
  const hub::PsxProjectionResult proj = hub::projectPsxSequence(seq, &akaoBank, projOpts);
  check(!proj.score.instruments.empty(), "instrument vibrato: the projection builds a hub instrument");
  if (proj.score.instruments.empty()) return;
  const hub::HubInstrument& hi = proj.score.instruments[0];
  checkNear(hi.vibratoRateHz, art.instrumentVibratoRateHz, 1e-9,
            "instrument vibrato: the articulation's rate reaches HubInstrument");
  checkNear(hi.vibratoDepthCents, art.instrumentVibratoDepthCents, 1e-9,
            "instrument vibrato: the articulation's p-p depth reaches HubInstrument");
  checkNear(hi.vibratoDelaySeconds, art.instrumentVibratoDelaySeconds, 1e-9,
            "instrument vibrato: the articulation's delay reaches HubInstrument");
  {
    // The instrument LFO is optional in the hub JSON: written when present, read back; absent = none.
    std::string jsonError;
    const std::optional<std::string> json = hub::hubScoreToJson(proj.score, &jsonError);
    check(json.has_value(), "instrument vibrato: the hub score serialises (" + jsonError + ")");
    if (json.has_value()) {
      const std::optional<hub::HubScore> back = hub::hubScoreFromJson(*json, &jsonError);
      check(back.has_value() && !back->instruments.empty(),
            "instrument vibrato: the hub score reads back (" + jsonError + ")");
      if (back.has_value() && !back->instruments.empty()) {
        checkNear(back->instruments[0].vibratoRateHz, art.instrumentVibratoRateHz, 1e-9,
                  "instrument vibrato: rate survives the hub JSON round trip");
        checkNear(back->instruments[0].vibratoDepthCents, art.instrumentVibratoDepthCents, 1e-9,
                  "instrument vibrato: depth survives the hub JSON round trip");
        checkNear(back->instruments[0].vibratoDelaySeconds, art.instrumentVibratoDelaySeconds, 1e-9,
                  "instrument vibrato: delay survives the hub JSON round trip");
      }
    }
  }
  const play::HubSchedule plan = play::scheduleFromHub(proj.score);
  play::N64RendererConfig cfg;
  cfg.sampleRate = 48000;
  cfg.targetDriver = "n64";
  cfg.maxVoices = 8;
  cfg.reverbSendGain = 0.0f;
  cfg.material = bank;
  play::N64Renderer renderer(cfg);
  std::string err;
  check(renderer.configureFromPlan(plan, &err), "instrument vibrato: N64Renderer configures cleanly: " + err);
  const std::size_t frames = 48000;
  std::vector<float> chunkLeft(64, 0.0f), chunkRight(64, 0.0f);
  double lo = 1e9, hiSwing = -1e9;
  double beforeDelay = 0.0;
  const std::size_t delayFrames = static_cast<std::size_t>(std::llround(art.instrumentVibratoDelaySeconds * 48000.0));
  for (std::size_t done = 0; done + 64 <= frames; done += 64) {
    std::fill(chunkLeft.begin(), chunkLeft.end(), 0.0f);
    std::fill(chunkRight.begin(), chunkRight.end(), 0.0f);
    renderer.render(chunkLeft.data(), chunkRight.data(), 64);
    double value = 0.0;
    for (std::size_t slot = 0; slot < 8; ++slot) {
      const play::SdspVoiceView view = renderer.voiceView(slot);
      if (view.active) {
        value = view.instrumentVibratoCents;
        break;
      }
    }
    if (done + 64 <= delayFrames) {
      beforeDelay = std::max(beforeDelay, std::abs(value));
    } else {
      lo = std::min(lo, value);
      hiSwing = std::max(hiSwing, value);
    }
  }
  const double swing = hiSwing - lo;
  std::printf("  instrument vibrato: engine instrumentVibratoCents swing = %.2f cents p-p (expected %.2f), "
              "before the delay = %.3f\n", swing, art.instrumentVibratoDepthCents, beforeDelay);
  check(swing > 0.8 * art.instrumentVibratoDepthCents && swing < 1.2 * art.instrumentVibratoDepthCents,
        "instrument vibrato: the engine applies the instrument's own 2*1.0309929847717^depth cents p-p swing");
  check(beforeDelay < 0.01, "instrument vibrato: silence before the oscDelay (vibDelay<<14 us) has elapsed");
  check(art.instrumentVibratoDelaySeconds > 0.16 && art.instrumentVibratoDelaySeconds < 0.17,
        "instrument vibrato: vibDelay 10 = 10<<14 us = 0.16384 s");
}

// ---- [10] THE LOOP KERNEL: the taps at a wrap come from the loop's END ------------------------------
//
// THE USER'S 2026-11-28 REPORT: "still hearing clicks in sample loops". The loop points and the seam measure sound
// (`docs/222` section 9a), so the click had to be in the KERNEL. The S-DSP resampler reads `[i-2, i-1, i, i+1]`;
// when a voice wraps, the position jumps to the loop start, so `i-1`/`i-2` land BEFORE it. The engine returned the
// ATTACK PREFIX's samples there - right on the first pass, wrong on every pass after it, where the hardware's
// interpolator holds the loop region's END. This fixture makes the two choices 100x apart: the prefix ends on a
// sine's PEAK (index 219, +0.995) and the loop starts at zero (index 220, 0.000), so reading the prefix at a wrap
// is a near-full-scale step; reading the loop's end (index 440, -0.014) is continuous.
//
// THE CHECK IS DISCRIMINATING: `Voice::loopWrapped` is the whole fix, so with the tap switch removed the worst
// output step measures tens of times the waveform's own step and the bound below fails.
void runN64LoopKernelSection() {
  auto bank = std::make_shared<n64::N64NativeBank>();
  n64::N64NativeSample sample;
  sample.pcm.resize(441);
  // THE PREFIX IS FULL-SCALE DC AND THE LOOP IS A QUIET SINE. Two look-behind taps read from the prefix at a wrap
  // are then ~0.37 of full scale against a loop whose own step is ~0.0003 - a click two orders of magnitude above
  // the waveform. The entry from the prefix into the loop is a real step in the source and happens once, in both
  // decodes, so the measurement starts after the first pass (sample 500).
  for (std::size_t i = 0; i < sample.pcm.size(); ++i) {
    if (i < 220) {
      sample.pcm[i] = 12000;
    } else {
      const double phase = 2.0 * 3.14159265358979323846 * static_cast<double>(i - 220) / 221.0;
      sample.pcm[i] = static_cast<std::int16_t>(std::sin(phase) * 300.0);
    }
  }
  sample.looped = true;
  sample.loopStartSamples = 220;
  sample.loopEndSamples = 441;
  sample.sourceRateHz = 44100.0;
  sample.rootKey = 60;
  // A FRACTIONAL PITCH IS REQUIRED: at an exact ratio of 1 every phase is 0, the gaussian's outer taps have zero
  // weight, and the tap choice this section tests cannot show. 59.5 gives a 1.029 step.
  sample.rootKeyFull = 59.5;
  bank->samples.push_back(std::move(sample));

  const play::HubSchedule schedule = buildReleaseFixture(0.5);
  play::N64RendererConfig config;
  config.sampleRate = 44100;
  config.maxVoices = 4;
  config.material = bank;
  config.reverbSendGain = 0.0f;
  play::N64Renderer renderer(config);
  std::string error;
  check(renderer.configureFromPlan(schedule, &error), "10: the loop-kernel fixture plan configures");
  constexpr std::size_t kBlock = 16;
  constexpr std::size_t kFrames = 22050;  // 0.5 s: the note is held 0.5 s
  std::vector<double> mono;
  mono.reserve(kFrames);
  std::vector<float> left(kBlock, 0.0f);
  std::vector<float> right(kBlock, 0.0f);
  for (std::size_t rendered = 0; rendered < kFrames; rendered += kBlock) {
    std::fill(left.begin(), left.end(), 0.0f);
    std::fill(right.begin(), right.end(), 0.0f);
    renderer.render(left.data(), right.data(), kBlock);
    for (std::size_t i = 0; i < kBlock && mono.size() < kFrames; ++i) {
      mono.push_back(static_cast<double>(left[i]));
    }
  }
  // THE LOOP PHASE ONLY: from sample 500 the voice is inside the loop and every wrap is a wrap.
  constexpr std::size_t kSkip = 500;
  std::vector<double> steps;
  steps.reserve(mono.size() - kSkip);
  for (std::size_t i = kSkip + 1; i < mono.size(); ++i) steps.push_back(std::fabs(mono[i] - mono[i - 1]));
  std::vector<double> sorted = steps;
  std::sort(sorted.begin(), sorted.end());
  const double median = sorted.empty() ? 0.0 : sorted[sorted.size() / 2];
  const double worst = sorted.empty() ? 0.0 : sorted.back();
  // The loop's own step is ~300*2*pi/221/32768 = 0.00026 of full scale; a prefix tap at a wrap contributes
  // ~0.37 * the kernel's outer weight. The bound sits between them.
  const double bound = std::max(0.002, median * 8.0);
  check(worst < bound,
        "10: no click at the loop wrap (worst step " + std::to_string(worst) + ", bound " + std::to_string(bound) +
            ", median " + std::to_string(median) + ")");
}

void runN64PriorityAndPoolSection() {
  std::printf("== [11] fixture-free: Conker CC16 priority stealing & 44-voice pool ==\n");
  auto bank = buildReleaseMaterial();
  // Part A: 2-voice pool with 3 tracks testing priority drop and priority steal.
  {
    play::HubSchedule schedule;
    schedule.ticksPerQuarter = 48;
    schedule.lengthTicks = 192;
    schedule.tempoMap.push_back(hub::HubTempoPoint{0, 120.0});
    const auto addTrack = [&](int id, int startTick, int durTicks) {
      play::ScheduleTrack track;
      track.id = id;
      track.endTick = 192;
      play::ScheduleNote note;
      note.track = id;
      note.startTick = startTick;
      note.durationTicks = durTicks;
      note.pitch = 60.0;
      note.velocity = 1.0;
      note.program = 0;
      note.instrumentId = "psx:smp:0";
      track.notes.push_back(note);
      hub::HubAdsrLane lane;
      lane.tick = 0;
      lane.attackSeconds = 0.0001;
      lane.decaySeconds = 0.0;
      lane.sustainLevel = 1.0;
      lane.releaseSeconds = 0.5;
      track.envelopes.push_back(lane);
      schedule.tracks.push_back(std::move(track));
    };
    addTrack(0, 0, 144);
    addTrack(1, 0, 144);
    addTrack(2, 24, 24);
    {
      play::ScheduleNote note;
      note.track = 2;
      note.startTick = 72;
      note.durationTicks = 48;
      note.pitch = 60.0;
      note.velocity = 1.0;
      note.program = 0;
      note.instrumentId = "psx:smp:0";
      schedule.tracks.back().notes.push_back(note);
    }
    hub::HubInstrument inst;
    inst.id = "psx:smp:0";
    inst.regions.push_back(hub::HubRegion{0, 127, "psx:smp:0"});
    schedule.instruments.push_back(std::move(inst));
    hub::HubSample sample;
    sample.id = "psx:smp:0";
    sample.encoding = "pcm_s16";
    schedule.samples.push_back(std::move(sample));

    play::N64RendererConfig config;
    config.sampleRate = 44100;
    config.maxVoices = 2;
    config.material = bank;
    config.reverbSendGain = 0.0f;
    config.priorityMoves = {
        {0, 0, 20},
        {0, 1, 10},
        {0, 2, 5},
        {60, 2, 30},
    };
    play::N64Renderer renderer(config);
    std::string error;
    check(renderer.configureFromPlan(schedule, &error),
          "11: priority stealing fixture plan configures: " + error);

    constexpr std::size_t kBlock = 16;
    std::vector<float> left(kBlock, 0.0f);
    std::vector<float> right(kBlock, 0.0f);
    const std::uint64_t tick48 = renderer.frameAtTick(48);
    std::uint64_t rendered = 0;
    while (rendered < tick48) {
      renderer.render(left.data(), right.data(), kBlock);
      rendered += kBlock;
    }
    const int t0 = renderer.voiceView(0).track;
    const int t1 = renderer.voiceView(1).track;
    check((t0 == 0 && t1 == 1) || (t0 == 1 && t1 == 0),
          "11: lower-priority track 2 (prio 5) is dropped rather than stealing tracks 0/1 (prio 20/10)");
    checkEq(static_cast<long long>(renderer.status().notesStolen), 1,
            "11: dropped low-priority note increments notesStolen once");

    const std::uint64_t tick96 = renderer.frameAtTick(96);
    while (rendered < tick96) {
      renderer.render(left.data(), right.data(), kBlock);
      rendered += kBlock;
    }
    const int a0 = renderer.voiceView(0).track;
    const int a1 = renderer.voiceView(1).track;
    check((a0 == 0 && a1 == 2) || (a0 == 2 && a1 == 0),
          "11: raised-priority track 2 (prio 30) steals lowest-priority track 1 (prio 10) and keeps track 0 (prio 20)");
  }

  // Part B: 44-voice Conker pool sounds 25 simultaneous tracks (>16) with zero steals.
  {
    play::HubSchedule schedule;
    schedule.ticksPerQuarter = 48;
    schedule.lengthTicks = 96;
    schedule.tempoMap.push_back(hub::HubTempoPoint{0, 120.0});
    for (int id = 0; id < 25; ++id) {
      play::ScheduleTrack track;
      track.id = id;
      track.endTick = 96;
      play::ScheduleNote note;
      note.track = id;
      note.startTick = 0;
      note.durationTicks = 48;
      note.pitch = 60.0;
      note.velocity = 1.0;
      note.program = 0;
      note.instrumentId = "psx:smp:0";
      track.notes.push_back(note);
      hub::HubAdsrLane lane;
      lane.tick = 0;
      lane.attackSeconds = 0.0001;
      lane.sustainLevel = 1.0;
      lane.releaseSeconds = 0.5;
      track.envelopes.push_back(lane);
      schedule.tracks.push_back(std::move(track));
    }
    hub::HubInstrument inst;
    inst.id = "psx:smp:0";
    inst.regions.push_back(hub::HubRegion{0, 127, "psx:smp:0"});
    schedule.instruments.push_back(std::move(inst));
    hub::HubSample sample;
    sample.id = "psx:smp:0";
    sample.encoding = "pcm_s16";
    schedule.samples.push_back(std::move(sample));

    play::N64RendererConfig config;
    config.sampleRate = 44100;
    config.maxVoices = 44;
    config.material = bank;
    config.reverbSendGain = 0.0f;
    play::N64Renderer renderer(config);
    std::string error;
    check(renderer.configureFromPlan(schedule, &error),
          "11: 44-voice Conker pool plan configures: " + error);
    std::vector<float> left(256, 0.0f);
    std::vector<float> right(256, 0.0f);
    renderer.render(left.data(), right.data(), 256);
    checkEq(static_cast<long long>(renderer.voiceCapacity()), 44, "11: voiceCapacity reports 44");
    checkEq(static_cast<long long>(renderer.soundingVoiceCount()), 25,
            "11: 25 simultaneous tracks sound simultaneously without stealing");
    checkEq(static_cast<long long>(renderer.status().notesStolen), 0, "11: 0 notes stolen in 44-voice pool");
    bool slotsPast16Active = true;
    for (std::size_t v = 16; v < 25; ++v) {
      if (!renderer.voiceView(v).active) slotsPast16Active = false;
    }
    check(slotsPast16Active, "11: voiceView slots 16..24 are active beyond the old 16-voice meter ceiling");
  }
}

// ---- [12] THE SAME-CHANNEL RELEASE TAIL (fixture-free) -----------------------------------------------
//
// THE USER'S 2026-12-18 REPORT: "For the N64 driver, I'm hearing some clicks, when notes get cut off ... if the
// notes in the channels are cutting it off (I believe we need to have the release ADSR playing for N64 to avoid
// clicks".  On the N64 the note pool keeps a keyed-off note sounding its release while the next note on the same
// channel allocates another note (docs/190 §190.1).  This engine's `startNote` looked up the track's PREFERRED
// voice slot first and accepted it when it was in the Release stage, then overwrote it - so the next note on the
// channel cut the previous note's release at whatever level it had reached (a step = a click) even with 23 free
// voices.  `buildReleaseFixture`'s note ends at tick 12; the second note starts at tick 24, inside that release.
// The check reads the LIVE voice table: two voices must be sounding (the release tail + the new note), the tail's
// envelope must still be mid-release, and no voice may be stolen.  With the preferred-slot reclaim the engine
// reports ONE sounding voice and the release envelope has been reset into the new note's attack, so this fails.
void runN64ReleaseTailSection() {
  std::printf("== [12] fixture-free: a same-channel next note keeps the previous release tail ==\n");
  play::HubSchedule schedule;
  schedule.ticksPerQuarter = 48;
  schedule.lengthTicks = 96;
  schedule.tempoMap.push_back(hub::HubTempoPoint{0, 120.0});
  play::ScheduleTrack track;
  track.id = 0;
  track.endTick = 96;
  const auto addNote = [&track](std::int32_t startTick, std::int32_t durationTicks, double pitch) {
    play::ScheduleNote note;
    note.track = 0;
    note.startTick = startTick;
    note.durationTicks = durationTicks;
    note.pitch = pitch;
    note.velocity = 1.0;
    note.program = 0;
    note.instrumentId = "psx:smp:0";
    track.notes.push_back(note);
  };
  addNote(0, 12, 60.0);   // 0.125 s: key-off at tick 12
  addNote(24, 12, 64.0);  // 0.250 s: starts while the first note's 0.5 s release is still sounding
  hub::HubAdsrLane lane;
  lane.tick = 0;
  lane.attackSeconds = 0.0001;
  lane.decaySeconds = 0.0;
  lane.sustainLevel = 1.0;
  lane.releaseSeconds = 0.5;
  track.envelopes.push_back(lane);
  schedule.tracks.push_back(std::move(track));
  hub::HubInstrument instrument;
  instrument.id = "psx:smp:0";
  hub::HubRegion region;
  region.lowKey = 0;
  region.highKey = 127;
  region.sample = "psx:smp:0";
  instrument.regions.push_back(region);
  schedule.instruments.push_back(std::move(instrument));
  hub::HubSample sample;
  sample.id = "psx:smp:0";
  sample.encoding = "pcm_s16";
  sample.sampleRate = 44100;
  schedule.samples.push_back(std::move(sample));

  play::N64RendererConfig config;
  config.sampleRate = 44100;
  config.maxVoices = 24;  // OoT/MM's note pool: plenty of free voices for the release tail
  config.material = buildReleaseMaterial();
  config.reverbSendGain = 0.0f;
  play::N64Renderer renderer(config);
  std::string error;
  check(renderer.configureFromPlan(schedule, &error),
        "12: the same-channel fixture plan configures: " + error);
  const std::uint64_t tick24 = renderer.frameAtTick(24);
  const std::uint64_t probeFrame = tick24 + 882;  // 20 ms after the second note starts
  constexpr std::size_t kBlock = 16;
  std::vector<float> left(kBlock, 0.0f);
  std::vector<float> right(kBlock, 0.0f);
  std::uint64_t rendered = 0;
  while (rendered + kBlock <= probeFrame) {
    std::fill(left.begin(), left.end(), 0.0f);
    std::fill(right.begin(), right.end(), 0.0f);
    renderer.render(left.data(), right.data(), kBlock);
    rendered += kBlock;
  }
  std::printf("  release tail: at %.3f s sounding voices %zu (stolen %zu), slot0 env %.3f\n",
              static_cast<double>(rendered) / 44100.0, renderer.soundingVoiceCount(),
              renderer.status().notesStolen, renderer.voiceView(0).envelope);
  checkEq(static_cast<long long>(renderer.soundingVoiceCount()), 2,
          "12: the new note allocates a second voice instead of overwriting the release tail");
  checkEq(static_cast<long long>(renderer.status().notesStolen), 0,
          "12: no voice is stolen: the pool had free voices");
  check(renderer.voiceView(0).active && renderer.voiceView(0).envelope > 0.2 &&
            renderer.voiceView(0).envelope < 0.99,
        "12: the keyed-off voice is still mid-release (envelope " +
            std::to_string(renderer.voiceView(0).envelope) + ")");
}

void runN64PitchAndReverbSection() {
  std::printf("== [9] fixture-free: N64 pitch accuracy, high-key headroom, and reverb sends ==\n");
  constexpr double kPi = 3.14159265358979323846;
  auto makeSineBank = [&](double rootKeyFull) {
    auto bank = std::make_shared<n64::N64NativeBank>();
    n64::N64NativeSample sample;
    sample.pcm.resize(100);
    for (std::size_t i = 0; i < sample.pcm.size(); ++i) {
      sample.pcm[i] = static_cast<std::int16_t>(
          std::sin(2.0 * kPi * static_cast<double>(i) / 100.0) * 16000.0);
    }
    sample.looped = true;
    sample.loopStartSamples = 0;
    sample.loopEndSamples = 100;
    sample.sourceRateHz = 44100.0;  // 441.0 Hz fundamental at rootKeyFull
    sample.rootKey = static_cast<int>(std::lround(rootKeyFull));
    sample.rootKeyFull = rootKeyFull;
    bank->samples.push_back(std::move(sample));
    return bank;
  };
  auto estimateZeroCrossingHz = [](const std::vector<float>& mono, unsigned rate) {
    std::size_t crossings = 0;
    const std::size_t start = std::min<std::size_t>(mono.size() / 10, 512);
    for (std::size_t i = start + 1; i < mono.size(); ++i) {
      if (mono[i - 1] <= 0.0f && mono[i] > 0.0f) ++crossings;
    }
    const double durSec = static_cast<double>(mono.size() - start) / static_cast<double>(rate);
    return durSec > 0.0 ? static_cast<double>(crossings) / durSec : 0.0;
  };
  auto makeEvent = [](Category cat, std::uint8_t op, std::int32_t tick, std::int32_t dur,
                      std::int32_t key, std::int32_t operand) {
    Event ev;
    ev.category = cat;
    ev.opcode = op;
    ev.tick = tick;
    ev.duration = dur;
    ev.key = key;
    ev.operand = operand;
    return ev;
  };
  auto renderSingleKey = [&](const std::shared_ptr<const n64::N64NativeBank>& bank, int key) {
    Sequence seq;
    seq.ppqn = 48;
    Track tr;
    tr.events.push_back(makeEvent(Category::Control, 0xA1, 0, 0, -1, 0));
    tr.events.push_back(makeEvent(Category::Note, 0x00, 0, 96, key, 0));
    tr.endTick = 96;
    seq.tracks.push_back(std::move(tr));
    play::AkaoBank akaoBank;
    akseq::play::AkaoArticulation art;
    art.unityKey = 60;
    art.fineTuneCents = 0;
    akaoBank.articulations.push_back(art);
    hub::PsxProjectionOptions projOpts;
    projOpts.sourceDriver = "n64";
    const auto proj = hub::projectPsxSequence(seq, &akaoBank, projOpts);
    const play::HubSchedule plan = play::scheduleFromHub(proj.score);
    play::N64RendererConfig cfg;
    cfg.sampleRate = 48000;
    cfg.targetDriver = "n64";
    cfg.maxVoices = 8;
    cfg.reverbSendGain = 0.0f;
    cfg.material = bank;
    play::N64Renderer renderer(cfg);
    std::string err;
    check(renderer.configureFromPlan(plan, &err), "pitch: N64Renderer configures cleanly: " + err);
    const std::size_t frames = 9600;  // 0.2 s
    std::vector<float> left(frames, 0.0f);
    std::vector<float> right(frames, 0.0f);
    renderer.render(left.data(), right.data(), frames);
    return estimateZeroCrossingHz(left, cfg.sampleRate);
  };

  // 1) Fractional rootKeyFull tuneCents sign check: playing MIDI 69 when sample rootKeyFull = 69.25
  // must transpose DOWN (-25 cents from 441.0 Hz => ~434.7 Hz), never UP (+25 cents => ~447.4 Hz).
  const auto tunedBank = makeSineBank(69.25);
  const double tunedHz = renderSingleKey(tunedBank, 69);
  std::printf("  pitch: MIDI 69 against rootKeyFull=69.25 measured %.2f Hz (expected ~434.7 Hz)\n", tunedHz);
  check(tunedHz > 425.0 && tunedHz < 440.0,
        "pitch: rootKeyFull fractional offset transposes in the right direction (-25 ct)");

  // 2) High-key range (> +24 st above unity): PS1 SPU pitch registers cap at +24 st (4.0x); N64 must scale past.
  const auto c4Bank = makeSineBank(60.0);
  const double hz60 = renderSingleKey(c4Bank, 60);
  const double hz84 = renderSingleKey(c4Bank, 84);
  const double hz96 = renderSingleKey(c4Bank, 96);
  const double hz108 = renderSingleKey(c4Bank, 108);
  std::printf("  pitch ladder (root 60 @ 441 Hz): k60=%.1f Hz, k84=%.1f Hz, k96=%.1f Hz, k108=%.1f Hz\n",
              hz60, hz84, hz96, hz108);
  check(hz84 > hz60 * 3.8 && hz84 < hz60 * 4.2, "pitch: key 84 is +24 st (~4x key 60)");
  check(hz96 > hz84 * 1.8 && hz96 < hz84 * 2.2, "pitch: key 96 (+36 st) keeps scaling (~2x key 84, no PS1 cap)");
  check(hz108 > hz96 * 1.8 && hz108 < hz96 * 2.2, "pitch: key 108 (+48 st) keeps scaling (~2x key 96)");

  // 2b) Multi-semitone 0xC0 + 0xD8 pitch-bend carry during a held note (DK Rap Track 16 law):
  // Note starts at key 52 under 0xC0=-5 (sounding 47.0), then mid-note sweeps back up to 0xC0=0, 0xD8=0 (52.0).
  {
    Sequence bendSeq;
    bendSeq.ppqn = 48;
    Track tr;
    tr.events.push_back(makeEvent(Category::Control, 0xA1, 0, 0, -1, 0));
    Event c0Init = makeEvent(Category::Control, 0xC0, 0, 0, -1, 0);
    c0Init.operandBytes = 1;
    c0Init.raw[0] = static_cast<std::uint8_t>(static_cast<std::int8_t>(-5));
    c0Init.operand = c0Init.raw[0];
    tr.events.push_back(c0Init);
    Event note = makeEvent(Category::Note, 0x00, 0, 96, 52, 0);
    note.duration = 96;
    tr.events.push_back(note);
    Event c0End = makeEvent(Category::Control, 0xC0, 48, 0, -1, 0);
    c0End.operandBytes = 1;
    c0End.raw[0] = 0;
    c0End.operand = 0;
    tr.events.push_back(c0End);
    Event d8End = makeEvent(Category::Control, 0xD8, 48, 0, -1, 0);
    d8End.operandBytes = 1;
    d8End.raw[0] = 0;
    d8End.operand = 0;
    tr.events.push_back(d8End);
    tr.endTick = 96;
    bendSeq.tracks.push_back(std::move(tr));

    play::AkaoBank akaoBank;
    akseq::play::AkaoArticulation art;
    art.unityKey = 60;
    akaoBank.articulations.push_back(art);
    hub::PsxProjectionOptions projOpts;
    projOpts.sourceDriver = "n64";
    const auto proj = hub::projectPsxSequence(bendSeq, &akaoBank, projOpts);
    const play::HubSchedule plan = play::scheduleFromHub(proj.score);
    play::N64RendererConfig cfg;
    cfg.sampleRate = 48000;
    cfg.targetDriver = "n64";
    cfg.maxVoices = 8;
    cfg.reverbSendGain = 0.0f;
    cfg.material = c4Bank;
    play::N64Renderer renderer(cfg);
    std::string err;
    check(renderer.configureFromPlan(plan, &err), "pitch-bend: N64Renderer configures cleanly: " + err);
    const std::size_t frames = 48000;  // 1.0 s (tick 48 at 120 BPM = 0.5 s)
    std::vector<float> left(frames, 0.0f);
    std::vector<float> right(frames, 0.0f);
    renderer.render(left.data(), right.data(), frames);
    const double earlyHz = estimateZeroCrossingHz(
        std::vector<float>(left.begin(), left.begin() + 19200), cfg.sampleRate);
    const double lateHz = estimateZeroCrossingHz(
        std::vector<float>(left.begin() + 26400, left.begin() + 45600), cfg.sampleRate);
    const double ratio = earlyHz > 0.0 ? (lateHz / earlyHz) : 0.0;
    std::printf("  pitch-bend carry (-5->0 st): early=%.1f Hz, late=%.1f Hz (ratio %.3f, expected ~1.335)\n",
                earlyHz, lateHz, ratio);
    check(ratio > 1.28 && ratio < 1.39, "pitch-bend: held note bends up by +5 semitones on 0xC0 reset");
  }

  // 3) Per-channel reverb send & custom parameters: dry track must not leak into aux wet bus, while 0xC2+0xEA track does.
  auto makeReverbSeq = [&](bool sendOn) {
    Sequence seq;
    seq.ppqn = 48;
    Track tr;
    tr.events.push_back(makeEvent(Category::Control, 0xA1, 0, 0, -1, 0));
    if (sendOn) {
      tr.events.push_back(makeEvent(Category::Control, 0xC2, 0, 0, -1, 0));
      tr.events.push_back(makeEvent(Category::Control, 0xEA, 0, 0, -1, 0x60));
    } else {
      tr.events.push_back(makeEvent(Category::Control, 0xC3, 0, 0, -1, 0));
    }
    tr.events.push_back(makeEvent(Category::Note, 0x00, 0, 12, 60, 0));
    tr.endTick = 12;
    seq.tracks.push_back(std::move(tr));
    return seq;
  };
  auto tailDiffWithBypass = [&](bool sendOn) {
    const Sequence seq = makeReverbSeq(sendOn);
    play::AkaoBank akaoBank;
    akseq::play::AkaoArticulation art;
    art.unityKey = 60;
    akaoBank.articulations.push_back(art);
    hub::PsxProjectionOptions projOpts;
    projOpts.sourceDriver = "n64";
    const auto proj = hub::projectPsxSequence(seq, &akaoBank, projOpts);
    const play::HubSchedule plan = play::scheduleFromHub(proj.score);
    play::N64ReverbParameters custom;
    custom.system = play::N64ReverbSystem::Zelda64;
    custom.nativeSampleRate = 32000;
    custom.windowSamples = 256;
    custom.feedbackGain = 0.65f;
    custom.outputGain = 0.85f;
    auto runOnce = [&](bool bypassed) {
      play::N64RendererConfig cfg;
      cfg.sampleRate = 44100;
      cfg.targetDriver = "n64";
      cfg.maxVoices = 8;
      cfg.customReverbParameters = custom;
      cfg.reverbSendGain = 1.0f;
      cfg.material = c4Bank;
      play::N64Renderer r(cfg);
      std::string err;
      (void)r.configureFromPlan(plan, &err);
      r.setReverbBypassed(bypassed);
      std::vector<float> l(22050, 0.0f), ri(22050, 0.0f);
      r.render(l.data(), ri.data(), l.size());
      return l;
    };
    const auto wet = runOnce(false);
    const auto dry = runOnce(true);
    double maxDiff = 0.0;
    for (std::size_t i = 0; i < wet.size(); ++i) {
      maxDiff = std::max(maxDiff, std::abs(static_cast<double>(wet[i] - dry[i])));
    }
    return maxDiff;
  };
  const double dryTrackWetDiff = tailDiffWithBypass(false);
  const double sendTrackWetDiff = tailDiffWithBypass(true);
  std::printf("  reverb send isolation: zero-send diff=%.6f, 0xC2+0xEA(0x60) diff=%.6f\n",
              dryTrackWetDiff, sendTrackWetDiff);
  check(dryTrackWetDiff < 1e-6, "reverb: track with 0xC3 (no send) stays strictly dry");
  check(sendTrackWetDiff > 0.01, "reverb: track with 0xC2+0xEA routes wet signal into custom N64 reverb");
}

// ---- [4] the real SM64 fixture --------------------------------------------------------------------
// PINNED REGRESSION VALUES. Fixture identity: `Mario64N64/Super Mario 64 (USA).z64`, game code NSME,
// 8,388,608 bytes (the US retail build docs/165 section 2.2 measures). Measured 2026-11-09 by this gate:
// `play::Player` at 44100 Hz, 2.0 s, the transcoded N64 bank, default Player policy. A different
// game/version is NOT pinned — the section then only asserts the two sequences differ.
//
// RE-PINNED 2026-11-10 (Lead, N64 reverb round): the model-level fixes landed since the 2026-11-09 pin
// both change the rendered PCM, so both checksums moved and were re-measured on the same real US ROM
// (8,388,608 B, game code NSME v0, `play::Player` 44100 Hz, 2.0 s, transcoded bank, default policy):
//   * the 0xA1 program-change bake (`eb61f7d7`): the import now emits 16 A1 for sequence 1 and 716 for
//     sequence 2 (program map 17 entries), so notes no longer all sound the bank's program 0;
//   * the loop-plan fallback in the bank builder: every program use now resolves (seq 1: 35/35, seq 2:
//     82/82, 20 articulations / 20 samples, worst encoder SNR 19.82 dB; the 331-cent loop residual stays
//     folded into `fineTuneCents` by design, docs/167 §167.5.5/§167.5.6).
// The N64 reverb does NOT move these pins: this gate renders with the default PSX preset unit
// (PlayerOptions::useN64Reverb false), which is the byte-identical pre-reverb behaviour, and the reverb
// wiring has its own fixture-free section [6].
// Re-pinned 2026-11-10 (the 3:20AM audit, docs/173): the envelope fixes are audible by design - a
// silence-decay script's decay TIME is now fitted (the all-zero candidate table used to return the
// fastest shift), and near-silence long fades map to decreasing-sustain ramps - so the songs whose
// banks carry those envelopes render different PCM. SM64 seq 1: 0x335CF57CCCDDB20E -> below; seq 2:
// 0x905A144F1B664BE1 -> below.
// Re-pinned 2026-11-11 after N64 sample loop seam crossfade and synthetic wave pitch fixes:
// loop fallback (a) now passes looped=true to resamplePcm (eliminating 0-sample padding) and crossfades
// the tail seam into the loop start precursor, removing clicks across loop repeats.
// Re-pinned 2026-11-12 (round 3 memory-first ranking: the stored rate of every looped row changed; the tuning-dedupe fix stores one payload per sample and folds each TunedSample
// tuning into the articulation unity key, and the general-law planner is quality-first, so every stored rate and
// pitch fold changed; round 2 added the exact-zero-sustain fade ramp): the release-envelope fix (the PSX candidate release ladder is now fitted from the
// key-off LEVEL, so a half-level hold releases over the script's own time instead of half of it) and the
// general exact-loop rate law change every sustained row's tail and many looped samples' bytes.
constexpr std::uint64_t kUsRomSequence1Checksum = 0x7A4F53689EB765B4ull;  // blob 1, 2.0 s @ 44100
constexpr std::uint64_t kUsRomSequence2Checksum = 0x01F543630607B699ull;  // blob 2, 2.0 s @ 44100

// The OoT extracted census set's first MUSIC member (blob 3; blobs 0..2 are the `.prg` engine programs).
// ALSO re-pinned 2026-11-15 for the wrap gate: a loop plan that moves the loop start and makes the wrap worse is
// now refused (docs/200 §200.4), so the encoded bytes change for exactly those rows.
// Re-pinned 2026-11-14 for the loop-seam crossfade in the primary loop-planning rung (docs/200 §200.4): every
// planned looped row's last block is now blended into the pre-start samples, so the encoded PCM changes by
// design and the seam metric that motivates it reads 1.4-2.3x instead of 3.6-31.7x.
constexpr std::uint64_t kOotMusicChecksum = 0x4929548918380F2Dull;  // blob 3 'seq_3.aseq', 2.0 s @ 44100
// (was 0xD307BD56AF9B8A15 pre docs/173's envelope fixes; moved for the same reason as the SM64 pins)

struct SongRender {
  RenderStats stats;
  bool played = false;
};

int runRealSm64Section(const std::string& root) {
  std::printf("== [4] fixture-gated: locate, import and RENDER a real SM64 ROM ==\n");
  const std::filesystem::path romPath =
      std::filesystem::path(root) / "Mario64N64" / "Super Mario 64 (USA).z64";
  if (!std::filesystem::is_regular_file(romPath)) {
    std::printf("SKIP [4]: fixture missing: %s\n", romPath.string().c_str());
    return 3;
  }
  const std::vector<std::uint8_t> raw = readWholeFile(romPath);
  check(!raw.empty(), "sm64: the ROM file reads");
  if (raw.empty()) return 1;
  std::printf("  rom: %s, %llu byte(s)\n", romPath.string().c_str(),
              static_cast<unsigned long long>(raw.size()));

  const n64::N64RomProbe probe = n64::probeN64Rom(raw);
  check(probe.order != n64::N64RomOrder::Unknown, "sm64: the container probe identifies an N64 dump");
  if (probe.order == n64::N64RomOrder::Unknown) return 1;
  std::printf("  rom probe: game code \"%s\", title \"%s\", version %d, order %d\n",
              probe.gameCode.c_str(), probe.title.c_str(), static_cast<int>(probe.version),
              static_cast<int>(probe.order));
  const std::vector<std::uint8_t> normalised = n64::normaliseN64Rom(raw, probe.order);
  checkEq(static_cast<long long>(normalised.size()), static_cast<long long>(raw.size()),
          "sm64: normalisation preserves the image size");

  const n64::N64Sm64LocateOptions locateOptions;  // the measured US structural expectations
  std::string detail;
  n64::N64Sm64LocatedBlobs blobs;
  const akseq::base::Result<n64::N64SetImage> located =
      n64::locateSm64Set(normalised, locateOptions, &detail, &blobs);
  check(located.ok(), "sm64: the structural locator completes a set");
  if (!located.ok()) {
    std::printf("  (locator refused: %s: %s)\n", akseq::base::codeName(located.error.code),
                located.error.detail.c_str());
    return 1;
  }
  std::printf("  located: ctl=0x%X+%u tbl=0x%X+%u sequences=0x%X+%u bank_sets=0x%X+%u\n",
              static_cast<unsigned>(blobs.ctlOffset), static_cast<unsigned>(blobs.ctlSize),
              static_cast<unsigned>(blobs.tblOffset), static_cast<unsigned>(blobs.tblSize),
              static_cast<unsigned>(blobs.sequenceTableOffset),
              static_cast<unsigned>(blobs.sequenceTableSize),
              static_cast<unsigned>(blobs.bankSetsOffset),
              static_cast<unsigned>(blobs.bankSetsSize));
  std::printf("  located counts: banks=%d sequences=%d bank-set assignments=%d contiguous=%d score=%d\n",
              blobs.bankCount, blobs.sequenceCount, blobs.bankSetAssignments,
              blobs.contiguousChain ? 1 : 0, blobs.score);
  std::printf("  locator note: %s\n", detail.c_str());
  checkEq(static_cast<long long>(located.value.blobCount(n64::N64BlobKind::Sequence)),
          static_cast<long long>(blobs.sequenceCount),
          "sm64: the set carries one Sequence blob per located sequence");

  // The US build's structural counts (docs/165 section 2.3: 38 ctl / 38 tbl / 35 sequences / 46
  // assignments). These are version data, not offsets, so they are pinned only for the identity the
  // fixture declares.
  const bool usFixture = probe.gameCode == "NSME" && raw.size() == 8388608u;
  if (usFixture) {
    checkEq(blobs.bankCount, 38, "sm64: the US build's 38 .ctl/.tbl bank records");
    checkEq(blobs.sequenceCount, 35, "sm64: the US build's 35 gMusicData sequences");
    checkEq(blobs.bankSetAssignments, 46, "sm64: the US build's 46 gBankSetsData assignments");
    check(blobs.contiguousChain, "sm64: the measured US chain is contiguous");
  } else {
    check(blobs.bankCount > 0 && blobs.sequenceCount > 0,
          "sm64: a non-US-build fixture still locates a non-empty bank/sequence set (not pinned)");
  }

  const auto importAndRender = [&located](int sequenceIndex, const std::string& label) {
    SongRender answer;
    n64::N64ImportOptions importOptions;
    importOptions.sequenceIndex = sequenceIndex;
    const akseq::base::Result<n64::N64Import> imported =
        n64::importN64Set(located.value, importOptions);
    check(imported.ok(), "sm64 " + label + ": importN64Set completes: " +
                            (imported.ok() ? std::string("ok") : imported.error.detail));
    if (!imported.ok()) return answer;
    const n64::N64Import& result = imported.value;
    const int notes = countNotes(result.sequence);
    std::printf("  import [%s]: sequence %d, %zu track(s), %d note(s), hasBank=%d, bankLabel=\"%s\"\n",
                label.c_str(), sequenceIndex, result.sequence.tracks.size(), notes,
                result.hasBank ? 1 : 0, result.bankLabel.c_str());
    std::printf("  import [%s]: records=%d uses=%d resolved=%d unresolved=%d articulations=%d samples=%d "
                "encodedBytes=%d snr=%.2f dB loopCents=%d fitsAram=%d\n",
                label.c_str(), result.stats.bankRecords, result.stats.bankUses,
                result.stats.bankUsesResolved, result.stats.bankUsesUnresolved,
                result.stats.bankArticulations, result.stats.bankSamples,
                result.stats.bankEncodedSampleBytes, result.stats.bankWorstSnrDb,
                result.stats.bankWorstLoopCents, result.stats.bankFitsAram ? 1 : 0);
    // The bank build's own gaps: printed, not asserted past `hasBank`, because how many of the song's
    // program uses resolve is an N2 transcode fact (the first unresolved reason is the useful one).
    int programChanges = 0;
    int unresolvedLines = 0;
    std::string firstUnresolved;
    for (const Track& track : result.sequence.tracks) {
      for (const Event& event : track.events) {
        if (event.opcode == 0xA1) ++programChanges;
      }
    }
    for (const std::string& line : result.stats.diagnostics) {
      if (line.rfind("bank: unresolved:", 0) != 0) continue;
      if (unresolvedLines == 0) firstUnresolved = line;
      ++unresolvedLines;
    }
    std::printf("  import [%s]: program-change events in the model = %d; unresolved-use report lines = %d\n",
                label.c_str(), programChanges, unresolvedLines);
    if (!firstUnresolved.empty()) {
      std::printf("  import [%s]: first unresolved reason: %s\n", label.c_str(),
                  firstUnresolved.c_str());
    }
    std::printf("  import [%s]: decode: %d command(s), %d note(s), %d unknown command(s); "
                "versionText=\"%s\"\n",
                label.c_str(), result.stats.decode.commands, result.stats.decode.notes,
                result.stats.decode.unknownCommands, result.versionText.c_str());
    check(result.hasBank, "sm64 " + label + ": hasBank == true (the transcoded bank exists)");
    check(!result.bank.empty(), "sm64 " + label + ": the transcoded bank is non-empty");
    check(static_cast<int>(result.bank.articulations.size()) == result.stats.bankArticulations,
          "sm64 " + label + ": the articulation count matches the import's own tally");
    check(notes > 0, "sm64 " + label + ": the canonical model carries notes");

    play::PlayerOptions playerOptions;
    playerOptions.sampleRate = 44100;  // the Player's own rate; the render contract uses it
    playerOptions.bank = std::make_shared<const play::AkaoBank>(result.bank);
    answer.stats = renderModel(result.sequence, playerOptions, 2.0, label);
    checkEq(static_cast<long long>(answer.stats.samples), static_cast<long long>(2) * 44100 * 2,
            "sm64 " + label + ": the render wrote 2.0 s of interleaved stereo frames");
    check(answer.stats.peakDbfs > kPeakFloorDbfs,
          "sm64 " + label + ": AUDIBLE - peak above -40 dBFS (got " +
              std::to_string(answer.stats.peakDbfs) + " dBFS)");
    check(answer.stats.rmsDbfs > kRmsFloorDbfs,
          "sm64 " + label + ": AUDIBLE - RMS above -60 dBFS (got " +
              std::to_string(answer.stats.rmsDbfs) + " dBFS)");
    // THE BANK IS ACTUALLY WHAT SOUNDS: the same model through the Player's preview-bank fallback must
    // produce DIFFERENT PCM. Without this, a render that silently fell back to the preview bank would still
    // pass the non-silence floor and "the N64 bank is audible" would be untested.
    play::PlayerOptions previewOptions = playerOptions;
    previewOptions.bank.reset();
    const RenderStats preview =
        renderModel(result.sequence, previewOptions, 2.0, label + " preview-bank fallback");
    check(answer.stats.checksum != preview.checksum,
          "sm64 " + label + ": the PCM comes from the transcoded N64 bank, not the preview bank");
    answer.played = result.hasBank && answer.stats.peakDbfs > kPeakFloorDbfs;
    return answer;
  };

  const SongRender first = importAndRender(1, "sequence 1");
  if (!first.played) return 1;
  const SongRender second = importAndRender(2, "sequence 2");
  if (!second.played) return 1;

  check(first.stats.checksum != second.stats.checksum,
        "sm64: sequence 2 renders different PCM from sequence 1, so song selection matters");
  if (usFixture) {
    char expected[64] = {};
    std::snprintf(expected, sizeof(expected), "0x%016llX",
                  static_cast<unsigned long long>(kUsRomSequence1Checksum));
    char actual[64] = {};
    std::snprintf(actual, sizeof(actual), "0x%016llX",
                  static_cast<unsigned long long>(first.stats.checksum));
    check(first.stats.checksum == kUsRomSequence1Checksum,
          "sm64: sequence 1's PCM checksum equals the pinned US-build regression value " +
              std::string(expected) + " (got " + actual + ")");
    std::snprintf(expected, sizeof(expected), "0x%016llX",
                  static_cast<unsigned long long>(kUsRomSequence2Checksum));
    char actual2[64] = {};
    std::snprintf(actual2, sizeof(actual2), "0x%016llX",
                  static_cast<unsigned long long>(second.stats.checksum));
    check(second.stats.checksum == kUsRomSequence2Checksum,
          "sm64: sequence 2's PCM checksum equals the pinned US-build regression value " +
              std::string(expected) + " (got " + actual2 + ")");
  } else {
    std::printf("  (fixture is not the measured US build: checksums printed, not pinned)\n");
  }

  // THE FALSIFICATION HALF on the real fixture path: the same measurement routine over a sequence with no
  // notes must be silent and fail the floor the two songs above passed.
  play::PlayerOptions silentOptions;
  silentOptions.sampleRate = 44100;
  silentOptions.bank = std::make_shared<const play::AkaoBank>(play::AkaoBank{});
  const RenderStats silent =
      renderModel(Sequence{}, silentOptions, 0.5, "empty sequence (falsification)");
  check(!(silent.peakDbfs > kPeakFloorDbfs),
        "sm64 falsification: an empty sequence fails the same peak floor the real songs passed");
  check(!(silent.rmsDbfs > kRmsFloorDbfs),
        "sm64 falsification: an empty sequence fails the same RMS floor the real songs passed");
  return 0;
}

// ---- [5] the extracted OoT set --------------------------------------------------------------------
int runOotSection(const std::string& root) {
  std::printf("== [5] fixture-gated: the extracted OoT set imports (model real, bank named absent) ==\n");
  const std::filesystem::path setDirectory =
      std::filesystem::path(root) / "scratch" / "n64" / "work" / "census" / "oot";
  if (!std::filesystem::is_directory(setDirectory)) {
    std::printf("SKIP [5]: extracted OoT set missing: %s\n", setDirectory.string().c_str());
    return 3;
  }
  std::string detail;
  const akseq::base::Result<n64::N64SetImage> built =
      n64::buildSetFromExtractedFiles(setDirectory, n64::MmlAbiId::Unknown, &detail);
  check(built.ok(), "oot: buildSetFromExtractedFiles recognises the extracted layout");
  if (!built.ok()) {
    std::printf("  (loader refused: %s: %s)\n", akseq::base::codeName(built.error.code),
                built.error.detail.c_str());
    return 1;
  }
  std::printf("  set loader note: %s\n", detail.c_str());
  std::printf("  set: abiHint=%d, %zu blob(s)\n", static_cast<int>(built.value.abiHint),
              built.value.blobs.size());

  // WHICH BLOB IS A MUSIC SEQUENCE. The extracted loader orders Sequence blobs by numeric id, and in THIS
  // extraction ids 0..2 are the engine's `.prg` program blobs (the docs call id 0 the dyntbl program): all
  // three decode to 0 notes. The gate therefore scans from id 1 upward for the first blob whose canonical
  // model carries notes and pins what this extraction actually contains, rather than inventing an index.
  int selectedIndex = -1;
  std::optional<n64::N64Import> chosen;
  for (int probeIndex = 1; probeIndex <= 8 && !chosen.has_value(); ++probeIndex) {
    n64::N64ImportOptions probeOptions;
    probeOptions.sequenceIndex = probeIndex;
    akseq::base::Result<n64::N64Import> probeImport = n64::importN64Set(built.value, probeOptions);
    if (!probeImport.ok()) {
      std::printf("  oot sequence probe[%d]: refused %s\n", probeIndex,
                  akseq::base::codeName(probeImport.error.code));
      continue;
    }
    const int probeNotes = countNotes(probeImport.value.sequence);
    std::printf("  oot sequence probe[%d]: %zu track(s), %d note(s), %d command(s)\n", probeIndex,
                probeImport.value.sequence.tracks.size(), probeNotes,
                probeImport.value.stats.decode.commands);
    if (probeNotes > 0) {
      selectedIndex = probeIndex;
      chosen = std::move(probeImport.value);
    }
  }
  check(chosen.has_value(), "oot: the extraction contains a music sequence with notes");
  if (!chosen.has_value()) return 1;
  checkEq(selectedIndex, 3,
          "oot: the first music sequence is blob 3 (blobs 0..2 are the .prg program blobs in this "
          "extraction)");
  const n64::N64Import& result = *chosen;
  const int notes = countNotes(result.sequence);
  std::printf("  oot import: %zu track(s), %d note(s), hasBank=%d, bankLabel=\"%s\"\n",
              result.sequence.tracks.size(), notes, result.hasBank ? 1 : 0,
              result.bankLabel.c_str());
  std::printf("  oot import: abi=%d, zeldaFonts=%d, zeldaSamplesResolved=%d, zeldaSamplesRefused=%d, "
              "decode: %d command(s)/%d note(s)\n",
              static_cast<int>(result.abi), result.stats.zeldaFonts, result.stats.zeldaSamplesResolved,
              result.stats.zeldaSamplesRefused, result.stats.decode.commands, result.stats.decode.notes);
  check(!result.sequence.tracks.empty(), "oot: the model is real (tracks > 0)");
  check(notes > 0, "oot: the model is real (notes > 0)");

  // The chosen blob must be a MUSIC member, not one of the `.prg` engine program blobs: the import's own
  // `sequence: blob <i> ['<name>']` report line names it.
  {
    std::string sequenceLine;
    for (const std::string& line : result.stats.diagnostics) {
      if (line.rfind("sequence: blob ", 0) == 0) {
        sequenceLine = line;
        break;
      }
    }
    std::printf("  oot chosen member: %s\n", sequenceLine.c_str());
    check(!sequenceLine.empty(), "oot: the report names the sequence blob it imported");
    check(sequenceLine.find(".prg") == std::string::npos,
          "oot: the chosen member is a music sequence, not a .prg engine program blob");
  }

  if (result.hasBank) {
    // THE ZELDA64 BANK BUILT (the wiring landed 2026-11-09): the audible claim is available for OoT too.
    std::printf("  oot bank: BUILT - %zu articulation(s), %zu sample byte(s), label=\"%s\"\n",
                result.bank.articulations.size(), result.bank.samples.size(),
                result.bankLabel.c_str());
    check(!result.bank.empty(), "oot: the built Zelda64 bank is non-empty");
    check(static_cast<int>(result.bank.articulations.size()) > 0,
          "oot: the built bank carries articulations");
    check(static_cast<int>(result.bank.articulations.size()) == result.stats.bankArticulations,
          "oot: the articulation count matches the import's own tally");

    play::PlayerOptions playerOptions;
    playerOptions.sampleRate = 44100;
    playerOptions.bank = std::make_shared<const play::AkaoBank>(result.bank);
    const RenderStats rendered = renderModel(result.sequence, playerOptions, 2.0, "oot sequence 3");
    checkEq(static_cast<long long>(rendered.samples), static_cast<long long>(2) * 44100 * 2,
            "oot: the render wrote 2.0 s of interleaved stereo frames");
    check(rendered.peakDbfs > kPeakFloorDbfs,
          "oot: AUDIBLE - peak above -40 dBFS (got " + std::to_string(rendered.peakDbfs) + " dBFS)");
    check(rendered.rmsDbfs > kRmsFloorDbfs,
          "oot: AUDIBLE - RMS above -60 dBFS (got " + std::to_string(rendered.rmsDbfs) + " dBFS)");
    play::PlayerOptions previewOptions = playerOptions;
    previewOptions.bank.reset();
    const RenderStats preview =
        renderModel(result.sequence, previewOptions, 2.0, "oot sequence 3 preview-bank fallback");
    check(rendered.checksum != preview.checksum,
          "oot: the PCM comes from the built Zelda64 bank, not the preview bank");
    if (kOotMusicChecksum != 0) {
      char expected[64] = {};
      std::snprintf(expected, sizeof(expected), "0x%016llX",
                    static_cast<unsigned long long>(kOotMusicChecksum));
      char actual[64] = {};
      std::snprintf(actual, sizeof(actual), "0x%016llX",
                    static_cast<unsigned long long>(rendered.checksum));
      check(rendered.checksum == kOotMusicChecksum,
            "oot: the PCM checksum equals the pinned extracted-census regression value " +
                std::string(expected) + " (got " + actual + ")");
    } else {
      std::printf("  oot: PIN ME - the Zelda64 bank built for the first time with this gate; pin the "
                  "checksum 0x%016llX above as kOotMusicChecksum and until then this branch checks only "
                  "that the render is real and audible.\n",
                  static_cast<unsigned long long>(rendered.checksum));
    }
  } else {
    // THE BANK STILL DEGRADES. The honest claim is "model real, bank named as absent": the model is
    // complete, the bank is absent, and the report says exactly why. The reason's CONTRACT wording is
    // pinned; the cause TAIL is printed rather than pinned byte-for-byte ON PURPOSE: N2's Zelda64 bank
    // wiring landed in this same round and its refusal wording is still moving (measured between two of
    // this gate's runs: "... transcode path is not built yet - UnsupportedValue: buildZelda64Bank ...",
    // then "... whole-set parse refused - CorruptHeader: ..."), so a byte-exact pin would make the suite
    // red for a teammate's in-flight core work instead of for this gate's subject.
    check(result.bank.empty(), "oot: no articulations are invented for the absent Zelda64 bank");
    check(result.bankLabel.find("EMPTY") != std::string::npos,
          "oot: bankLabel says the bank is empty");
    std::string degradedLine;
    for (const std::string& line : result.stats.diagnostics) {
      if (line.rfind("bank: EMPTY (degraded:", 0) == 0) {
        degradedLine = line;
        break;
      }
    }
    std::printf("  oot degraded bank line: %s\n", degradedLine.c_str());
    check(!degradedLine.empty(), "oot: the report carries the by-name degraded bank reason");
    check(degradedLine.rfind("bank: EMPTY (degraded: the Zelda64 ", 0) == 0,
          "oot: the degraded reason is the Zelda64 bank, named on a bank: EMPTY line");
    check(degradedLine.find("the sequence's canonical model is complete and imported") !=
              std::string::npos,
          "oot: the degraded reason states the model is complete and imported, not half-imported");
    check(degradedLine.find("buildZelda64Bank") != std::string::npos ||
              degradedLine.find("CorruptHeader") != std::string::npos ||
              degradedLine.find("UnsupportedValue") != std::string::npos,
          "oot: the degraded reason carries the named refusal (its own code or builder)");

    // THE RENDER IS NOT USED AS PROOF IN THIS BRANCH, and the reason is named: an empty bank makes the
    // Player fall back to its own synthetic preview waveforms (player.cpp:2405), so a non-silent render
    // would measure the PREVIEW bank, not OoT. The built-bank branch above renders for real the moment
    // the Zelda64 transcode lands.
    std::printf("  oot render: SKIPPED on purpose - hasBank == false, so the Player would play its "
                "synthetic preview bank; a render here would not be evidence about the OoT bank.\n");
  }
  return 0;
}

// ---- [7] the BYTES route: the driver's set-image path must read the SONG's own font list --------------------
//
// THE DEFECT THIS PINS (measured 2026-11-12 from the shipped 0.8.8 build, user report: "End Credits are
// playing the wrong samples unless instruments are changed, my guess is that it's playing the instruments
// from the song before it"). The set image's wire format does not serialise blob names (n64_set.h:150-167),
// and the `n64` input driver imports the BYTES (`InputBytes::image`), so the "seq_<tableId>.aseq" name the
// ROM locator stamped on each Sequence blob is gone by the time `importN64Set` runs. The pre-fix fallback
// used the DENSE blob index as the game's sequence-table id. Every OoT table id after the size-0 alias row
// is one higher than its dense ordinal (109 packed blobs for 110 later rows... measured on this fixture:
// End Credits A = table id 103, dense ordinal 102), so the font list read was the NEIGHBOURING sequence's and
// the song played another soundfont. This section imports the SAME member two ways - the in-memory located
// set (names present) and `set.bytes` (the driver's route, names stripped) - and requires them to resolve the
// same font list, program uses and articulations, and the bytes route to report the recovered id 103.
// WITHOUT THIS: the bytes route resolves font list [9] / 126 of 147 uses instead of [33] / 147 of 147, and
// nothing else in the suite exercises the driver route for a Zelda64 set.
int runOotBytesRouteSection(const std::string& root) {
  std::printf("== [7] fixture-gated: the driver's BYTES route recovers the OoT sequence-table id ==\n");
  const std::filesystem::path folder = std::filesystem::path(root) / "Zelda64N64";
  std::filesystem::path romPath;
  std::error_code ec;
  for (std::filesystem::directory_iterator it(folder, ec), end; it != end; it.increment(ec)) {
    if (ec) break;
    if (!it->is_regular_file(ec)) continue;
    std::string extension = it->path().extension().string();
    std::transform(extension.begin(), extension.end(), extension.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (extension == ".z64" || extension == ".n64" || extension == ".v64") {
      romPath = it->path();
      break;
    }
  }
  if (romPath.empty()) {
    std::printf("SKIP [7]: no Zelda64 ROM under %s\n", folder.string().c_str());
    return 3;
  }
  const std::vector<std::uint8_t> romBytes = readWholeFile(romPath);
  check(!romBytes.empty(), "oot-bytes: the Zelda64 ROM reads");
  if (romBytes.empty()) return 1;
  const n64::N64RomProbe probe = n64::probeN64Rom(romBytes);
  check(probe.order != n64::N64RomOrder::Unknown, "oot-bytes: the Zelda64 ROM is recognised");
  if (probe.order == n64::N64RomOrder::Unknown) return 1;
  const std::vector<std::uint8_t> normalised = n64::normaliseN64Rom(romBytes, probe.order);
  std::string locateDetail;
  const akseq::base::Result<n64::N64SetImage> located =
      n64::locateOotSet(normalised, {}, &locateDetail);
  check(located.ok(), "oot-bytes: locateOotSet builds the table-aligned set");
  if (!located.ok()) {
    std::printf("  (locator refused: %s: %s)\n", akseq::base::codeName(located.error.code),
                located.error.detail.c_str());
    return 1;
  }
  const n64::N64SetImage& set = located.value;
  const int sequenceBlobs = static_cast<int>(set.blobCount(n64::N64BlobKind::Sequence));
  std::printf("  locator: %zu blob(s), %d Sequence blob(s)\n", set.blobs.size(), sequenceBlobs);

  // END CREDITS A is the user's report; the locator names each Sequence blob with its game-side table id.
  int endCreditsOrdinal = -1;
  int ordinal = 0;
  for (const n64::N64SetBlob& blob : set.blobs) {
    if (blob.kind != n64::N64BlobKind::Sequence) continue;
    if (blob.name == "seq_103.aseq") {
      endCreditsOrdinal = ordinal;
      break;
    }
    ++ordinal;
  }
  check(endCreditsOrdinal >= 0,
        "oot-bytes: the locator's Sequence blob for sequence table id 103 (End Credits A) is present");
  if (endCreditsOrdinal < 0) {
    std::printf("SKIP [7]: this Zelda64 fixture carries no sequence table id 103\n");
    return 3;
  }
  check(endCreditsOrdinal != 103,
        "oot-bytes: the dense blob ordinal is NOT the table id (the zero-size alias row makes them differ; "
        "ordinal " + std::to_string(endCreditsOrdinal) + ")");
  std::printf("  End Credits A: table id 103, dense blob ordinal %d\n", endCreditsOrdinal);

  n64::N64ImportOptions options;
  options.sequenceIndex = endCreditsOrdinal;
  const akseq::base::Result<n64::N64Import> named =
      n64::importN64Set(set, options);  // the in-memory route: blob names present
  check(named.ok(), "oot-bytes: the in-memory (named) import succeeds");
  const akseq::base::Result<n64::N64Import> driver =
      n64::importN64Set(std::span<const std::uint8_t>(set.bytes.data(), set.bytes.size()), options);
  check(driver.ok(), "oot-bytes: the BYTES (driver) import succeeds");
  if (!named.ok() || !driver.ok()) {
    if (!named.ok()) {
      std::printf("  named error: %s: %s\n", akseq::base::codeName(named.error.code),
                  named.error.detail.c_str());
    }
    if (!driver.ok()) {
      std::printf("  bytes error: %s: %s\n", akseq::base::codeName(driver.error.code),
                  driver.error.detail.c_str());
    }
    return 1;
  }
  const n64::N64Import& inMemory = named.value;
  const n64::N64Import& bytesRoute = driver.value;
  auto reportLine = [](const n64::N64Import& imported, const std::string& prefix) {
    for (const std::string& line : imported.stats.diagnostics) {
      if (line.rfind(prefix, 0) == 0) return line;
    }
    return std::string();
  };
  auto fontListOf = [&reportLine](const n64::N64Import& imported) {
    const std::string uses = reportLine(imported, "bank: program uses:");
    const std::size_t at = uses.find("sequence font list ");
    return at == std::string::npos ? std::string() : uses.substr(at);
  };
  const std::string namedRecovered = reportLine(inMemory, "bank: sequence table id ");
  const std::string bytesRecovered = reportLine(bytesRoute, "bank: sequence table id ");
  const std::string namedFonts = fontListOf(inMemory);
  const std::string bytesFonts = fontListOf(bytesRoute);
  std::printf("  in-memory: %s | uses %d/%d resolved | %d articulation(s) | hasBank=%d\n",
              namedFonts.c_str(), inMemory.stats.bankUsesResolved, inMemory.stats.bankUses,
              inMemory.stats.bankArticulations, inMemory.hasBank ? 1 : 0);
  std::printf("  bytes    : %s | uses %d/%d resolved | %d articulation(s) | hasBank=%d\n",
              bytesFonts.c_str(), bytesRoute.stats.bankUsesResolved, bytesRoute.stats.bankUses,
              bytesRoute.stats.bankArticulations, bytesRoute.hasBank ? 1 : 0);
  std::printf("  in-memory recovered line: %s\n", namedRecovered.c_str());
  std::printf("  bytes     recovered line: %s\n", bytesRecovered.c_str());

  // THE FALSIFIABLE CLAIMS. Pre-fix (fallback id = dense ordinal = 102) the bytes route read font list [9]
  // and 126/147 uses: every one of the four equality checks below fails, and so does the recovered-id line.
  check(bytesRecovered.find("sequence table id 103 recovered") != std::string::npos,
        "oot-bytes: the report names the RECOVERED sequence table id 103 (not the dense ordinal)");
  check(!namedFonts.empty() && bytesFonts == namedFonts,
        "oot-bytes: the bytes route reads the SAME sequence font list as the named route (got \"" + bytesFonts +
            "\" vs \"" + namedFonts + "\")");
  checkEq(bytesRoute.stats.bankUsesResolved, inMemory.stats.bankUsesResolved,
          "oot-bytes: the bytes route resolves as many program uses as the named route");
  checkEq(bytesRoute.stats.bankUsesUnresolved, inMemory.stats.bankUsesUnresolved,
          "oot-bytes: the bytes route leaves as few program uses unresolved as the named route");
  checkEq(bytesRoute.stats.bankUses, inMemory.stats.bankUses,
          "oot-bytes: the bytes route needs the same number of program uses");
  checkEq(bytesRoute.stats.bankArticulations, inMemory.stats.bankArticulations,
          "oot-bytes: the bytes route builds the same articulation count");
  check(bytesRoute.hasBank && inMemory.hasBank,
        "oot-bytes: both routes built a real Zelda64 bank (not the degraded empty one)");
  checkEq(inMemory.stats.bankUsesResolved, inMemory.stats.bankUses,
          "oot-bytes: the named route resolves every program use (the font list is the song's own)");
  return 0;
}

// ---- [6] the packed-sequence USF folder: the rebuilt bank renders ---------------------------------

int runSmashUsfSection(const std::string& root) {
  std::printf("== [6] fixture-gated: a packed-sequence USF renders with its rebuilt bank ==\n");
  std::error_code ec;
  const std::filesystem::path dir = std::filesystem::path(root) / "smashbrosn64";
  if (!std::filesystem::is_directory(dir, ec)) {
    std::printf("SKIP [6]: no smashbrosn64 under AKSEQ_N64_DIR\n");
    return 0;
  }
  n64::UsfLoadOptions options;
  std::string detail;
  const akseq::base::Result<n64::UsfCatalogue> catalogue = n64::scanUsfFolder(dir, options, &detail);
  check(catalogue.ok(), "smash: the USF folder scans");
  if (!catalogue.ok()) return 1;
  const n64::UsfSongInfo* intro = nullptr;
  for (const n64::UsfSongInfo& song : catalogue.value.songs) {
    if (song.title == "Intro") intro = &song;
  }
  check(intro != nullptr, "smash: the Intro row is present");
  if (intro == nullptr) return 1;
  std::string buildDetail;
  const akseq::base::Result<n64::N64SetImage> image =
      n64::buildUsfSet(intro->path, options, &buildDetail);
  check(image.ok(), "smash: Intro's set image builds");
  if (!image.ok()) return 1;
  const akseq::base::Result<n64::N64Import> imported = n64::importN64Set(image.value);
  check(imported.ok(), "smash: Intro imports");
  if (!imported.ok()) return 1;
  const n64::N64Import& result = imported.value;
  const int notes = countNotes(result.sequence);
  std::printf("  smash import: %zu track(s), %d note(s), hasBank=%d, articulations=%d, samples=%d, "
              "encodedBytes=%d, snr=%.2f dB\n",
              result.sequence.tracks.size(), notes, result.hasBank ? 1 : 0,
              result.stats.bankArticulations, result.stats.bankSamples,
              result.stats.bankEncodedSampleBytes, result.stats.bankWorstSnrDb);
  check(result.hasBank, "smash: the rebuilt runtime ALBank is attached (hasBank == true)");
  check(!result.bank.empty(), "smash: the rebuilt bank is non-empty");
  check(notes > 100, "smash: the canonical model carries notes");
  {
    int silentSamples = 0;
    for (const n64::N64NativeSample& sample : result.nativeBank.samples) {
      int peak = 0;
      for (const std::int16_t value : sample.pcm) {
        peak = std::max(peak, std::abs(static_cast<int>(value)));
      }
      if (peak < 64) ++silentSamples;
    }
    std::printf("  smash model: %zu track(s), %d note(s); native samples %zu (%d silent)\n",
                result.sequence.tracks.size(), notes, result.nativeBank.samples.size(), silentSamples);
    check(silentSamples == 0, "smash: every articulation carries decoded PCM (no silent sample)");
  }
  play::PlayerOptions playerOptions;
  playerOptions.sampleRate = 32006;  // the oracle renders Smash at 32006 Hz; A/B at the same rate
  playerOptions.bank = std::make_shared<const play::AkaoBank>(result.bank);
  std::string wavPath = environmentText("AKSEQ_SMASH_WAV");
  const RenderStats rendered = renderModel(result.sequence, playerOptions, 3.0, "smash Intro", wavPath);
  check(rendered.peakDbfs > kPeakFloorDbfs,
        "smash: Intro renders AUDIBLE (peak above -40 dBFS, got " + std::to_string(rendered.peakDbfs) + ")");
  check(rendered.rmsDbfs > kRmsFloorDbfs,
        "smash: Intro renders a real RMS level (above -60 dBFS, got " + std::to_string(rendered.rmsDbfs) +
            ")");
  return gFailures == 0 ? 0 : 1;
}

}  // namespace

// ---- [13] THE N64 PRIORITY LAW (fixture-free, docs/200 §200.17) ---------------------------------------
//
// The N64 (EAD AudioSeq) note pool gives each channel a notePriority for a sounding note and a second
// priority (OoT `someOtherPriority`, default 1) for a released/decaying one (`notepri` sets the low and high
// nibbles; decomp seqplayer.c AudioSeq_SetChannelPriorities / playback.c Audio_AllocNote). The allocator
// recycles released voices first, then steals an active voice ONLY when its priority is strictly lower than
// the incoming note's; otherwise it drops the new note. The user's 2026-12-18 report is End Credits B
// measure 10: a release-hold instrument on channel 5 (priority 2) fills the 24-note pool with tails, and
// the old engine - with every voice at priority 5 and the steal rule picking the lowest ENVELOPE - cut the
// quieter high-priority melody instead. These checks pin each branch of the law on synthetic hubs.
void runN64PriorityLawSection() {
  std::printf("== [13] fixture-free: N64 source priority lane and pool allocation law ==\n");
  const auto makeHub = []() {
    hub::HubScore score;
    score.timing.ticksPerQuarter = 48;
    score.timing.lengthTicks = 96;
    score.timing.tempoMap.push_back(hub::HubTempoPoint{0, 120.0});
    hub::HubInstrument instrument;
    instrument.id = "psx:smp:0";
    hub::HubRegion region;
    region.lowKey = 0;
    region.highKey = 127;
    region.sample = "psx:smp:0";
    instrument.regions.push_back(region);
    score.instruments.push_back(std::move(instrument));
    hub::HubSample sample;
    sample.id = "psx:smp:0";
    sample.encoding = "pcm_s16";
    sample.sampleRate = 44100;
    score.samples.push_back(std::move(sample));
    return score;
  };
  const auto makeEnvelope = [](double decay, double sustain, double release) {
    hub::HubAdsrLane lane;
    lane.tick = 0;
    lane.attackSeconds = 0.001;
    lane.decaySeconds = decay;
    lane.sustainLevel = sustain;
    lane.releaseSeconds = release;
    lane.linearRelease = true;
    return lane;
  };
  const auto addTrack = [](hub::HubScore& score, int id, std::vector<hub::HubNote> notes,
                           const hub::HubAdsrLane& envelope,
                           std::vector<hub::HubPriorityPoint> priorities) {
    hub::HubTrack track;
    track.id = id;
    track.endTick = score.timing.lengthTicks;
    track.notes = std::move(notes);
    track.programs = {{0, 0, "psx:smp:0"}};
    track.envelopes = {envelope};
    track.priorities = std::move(priorities);
    score.tracks.push_back(std::move(track));
  };
  const auto runTo = [](play::N64Renderer& renderer, std::uint64_t frame) {
    constexpr std::size_t kBlock = 128;
    std::vector<float> left(kBlock, 0.0f), right(kBlock, 0.0f);
    std::uint64_t done = 0;
    while (done < frame) {
      const std::size_t count = static_cast<std::size_t>(std::min<std::uint64_t>(kBlock, frame - done));
      std::fill(left.begin(), left.begin() + static_cast<std::ptrdiff_t>(count), 0.0f);
      std::fill(right.begin(), right.begin() + static_cast<std::ptrdiff_t>(count), 0.0f);
      renderer.render(left.data(), right.data(), count);
      done += count;
    }
  };
  const auto activeTrackMask = [](const play::N64Renderer& renderer) {
    unsigned mask = 0;
    for (std::size_t slot = 0; slot < renderer.voiceCapacity(); ++slot) {
      const play::SdspVoiceView view = renderer.voiceView(slot);
      if (view.active && view.track >= 0 && view.track < 32) mask |= 1u << view.track;
    }
    return mask;
  };

  // (a) A RELEASED tail is recycled before any active voice, even when that active voice is much quieter
  // and carries a higher priority. Old envelope-only steal would cut track 0 (envelope 0.5 < tail 0.94).
  {
    hub::HubScore score = makeHub();
    addTrack(score, 0, {{0, 96, 60.0, 1.0}}, makeEnvelope(0.05, 0.5, 0.1), {{0, 10, 1}});
    addTrack(score, 1, {{0, 12, 60.0, 1.0}, {24, 12, 64.0, 1.0}}, makeEnvelope(0.0, 1.0, 2.0),
             {{0, 2, 1}});
    const play::HubSchedule plan = play::scheduleFromHub(score);
    play::N64RendererConfig config;
    config.sampleRate = 44100;
    config.maxVoices = 2;
    config.material = buildReleaseMaterial();
    config.reverbSendGain = 0.0f;
    play::N64Renderer renderer(config);
    std::string error;
    check(renderer.configureFromPlan(plan, &error), "13a: the priority fixture configures: " + error);
    runTo(renderer, renderer.frameAtTick(24) + 882);
    const unsigned mask = activeTrackMask(renderer);
    std::printf("  priority a: active tracks 0x%X, voices %zu, started %zu, stolen %zu\n", mask,
                renderer.soundingVoiceCount(), renderer.status().notesStarted,
                renderer.status().notesStolen);
    checkEq(static_cast<long long>(renderer.soundingVoiceCount()), 2,
            "13a: both the high-priority held note and the new low-priority note sound");
    check((mask & (1u << 0)) != 0, "13a: the high-priority held track is NOT stolen (quietest is not the rule)");
    check((mask & (1u << 1)) != 0, "13a: the low-priority channel recycles its released tail for its next note");
  }

  // (b) No released voice, both active voices at or above the incoming note's priority: the new note is
  // DROPPED, not stolen (the OoT Audio_FindNodeWithPrioLessThan `limit <= best` refusal).
  {
    hub::HubScore score = makeHub();
    addTrack(score, 0, {{0, 96, 60.0, 1.0}, {24, 12, 64.0, 1.0}}, makeEnvelope(0.0, 1.0, 0.1),
             {{0, 2, 1}});
    addTrack(score, 1, {{0, 96, 60.0, 1.0}}, makeEnvelope(0.0, 1.0, 0.1), {{0, 10, 1}});
    const play::HubSchedule plan = play::scheduleFromHub(score);
    play::N64RendererConfig config;
    config.sampleRate = 44100;
    config.maxVoices = 2;
    config.material = buildReleaseMaterial();
    config.reverbSendGain = 0.0f;
    play::N64Renderer renderer(config);
    std::string error;
    check(renderer.configureFromPlan(plan, &error), "13b: the refusal fixture configures: " + error);
    runTo(renderer, renderer.frameAtTick(24) + 882);
    std::printf("  priority b: voices %zu, started %zu, stolen %zu\n", renderer.soundingVoiceCount(),
                renderer.status().notesStarted, renderer.status().notesStolen);
    checkEq(static_cast<long long>(renderer.status().notesStarted), 2,
            "13b: the equal-priority new note is dropped (the two held notes started; the third did not)");
    checkEq(static_cast<long long>(renderer.soundingVoiceCount()), 2,
            "13b: the two held notes keep sounding");
    checkEq(static_cast<long long>(renderer.status().notesStolen), 1,
            "13b: the refused note is counted once");
  }

  // (c) When an active voice must be stolen, the LOWEST PRIORITY wins even if it is louder than a quiet
  // higher-priority voice. Old envelope-only steal cut track 0 (envelope 0.3); the law cuts track 1 (prio 2).
  {
    hub::HubScore score = makeHub();
    addTrack(score, 0, {{0, 96, 60.0, 1.0}}, makeEnvelope(0.05, 0.3, 0.1), {{0, 10, 1}});
    addTrack(score, 1, {{0, 96, 60.0, 1.0}}, makeEnvelope(0.0, 1.0, 0.1), {{0, 2, 1}});
    addTrack(score, 2, {{24, 12, 64.0, 1.0}}, makeEnvelope(0.0, 1.0, 0.1), {{0, 3, 1}});
    const play::HubSchedule plan = play::scheduleFromHub(score);
    play::N64RendererConfig config;
    config.sampleRate = 44100;
    config.maxVoices = 2;
    config.material = buildReleaseMaterial();
    config.reverbSendGain = 0.0f;
    play::N64Renderer renderer(config);
    std::string error;
    check(renderer.configureFromPlan(plan, &error), "13c: the priority-steal fixture configures: " + error);
    runTo(renderer, renderer.frameAtTick(24) + 882);
    const unsigned mask = activeTrackMask(renderer);
    std::printf("  priority c: active tracks 0x%X, voices %zu, started %zu, stolen %zu\n", mask,
                renderer.soundingVoiceCount(), renderer.status().notesStarted,
                renderer.status().notesStolen);
    check((mask & (1u << 0)) != 0, "13c: the high-priority loud track survives the steal");
    check((mask & (1u << 2)) != 0, "13c: the incoming priority-3 note takes the priority-2 voice");
    check((mask & (1u << 1)) == 0, "13c: the priority-2 active voice is the victim (not the quietest voice)");
  }
}

// ---- [13b] THE VELOCITY-TO-GAIN LAW (fixture-free, docs/200 §200.18) ---------------------------------
//
// THE USER'S 2026-12-18 REPORT: "hearing some issues with velocity in some songs like Mario and Zelda".
// The N64 EAD AudioSeq driver turns the note's velocity byte into a GAIN with `velocitySquare =
// (velocity/127)^2` (docs/166 §4.6, docs/165 §7.2; OoT decomp seqplayer.c:1116 `SQ(velocity)/SQ(127)`).
// The hub keeps `HubNote::velocity = velocity/127` (the musical byte, so MIDI/SF2 exports keep it), and the
// old N64 engine used that value directly as the voice gain: a velocity-64 note (0.504) played 0.504 amplitude
// instead of 0.254, compressing the dynamics by ~6 dB. The hub now states `velocitySquared` and the engine
// squares the velocity before applying it; this check measures the two renders so a missing square fails.
void runN64VelocityLawSection() {
  std::printf("== [13b] fixture-free: the N64 velocity-to-gain law (squared) ==\n");
  const auto makeHub = [](bool squared) {
    hub::HubScore score;
    score.timing.ticksPerQuarter = 48;
    score.timing.lengthTicks = 48;
    score.timing.tempoMap.push_back(hub::HubTempoPoint{0, 120.0});
    score.velocitySquared = squared;
    hub::HubTrack track;
    track.id = 0;
    track.endTick = 48;
    hub::HubNote note;
    note.startTick = 0;
    note.durationTicks = 48;
    note.pitch = 60.0;
    note.velocity = 0.5;  // a mid velocity where linear and squared differ by exactly 0.5 (6 dB)
    track.notes.push_back(note);
    track.programs = {{0, 0, "psx:smp:0"}};
    hub::HubAdsrLane envelope;
    envelope.tick = 0;
    envelope.attackSeconds = 0.0001;
    envelope.sustainLevel = 1.0;
    envelope.releaseSeconds = 0.05;
    track.envelopes.push_back(envelope);
    score.tracks.push_back(std::move(track));
    hub::HubInstrument instrument;
    instrument.id = "psx:smp:0";
    hub::HubRegion region;
    region.lowKey = 0;
    region.highKey = 127;
    region.sample = "psx:smp:0";
    instrument.regions.push_back(region);
    score.instruments.push_back(std::move(instrument));
    hub::HubSample sample;
    sample.id = "psx:smp:0";
    sample.encoding = "pcm_s16";
    sample.sampleRate = 44100;
    score.samples.push_back(std::move(sample));
    return score;
  };
  const auto renderPeak = [](const hub::HubScore& score) {
    const play::HubSchedule plan = play::scheduleFromHub(score);
    play::N64RendererConfig config;
    config.sampleRate = 44100;
    config.maxVoices = 1;
    config.material = buildReleaseMaterial();
    config.reverbSendGain = 0.0f;
    play::N64Renderer renderer(config);
    std::string error;
    check(renderer.configureFromPlan(plan, &error), "13b: the velocity fixture configures: " + error);
    constexpr std::size_t kFrames = 4410;  // 100 ms, inside the 0.5 s note
    std::vector<float> left(kFrames, 0.0f), right(kFrames, 0.0f);
    renderer.render(left.data(), right.data(), kFrames);
    double peak = 0.0;
    for (float value : left) peak = std::max(peak, std::abs(static_cast<double>(value)));
    return peak;
  };
  const double linearPeak = renderPeak(makeHub(false));
  const double squaredPeak = renderPeak(makeHub(true));
  const double ratio = linearPeak > 0.0 ? squaredPeak / linearPeak : 0.0;
  std::printf("  velocity 0.5 gain: linear peak %.6f, squared-law peak %.6f (ratio %.4f, expected 0.500)\n",
              linearPeak, squaredPeak, ratio);
  check(linearPeak > 0.001, "13b: the linear control renders a note");
  check(ratio > 0.47 && ratio < 0.53,
        "13b: velocity 0.5 is squared to 0.25 gain (ratio 0.5); applying the byte linearly fails this");
}

// ---- [14] 82b End Credits B's priority lane, from the real OoT ROM (fixture-gated) ---------------------
//
// THE USER'S 2026-12-18 REPORT: measure 10 of 82b End Credits B plays a release-hold instrument (decay
// index 0, releaseSeconds 60 s in the bank) whose notes fill the 24-note pool. The source states the
// channel priorities itself: channel 5 (the spammer's two layers = tracks 14/15) is notePriority 2 and
// channel 1 is 10 (channel 2=9, 3=7, 12=8, 9=6). This gate reads them off the ROM through the real import,
// the driver adoption funnel (attachHubProjection), the hub priority lane and the plan the engine reads.
int runN64Priority82bSection(const std::string& root) {
  std::printf("== [14] fixture-gated: 82b End Credits B carries the source channel priorities into the hub ==\n");
  const std::filesystem::path folder = std::filesystem::path(root) / "Zelda64N64";
  std::filesystem::path romPath;
  std::error_code ec;
  for (std::filesystem::directory_iterator it(folder, ec), end; it != end; it.increment(ec)) {
    if (ec) break;
    if (!it->is_regular_file(ec)) continue;
    std::string extension = it->path().extension().string();
    std::transform(extension.begin(), extension.end(), extension.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (extension == ".z64" || extension == ".n64" || extension == ".v64") {
      romPath = it->path();
      break;
    }
  }
  if (romPath.empty()) {
    std::printf("SKIP [14]: no Zelda64 ROM under %s\n", folder.string().c_str());
    return 3;
  }
  const std::vector<std::uint8_t> romBytes = readWholeFile(romPath);
  const n64::N64RomProbe probe = n64::probeN64Rom(romBytes);
  if (probe.order == n64::N64RomOrder::Unknown) return 1;
  const std::vector<std::uint8_t> normalised = n64::normaliseN64Rom(romBytes, probe.order);
  std::string locateDetail;
  const akseq::base::Result<n64::N64SetImage> located = n64::locateOotSet(normalised, {}, &locateDetail);
  check(located.ok(), "14: locateOotSet builds the OoT set");
  if (!located.ok()) return 1;
  const n64::N64SetImage& set = located.value;
  int ordinalFor82b = -1;
  int ordinal = 0;
  for (const n64::N64SetBlob& blob : set.blobs) {
    if (blob.kind != n64::N64BlobKind::Sequence) continue;
    if (blob.name == "seq_104.aseq") {
      ordinalFor82b = ordinal;
      break;
    }
    ++ordinal;
  }
  if (ordinalFor82b < 0) {
    std::printf("SKIP [14]: this Zelda64 fixture carries no sequence table id 104\n");
    return 3;
  }
  n64::N64ImportOptions options;
  options.sequenceIndex = ordinalFor82b;
  const akseq::base::Result<n64::N64Import> imported = n64::importN64Set(set, options);
  check(imported.ok(), "14: 82b End Credits B imports from the ROM");
  if (!imported.ok()) return 1;
  const n64::N64Import& result = imported.value;
  checkEq(static_cast<long long>(result.sequence.tracks.size()), 41,
          "14: 82b imports its 41 model tracks");
  checkEq(static_cast<long long>(result.modelTrackChannel.size()),
          static_cast<long long>(result.sequence.tracks.size()),
          "14: every model track has a source-channel mapping");
  const auto priorityAtZero = [&result](int channel) -> const n64::N64Import::PriorityPoint* {
    for (const n64::N64Import::PriorityPoint& point : result.priorityTimeline) {
      if (point.channel == channel && point.tick == 0) return &point;
    }
    return nullptr;
  };
  const n64::N64Import::PriorityPoint* ch5 = priorityAtZero(5);
  const n64::N64Import::PriorityPoint* ch1 = priorityAtZero(1);
  const n64::N64Import::PriorityPoint* ch2 = priorityAtZero(2);
  check(ch5 != nullptr && ch5->priority == 2 && ch5->releasePriority == 1,
        "14: channel 5 (the release-hold instrument) has notePriority 2 / releasePriority 1");
  check(ch1 != nullptr && ch1->priority == 10, "14: channel 1 has notePriority 10");
  check(ch2 != nullptr && ch2->priority == 9, "14: channel 2 has notePriority 9");
  check(result.modelTrackChannel.size() > 15 && result.modelTrackChannel[14] == 5 &&
            result.modelTrackChannel[15] == 5,
        "14: model tracks 14/15 map back to source channel 5");

  // THE DRIVER ADOPTION FUNNEL fills the hub lane; the plan the engine reads carries it.
  akseq::driver::ImportedSong song;
  song.sequence = std::move(imported.value.sequence);
  song.bank = std::move(imported.value.bank);
  song.n64NativeBank = std::make_shared<const n64::N64NativeBank>(std::move(imported.value.nativeBank));
  song.n64NotePoolSize = imported.value.notePoolSize;
  song.n64Priorities = std::move(imported.value.priorityTimeline);
  song.n64ModelTrackChannel = std::move(imported.value.modelTrackChannel);
  song.n64VelocitySquared = imported.value.velocitySquared;
  song.sourceDriverId = "n64";
  const bool projected = akseq::driver::attachHubProjection(song, "test");
  check(projected, "14: the driver adoption funnel projects 82b to the hub");
  checkEq(static_cast<long long>(song.hubScore.tracks.size()), 41, "14: the hub has 41 tracks");
  check(song.hubScore.tracks.size() > 15 && !song.hubScore.tracks[14].priorities.empty() &&
            song.hubScore.tracks[14].priorities.front().priority == 2 &&
            song.hubScore.tracks[14].priorities.front().releasePriority == 1,
        "14: the hub priority lane carries track 14's channel-5 priority 2 / release 1");
  check(song.hubScore.tracks.size() > 3 && !song.hubScore.tracks[3].priorities.empty() &&
            song.hubScore.tracks[3].priorities.front().priority == 10,
        "14: the hub priority lane carries channel 1's priority 10 on its track");
  check(song.hubScore.velocitySquared,
        "14: 82b (EAD AudioSeq) carries the squared velocity-to-gain law on the hub");
  const play::HubSchedule plan = play::scheduleFromHub(song.hubScore);
  check(plan.tracks.size() > 14 && !plan.tracks[14].priorities.empty() &&
            plan.tracks[14].priorities.front().priority == 2,
        "14: the plan the engine receives carries the priority lane on track 14");
  check(plan.velocitySquared, "14: the plan the engine receives carries the squared velocity law");
  play::N64RendererConfig config;
  config.sampleRate = 44100;
  config.maxVoices = result.notePoolSize;
  config.material = song.n64NativeBank;
  config.reverbSendGain = 0.0f;
  play::N64Renderer renderer(config);
  std::string error;
  check(renderer.configureFromPlan(plan, &error), "14: the N64 renderer accepts 82b: " + error);
  bool priorityReport = false;
  for (const std::string& line : renderer.report()) {
    if (line.rfind("priority: 41 track(s)", 0) == 0) priorityReport = true;
  }
  check(priorityReport, "14: the renderer reports 41 tracks carrying the source priority lane");
  // Render into measure 10 (tick 1728 is its downbeat at 140 BPM) and print the live pool state.
  const std::uint64_t probeFrame = renderer.frameAtTick(1904);
  constexpr std::size_t kBlock = 1024;
  std::vector<float> left(kBlock, 0.0f), right(kBlock, 0.0f);
  std::uint64_t rendered = 0;
  while (rendered < probeFrame) {
    const std::size_t count = static_cast<std::size_t>(std::min<std::uint64_t>(kBlock, probeFrame - rendered));
    std::fill(left.begin(), left.begin() + static_cast<std::ptrdiff_t>(count), 0.0f);
    std::fill(right.begin(), right.begin() + static_cast<std::ptrdiff_t>(count), 0.0f);
    renderer.render(left.data(), right.data(), count);
    rendered += count;
  }
  std::printf("  82b at tick 1904 (measure 10): sounding voices %zu of %zu, started %zu, stolen/recycled %zu\n",
              renderer.soundingVoiceCount(), renderer.voiceCapacity(), renderer.status().notesStarted,
              renderer.status().notesStolen);
  check(renderer.soundingVoiceCount() > 0 && renderer.soundingVoiceCount() <= 24,
        "14: measure 10 sounds inside the 24-note pool");
  return 0;
}

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);  // an unbuffered run shows where a crash happened
  std::printf("n64_playback: N3 - the canonical N64 model projects through the hub and plays (docs/168 "
              "section 168.6)\n");

  // EVERY FIXTURE-FREE CHECK FIRST (docs/168 sections 168.5/168.6): without fixtures the gate must still
  // prove the model/projection/player seams, then SKIP (3) rather than pass vacuously.
  runHubProjectionSection();
  runSyntheticPlaybackSection();
  runN64ReverbSection();
  runN64ReleaseSection();
  runN64PitchAndReverbSection();
  runN64VibratoSection();
  runN64InstrumentVibratoSection();
  runN64LoopKernelSection();
  runN64PriorityAndPoolSection();
  runN64ReleaseTailSection();
  runN64PriorityLawSection();
  runN64VelocityLawSection();
  if (gFailures != 0) {
    std::printf("n64_playback: FAIL - %d check(s), %d failure(s) (fixture-free sections)\n", gChecks,
                gFailures);
    return 1;
  }

  const std::string root = fixtureRoot();
  if (root.empty()) {
    std::printf("SKIP [4][5]: AKSEQ_N64_DIR is not set (the real SM64 ROM and the extracted OoT census "
                "live behind it)\n");
    std::printf("n64_playback: fixture-free PASS - %d check(s), 0 failure(s); real-fixture sections "
                "SKIPPED (no AKSEQ_N64_DIR)\n",
                gChecks);
    return 3;  // CTest SKIP_RETURN_CODE
  }

  const int sm64Result = runRealSm64Section(root);
  if (sm64Result == 3) {
    std::printf("n64_playback: fixture-free PASS - %d check(s), 0 failure(s); real-fixture sections "
                "SKIPPED (the named fixture file is missing under AKSEQ_N64_DIR)\n",
                gChecks);
    return 3;  // the named fixture is the SM64 ROM: absent means SKIP, not PASS and not FAIL
  }
  if (sm64Result != 0) {
    std::printf("n64_playback: FAIL - %d check(s), %d failure(s) (real SM64 section)\n", gChecks,
                gFailures);
    return 1;
  }

  const int ootResult = runOotSection(root);
  if (ootResult == 1) {
    std::printf("n64_playback: FAIL - %d check(s), %d failure(s) (OoT section)\n", gChecks, gFailures);
    return 1;
  }
  if (ootResult == 3) {
    std::printf("n64_playback: note - the optional OoT extracted-set section was skipped\n");
  }

  const int ootBytesResult = runOotBytesRouteSection(root);
  if (ootBytesResult == 1) {
    std::printf("n64_playback: FAIL - %d check(s), %d failure(s) (OoT bytes-route section)\n", gChecks,
                gFailures);
    return 1;
  }
  if (ootBytesResult == 3) {
    std::printf("n64_playback: note - the optional OoT bytes-route section was skipped\n");
  }

  const int priority82bResult = runN64Priority82bSection(root);
  if (priority82bResult == 1) {
    std::printf("n64_playback: FAIL - %d check(s), %d failure(s) (82b priority section)\n", gChecks,
                gFailures);
    return 1;
  }
  if (priority82bResult == 3) {
    std::printf("n64_playback: note - the 82b priority section was skipped\n");
  }

  const int smashResult = runSmashUsfSection(root);
  if (smashResult == 1) {
    std::printf("n64_playback: FAIL - %d check(s), %d failure(s) (Smash USF section)\n", gChecks,
                gFailures);
    return 1;
  }

  if (gFailures != 0) {
    std::printf("n64_playback: FAIL - %d check(s), %d failure(s)\n", gChecks, gFailures);
    return 1;
  }
  std::printf("n64_playback: PASS - %d check(s), 0 failure(s); the real SM64 render was measured and "
              "the OoT model/bank split is named\n",
              gChecks);
  return 0;
}
