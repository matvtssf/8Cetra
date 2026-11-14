// Tests for the SNES -> hub projection (docs/156 increment 5).
//
// The differences from the PSX adapter are what this checks: the S-DSP echo state reaches the hub in hardware
// units (signed EFB, EON routing, signed FIR), BRR rows keep their encoding and 32 kHz rate, and the
// driver-specific lanes the hub cannot map yet are named in the report instead of being dropped silently.
// The shared walk's note/tie/timing behaviour is also asserted here so a refactor of the common code cannot
// quietly diverge between the two families.

#include "akseq/hub/snes_projection.h"

#include "akseq/codec/akao/akao_seq.h"
#include "akseq/play/akao_bank.h"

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

akseq::codec::akao::Event makeEvent(akseq::codec::akao::Category category, std::int32_t tick) {
  akseq::codec::akao::Event event;
  event.category = category;
  event.tick = tick;
  return event;
}

akseq::codec::akao::Sequence makeSequence() {
  using akseq::codec::akao::Category;
  using akseq::codec::akao::Event;
  using akseq::codec::akao::Sequence;
  using akseq::codec::akao::Track;

  Sequence sequence;
  sequence.ppqn = 48;
  sequence.snesEcho.present = true;
  sequence.snesEcho.delay = 3;
  sequence.snesEcho.feedback = 0xA6;  // raw signed byte = -90: masking to 0..127 grows the echo
  sequence.snesEcho.volume = 100;
  sequence.snesEcho.fir = {0x01, 0xFE, 0x03, 0xFC, 0x05, 0xFA, 0x07, 0xF8};
  sequence.snesEcho.routingMask = 0x05;
  sequence.snesEcho.enabled = true;
  sequence.snesEcho.source = "fixture registers";
  sequence.driverPitchSlides.resize(2);
  sequence.driverExpressionDecays.resize(1);
  // A REAL decay cue (docs/189 189.21): the projection skips a zero-length or non-falling cue, so the fixture must state one
  // for the "projected" report line to exist.
  sequence.driverExpressionDecays[0].tick = 0;
  sequence.driverExpressionDecays[0].track = 0;
  sequence.driverExpressionDecays[0].from = 127;
  sequence.driverExpressionDecays[0].to = 40;
  sequence.driverExpressionDecays[0].length = 48;

  Track lead;
  lead.endTick = 96;
  {
    Event tempo = makeEvent(Category::Tempo, 0);
    tempo.opcode = 0xE8;
    tempo.operandBytes = 2;
    tempo.operand = 0x65;  // arbitrary period; the check only requires a positive bpm point
    tempo.raw = {0x65, 0x00, 0};  // SNES tempo operands are driver-specific; a byte pair is carried as-is
    lead.events.push_back(tempo);

    Event meter = makeEvent(Category::Meter, 0);
    meter.opcode = 0xFD;
    meter.raw = {48, 3, 0};  // 3/4
    lead.events.push_back(meter);

    Event note1 = makeEvent(Category::Note, 0);
    note1.key = 62;
    note1.duration = 10;
    note1.deltaTime = 12;
    lead.events.push_back(note1);

    Event tie = makeEvent(Category::Tie, 10);
    tie.duration = 4;
    tie.deltaTime = 4;
    lead.events.push_back(tie);

    Event note2 = makeEvent(Category::Note, 24);
    note2.key = 69;
    note2.duration = 8;
    note2.deltaTime = 10;
    lead.events.push_back(note2);
  }
  sequence.tracks = {lead};
  sequence.noteCount = 2;
  return sequence;
}

akseq::play::AkaoBank makeBank() {
  akseq::play::AkaoBank bank;
  bank.spuDest = 0x2000;
  bank.samples = std::vector<std::uint8_t>(32, 0);
  akseq::play::AkaoArticulation strings;
  strings.unityKey = 60;
  strings.fineTuneCents = 3;
  strings.spuLoop = 0x2010;
  strings.sourceBrrBytes = 128;  // a BRR row from a cartridge bank
  akseq::play::AkaoArticulation horn;
  horn.unityKey = 57;
  horn.fineTuneCents = -2;
  horn.spuLoop = 0x2010;
  horn.sourceBrrBytes = 64;
  bank.articulations = {strings, horn};
  bank.articulationNames = {"strings", "horn"};
  return bank;
}

}  // namespace

