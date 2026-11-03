// Tests for the Impulse Tracker import -> hub projection (docs/156 increment 10).
//
// Pinned: the IT result's REAL per-note velocity side table becomes hub velocity (IT is one of the two sources
// that carry velocity, so it must not arrive at the default), the bank becomes instrument/sample identities,
// and the importer's stats/diagnostics keep every dropped class named in the projection report.

#include "akseq/hub/it_projection.h"

#include "akseq/codec/akao/akao_seq.h"
#include "akseq/codec/it/it_import.h"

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

akseq::codec::it::ItImport makeImport() {
  using akseq::codec::akao::Category;
  using akseq::codec::akao::Event;
  using akseq::codec::akao::Sequence;
  using akseq::codec::akao::Track;
  using akseq::codec::it::ItImport;

  ItImport imported;
  imported.songName = "fixture it";
  imported.versionText = "IT 2.15";
  Sequence sequence;
  sequence.ppqn = 48;
  Track lead;
  lead.endTick = 96;
  {
    Event tempo;
    tempo.opcode = 0xE8;
    tempo.category = Category::Tempo;
    tempo.operandBytes = 2;
    tempo.raw = {0x65, 0x00, 0};
    tempo.operand = 0x65;
    lead.events.push_back(tempo);

    Event meter;
    meter.opcode = 0xFD;
    meter.category = Category::Meter;
    meter.raw = {48, 4, 0};
    lead.events.push_back(meter);

    Event loopStart;
    loopStart.opcode = 0xC8;
    loopStart.category = Category::Loop;
    lead.events.push_back(loopStart);

    Event note1;
    note1.category = Category::Note;
    note1.key = 60;
    note1.tick = 0;
    note1.duration = 10;
    note1.deltaTime = 12;
    lead.events.push_back(note1);

    Event tie;
    tie.opcode = 0x86;
    tie.category = Category::Tie;
    tie.tick = 10;
    tie.duration = 4;
    tie.deltaTime = 4;
    lead.events.push_back(tie);

    Event note2;
    note2.category = Category::Note;
    note2.key = 64;
    note2.tick = 24;
    note2.duration = 8;
    note2.deltaTime = 10;
    lead.events.push_back(note2);

    Event loopUntil;
    loopUntil.opcode = 0xC9;
    loopUntil.category = Category::Loop;
    loopUntil.tick = 96;
    loopUntil.operand = 2;
    loopUntil.raw = {2, 0, 0};
    lead.events.push_back(loopUntil);
  }
  for (std::size_t i = 0; i < lead.events.size(); ++i) {
    lead.events[i].offset = static_cast<std::uint32_t>(i);
  }
  sequence.tracks = {lead};
  sequence.noteCount = 2;
  imported.sequence = sequence;
  imported.velocities.set(0, 3, 100);  // the first note (event offset 3): 100/127, not the default 127

  imported.bank.spuDest = 0;
  akseq::play::AkaoArticulation piano;
  piano.unityKey = 60;
  piano.spuLoop = 0x0100;
  akseq::play::AkaoArticulation bell;
  bell.unityKey = 72;
  bell.spuLoop = 0x0200;
  imported.bank.articulations = {piano, bell};
  imported.bank.articulationNames = {"piano", "bell"};
  imported.hasBank = true;
  imported.bankLabel = "Impulse Tracker sample bank (2 programs, 0 octave copies)";

  imported.stats.sourceChannels = 4;
  imported.stats.sourceOrders = 3;
  imported.stats.rowsWalked = 64;
  imported.stats.sourceCells = 20;
  imported.stats.keptTracks = 1;
  imported.stats.droppedTracks = 2;
  imported.stats.notes = 2;
  imported.stats.ties = 1;
  imported.stats.tempoEvents = 1;
  imported.stats.loops = 1;
  imported.stats.timelineTicks = 96;
  imported.stats.sequenceSeconds = 2.5;
  imported.diagnostics.push_back("effects S6x: 3 pattern-delay site(s) baked into the timeline");
  return imported;
}

}  // namespace

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  using namespace akseq::hub;

  const akseq::codec::it::ItImport imported = makeImport();
  ItProjectionOptions options;
  options.sourceContainer = "fixture.it";
  const ItProjectionResult projection = projectItImport(imported, options);
  const HubScore& score = projection.score;

  std::printf("== it projection: provenance and notes ==\n");
  check(score.provenance.sourceDriver == "it", "provenance: the source driver is it");
  check(score.provenance.sourceName == "fixture it", "provenance: the module song name is carried");
  check(score.provenance.sourceContainer == "fixture.it", "provenance: the container is carried");
  check(!score.provenance.nativeAnchor, "provenance: a module import has no native anchor");
  check(score.tracks.size() == 1 && score.tracks[0].notes.size() == 2,
        "notes: the converted notes reach the hub (ties folded)");
  check(score.timing.loop.kind == HubLoopKind::Counted && score.timing.loop.executions == 2,
        "timing: the counted loop is carried");

  std::printf("== it projection: the velocity side table is real data ==\n");
  check(std::abs(score.tracks[0].notes[0].velocity - 100.0 / 127.0) < 1e-9,
        "velocity: the first note carries 100/127 from the IT side table");
  check(score.tracks[0].notes[1].velocity == 1.0,
        "velocity: a note without an entry keeps the stated default");

  std::printf("== it projection: bank identities and reported facts ==\n");
  check(score.instruments.size() == 2 && score.instruments[0].name == "piano",
        "bank: the IT bank becomes instrument identities");
  check(score.samples.size() == 2 && score.samples[0].encoding == "psx_adpcm",
        "bank: the converted PSX-ADPCM samples are carried");
  std::string reportText;
  for (const std::string& line : projection.report) reportText += line + "\n";
  check(reportText.find("IT 2.15") != std::string::npos, "report: the tracker version is stated");
  check(reportText.find("4 channel(s)") != std::string::npos, "report: the module statistics are stated");
  check(reportText.find("real per-note velocity") != std::string::npos,
        "report: the real-velocity count is stated");
  check(reportText.find("bank: Impulse Tracker sample bank") != std::string::npos,
        "report: the bank label is stated");
  check(reportText.find("import diagnostic:") != std::string::npos,
        "report: the importer's named dropped classes travel");
  check(reportText.find("timeline 96") != std::string::npos, "report: the timeline ticks/seconds are stated");

  std::printf("== it projection: schema round-trip and no-bank case ==\n");
  {
    const auto json = hubScoreToJson(score);
    check(json.has_value(), "schema: the projection serialises");
    if (json.has_value()) {
      const auto decoded = hubScoreFromJson(*json);
      check(decoded.has_value(), "schema: it parses back");
      if (decoded.has_value()) {
        check(hubScoreToJson(*decoded).value_or("") == *json, "schema: re-encoding is byte-identical");
      }
    }
  }
  {
    akseq::codec::it::ItImport noBank = imported;
    noBank.hasBank = false;
    noBank.bank = {};
    noBank.bankLabel.clear();
    const ItProjectionResult bare = projectItImport(noBank, options);
    check(bare.score.instruments.empty() && bare.score.samples.empty(),
          "no bank: no sample/instrument identities are invented");
    std::string bareText;
    for (const std::string& line : bare.report) bareText += line + "\n";
    check(bareText.find("no bank supplied") != std::string::npos,
          "no bank: the absence is stated in the report");
  }

  std::printf("\nchecks: %d passed, %d failed\n", g_checks - g_failures, g_failures);
  return g_failures == 0 ? 0 : 1;
}
