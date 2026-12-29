// Tests for the SOURCE-BYTE families -> neutral hub projection (docs/158 Phase 1: N-SPC and Suzuki).
//
// What this checks, in the order the adapter can be wrong: the family's own tempo law; notes carried with the
// driver's sounding length and tie folding; the driver-aware effect lanes projected as volume/pan/reverb-send
// breakpoints at the lane reader's own values; the captured S-DSP echo in hardware units; the transcoded bank
// identities; the named (never fabricated) not-projected lanes; the caller-supplied loop and its honest
// absence; the schema round-trip; and the planner's fidelity audit on the projection.
//
// Fixture-free: every Sequence and bank is built inside the test (the fixtures stay user data, AGENTS.md §9).

#include "akseq/hub/source_byte_projection.h"

#include "akseq/codec/akao/akao_seq.h"
#include "akseq/codec/snes/ninspc_spc.h"
#include "akseq/hub/hub_score.h"
#include "akseq/hub/planner.h"
#include "akseq/play/akao_bank.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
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

using akseq::codec::akao::Category;
using akseq::codec::akao::Event;
using akseq::codec::akao::Sequence;
using akseq::codec::akao::SourceDriver;
using akseq::codec::akao::Track;

Event makeEvent(Category category, std::int32_t tick, const char* mnemonic) {
  Event event;
  event.category = category;
  event.tick = tick;
  event.mnemonic = mnemonic;
  return event;
}

Event makeControl(std::int32_t tick, const char* mnemonic, std::uint8_t opcode, std::uint8_t operand) {
  Event event = makeEvent(Category::Control, tick, mnemonic);
  event.opcode = opcode;
  event.operandBytes = 1;
  event.raw = {operand, 0, 0};
  event.operand = operand;
  return event;
}

Sequence makeNinSpcSequence() {
  Sequence sequence;
  sequence.ppqn = 48;
  sequence.driver = SourceDriver::NinSnes;
  sequence.snesEcho.present = true;
  sequence.snesEcho.delay = 3;
  sequence.snesEcho.feedback = 0xA6;  // raw signed byte = -90: masking to 0..127 grows the echo
  sequence.snesEcho.volume = 100;
  sequence.snesEcho.fir = {0x01, 0xFE, 0x03, 0xFC, 0x05, 0xFA, 0x07, 0xF8};
  sequence.snesEcho.routingMask = 0x05;
  sequence.snesEcho.enabled = true;
  sequence.snesEcho.source = "fixture registers";

  Track lead;
  lead.endTick = 96;
  {
    Event tempo = makeEvent(Category::Tempo, 0, "Tempo");
    tempo.opcode = 0xE7;
    tempo.operandBytes = 1;
    tempo.raw = {32, 0, 0};
    tempo.operand = 32;
    lead.events.push_back(tempo);
    lead.events.push_back(makeControl(0, "Volume", 0xED, 100));
    lead.events.push_back(makeControl(0, "Pan", 0xE1, 32));
    lead.events.push_back(makeControl(0, "EchoOn", 0xF5, 0x01));
    Event vibrato = makeControl(0, "VibratoOn", 0xE3, 64);
    vibrato.operandBytes = 3;
    vibrato.raw = {0, 0, 64};
    lead.events.push_back(vibrato);

    Event note1 = makeEvent(Category::Note, 0, "Note");
    note1.opcode = 0x80;
    note1.key = 60;
    note1.duration = 10;
    note1.deltaTime = 10;
    lead.events.push_back(note1);
    Event tie = makeEvent(Category::Tie, 10, "Tie");
    tie.opcode = 0xC6;
    tie.duration = 6;
    tie.deltaTime = 6;
    lead.events.push_back(tie);
    Event note2 = makeEvent(Category::Note, 24, "Note");
    note2.opcode = 0x84;
    note2.key = 67;
    note2.duration = 12;
    note2.deltaTime = 12;
    lead.events.push_back(note2);
    Event percussion = makeEvent(Category::Note, 48, "Percussion");
    percussion.opcode = 0xB0;
    percussion.key = 48;
    percussion.duration = 8;
    percussion.deltaTime = 8;
    lead.events.push_back(percussion);
    // PROGRAM TIMELINE (schema v1, docs/189 P2): N-SPC's vcmd 0x00 decodes as "ProgramChange" with the
    // source's program number in its operand byte. Appended at the end so the note-index expectations above
    // keep their event positions. Two of them: program 3 is PAST this fixture bank's two rows (unresolved, and
    // named as such), program 1 is INSIDE them and must resolve to the bank's row-order articulation id.
    lead.events.push_back(makeControl(0, "ProgramChange", 0xE4, 3));
    lead.events.push_back(makeControl(0, "ProgramChange", 0xE4, 1));
  }
  Track backing;
  backing.endTick = 48;
  {
    Event note = makeEvent(Category::Note, 0, "Note");
    note.opcode = 0x90;
    note.key = 72;
    note.duration = 16;
    note.deltaTime = 16;
    backing.events.push_back(note);
  }
  sequence.tracks = {lead, backing};
  sequence.noteCount = 4;
  return sequence;
}

