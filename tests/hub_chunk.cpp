// Tests for the project's optional HUB0 chunk and its deterministic regeneration (docs/156 increment 12).
//
// Pinned: a project without a hub payload still encodes/decodes unchanged (v1 compatibility); a project WITH one
// round-trips it byte-for-byte; the regenerator produces identical JSON on repeated calls (no clock), handles
// the PSX and SNES source families, includes the S-DSP echo for a SNES source, projects the source-byte and NES
// families through their adapters, regenerates the previously-refused evaluated families (MIDI) from the stored
// converted model with its import-time gaps named, and REFUSES a family with no hub adapter (Lufia).

#include "akseq/hub/project_hub.h"

#include "akseq/codec/akao/akao_seq.h"
#include "akseq/hub/hub_score.h"
#include "akseq/project/project_file.h"

#include <cmath>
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

akseq::codec::akao::Sequence makeSequence() {
  using akseq::codec::akao::Category;
  using akseq::codec::akao::Event;
  using akseq::codec::akao::Sequence;
  using akseq::codec::akao::Track;
  Sequence sequence;
  sequence.ppqn = 48;
  Track lead;
  lead.endTick = 48;
  Event tempo;
  tempo.opcode = 0xE8;
  tempo.category = Category::Tempo;
  tempo.operandBytes = 2;
  tempo.raw = {0x60, 0x64, 0};  // arbitrary period; the projection only needs a positive bpm
  tempo.operand = 0x6460;
  lead.events.push_back(tempo);
  Event meter;
  meter.opcode = 0xFD;
  meter.category = Category::Meter;
  meter.raw = {48, 4, 0};
  lead.events.push_back(meter);
  Event note;
  note.category = Category::Note;
  note.key = 60;
  note.tick = 0;
  note.duration = 10;
  note.deltaTime = 12;
  lead.events.push_back(note);
  sequence.tracks = {lead};
  sequence.noteCount = 1;
  sequence.snesEcho.present = true;
  sequence.snesEcho.delay = 2;
  sequence.snesEcho.feedback = 0xAA;
  sequence.snesEcho.volume = 90;
  sequence.snesEcho.routingMask = 0x01;
  sequence.snesEcho.enabled = true;
  sequence.snesEcho.source = "fixture";
  return sequence;
}

akseq::play::AkaoBank makeBank() {
  akseq::play::AkaoBank bank;
  bank.spuDest = 0;
  akseq::play::AkaoArticulation art;
  art.unityKey = 60;
  art.spuLoop = 0x0100;
  bank.articulations = {art};
  bank.articulationNames = {"lead"};
  return bank;
}

akseq::project::Project makeProject(const std::string& driver) {
  akseq::project::Project project;
  project.sequence = makeSequence();
  project.bank = makeBank();
  project.sourceDriver = driver;
  project.targetDriver = "ff8";
  project.sourceName = "hub chunk fixture";
  project.sourceContainer = "fixture";
  project.nativeAnchor = false;
  return project;
}