int main() {
  using namespace akseq::hub;
  using akseq::codec::akao::Sequence;

  std::printf("== snes projection: echo in hardware units ==\n");
  const Sequence sequence = makeSequence();
  const akseq::play::AkaoBank bank = makeBank();
  SnesProjectionOptions options;
  options.sourceDriver = "ff6";
  options.sourceName = "fixture snes song";
  const SnesProjectionResult projection = projectSnesSequence(sequence, &bank, options);
  const HubScore& score = projection.score;

  check(score.echo.has_value(), "echo: the S-DSP state reaches the hub");
  if (score.echo.has_value()) {
    check(score.echo->enabled, "echo: the enable state survives");
    check(score.echo->delayUnits16Ms == 3, "echo: the EDL delay keeps its 16 ms unit");
    check(score.echo->feedbackSigned == -90,
          "echo: EFB stays the signed register (masking 0xA6 to 166 would grow the echo)");
    check(std::abs(score.echo->volume - (100.0 / 127.0)) < 1e-12, "echo: EVOL is normalised to 0..1");
    check(score.echo->routingMask == 0x05, "echo: the EON routing mask survives");
    check(score.echo->fir[1] == -2 && score.echo->fir[7] == -8,
          "echo: the FIR coefficients are signed");
    check(score.echo->source == "fixture registers", "echo: the diagnostic provenance survives");
  }

  std::printf("== snes projection: timing, notes and BRR identities ==\n");
  check(score.timing.ticksPerQuarter == 48, "timing: 48 ticks per quarter");
  check(score.timing.tempoMap.size() == 1 && score.timing.tempoMap[0].bpm > 0.0,
        "timing: the tempo point is positive");
  check(score.timing.meterMap.size() == 1 && score.timing.meterMap[0].numerator == 3 &&
            score.timing.meterMap[0].denominator == 4,
        "timing: 0xFD {48,3} becomes 3/4");
  check(score.tracks.size() == 1 && score.tracks[0].notes.size() == 2,
        "notes: two notes with the tie folded away");
  const std::int32_t expectedFirst = akseq::codec::akao::audibleTicksOfNote(sequence.tracks[0], 2);
  check(score.tracks[0].notes[0].durationTicks == expectedFirst && expectedFirst > 10,
        "notes: the tie extends the audible length (got " +
            std::to_string(score.tracks[0].notes[0].durationTicks) + ")");
  check(score.samples.size() == 2 && score.samples[0].encoding == "brr" &&
            score.samples[0].sampleRate == 32000 && score.samples[0].tuneCents == 3,
        "bank: a BRR row keeps its encoding, 32 kHz rate and fine tune");
  check(score.instruments.size() == 2 && score.instruments[0].name == "strings",
        "bank: instrument names come from the bank, not invented");

  std::printf("== snes projection: named losses and round-trip ==\n");
  std::string reportText;
  for (const std::string& line : projection.report) reportText += line + "\n";
  check(reportText.find("snes projection:") != std::string::npos, "report: uses the snes family label");
  check(reportText.find("S-DSP echo state is projected") != std::string::npos,
        "report: the echo projection is stated");
  check(reportText.find("driver pitch-slide trajectory") != std::string::npos,
        "report: the driver pitch-slide lanes are named as not projected");
  // THE FF4 GAIN ENVELOPE IS NOW PROJECTED (docs/189 189.21): the decay lanes become per-note envelope lanes, so the
  // report names them as projected instead of as a gap. The check asserts the PROJECTED claim.
  check(reportText.find("driver expression-decay envelope(s) projected") != std::string::npos,
        "report: the driver expression-decay lanes are projected, not named as a gap");
  check(reportText.find("NOT projected") != std::string::npos,
        "report: the generic control/effect ledger line is present");

  std::string error;
  const auto json = hubScoreToJson(score, &error);
  check(json.has_value(), "schema: the projection serialises: " + error);
  if (json.has_value()) {
    const auto decoded = hubScoreFromJson(*json, &error);
    check(decoded.has_value(), "schema: it parses back: " + error);
    if (decoded.has_value()) {
      const auto again = hubScoreToJson(*decoded, &error);
      check(again.has_value() && *again == *json, "schema: re-encoding is byte-identical");
      check(decoded->echo.has_value() && decoded->echo->feedbackSigned == -90,
            "schema: the signed feedback survives JSON");
    }
  }

  std::printf("== snes projection: no echo state is an explicit null ==\n");
  {
    Sequence dry = makeSequence();
    dry.snesEcho = {};
    const SnesProjectionResult none = projectSnesSequence(dry, &bank, options);
    check(!none.score.echo.has_value(), "echo: a model without S-DSP state has no echo lane");
    std::string noneText;
    for (const std::string& line : none.report) noneText += line + "\n";
    check(noneText.find("carries no S-DSP echo state") != std::string::npos,
          "echo: the absent state is stated in the report");
  }

  std::printf("\nchecks: %d passed, %d failed\n", g_checks - g_failures, g_failures);
  return g_failures == 0 ? 0 : 1;
}