Sequence makeSuzukiSequence() {
  Sequence sequence;
  sequence.ppqn = 48;
  sequence.driver = SourceDriver::SuzukiSnes;
  sequence.snesEcho.present = true;
  sequence.snesEcho.delay = 4;
  sequence.snesEcho.feedback = 0x20;
  sequence.snesEcho.volume = 90;
  sequence.snesEcho.fir = {0x0A, 0xF6, 0x0A, 0xF6, 0x0A, 0xF6, 0x0A, 0xF6};
  sequence.snesEcho.routingMask = 0x03;
  sequence.snesEcho.enabled = true;
  sequence.snesEcho.source = "suzuki fixture registers";

  Track track;
  track.endTick = 48;
  {
    Event tempo = makeEvent(Category::Tempo, 0, "Tempo");
    tempo.opcode = 0xD1;
    tempo.operandBytes = 1;
    tempo.raw = {100, 0, 0};
    tempo.operand = 100;
    track.events.push_back(tempo);
    track.events.push_back(makeControl(0, "Volume", 0xE2, 64));
    track.events.push_back(makeControl(0, "Pan", 0xE7, 64));
    Event echo = makeEvent(Category::Control, 0, "EchoOn");
    echo.opcode = 0xFA;
    echo.operandBytes = 0;  // the Suzuki enable command carries no operand
    track.events.push_back(echo);
    Event note = makeEvent(Category::Note, 0, "Note");
    note.opcode = 0x80;
    note.key = 64;
    note.duration = 16;
    note.deltaTime = 16;
    track.events.push_back(note);
  }
  sequence.tracks = {track};
  sequence.noteCount = 1;
  return sequence;
}

Sequence makeNesSequence(bool infiniteLoop) {
  Sequence sequence;
  sequence.ppqn = 48;
  sequence.driver = SourceDriver::Nes;
  Track track;
  track.endTick = 96;
  {
    Event tempo = makeEvent(Category::Tempo, 0, "TempoBpm");
    tempo.opcode = 0xE0;
    tempo.operandBytes = 2;
    tempo.operand = 120;  // FF2/FF3 land the BPM itself
    track.events.push_back(tempo);  // index 0

    Event start = makeEvent(Category::Loop, 0, "LoopStart");
    track.events.push_back(start);  // index 1

    Event note1 = makeEvent(Category::Note, 0, "Note");
    note1.opcode = 0x80;
    note1.key = 60;
    note1.duration = 24;
    note1.deltaTime = 24;
    track.events.push_back(note1);  // index 2

    Event note2 = makeEvent(Category::Note, 24, "Note");
    note2.key = 64;
    note2.duration = 24;
    note2.deltaTime = 24;
    track.events.push_back(note2);  // index 3

    Event close = makeEvent(infiniteLoop ? Category::Jump : Category::Loop, 48,
                            infiniteLoop ? "LoopForever" : "LoopUntil");
    close.target = 1;  // the LoopStart's event index
    close.operand = infiniteLoop ? 0 : 3;
    track.events.push_back(close);  // index 4

    track.events.push_back(makeControl(0, "Volume", 0xE0, 15));  // a level event: named, not projected

    Event kick = makeEvent(Category::Note, 72, "Note");  // the FF3 kick has no pitch in the model
    kick.opcode = 0x80;
    kick.key = -1;
    kick.duration = 8;
    track.events.push_back(kick);
  }
  sequence.tracks = {track};
  sequence.noteCount = 3;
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
  strings.sourceBrrBytes = 288;  // a BRR row from the snapshot: 16-byte blocks + header
  akseq::play::AkaoArticulation horn;
  horn.unityKey = 57;
  // THE LOOP-GRID CORRECTION PIN (measured 2026-11-15, the SMRPG oracle A/B). The builders fold the PSX
  // transcode's loop-stretch compensation into `fineTuneCents` for the Player's transcode law; the native
  // S-DSP engine sounds the ORIGINAL BRR and must NOT consume it - Flower Garden 103's lead row carried a
  // +417.7c correction for its 44100 Hz store and played +417c sharp until the projection stripped it. This
  // row mirrors that fold shape: fine -2 plus a folded +418 correction at a 44100 store (zero rate shift, so
  // the assertion isolates the correction term alone). The projection must read -2, not 416.
  horn.fineTuneCents = -2 + 418;
  horn.loopPitchCorrectionCents = 418;
  horn.spuLoop = 0x2010;
  horn.sourceBrrBytes = 144;
  bank.articulations = {strings, horn};
  bank.articulationNames = {"strings", "horn"};
  return bank;
}

std::string reportText(const std::vector<std::string>& report) {
  std::string text;
  for (const std::string& line : report) text += line + "\n";
  return text;
}

// A NES-SHAPED BANK: two rows plus the 128-entry program map every NES builder fills (`nes_bank.h`'s
// `program = voice * 16 + index` contract). Without the map a program past the rows is unresolvable, which is the
// right answer for a bank that states no map - so the instrument-timeline fixture needs the map to exercise the
// production law.
akseq::play::AkaoBank makeNesBank() {
  akseq::play::AkaoBank bank = makeBank();
  bank.programMap.assign(128, -1);
  bank.programMap[0] = 0;    // pulse 12.5 % block
  bank.programMap[16] = 1;   // pulse 25 % block
  bank.programMap[117] = 0;  // noise-periodic block, code 5
  return bank;
}

}  // namespace