akseq::project::Project makeNinSpcProject() {
  using akseq::codec::akao::Category;
  using akseq::codec::akao::Event;
  using akseq::codec::akao::Sequence;
  using akseq::codec::akao::SourceDriver;
  using akseq::codec::akao::Track;

  Sequence sequence;
  sequence.ppqn = 48;
  sequence.driver = SourceDriver::NinSnes;
  sequence.snesEcho.present = true;
  sequence.snesEcho.delay = 3;
  sequence.snesEcho.feedback = 0xA6;
  sequence.snesEcho.volume = 100;
  sequence.snesEcho.routingMask = 0x01;
  sequence.snesEcho.enabled = true;
  sequence.snesEcho.source = "fixture";

  Track lead;
  lead.endTick = 48;
  Event tempo;
  tempo.category = Category::Tempo;
  tempo.mnemonic = "Tempo";
  tempo.opcode = 0xE7;
  tempo.operandBytes = 1;
  tempo.raw = {32, 0, 0};
  tempo.operand = 32;
  lead.events.push_back(tempo);
  Event note;
  note.category = Category::Note;
  note.mnemonic = "Note";
  note.opcode = 0x80;
  note.key = 60;
  note.duration = 24;
  note.deltaTime = 24;
  lead.events.push_back(note);
  sequence.tracks = {lead};
  sequence.noteCount = 1;

  akseq::project::Project project;
  project.sequence = std::move(sequence);
  project.bank = makeBank();
  project.sourceDriver = "actraiser";
  project.targetDriver = "ff7";
  project.sourceName = "hub chunk n-spc fixture";
  project.sourceContainer = "fixture.spc";
  project.nativeAnchor = true;
  return project;
}

}  // namespace

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  using namespace akseq::hub;

  std::printf("== hub chunk: deterministic regeneration for a PSX source ==\n");
  const akseq::project::Project psx = makeProject("ff7");
  {
    const HubRegeneration first = regenerateProjectHub(psx);
    check(first.ok, "psx: regeneration succeeds: " + first.reason);
    check(!first.json.empty(), "psx: the payload is not empty");
    const HubRegeneration second = regenerateProjectHub(psx);
    check(second.ok && second.json == first.json,
          "psx: two regenerations are byte-identical (no clock in the payload)");
    const auto decoded = hubScoreFromJson(first.json);
    check(decoded.has_value(), "psx: the payload parses through the hub reader");
    if (decoded.has_value()) {
      check(decoded->schemaVersion == kHubSchemaVersion, "psx: the payload carries the current schema version");
      check(decoded->provenance.sourceDriver == "ff7", "psx: the payload names its source driver");
      check(decoded->tracks.size() == 1 && decoded->tracks[0].notes.size() == 1,
            "psx: the payload carries the project's note");
    }
  }

  std::printf("== hub chunk: the .8CT container carries and preserves it ==\n");
  {
    akseq::project::Project withHub = psx;
    const HubRegeneration regeneration = regenerateProjectHub(withHub);
    check(regeneration.ok, "container: regeneration succeeds");
    withHub.hubJson = regeneration.json;
    std::string error;
    const auto encoded = akseq::project::encodeProject(withHub, &error);
    check(encoded.has_value(), "container: the project encodes with HUB0: " + error);
    if (encoded.has_value()) {
      const std::string marker = "HUB0";
      bool found = false;
      const std::string text(encoded->begin(), encoded->end());
      found = text.find(marker) != std::string::npos;
      check(found, "container: the bytes contain the HUB0 chunk id");
      const auto decoded = akseq::project::decodeProject(*encoded, &error);
      check(decoded.has_value(), "container: the project decodes: " + error);
      if (decoded.has_value()) {
        check(decoded->hubJson == regeneration.json, "container: the payload round-trips exactly");
        const auto reencoded = akseq::project::encodeProject(*decoded, &error);
        check(reencoded.has_value() && *reencoded == *encoded,
              "container: a re-encode is byte-identical");
        const HubRegeneration again = regenerateProjectHub(*decoded);
        check(again.ok && again.json == decoded->hubJson,
              "container: regenerating from the loaded model reproduces the saved payload");
      }
    }

    // V1 COMPATIBILITY: the same project without a payload still encodes/decodes and has no HUB0.
    akseq::project::Project withoutHub = psx;
    withoutHub.hubJson.clear();
    const auto bare = akseq::project::encodeProject(withoutHub, &error);
    check(bare.has_value(), "compat: a project without a payload encodes: " + error);
    if (bare.has_value()) {
      const std::string text(bare->begin(), bare->end());
      check(text.find("HUB0") == std::string::npos, "compat: no HUB0 chunk is written when absent");
      const auto decoded = akseq::project::decodeProject(*bare, &error);
      check(decoded.has_value() && decoded->hubJson.empty(),
            "compat: a file without HUB0 loads with an empty payload");
    }
  }

  std::printf("== hub chunk: SNES sources include the echo lane ==\n");
  {
    const akseq::project::Project snes = makeProject("ff6");
    const HubRegeneration regeneration = regenerateProjectHub(snes);
    check(regeneration.ok, "snes: regeneration succeeds: " + regeneration.reason);
    check(regeneration.json.find("\"echo\"") != std::string::npos,
          "snes: the payload carries the echo lane");
    check(regeneration.json.find("\"delay_units_16ms\": 2") != std::string::npos,
          "snes: the echo's hardware-unit delay is in the payload");
    const auto decoded = hubScoreFromJson(regeneration.json);
    check(decoded.has_value() && decoded->echo.has_value(),
          "snes: the payload parses with an echo state");
  }

  std::printf("== hub chunk: source-byte families regenerate through their own adapter ==\n");
  {
    const akseq::project::Project ninspc = makeNinSpcProject();
    const HubRegeneration regeneration = regenerateProjectHub(ninspc);
    check(regeneration.ok, "n-spc: regeneration succeeds: " + regeneration.reason);
    if (regeneration.ok) {
      const auto decoded = hubScoreFromJson(regeneration.json);
      check(decoded.has_value(), "n-spc: the payload parses through the hub reader");
      if (decoded.has_value()) {
        check(decoded->provenance.sourceDriver == "actraiser",
              "n-spc: the payload names the project's source driver");
        check(decoded->tracks.size() == 1 && decoded->tracks[0].notes.size() == 1,
              "n-spc: the project's note is in the payload");
        check(decoded->timing.tempoMap.size() == 1 &&
                  std::abs(decoded->timing.tempoMap[0].bpm - 78.125) < 1e-9,
              "n-spc: the family tempo law is in the payload");
        check(decoded->instruments.size() == 1 &&
                  decoded->instruments[0].id.rfind("n-spc:art:", 0) == 0,
              "n-spc: the namespaced bank identities are in the payload");
        check(decoded->echo.has_value(), "n-spc: the captured echo state is in the payload");
        check(decoded->timing.loop.kind == HubLoopKind::None,
              "n-spc: no loop is invented; the .8CT model stores no playlist loop");
      }
      const HubRegeneration second = regenerateProjectHub(ninspc);
      check(second.ok && second.json == regeneration.json,
            "n-spc: two regenerations are byte-identical (no clock in the payload)");
    }
  }

  std::printf("== hub chunk: the NES family regenerates through its adapter too ==\n");
  {
    akseq::project::Project nes = makeNinSpcProject();
    nes.sequence.driver = akseq::codec::akao::SourceDriver::Nes;
    nes.sourceDriver = "ff2";
    auto& events = nes.sequence.tracks[0].events;
    for (auto& event : events) {
      if (event.category == akseq::codec::akao::Category::Tempo && event.mnemonic != nullptr &&
          std::string(event.mnemonic) == "Tempo") {
        event.mnemonic = "TempoBpm";
        event.operand = 120;  // FF2/FF3 land the BPM itself
      }
    }
    akseq::codec::akao::Event start;
    start.category = akseq::codec::akao::Category::Loop;
    start.mnemonic = "LoopStart";
    start.tick = 0;
    events.insert(events.begin(), start);
    akseq::codec::akao::Event close;
    close.category = akseq::codec::akao::Category::Loop;
    close.mnemonic = "LoopUntil";
    close.tick = 48;
    close.operand = 2;
    close.target = 0;  // the LoopStart's event index (it was inserted at the front)
    events.push_back(close);

    const HubRegeneration regeneration = regenerateProjectHub(nes);
    check(regeneration.ok, "nes: regeneration succeeds: " + regeneration.reason);
    if (regeneration.ok) {
      const auto decoded = hubScoreFromJson(regeneration.json);
      check(decoded.has_value(), "nes: the payload parses through the hub reader");
      if (decoded.has_value()) {
        check(decoded->timing.tempoMap.size() == 1 &&
                  std::abs(decoded->timing.tempoMap[0].bpm - 120.0) < 1e-9,
              "nes: the TempoBpm command is in the payload as BPM");
        check(decoded->timing.loop.kind == HubLoopKind::Counted &&
                  decoded->timing.loop.startTick == 0 && decoded->timing.loop.endTick == 48 &&
                  decoded->timing.loop.executions == 2,
              "nes: the edge pair becomes the payload's counted loop");
        check(!decoded->echo.has_value(), "nes: no echo state is invented for the 2A03");
      }
    }
  }

  std::printf("== hub chunk: refusals are named ==\n");
  {
    // A MIDI PROJECT NO LONGER REFUSES (docs/189 P2d / item F: the HUB0 dispatch refusals are the migration's
    // target). A project stores the converted Sequence, so the generic walk projects it; the import-time
    // analysis that the document does not carry is NAMED by the dispatch, not silently dropped. The refusal that
    // remains is a family with no hub adapter at all.
    akseq::project::Project midiProject = makeProject("midi");
    const HubRegeneration midiRegeneration = regenerateProjectHub(midiProject);
    check(midiRegeneration.ok,
          "midi: a MIDI project regenerates from its stored converted model: " + midiRegeneration.reason);
    if (midiRegeneration.ok) {
      const auto decoded = hubScoreFromJson(midiRegeneration.json);
      check(decoded.has_value(), "midi: the payload parses through the hub reader");
    }

    akseq::project::Project lufia = makeProject("lufia1");
    lufia.sequence.driver = akseq::codec::akao::SourceDriver::LufiaSnes;
    const HubRegeneration lufiaRegeneration = regenerateProjectHub(lufia);
    // THE LUFIA ADAPTER LANDED (docs/189 189.10.2, 2026-11-15): a Lufia project now regenerates from its own adapter.
    check(lufiaRegeneration.ok,
          "lufia: a Lufia project regenerates through its hub adapter: " + lufiaRegeneration.reason);
    // AND THE REFUSAL CONTRACT IS STILL TESTED with an UNRECOGNISED source driver.
    akseq::project::Project uncovered = makeProject("ff7");
    uncovered.sequence.driver = static_cast<akseq::codec::akao::SourceDriver>(0x7F);
    const HubRegeneration refused = regenerateProjectHub(uncovered);
    check(!refused.ok && refused.reason.find("no hub adapter") != std::string::npos,
          "refusal: an uncovered source driver is refused by name (" + refused.reason + ")");

    akseq::project::Project empty;
    empty.sourceDriver = "ff7";
    const HubRegeneration noSequence = regenerateProjectHub(empty);
    check(!noSequence.ok && noSequence.reason.find("no sequence") != std::string::npos,
          "refusal: an empty project is refused by name");
  }

  std::printf("\nchecks: %d passed, %d failed\n", g_checks - g_failures, g_failures);
  return g_failures == 0 ? 0 : 1;
}