int main() {
  using namespace akseq::hub;

  std::printf("== n-spc projection: timing, notes, tracks ==\n");
  const Sequence ninSpc = makeNinSpcSequence();
  const akseq::play::AkaoBank bank = makeBank();
  SourceByteProjectionOptions options;
  options.sourceDriver = "actraiser";
  options.sourceName = "fixture song";
  options.sourceContainer = "fixture.spc";
  const SourceByteProjectionResult projection = projectSourceByteSequence(ninSpc, &bank, options);
  const HubScore& score = projection.score;

  check(score.provenance.sourceDriver == "actraiser", "provenance: the caller's source driver id is carried");
  check(score.provenance.nativeAnchor, "provenance: the native anchor flag is carried");
  check(score.timing.ticksPerQuarter == 48, "timing: 48 ticks per quarter is carried from the model");
  check(score.timing.tempoMap.size() == 1 &&
            std::abs(score.timing.tempoMap[0].bpm - 78.125) < 1e-9,
        "timing: the N-SPC tempo law gives 625*32/256 = 78.125 BPM");
  // THE FIXED SFX PERIOD IS AUTHORITATIVE (docs/189 189.24): an effect route carries the driver's tick on the model, and it
  // must REPLACE the stream's SFX-gated composer tempo (78.125 here) - 33764 is the measured ActRaiser effect period.
  {
    Sequence sfx = makeNinSpcSequence();
    sfx.headTempoPeriod = 33764;
    sfx.headTempoOverridesStream = true;  // the authoritative SFX clock (release 0.8.20 flag)
    const SourceByteProjectionResult sfxProjection = projectSourceByteSequence(sfx, &bank, options);
    check(sfxProjection.score.timing.tempoMap.size() == 1 &&
              std::abs(sfxProjection.score.timing.tempoMap[0].bpm - 157.043) < 0.01,
          "timing: the model's fixed SFX period replaces the stream's SFX-gated tempo");
  }
  // A N-SPC TEMPO FADE RAMPS LINEARLY OVER `raw[0]` TICKS TO ITS TARGET AT `tick + raw[0]`.
  {
    Sequence faded = makeNinSpcSequence();
    Event fade = makeEvent(Category::Tempo, 48, "TempoFade");
    fade.opcode = 0xE6;
    fade.operandBytes = 2;
    fade.raw[0] = 32;  // duration in ticks (48 -> 80)
    fade.raw[1] = 64;  // target: BPM = 625*64/256 = 156.25
    faded.tracks[0].events.push_back(fade);
    const SourceByteProjectionResult fadedProjection =
        projectSourceByteSequence(faded, &bank, options);
    bool landedAtEnd = false;
    bool sawIntermediate = false;
    for (const HubTempoPoint& point : fadedProjection.score.timing.tempoMap) {
      if (point.tick == 80 && std::abs(point.bpm - 156.25) < 1e-9) landedAtEnd = true;
      if (point.tick > 48 && point.tick < 80 && point.bpm > 97.65625 && point.bpm < 156.25) {
        sawIntermediate = true;
      }
    }
    check(landedAtEnd && sawIntermediate,
          "timing: a tempo fade ramps linearly across its duration and lands target BPM at tick + raw[0]");
    check(reportText(fadedProjection.report).find("tempo fade(s) land their TARGET tempo") !=
              std::string::npos,
          "timing: the report states the tempo fade projection");
  }
  check(score.tracks.size() == 2, "tracks: both model tracks are projected");
  check(score.tracks[0].notes.size() == 3, "notes: lead has two melodic notes plus the percussion hit");
  check(score.tracks[1].notes.size() == 1, "notes: the backing track's note is projected");
  check(score.tracks[0].notes[0].startTick == 0 && std::abs(score.tracks[0].notes[0].pitch - 60.0) < 1e-9,
        "notes: the first note's tick and key are carried as start/pitch");
  const std::int32_t expectedAudible =
      akseq::codec::akao::audibleTicksOfNote(ninSpc.tracks[0], 5);  // index of the first Note event
  check(score.tracks[0].notes[0].durationTicks == expectedAudible,
        "notes: the note carries the driver's audible length (expected " +
            std::to_string(expectedAudible) + ", got " +
            std::to_string(score.tracks[0].notes[0].durationTicks) + ")");
  check(expectedAudible > static_cast<std::int32_t>(ninSpc.tracks[0].events[5].duration),
        "notes: the following tie extends the first note's audible length");
  check(std::abs(score.tracks[0].notes[0].velocity - 126.0 / 127.0) < 1e-9,
        "notes: velocity is the driver's own note-param table value (index 15 = $FC/2 over 127), not 1.0");
  // PROGRAM TIMELINE (schema v1, docs/189 P2): the source's own program number reaches the hub, and a program
  // that is inside the bank's rows resolves to the row's OWN id (the bank's build order is the family's
  // instrument/SRCN order); a program past the rows stays unresolved and is counted, never pointed at a
  // guessed articulation.
  check(score.tracks[0].programs.size() == 2, "programs: both program changes are projected");
  if (score.tracks[0].programs.size() == 2) {
    check(score.tracks[0].programs[0].tick == 0 && score.tracks[0].programs[0].program == 3 &&
              score.tracks[0].programs[0].instrumentId.empty(),
          "programs: a program past the bank's rows keeps its number and claims no instrument id");
    check(score.tracks[0].programs[1].program == 1 &&
              score.tracks[0].programs[1].instrumentId == "n-spc:art:1",
          "programs: a program inside the bank's rows resolves to the row-order articulation id");
  }
  check(score.tracks[1].programs.empty(), "programs: a track with no program command gets no assignment");
  check(score.timing.lengthTicks == 96, "timing: the song length covers the longest track end tick");

  std::printf("== n-spc projection: effect lanes and echo ==\n");
  const auto hasControl = [&score](std::size_t track, HubLevelParam param) {
    for (const HubControlPoint& control : score.tracks[track].controls) {
      if (control.param == param) return true;
    }
    return false;
  };
  check(hasControl(0, HubLevelParam::Volume), "controls: the volume command becomes a volume breakpoint");
  check(hasControl(0, HubLevelParam::Pan), "controls: the pan command becomes a pan breakpoint");
  check(hasControl(0, HubLevelParam::ReverbSend),
        "controls: the EON routing becomes a per-track reverb-send breakpoint");
  bool volumeInRange = true;
  for (const HubControlPoint& control : score.tracks[0].controls) {
    if (control.param == HubLevelParam::Volume &&
        (control.value < 0.0 || control.value > 1.0)) {
      volumeInRange = false;
    }
    if (control.param == HubLevelParam::Pan && (control.value < -1.0 || control.value > 1.0)) {
      volumeInRange = false;
    }
  }
  check(volumeInRange, "controls: level values stay in the hub's 0..1 / -1..1 ranges");
  check(score.echo.has_value(), "echo: the captured S-DSP state reaches the hub");
  if (score.echo.has_value()) {
    check(score.echo->enabled && score.echo->delayUnits16Ms == 3 && score.echo->feedbackSigned == -90,
          "echo: enabled/delay/signed feedback are the captured hardware values");
    check(std::abs(score.echo->volume - 100.0 / 127.0) < 1e-9,
          "echo: EVOL is normalised to 0..1");
    check(score.echo->routingMask == 0x05 && score.echo->fir[0] == 1 && score.echo->fir[1] == -2 &&
              score.echo->fir[2] == 3,
          "echo: the EON routing and signed FIR coefficients are carried");
  }

  std::printf("== n-spc projection: bank identities and named losses ==\n");
  check(score.instruments.size() == 2 && score.samples.size() == 2,
        "bank: one instrument and one sample per articulation");
  check(score.instruments[0].id == "n-spc:art:0" && score.instruments[0].name == "strings",
        "bank: the ids are namespaced by the family and the bank's own name is kept");
  // THE ENGINE'S PITCH LAW (measured 2026-11-14, the Lufia corpus A/B - the user's "all of the SNES drivers are
  // broken in the same way"): the native S-DSP engine sounds the ORIGINAL BRR at the S-DSP's own 32 kHz cursor,
  // and the key fields are the UNFOLDED driver law - rateTuningShift(storedRate) is exactly the fold the bank
  // builders applied so a 44100-unity register plays the RESAMPLED PSX bank sample; consuming it double-counted
  // the stored rate and detuned every row by S*S/(44100*32000). This fixture states no stored rate, so the
  // recorded 44100 has a ZERO shift: root 60 / cents 3 stand unchanged, only the declared rate is the cursor's.
  check(score.samples[0].encoding == "brr" && score.samples[0].sampleRate == 32000,
        "bank: a BRR source row is declared at the S-DSP's 32 kHz cursor, which is what the engine sounds");
  check(score.samples[0].rootKey == 60 && score.samples[0].tuneCents == 3 &&
            score.samples[0].encodedBytes == 288,
        "bank: unity key, fine tune and the recorded source BRR size are carried");
  check(score.samples[1].tuneCents == -2,
        "bank: the transcode's folded loop-grid correction is stripped from the engine's cents "
        "(a correction that keeps the RESAMPLED row's loop on grid must not detune the native row)");
  const std::string report = reportText(projection.report);
  check(report.find("NOT projected") != std::string::npos &&
            report.find("vibrato depth point") != std::string::npos,
        "report: the unmeasured vibrato lane is named, not fabricated");
  // THE VELOCITY LAW REPLACED THE OLD "no per-note velocity" GAP (docs/132 §2.3, commit 538b39ce): the note
  // param's nibble now reaches the hub through the driver's own sixteen-entry table, so the report states THAT
  // rather than a missing field.
  check(report.find("velocity nibble") != std::string::npos,
        "report: the velocity nibble's table law is stated");
  check(report.find("row-order articulation id") != std::string::npos,
        "report: the program→instrument resolution gap is named, not fabricated");
  check(report.find("percussion note") != std::string::npos,
        "report: the percussion notes' schema gap is named");
  check(report.find("hub loop is None") != std::string::npos,
        "report: a loop the caller did not supply is stated, not invented");

  std::printf("== n-spc projection: caller-supplied loop, schema round-trip, planner ==\n");
  SourceByteProjectionOptions loopOptions = options;
  loopOptions.loopStartTick = 96;
  loopOptions.loopEndTick = 192;
  loopOptions.loopKind = HubLoopKind::Infinite;
  const SourceByteProjectionResult looped = projectSourceByteSequence(ninSpc, &bank, loopOptions);
  check(looped.score.timing.loop.kind == HubLoopKind::Infinite &&
            looped.score.timing.loop.startTick == 96 && looped.score.timing.loop.endTick == 192,
        "loop: ticks supplied from the caller's playlist are carried");
  const std::optional<std::string> json = hubScoreToJson(score);
  check(json.has_value(), "schema: the projection serialises");
  if (json.has_value()) {
    const std::optional<HubScore> reparsed = hubScoreFromJson(*json);
    check(reparsed.has_value(), "schema: the projection reads back through the strict reader");
    if (reparsed.has_value()) {
      check(reparsed->tracks.size() == 2 && reparsed->tracks[0].notes.size() == 3 &&
                reparsed->timing.tempoMap.size() == 1 && reparsed->echo.has_value(),
            "schema: the round trip keeps the tracks, notes, tempo point and echo state");
    }
  }
  const PlannedScore planned = planHubScore(score, "ff7");
  const LedgerAudit audit = auditFidelityLedger(score, planned);
  check(audit.complete, "planner: the fidelity ledger accounts for every difference on ff7");
  const PlannedScore unknownTarget = planHubScore(score, "actraiser");
  check(auditFidelityLedger(score, unknownTarget).complete,
        "planner: an unknown target bakes everything and the ledger still accounts for it");

  std::printf("== suzuki projection: family tempo law, lanes, echo ==\n");
  const Sequence suzuki = makeSuzukiSequence();
  SourceByteProjectionOptions suzukiOptions;
  suzukiOptions.sourceDriver = "sd3";
  suzukiOptions.sourceName = "suzuki fixture song";
  const SourceByteProjectionResult suzukiProjection =
      projectSourceByteSequence(suzuki, &bank, suzukiOptions);
  const HubScore& suzukiScore = suzukiProjection.score;
  check(suzukiScore.timing.tempoMap.size() == 1 &&
            std::abs(suzukiScore.timing.tempoMap[0].bpm - 100.0) < 1e-9,
        "suzuki: the family law gives 10000/100 = 100 BPM");
  check(suzukiScore.tracks.size() == 1 && suzukiScore.tracks[0].notes.size() == 1,
        "suzuki: the track and its note are projected");
  check(!suzukiScore.tracks[0].controls.empty(),
        "suzuki: the driver-aware lanes produce control breakpoints too");
  check(suzukiScore.echo.has_value(), "suzuki: the captured S-DSP echo state is projected");
  // THE EVOL REGISTER IS SIGNED (user report 2026-11-15: "some echo settings are way off"). SD3's 101 Not Awaken
  // carries EVOL = $DC = 220, which as the hardware means it is -36: the old raw `/127` published 1.732 and the
  // engine clamped the wet return to full scale. The hub carries the magnitude.
  {
    Sequence signedEcho = makeSuzukiSequence();
    signedEcho.snesEcho.volume = 0xDC;  // -36 as a signed register
    const SourceByteProjectionResult signedProjection =
        projectSourceByteSequence(signedEcho, &bank, suzukiOptions);
    check(signedProjection.score.echo.has_value() &&
              std::abs(signedProjection.score.echo->volume - 36.0 / 127.0) < 1e-9,
          "suzuki: a negative EVOL register becomes its 0..1 magnitude, not an unsigned byte above 1.0");
    check(reportText(signedProjection.report).find("NEGATIVE EVOL") != std::string::npos,
          "suzuki: the report names the wet-phase inversion the hub cannot carry");
  }
  // SUZUKI SLUR LAW: SlurOn..SlurOff with a same-key note extends the preceding note instead of re-attacking.
  {
    Sequence slurSeq = makeSuzukiSequence();
    auto& evs = slurSeq.tracks[0].events;
    std::size_t noteIdx = 0;
    while (noteIdx < evs.size() && evs[noteIdx].category != Category::Note) ++noteIdx;
    const std::int32_t t1 = evs[noteIdx].tick + evs[noteIdx].duration;
    Event slurOn;
    slurOn.tick = t1;
    slurOn.category = Category::Control;
    slurOn.mnemonic = "SlurOn";
    Event slurNote;
    slurNote.tick = t1;
    slurNote.duration = 24;
    slurNote.category = Category::Note;
    slurNote.key = evs[noteIdx].key;
    slurNote.mnemonic = "Note";
    Event slurOff;
    slurOff.tick = t1 + 24;
    slurOff.category = Category::Control;
    slurOff.mnemonic = "SlurOff";
    evs.insert(evs.begin() + static_cast<std::ptrdiff_t>(noteIdx + 1), {slurOn, slurNote, slurOff});
    slurSeq.tracks[0].endTick = t1 + 24;
    const SourceByteProjectionResult slurProj = projectSourceByteSequence(slurSeq, &bank, suzukiOptions);
    check(slurProj.score.tracks[0].notes.size() == 1 &&
              slurProj.score.tracks[0].notes[0].durationTicks >= evs[noteIdx].duration + 24,
          "suzuki: a same-key note inside SlurOn..SlurOff extends the preceding note instead of re-attacking");
  }
  // A SUZUKI KIT HIT WITH NO BANK ROW IS SILENT, NOT THE TRACK'S INSTRUMENT (user report 2026-11-15: "drums play
  // as sawtooth notes"; the byte-level law measured 2026-11-15 on the 103 SMRPG snapshots).
  //
  // The driver's percussion handler ($0FE9 on SMRPG) reads the zero-page kit entry's PROGRAM and loads THAT
  // (`CALL $1260`), then the entry's pan/volume/pitch key. There is no path back to the track's own instrument, so
  // a kit slot whose program this song never loaded (its SRCN is $FF in the driver's own table) sounds NOTHING -
  // measured: 717 such stale slots across the corpus, and the only hits that reach them are 10 in "999 Enter
  // Battle", where the projection used to play the track's melodic row transposed by the drum key (an audible
  // pitched tone where the hardware is silent). This fixture is the smallest shape of that: one drum row (key 60)
  // in the bank, two hits (key 60 and key 61): the routed one keeps its program change, the other must not be
  // projected as a sounding note at all and must be counted in the report.
  {
    akseq::play::AkaoBank kitBank = makeBank();
    akseq::play::AkaoArticulation drum;
    drum.unityKey = 60;
    drum.percussionIndex = 0;
    drum.percussionPan = 64;
    drum.drumUnityKey = 60;
    drum.spuLoop = 0x2010;
    kitBank.articulations.push_back(drum);
    kitBank.articulationNames.push_back("kick");

    Sequence kitSeq = makeSuzukiSequence();
    auto& kitEvents = kitSeq.tracks[0].events;
    Event hit = makeEvent(Category::Note, 0, "Percussion");
    hit.opcode = 0xB0;
    hit.key = 60;  // noteIndex 0: the kit bank HAS this row
    hit.duration = 8;
    hit.deltaTime = 8;
    kitEvents.push_back(hit);
    Event staleHit = makeEvent(Category::Note, 8, "Percussion");
    staleHit.opcode = 0xB0;
    staleHit.key = 61;  // noteIndex 1: no row - a stale zero-page slot in the snapshot
    staleHit.duration = 8;
    staleHit.deltaTime = 8;
    kitEvents.push_back(staleHit);
    kitSeq.tracks[0].endTick = 16;

    const SourceByteProjectionResult kitProjection = projectSourceByteSequence(kitSeq, &kitBank, suzukiOptions);
    const HubScore& kitScore = kitProjection.score;
    std::size_t percussionNotesProjected = 0;
    for (const HubNote& note : kitScore.tracks[0].notes) {
      if (std::abs(note.pitch - 61.0) < 1e-9) ++percussionNotesProjected;
    }
    check(percussionNotesProjected == 0,
          "suzuki: a kit hit whose key has no drum row is SILENT, not sounded at the track's instrument");
    check(kitScore.tracks[0].notes.size() == 2,
          "suzuki: the routed hit (key 60) and the track's own melodic note still project");
    const std::string kitReport = reportText(kitProjection.report);
    check(kitReport.find("SILENT") != std::string::npos &&
              kitReport.find("SRCN is $FF") != std::string::npos,
          "suzuki: the report names the silent hit and why the snapshot cannot sound it");
  }
  const std::string suzukiReport = reportText(suzukiProjection.report);
  check(suzukiReport.find("suzuki projection") != std::string::npos &&
            suzukiReport.find("10000/operand") != std::string::npos,
        "suzuki: the report names the family and its tempo law");

  std::printf("== source-byte projection: other drivers are refused ==\n");
  Sequence akaoSequence = makeNinSpcSequence();
  akaoSequence.driver = SourceDriver::Akao;
  const SourceByteProjectionResult refused = projectSourceByteSequence(akaoSequence, &bank, options);
  check(refused.score.tracks.empty() &&
            reportText(refused.report).find("REFUSED") != std::string::npos,
        "refusal: an AKAO document is not silently projected by the source-byte adapter");

  std::printf("== nes projection: timing, notes, loop edges, named gaps ==\n");
  const Sequence nes = makeNesSequence(false);
  NesProjectionOptions nesOptions;
  nesOptions.sourceDriver = "ff2";
  nesOptions.sourceName = "nes fixture song";
  const NesProjectionResult nesProjection = projectNesSequence(nes, &bank, nesOptions);
  const HubScore& nesScore = nesProjection.score;
  check(nesScore.timing.tempoMap.size() == 1 &&
            std::abs(nesScore.timing.tempoMap[0].bpm - 120.0) < 1e-9,
        "nes: the TempoBpm command is carried as BPM");
  check(nesScore.tracks.size() == 1 && nesScore.tracks[0].notes.size() == 2,
        "nes: the pitched notes are projected and the key-less kick is not given an invented pitch");
  check(nesScore.tracks[0].notes[0].startTick == 0 &&
            std::abs(nesScore.tracks[0].notes[0].pitch - 60.0) < 1e-9,
        "nes: the first note's tick and key are carried");
  check(nesScore.timing.loop.kind == HubLoopKind::Counted &&
            nesScore.timing.loop.startTick == 0 && nesScore.timing.loop.endTick == 48 &&
            nesScore.timing.loop.executions == 3,
        "nes: the LoopStart/LoopUntil edge pair becomes the hub's counted loop");
  check(!nesScore.echo.has_value(), "nes: the family has no S-DSP echo, so echo is null");
  check(nesScore.instruments.size() == 2 && nesScore.instruments[0].id == "nes:art:0",
        "nes: the transcoded bank identities are namespaced 'nes:'");
  const std::string nesReport = reportText(nesProjection.report);
  check(nesReport.find("nes projection") != std::string::npos &&
            nesReport.find("no per-note velocity") != std::string::npos,
        "nes: the report names the family and the stated velocity default");
  check(nesReport.find("key-less percussion note") != std::string::npos &&
            nesReport.find("NOT projected") != std::string::npos,
        "nes: the key-less percussion note and the unprojected level lane are named");
  const Sequence nesInfinite = makeNesSequence(true);
  const NesProjectionResult infinite = projectNesSequence(nesInfinite, &bank, nesOptions);
  check(infinite.score.timing.loop.kind == HubLoopKind::Infinite,
        "nes: a LoopForever edge pair becomes the hub's infinite loop");
  const NesProjectionResult wrong = projectNesSequence(ninSpc, &bank, nesOptions);
  check(wrong.score.tracks.empty() && reportText(wrong.report).find("REFUSED") != std::string::npos,
        "nes: a non-NES sequence is refused by name");

  // ---- THE NES INSTRUMENT TIMELINE (user report 2026-11-15) ------------------------------------------
  //
  // "the tones are no longer perfect 12.5/25/50/75 % square waves ... tones aren't mapped correctly, the NES
  // kick dpcm is not working, noise doesn't sound correct anymore". The projection carried NO program at all:
  // FF1's `$E0-$EF` envelope pattern (`EnvPattern`, program 28 = pulse-25 % block), FF2/FF3's `$F5-$F7`
  // (`Instrument`, program 16 = the 25 % pulse) and FF3's noise re-arm (`NoiseOn`, a period code) were counted
  // as "other control events" and dropped, so every plan note reached the engine with `program = -1` and the
  // renderer picked voices by track order at a hard-coded 50 % duty.
  std::printf("== nes projection: the instrument timeline ==\n");
  {
    const akseq::play::AkaoBank nesInstrBank = makeNesBank();
    Sequence withInstruments = makeNesSequence(false);
    Track& lead = withInstruments.tracks[0];
    // FF1 pulse 2: EnvPattern `$E0 | pattern`, program nesProgramNumber(Pulse12, 0) = 0.
    Event envPattern = makeControl(0, "EnvPattern", 0xE0, 0);
    envPattern.operand = 0;
    lead.events.insert(lead.events.begin(), envPattern);
    // FF3 noise: a per-hit period code re-arm, as `landFf3Track` lands it (bit 0x80 = the periodic tap).
    Event noiseOn = makeControl(0, "NoiseOn", 0xC8, 0);
    noiseOn.operand = 0x80 | 5;  // periodic tap, code 5
    lead.events.insert(lead.events.begin() + 1, noiseOn);
    // FF2/FF3 melodic timbre: program nesProgramNumber(Pulse25, 0) = 16.
    Event instrument = makeControl(0, "Instrument", 0xF6, 0);
    instrument.operand = 16;
    lead.events.insert(lead.events.begin() + 2, instrument);

    const NesProjectionResult instrumented =
        projectNesSequence(withInstruments, &nesInstrBank, nesOptions);
    const HubTrack& first = instrumented.score.tracks[0];
    bool sawEnvPattern = false;
    bool sawNoiseCode = false;
    bool sawInstrument = false;
    for (const HubProgramChange& change : first.programs) {
      if (change.program == 0) sawEnvPattern = true;
      if (change.program == (7 * 16 + 5)) sawNoiseCode = true;  // NoisePeriodic block, code 5
      if (change.program == 16) sawInstrument = true;
    }
    check(sawEnvPattern, "nes: an FF1 EnvPattern event becomes a program change (pulse 12.5 % block)");
    check(sawInstrument, "nes: an FF2/FF3 Instrument event becomes a program change (pulse 25 % block)");
    check(sawNoiseCode,
          "nes: an FF3 NoiseOn re-arm becomes a program change onto the voice's period-code row "
          "(periodic tap, code 5)");
    bool anyUnresolved = false;
    for (const HubProgramChange& change : first.programs) {
      if (change.instrumentId.empty()) anyUnresolved = true;
    }
    check(!anyUnresolved, "nes: every projected instrument event resolves to a bank row's id");
    const std::string instrumentReport = reportText(instrumented.report);
    check(instrumentReport.find("instrument event(s) projected as program change(s)") !=
              std::string::npos,
          "nes: the report says the instrument events reached the plan");
  }

  std::printf("== n-spc projection: PitchSlide readahead timing, +24 scale, and transpose ==\n");
  {
    const auto makeSlideSeq = [](std::int32_t slideTick, std::int32_t slideKey,
                                 int noteKey, std::uint8_t noteOpcode,
                                 std::uint8_t delay, std::uint8_t len, std::uint8_t targetRaw) {
      Sequence s;
      s.ppqn = 48;
      s.driver = SourceDriver::NinSnes;
      Track tr;
      tr.endTick = 48;
      Event tempo = makeEvent(Category::Tempo, 0, "Tempo");
      tempo.opcode = 0xE7;
      tempo.operandBytes = 1;
      tempo.raw = {48, 0, 0};
      tempo.operand = 48;
      tr.events.push_back(tempo);
      Event n = makeEvent(Category::Note, 0, "Note");
      n.opcode = noteOpcode;
      n.key = noteKey;
      n.duration = 34;
      n.deltaTime = 36;
      tr.events.push_back(n);
      Event slide = makeEvent(Category::Control, slideTick, "PitchSlide");
      slide.opcode = 0xF9;
      slide.operandBytes = 3;
      slide.raw = {delay, len, targetRaw};
      slide.key = slideKey;
      tr.events.push_back(slide);
      s.tracks.push_back(std::move(tr));
      return s;
    };

    // Case 1: pre-readahead layout (PitchSlide tick == note end tick 36, key == -1).
    const Sequence pre = makeSlideSeq(36, -1, 68, 0xAC, 6, 8, 0xAD);
    const SourceByteProjectionResult preProj = projectSourceByteSequence(pre, &bank, options);
    check(preProj.score.tracks[0].slides.size() == 1 &&
              preProj.score.tracks[0].slides[0].tick == 6 &&
              preProj.score.tracks[0].slides[0].durationTicks == 8 &&
              std::abs(preProj.score.tracks[0].slides[0].endPitch - 69.0) < 1e-6,
          "n-spc PitchSlide: pre-readahead layout anchors to noteStart + delay (6) and +24 scale (69.0)");

    // Case 2: re-anchored layout (PitchSlide already at note start tick 0, key == 69).
    const Sequence post = makeSlideSeq(0, 69, 68, 0xAC, 6, 8, 0xAD);
    const SourceByteProjectionResult postProj = projectSourceByteSequence(post, &bank, options);
    check(postProj.score.tracks[0].slides.size() == 1 &&
              postProj.score.tracks[0].slides[0].tick == 6 &&
              postProj.score.tracks[0].slides[0].durationTicks == 8 &&
              std::abs(postProj.score.tracks[0].slides[0].endPitch - 69.0) < 1e-6,
          "n-spc PitchSlide: re-anchored layout gives identical tick (6) and endPitch (69.0)");

    // Case 3: transposed note (opcode 0xA2 -> untranposed 58, key 48 => -10 transpose) -> $A4 bends to 50.0.
    const Sequence transposed = makeSlideSeq(36, -1, 48, 0xA2, 0, 15, 0xA4);
    const SourceByteProjectionResult trProj = projectSourceByteSequence(transposed, &bank, options);
    check(trProj.score.tracks[0].slides.size() == 1 &&
              trProj.score.tracks[0].slides[0].tick == 0 &&
              trProj.score.tracks[0].slides[0].durationTicks == 15 &&
              std::abs(trProj.score.tracks[0].slides[0].endPitch - 50.0) < 1e-6,
          "n-spc PitchSlide: recovers effective transpose (-10) so $A2->$A4 bends +2 (48 -> 50)");

    const auto readFile = [](const std::filesystem::path& path, std::vector<std::uint8_t>& outBytes) {
      std::ifstream f(path, std::ios::binary);
      if (!f) return false;
      outBytes.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
      return !outBytes.empty();
    };
    const auto findFixture = [](const char* rel) -> std::filesystem::path {
      for (const char* prefix : {"", "../", "../../"}) {
        const std::filesystem::path p = std::filesystem::path(prefix) / rel;
        if (std::filesystem::exists(p)) return p;
      }
      return {};
    };

    if (const auto p = findFixture("SMKSNES/06 Race Start.spc"); !p.empty()) {
      std::vector<std::uint8_t> spc;
      if (readFile(p, spc)) {
        const auto dec = akseq::codec::snes::decodeNinSpcSpc(spc);
        check(dec.ok(), "fixture: decode SMKSNES/06 Race Start.spc");
        if (dec.ok()) {
          SourceByteProjectionOptions smkOpts = options;
          smkOpts.sourceDriver = "smas";
          const auto res = projectSourceByteSequence(dec.value.sequence, nullptr, smkOpts);
          check(res.score.tracks.size() > 1 && !res.score.tracks[1].slides.empty() &&
                    !res.score.tracks[1].notes.empty(),
                "SMKSNES 06 Race Start: track 1 projects slides and notes");
          if (res.score.tracks.size() > 1 && !res.score.tracks[1].slides.empty() &&
              !res.score.tracks[1].notes.empty()) {
            const auto& s0 = res.score.tracks[1].slides[0];
            const auto& n0 = res.score.tracks[1].notes[0];
            check(s0.tick == 0 && s0.durationTicks == 15 &&
                      std::abs((s0.endPitch - n0.pitch) - 2.0) < 1e-6,
                  "SMKSNES 06 Race Start: first track-1 slide starts at tick 0, len 15, +2.0 semitones");
          }
        }
      }
    }
    if (const auto p = findFixture("SMKSNES/21 Rainbow Road.spc"); !p.empty()) {
      std::vector<std::uint8_t> spc;
      if (readFile(p, spc)) {
        const auto dec = akseq::codec::snes::decodeNinSpcSpc(spc);
        check(dec.ok(), "fixture: decode SMKSNES/21 Rainbow Road.spc");
        if (dec.ok()) {
          SourceByteProjectionOptions smkOpts = options;
          smkOpts.sourceDriver = "smas";
          const auto res = projectSourceByteSequence(dec.value.sequence, nullptr, smkOpts);
          check(res.score.tracks.size() > 2 && !res.score.tracks[2].slides.empty() &&
                    !res.score.tracks[2].notes.empty(),
                "SMKSNES 21 Rainbow Road: track 2 projects slides and notes");
          if (res.score.tracks.size() > 2 && !res.score.tracks[2].slides.empty() &&
              !res.score.tracks[2].notes.empty()) {
            const auto& s0 = res.score.tracks[2].slides[0];
            const auto& n0 = res.score.tracks[2].notes[0];
            check(s0.tick == 6 && s0.durationTicks == 8 &&
                      std::abs((s0.endPitch - n0.pitch) - 1.0) < 1e-6,
                  "SMKSNES 21 Rainbow Road: first track-2 slide starts at tick 6, len 8, +1.0 semitone");
          }
        }
      }
    }
    if (const auto p = findFixture("SMKSNES/11 Ghost Valley.spc"); !p.empty()) {
      std::vector<std::uint8_t> spc;
      if (readFile(p, spc)) {
        const auto dec = akseq::codec::snes::decodeNinSpcSpc(spc);
        check(dec.ok(), "fixture: decode SMKSNES/11 Ghost Valley.spc");
        if (dec.ok()) {
          SourceByteProjectionOptions smkOpts = options;
          smkOpts.sourceDriver = "smas";
          const auto res = projectSourceByteSequence(dec.value.sequence, nullptr, smkOpts);
          check(res.score.tracks.size() > 1 && !res.score.tracks[1].slides.empty() &&
                    !res.score.tracks[1].notes.empty(),
                "SMKSNES 11 Ghost Valley: track 1 projects slides and notes");
          if (res.score.tracks.size() > 1 && !res.score.tracks[1].slides.empty() &&
              !res.score.tracks[1].notes.empty()) {
            const auto& s0 = res.score.tracks[1].slides[0];
            const auto& n0 = res.score.tracks[1].notes[0];
            check(s0.tick == 22 && s0.durationTicks == 40 &&
                      std::abs((s0.endPitch - n0.pitch) - (-5.0)) < 1e-6,
                  "SMKSNES 11 Ghost Valley: first track-1 slide starts at tick 22, len 40, -5.0 semitones");
          }
        }
      }
    }
    if (const auto p = findFixture("ActRaiser1and2/1/01 Opening.spc"); !p.empty()) {
      std::vector<std::uint8_t> spc;
      if (readFile(p, spc)) {
        const auto dec = akseq::codec::snes::decodeNinSpcSpc(spc);
        check(dec.ok(), "fixture: decode ActRaiser1and2/1/01 Opening.spc");
        if (dec.ok()) {
          const auto res = projectSourceByteSequence(dec.value.sequence, nullptr, options);
          bool foundOctaveSlide = false;
          for (const HubTrack& tr : res.score.tracks) {
            for (const HubPitchSlide& s : tr.slides) {
              if (s.durationTicks == 18 && std::abs(s.endPitch - 82.0) < 1e-6) {
                for (const HubNote& n : tr.notes) {
                  if (n.startTick + 30 == s.tick && std::abs(n.pitch - 70.0) < 1e-6) {
                    foundOctaveSlide = true;
                  }
                }
              }
            }
          }
          check(foundOctaveSlide,
                "ActRaiser 01 Opening: $AE->$BA slide bends +12 semitones (70 -> 82) at noteStart + 30");
        }
      }
    }
  }

  std::printf("source-byte projection: %d check(s), %d failure(s)\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
