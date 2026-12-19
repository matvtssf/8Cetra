// Akao Sequencer — music editing bug hunt gate (2026-12-19).
//
// Fixture-free counterexamples for the note-moving cascade bugs and volume/velocity/mixer no-op bugs:
//   [1] Model-only AKAO (`seq.length == 0`: IT, MIDI, N64, GC, Wii, FFX, NDS, Sony SEQ, FF8, FF9)
//       `moveNoteStart` must NOT collapse silent gaps of subsequent notes or refuse non-FF7-table ticks.
//   [2] Model-only AKAO `setNoteKeyAcrossOctaves` must NOT mutate `seq.size`/`seq.length` away from 0,
//       insert bogus `0xA5 00` (SetOctave 0) dropping later notes by 5 octaves, or shift other tracks' offsets.
//   [3] Model-only AKAO `setNoteDuration` must accept arbitrary positive tick lengths (e.g. 120-ppq grids).
//   [4] Byte-stream AKAO (`seq.length > 0`: FF7 PSF, SNES AKAO) length-changing edits (`shiftFrom`) must
//       update PC-relative 16-bit branch operands (`0xF0`, `0xEF`, `0xEE`, `0xEC`) and `seq.drumKits[k].target`.
//   [5] Source-byte documents (`NinSnes`, `SuzukiSnes`, `LufiaSnes`, `CapcomSnes`) must expose editable
//       `LevelNode`s for dialect volume commands, ignore Note bytes `0xA3`/`0xA8`/`0xA9`, and assign unique
//       offsets when adding multiple volume events.
//   [6] N64 Volume (`0xA8 Expression`) edits must reach `projectPsxSequence` (`HubScore` & `N64Renderer`)
//       instead of being dropped by `n64VelocityOnlyExpression`.
//   [7] `play::buildSessionPlan` must forward `NoteVelocities` (`request.velocities`) to `projectDocument`
//       so IT/MIDI velocity edits reach native playback engines.
//   [8] Native `play::Renderer` (`SdspRenderer` / `NesApuRenderer`) must honour per-track Mixer Gain & Pan
//       overrides (`setTrackGain` / `setTrackPan`), matching `Player`.
//   [9] `hub::bakeAkaoLevelLanes` must assign unique non-zero `Event::offset`s and place inserted level
//       commands BEFORE same-tick `Note` events so subsequent `setControlEventOperand` edits hit the right node.

#include "akseq/codec/akao/akao_encode.h"
#include "akseq/codec/akao/akao_seq.h"
#include "akseq/edit/effect_lanes.h"
#include "akseq/edit/level_nodes.h"
#include "akseq/edit/song_edit.h"
#include "akseq/edit/source_notes.h"
#include "akseq/edit/source_effects.h"
#include "akseq/edit/volume_lane.h"
#include "akseq/hub/akao_effect_bake.h"
#include "akseq/hub/hub_score.h"
#include "akseq/hub/psx_projection.h"
#include "akseq/play/nes_apu_renderer.h"
#include "akseq/play/renderer.h"
#include "akseq/play/sdsp_engine.h"
#include "akseq/play/session_build.h"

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
  if (condition) {
    std::printf("  [ ok ] %s\n", what.c_str());
  } else {
    ++g_failures;
    std::printf("  [FAIL] %s\n", what.c_str());
  }
  std::fflush(stdout);
}

using akseq::codec::akao::Category;
using akseq::codec::akao::Event;
using akseq::codec::akao::Sequence;
using akseq::codec::akao::SourceDriver;
using akseq::codec::akao::Track;

Event makeModelNote(std::uint32_t offset, std::int32_t tick, int key, std::int32_t dur) {
  Event e;
  e.offset = offset;
  e.tick = tick;
  e.category = Category::Note;
  e.mnemonic = "Note";
  e.key = key;
  e.duration = dur;
  e.deltaTime = dur;
  e.opcode = static_cast<std::uint8_t>((key % 12) * 11 + 2);  // pitch class + nominal delta index
  return e;
}

Event makeControl(std::uint32_t offset, std::int32_t tick, std::uint8_t opcode,
                  std::initializer_list<std::uint8_t> ops, const char* mnemonic = "Control") {
  Event e;
  e.offset = offset;
  e.tick = tick;
  e.opcode = opcode;
  e.category = Category::Control;
  e.mnemonic = mnemonic;
  e.operandBytes = static_cast<std::uint8_t>(ops.size());
  std::size_t idx = 0;
  for (std::uint8_t b : ops) {
    if (idx < e.raw.size()) e.raw[idx] = b;
    ++idx;
  }
  if (e.operandBytes == 1) {
    e.operand = e.raw[0];
    e.signedOperand = static_cast<std::int8_t>(e.raw[0]);
  } else if (e.operandBytes >= 2) {
    const auto v = static_cast<std::uint16_t>(e.raw[0] | (e.raw[1] << 8));
    e.operand = v;
    e.signedOperand = static_cast<std::int16_t>(v);
  }
  return e;
}

std::uint8_t akaoNoteByte(int pitchClass, int ticks) {
  const auto table = akseq::edit::deltaTimeTable();
  for (std::size_t i = 0; i < table.size(); ++i) {
    if (static_cast<int>(table[i]) == ticks) {
      return static_cast<std::uint8_t>(pitchClass * 11 + static_cast<int>(i));
    }
  }
  return 0;
}

double rmsOf(const std::vector<float>& buf) {
  if (buf.empty()) return 0.0;
  double sum = 0.0;
  for (float v : buf) sum += static_cast<double>(v) * static_cast<double>(v);
  return std::sqrt(sum / static_cast<double>(buf.size()));
}

}  // namespace

int main() {
  std::printf("music_editing_bughunt: note-cascade and volume/velocity/mixer invariants\n");

  // ---- [1] Model-only AKAO moveNoteStart must preserve silent gaps on later notes -------------------
  {
    std::printf("[1] model-only AKAO moveNoteStart preserves later notes and non-FF7-table ticks\n");
    Sequence seq;
    seq.driver = SourceDriver::Akao;
    seq.ppqn = 48;
    seq.size = 0;
    seq.length = 0;
    Track t;
    // Note 0 at 0..24, silent gap 24..96, Note 1 at 96..120, silent gap 120..240, Note 2 at 240..288.
    t.events.push_back(makeModelNote(0, 0, 60, 24));
    t.events.push_back(makeModelNote(1, 96, 64, 24));
    t.events.push_back(makeModelNote(2, 240, 67, 48));
    t.endTick = 288;
    seq.tracks.push_back(t);

    // Move Note 1 to tick 80 (16 ticks earlier — not even in FF7's 11-entry delta table!).
    const auto moved = akseq::edit::moveNoteStart(seq, 0, 1, 80);
    check(moved.ok(), "moveNoteStart on model-only AKAO succeeds for an arbitrary tick (80)");
    check(seq.tracks[0].events[0].tick == 0, "Note 0 stays at tick 0");
    check(seq.tracks[0].events[1].tick == 80, "Note 1 lands at requested tick 80");
    check(seq.tracks[0].events[2].tick == 240,
          "Note 2 STAYS at tick 240 (silent gaps are NOT collapsed into back-to-back notes)");
  }

  // ---- [2] Model-only AKAO setNoteKeyAcrossOctaves keeps length==0, later octaves, and track 1 offsets
  {
    std::printf("[2] model-only AKAO setNoteKeyAcrossOctaves preserves length==0, octaves, and offsets\n");
    Sequence seq;
    seq.driver = SourceDriver::Akao;
    seq.ppqn = 48;
    seq.size = 0;
    seq.length = 0;

    Track t0;
    t0.events.push_back(makeModelNote(0, 0, 60, 48));   // C5
    t0.events.push_back(makeModelNote(1, 48, 64, 48));  // E5
    t0.events.push_back(makeModelNote(2, 96, 67, 48));  // G5
    t0.endTick = 144;
    seq.tracks.push_back(t0);

    Track t1;
    t1.events.push_back(makeModelNote(5, 0, 72, 48));  // per-track offset 5
    t1.endTick = 48;
    seq.tracks.push_back(t1);

    akseq::edit::NoteVelocities vels;
    vels.set(1, 5, 42);

    std::vector<akseq::edit::Shift> shifts;
    const auto changed = akseq::edit::setNoteKeyAcrossOctaves(seq, 0, 0, 74, &shifts);  // C5 -> D6
    if (!shifts.empty()) vels.applyShifts(shifts);

    check(changed.ok(), "setNoteKeyAcrossOctaves succeeds on model-only AKAO");
    check(seq.size == 0 && seq.length == 0,
          "seq.size and seq.length remain 0 (still recognized as an image-less model)");
    check(seq.tracks[1].events[0].offset == 5 && vels.get(1, seq.tracks[1].events[0].offset) == 42,
          "Track 1's per-track event offset and NoteVelocities entry are not shifted by Track 0's edit");

    // Lay out & encode as FF7 V1_0 and decode back to verify later notes did NOT drop to Octave 0!
    Sequence laidOut = seq;
    akseq::codec::akao::layoutImageLessSequence(laidOut);
    const auto encoded = akseq::codec::akao::encode(laidOut);
    check(encoded.ok(), "laid-out edited model-only sequence encodes cleanly");
    if (encoded.ok()) {
      const auto decoded = akseq::codec::akao::decode(encoded.value, 0x80100000);
      check(decoded.ok(), "encoded sequence decodes back cleanly");
      if (decoded.ok() && !decoded.value.tracks.empty()) {
        std::vector<int> keys;
        for (const Event& e : decoded.value.tracks[0].events) {
          if (e.category == Category::Note) keys.push_back(e.key);
        }
        check(keys.size() == 3 && keys[0] == 74 && keys[1] == 64 && keys[2] == 67,
              "decoded pitches are [74, 64, 67] — later notes did NOT drop 5 octaves to [4, 7]");
      }
    }
  }

  // ---- [3] Model-only AKAO setNoteDuration accepts arbitrary non-FF7-table ticks -------------------
  {
    std::printf("[3] model-only AKAO setNoteDuration accepts arbitrary positive ticks\n");
    Sequence seq;
    seq.driver = SourceDriver::Akao;
    seq.ppqn = 120;  // GameCube / MIDI timebase
    seq.size = 0;
    seq.length = 0;
    Track t;
    t.events.push_back(makeModelNote(0, 0, 60, 60));
    t.events.push_back(makeModelNote(1, 120, 62, 60));
    t.endTick = 180;
    seq.tracks.push_back(t);

    const auto dur = akseq::edit::setNoteDuration(seq, 0, 0, 70);
    check(dur.ok() && seq.tracks[0].events[0].duration == 70,
          "setNoteDuration accepts 70 ticks on a model-only AKAO sequence");
  }

  // ---- [4] Byte-stream AKAO shiftFrom updates PC-relative branch bytes (0xF0, 0xEC) & drumKits ------
  {
    std::printf("[4] byte-stream AKAO length-changing edit updates relative branch bytes and drumKits\n");
    // Layout: 1 track, pointer table [0x14..0x16), events start at 0x16:
    //   0x16: A5 05       (SetOctave 5, 2 bytes)
    //   0x18: EC 06 00    (DrumOn -> target = 0x18 + 3 + 6 = 0x21, 3 bytes)
    //   0x1B: F0 03 00    (LoopBranch -> target = 0x1B + 3 + 3 = 0x21, 3 bytes)
    //   0x1E: <C5, 24>    (Note at 0x1E, 1 byte)  <-- cross-octave edit here inserts +4 bytes!
    //   0x1F: ED          (DrumOff, 1 byte)
    //   0x20: A0          (End, 1 byte)
    //   [0x21..0x25): 4-byte drum table in sequence overlay (length = 0x25, size = 0x15)
    Sequence seq;
    seq.driver = SourceDriver::Akao;
    seq.ppqn = 48;
    seq.size = 0x15;
    seq.length = 0x25;
    seq.trackBits = 1;
    Sequence::DrumKit kit;
    kit.target = 0x21;
    kit.records[0].used = true;
    kit.records[0].articulation = 3;
    seq.drumKits.push_back(kit);

    Track t;
    t.offset = 0x16;
    t.events.push_back(makeControl(0x16, 0, 0xA5, {5}, "SetOctave"));
    Event drumOn = makeControl(0x18, 0, 0xEC, {0x06, 0x00}, "DrumOn");
    drumOn.target = 0x21;
    t.events.push_back(drumOn);
    Event loopBr = makeControl(0x1B, 0, 0xF0, {0x03, 0x00}, "LoopBranch");
    loopBr.category = Category::Jump;
    loopBr.target = 0x21;
    t.events.push_back(loopBr);
    Event note;
    note.offset = 0x1E;
    note.tick = 0;
    note.opcode = akaoNoteByte(0, 24);
    note.category = Category::Note;
    note.mnemonic = "Note";
    note.key = 60;
    note.deltaTime = 24;
    note.duration = 22;
    t.events.push_back(note);
    t.events.push_back(makeControl(0x1F, 24, 0xED, {}, "DrumOff"));
    Event end;
    end.offset = 0x20;
    end.tick = 24;
    end.opcode = 0xA0;
    end.category = Category::End;
    end.mnemonic = "End";
    t.events.push_back(end);
    t.endTick = 24;
    seq.tracks.push_back(t);

    std::vector<akseq::edit::Shift> shifts;
    const auto r = akseq::edit::setNoteKeyAcrossOctaves(seq, 0, 3, 72, &shifts);  // C5 -> C6 (+4 bytes)
    check(r.ok(), "cross-octave pitch edit succeeds on byte-stream AKAO");
    check(seq.drumKits[0].target == 0x25, "drumKits[0].target shifts by +4 (0x21 -> 0x25)");
    const Event& ecAfter = seq.tracks[0].events[1];
    const auto ecRel = static_cast<std::int16_t>(ecAfter.raw[0] | (ecAfter.raw[1] << 8));
    check(static_cast<std::int64_t>(ecAfter.offset) + 3 + ecRel ==
              static_cast<std::int64_t>(seq.drumKits[0].target),
          "0xEC DrumOn raw[0..1] relative offset resolves to shifted drumKits[0].target (drums stay drums)");
    const Event& f0After = seq.tracks[0].events[2];
    const auto f0Rel = static_cast<std::int16_t>(f0After.raw[0] | (f0After.raw[1] << 8));
    check(static_cast<std::int64_t>(f0After.offset) + 3 + f0Rel ==
              static_cast<std::int64_t>(f0After.target),
          "0xF0 LoopBranch raw[0..1] relative offset resolves to shifted target");
  }

  // ---- [5] Source-byte Volume levelNodes: dialect volume commands are editable, notes ignored -------
  {
    std::printf("[5] source-byte documents produce editable Volume LevelNodes and unique added offsets\n");
    Sequence ninspc;
    ninspc.driver = SourceDriver::NinSnes;
    ninspc.ppqn = 48;
    Track nt;
    // A Note whose opcode happens to be 0xA3 (a pitched N-SPC note, NOT AKAO Volume!)
    Event noteA3;
    noteA3.offset = 0x100;
    noteA3.tick = 0;
    noteA3.opcode = 0xA3;
    noteA3.category = Category::Note;
    noteA3.mnemonic = "Note";
    noteA3.key = 59;
    noteA3.duration = 48;
    noteA3.deltaTime = 48;
    nt.events.push_back(noteA3);
    // Real N-SPC Standard Volume command ($ED, 0..255 scale)
    Event volEd = makeControl(0x110, 48, 0xED, {200}, "Volume");
    nt.events.push_back(volEd);
    nt.endTick = 96;
    ninspc.tracks.push_back(nt);

    const auto ninNodes = akseq::edit::levelNodes(ninspc, 0);
    bool sawNoteAsNode = false;
    std::uint32_t foundVolOffset = 0xFFFFFFFFu;
    for (const auto& node : ninNodes) {
      if (node.offset == 0x100) sawNoteAsNode = true;
      if (node.offset == 0x110 && !node.readOnly) foundVolOffset = node.offset;
    }
    check(!sawNoteAsNode, "N-SPC 0xA3 Note byte is NOT misinterpreted as an AKAO Volume LevelNode");
    check(foundVolOffset == 0x110, "N-SPC $ED Volume command produces an editable LevelNode");

    // Add two new Volume effects at ticks 96 and 144 and ensure they receive distinct non-zero offsets!
    const auto add1 = akseq::edit::addSourceEffect(ninspc, 0, akseq::edit::EffectKind::Volume, 96);
    const auto add2 = akseq::edit::addSourceEffect(ninspc, 0, akseq::edit::EffectKind::Volume, 144);
    check(add1.ok() && add2.ok(), "two N-SPC Volume commands added cleanly");
    const std::uint32_t off1 = ninspc.tracks[0].events[add1.insertedIndex].offset;
    const std::uint32_t off2 = ninspc.tracks[0].events[add2.insertedIndex].offset;
    check(off1 != 0 && off2 != 0 && off1 != off2,
          "added source-byte Volume commands get distinct non-zero offsets (no offset==0 collision)");
    const auto edit2 = akseq::edit::setControlEventOperand(ninspc, 0, off2, 0, 64);
    check(edit2.ok() && ninspc.tracks[0].events[add2.insertedIndex].raw[0] == 64 &&
              ninspc.tracks[0].events[add1.insertedIndex].raw[0] != 64,
          "editing the second added Volume command changes ONLY the second command, not the first");

    // Lufia ($F1 dur, vol)
    Sequence lufia;
    lufia.driver = SourceDriver::LufiaSnes;
    lufia.ppqn = 48;
    Track lt;
    lt.events.push_back(makeControl(0x220, 24, 0xF1, {0, 90}, "vol"));  // lufia_spc.cpp's mnemonic
    lt.endTick = 48;
    lufia.tracks.push_back(lt);
    const auto lufiaNodes = akseq::edit::levelNodes(lufia, 0);
    bool sawLufiaVol = false;
    for (const auto& node : lufiaNodes) {
      if (node.offset == 0x220 && !node.readOnly && node.effective == 90) sawLufiaVol = true;
    }
    check(sawLufiaVol, "Lufia $F1 volume command produces an editable LevelNode with effective=90");
  }

  // ---- [6] N64 Volume (0xA8 Expression) edits reach projectPsxSequence / HubSchedule ----------------
  {
    std::printf("[6] N64 edited 0xA8 Expression nodes are projected into HubScore instead of dropped\n");
    Sequence n64;
    n64.driver = SourceDriver::Akao;
    n64.ppqn = 48;
    n64.size = 0;
    n64.length = 0;
    Track t;
    t.events.push_back(makeControl(0, 0, 0xE8, {0x00, 0x65}, "Tempo"));
    t.events[0].category = Category::Tempo;
    t.events.push_back(makeControl(1, 0, 0xA1, {0}, "ProgramChange"));
    // Tick 0: untouched import pair (0xA8 = 100, Note.velocity = 100)
    t.events.push_back(makeControl(2, 0, 0xA8, {100}, "Expression"));
    Event n0 = makeModelNote(3, 0, 60, 48);
    n0.velocity = 100;
    t.events.push_back(n0);
    // Tick 48: user edited 0xA8 in Volume tab from 100 -> 20 while Note.velocity is still 100!
    t.events.push_back(makeControl(4, 48, 0xA8, {100}, "Expression"));
    Event n1 = makeModelNote(5, 48, 64, 48);
    n1.velocity = 100;
    t.events.push_back(n1);
    t.endTick = 96;
    n64.tracks.push_back(t);

    const auto setOp = akseq::edit::setControlEventOperand(n64, 0, 4, 0, 20);
    check(setOp.ok(), "setControlEventOperand updates N64 0xA8 operand to 20");

    akseq::hub::PsxProjectionOptions opts;
    opts.sourceDriver = "n64";
    const auto proj = akseq::hub::projectPsxSequence(n64, nullptr, opts);
    bool tick48Attenuated = false;
    if (!proj.score.tracks.empty() && proj.score.tracks[0].notes.size() == 2) {
      // Effective gain at tick 48 is note.velocity * expressionAt(48); untouched tick 0 is ~100/127,
      // edited tick 48 must reflect 20/127 (not stay equal to tick 0!).
      double expr0 = 1.0;
      double expr48 = 1.0;
      for (const auto& ctrl : proj.score.tracks[0].controls) {
        if (ctrl.param == akseq::hub::HubLevelParam::Expression) {
          if (ctrl.tick <= 0) expr0 = ctrl.value;
          if (ctrl.tick <= 48) expr48 = ctrl.value;
        }
      }
      const double eff0 = proj.score.tracks[0].notes[0].velocity * expr0;
      const double eff48 = proj.score.tracks[0].notes[1].velocity * expr48;
      tick48Attenuated = (eff48 < eff0 * 0.35);
    }
    check(tick48Attenuated,
          "editing an N64 0xA8 Expression node attenuates the projected HubScore at that tick");
  }

  // ---- [7] buildSessionPlan forwards NoteVelocities to the planned HubSchedule ----------------------
  {
    std::printf("[7] buildSessionPlan forwards NoteVelocities side table into HubSchedule\n");
    Sequence itSeq;
    itSeq.driver = SourceDriver::Akao;
    itSeq.ppqn = 48;
    itSeq.size = 0;
    itSeq.length = 0;
    Track t;
    Event tempo = makeControl(0, 0, 0xE8, {0x00, 0x65}, "Tempo");
    tempo.category = Category::Tempo;
    t.events.push_back(tempo);
    t.events.push_back(makeModelNote(1, 0, 60, 48));
    t.events.push_back(makeModelNote(2, 48, 64, 48));
    t.endTick = 96;
    itSeq.tracks.push_back(t);

    akseq::edit::NoteVelocities vels;
    vels.set(0, 2, 16);  // Note at offset 2 set to quiet velocity 16/127

    akseq::play::SessionPlanRequest req;
    req.document = &itSeq;
    req.velocities = &vels;
    req.sourceDriverId = "it";
    const akseq::play::SessionPlan planned = akseq::play::buildSessionPlan(req);
    check(planned.refusal.empty() && !planned.plan.tracks.empty() &&
              planned.plan.tracks[0].notes.size() == 2,
          "buildSessionPlan builds the IT plan");
    if (!planned.plan.tracks.empty() && planned.plan.tracks[0].notes.size() == 2) {
      const double v0 = planned.plan.tracks[0].notes[0].velocity;
      const double v1 = planned.plan.tracks[0].notes[1].velocity;
      check(std::abs(v0 - 1.0) < 0.02 && std::abs(v1 - (16.0 / 127.0)) < 0.02,
            "planned note velocities carry the edited NoteVelocities entry (1.0 vs 16/127)");
    }
  }

  // ---- [8] Native play::Renderer honours setTrackGain and setTrackPan -------------------------------
  {
    std::printf("[8] native play::Renderer (SdspRenderer & NesApuRenderer) honours setTrackGain/Pan\n");
    akseq::hub::HubScore score;
    score.provenance.sourceDriver = "it";
    score.timing.ticksPerQuarter = 48;
    score.timing.lengthTicks = 96;
    score.timing.tempoMap.push_back({0, 120.0});
    akseq::hub::HubSample smp;
    smp.id = "psx:smp:0";
    smp.encoding = "pcm16";
    smp.sampleRate = 44100;
    smp.rootKey = 60;
    smp.loop.start = 0;
    smp.loop.end = 512;
    smp.loop.repeat = true;
    score.samples.push_back(smp);
    akseq::hub::HubInstrument inst;
    inst.id = "psx:art:0";
    akseq::hub::HubRegion reg;
    reg.lowKey = 0;
    reg.highKey = 127;
    reg.sample = "psx:smp:0";
    inst.regions.push_back(reg);
    score.instruments.push_back(inst);
    akseq::hub::HubTrack ht;
    ht.id = 0;
    ht.endTick = 96;
    ht.programs.push_back({0, 0, "psx:art:0"});
    ht.notes.push_back({0, 96, 60.0, 1.0, false});
    score.tracks.push_back(ht);
    const akseq::play::HubSchedule plan = akseq::play::scheduleFromHub(score);

    std::vector<std::int16_t> pcm(512);
    for (std::size_t i = 0; i < pcm.size(); ++i) {
      pcm[i] = static_cast<std::int16_t>(
          std::lround(16000.0 * std::sin(6.283185307179586 * 440.0 * static_cast<double>(i) / 44100.0)));
    }
    akseq::play::SdspSampleSource src;
    src.pcm = pcm;
    src.looped = true;
    src.loopStartSamples = 0;
    src.loopEndSamples = 512;
    src.sourceRateHz = 44100.0;
    src.rootKey = 60;
    akseq::play::SdspEngineConfig cfg;
    cfg.sampleRate = 44100;
    cfg.samples.push_back(src);

    auto renderSdsp = [&](int gain, int pan, double* rmsL, double* rmsR) {
      akseq::play::SdspRenderer renderer(cfg);
      std::string err;
      (void)renderer.configureFromPlan(plan, &err);
      renderer.setTrackGain(0, gain);
      renderer.setTrackPan(0, pan);
      std::vector<float> left(2048, 0.0f);
      std::vector<float> right(2048, 0.0f);
      renderer.render(left.data(), right.data(), 2048);
      *rmsL = rmsOf(left);
      *rmsR = rmsOf(right);
    };

    double baseL = 0.0, baseR = 0.0;
    double zeroL = 0.0, zeroR = 0.0;
    double halfL = 0.0, halfR = 0.0;
    double panLeftL = 0.0, panLeftR = 0.0;
    renderSdsp(-1, -1, &baseL, &baseR);
    renderSdsp(0, -1, &zeroL, &zeroR);
    renderSdsp(32, -1, &halfL, &halfR);
    renderSdsp(-1, 0, &panLeftL, &panLeftR);

    check(baseL > 0.01 && zeroL == 0.0 && zeroR == 0.0,
          "SdspRenderer setTrackGain(0, 0) silences track 0 completely");
    check(halfL > 0.001 && halfL < baseL * 0.45,
          "SdspRenderer setTrackGain(0, 32) attenuates track 0 proportionally");
    check(panLeftL > 0.01 && panLeftR < panLeftL * 0.05,
          "SdspRenderer setTrackPan(0, 0) pans track 0 hard left");

    // Also verify NesApuRenderer honours setTrackGain(0, 0) & attenuation!
    akseq::hub::HubScore nesScore = score;
    nesScore.provenance.sourceDriver = "ff1";
    nesScore.samples[0].id = "nes:pulse:2";
    nesScore.instruments[0].id = "nes:pulse:2";
    nesScore.instruments[0].regions[0].sample = "nes:pulse:2";
    nesScore.tracks[0].programs[0].instrumentId = "nes:pulse:2";
    const akseq::play::HubSchedule nesPlan = akseq::play::scheduleFromHub(nesScore);

    auto renderNes = [&](int gain, int pan, double* rmsLeft, double* rmsRight) {
      akseq::play::NesApuRenderer nes(44100);
      std::string err;
      (void)nes.configureFromPlan(nesPlan, &err);
      nes.setTrackGain(0, gain);
      nes.setTrackPan(0, pan);
      std::vector<float> left(2048, 0.0f);
      std::vector<float> right(2048, 0.0f);
      nes.render(left.data(), right.data(), 2048);
      *rmsLeft = rmsOf(left);
      *rmsRight = rmsOf(right);
    };
    double nesBase = 0.0, nesBaseR = 0.0, nesZero = 0.0, nesZeroR = 0.0;
    double nesPanL = 0.0, nesPanR = 0.0;
    renderNes(-1, -1, &nesBase, &nesBaseR);
    renderNes(0, -1, &nesZero, &nesZeroR);
    renderNes(-1, 0, &nesPanL, &nesPanR);
    check(nesBase > 0.005 && nesZero < 1e-5,
          "NesApuRenderer setTrackGain(0, 0) silences track 0");
    check(nesPanL > 0.005 && nesPanR < nesPanL * 0.05,
          "NesApuRenderer setTrackPan(0, 0) pans the mono track hard left");
  }

  // ---- [9] bakeAkaoLevelLanes assigns non-zero unique offsets & orders controls BEFORE same-tick notes
  {
    std::printf("[9] bakeAkaoLevelLanes assigns unique offsets and places Volume BEFORE same-tick Note\n");
    Sequence seq;
    seq.driver = SourceDriver::Akao;
    seq.ppqn = 48;
    seq.size = 0;
    seq.length = 0;
    Track t;
    t.events.push_back(makeControl(0, 0, 0xA1, {5}, "ProgramChange"));  // offset 0!
    t.events.push_back(makeModelNote(1, 0, 60, 48));
    t.events.push_back(makeModelNote(2, 48, 64, 48));
    t.endTick = 96;
    seq.tracks.push_back(t);

    akseq::hub::HubScore score;
    akseq::hub::HubTrack ht;
    ht.id = 0;
    ht.controls.push_back({48, akseq::hub::HubLevelParam::Volume, 0.5, 0});
    score.tracks.push_back(ht);

    const auto baked = akseq::hub::bakeAkaoLevelLanes(seq, score);
    check(baked.ok && baked.insertedEvents == 1, "bakeAkaoLevelLanes inserts the new Volume event");

    int volIdx = -1;
    int note48Idx = -1;
    std::uint32_t volOffset = 0;
    for (std::size_t i = 0; i < seq.tracks[0].events.size(); ++i) {
      const Event& e = seq.tracks[0].events[i];
      if (e.opcode == 0xA3 && e.tick == 48) {
        volIdx = static_cast<int>(i);
        volOffset = e.offset;
      }
      if (e.category == Category::Note && e.tick == 48) note48Idx = static_cast<int>(i);
    }
    check(volIdx >= 0 && note48Idx >= 0 && volIdx < note48Idx,
          "inserted Volume event at tick 48 is placed BEFORE the Note at tick 48");
    check(volOffset != 0,
          "inserted Volume event gets a unique non-zero offset (does not collide with ProgramChange at 0)");
    const auto editVol = akseq::edit::setControlEventOperand(seq, 0, volOffset, 0, 99);
    check(editVol.ok() && seq.tracks[0].events[0].raw[0] == 5 &&
              seq.tracks[0].events[static_cast<std::size_t>(volIdx)].raw[0] == 99,
          "setControlEventOperand on baked Volume offset edits Volume (99), NOT ProgramChange (5)");
  }

  // ---- [10] Capcom source-byte Volume command produces an editable LevelNode -------------------------
  {
    std::printf("[10] Capcom $07 Volume command produces an editable LevelNode\n");
    Sequence capcom;
    capcom.driver = SourceDriver::CapcomSnes;
    capcom.ppqn = 48;
    Track t;
    t.events.push_back(makeControl(0x330, 48, 0x07, {0x80}, "Volume"));
    t.endTick = 96;
    capcom.tracks.push_back(t);
    const auto nodes = akseq::edit::levelNodes(capcom, 0);
    bool found = false;
    for (const auto& node : nodes) {
      if (node.offset == 0x330 && !node.readOnly && node.volume == 0x80 && node.effective == 127) {
        found = true;
      }
    }
    check(found, "Capcom $07 Volume has a node at its event offset with raw 0x80 and effective 127");
  }

  // ---- [11] Source-byte non-growing insert keeps later notes where they were ---------------------------
  {
    std::printf("[11] source-byte pencil insert does not grow the timeline\n");
    Sequence src;
    src.driver = SourceDriver::NinSnes;
    src.ppqn = 48;
    Track t;
    Event a;
    a.offset = 0x10;
    a.tick = 0;
    a.opcode = 0xB0;
    a.category = Category::Note;
    a.mnemonic = "Note";
    a.key = 60;
    a.duration = 24;
    a.deltaTime = 24;
    Event b = a;
    b.offset = 0x20;
    b.tick = 96;
    t.events = {a, b};
    t.endTick = 120;
    src.tracks.push_back(t);
    const auto added = akseq::edit::insertSourceNoteInPlace(src, 0, 0, 62, 48, 24);
    check(added.ok(), "insertSourceNoteInPlace succeeds in the existing gap");
    if (added.ok()) {
      check(src.tracks[0].events[added.eventIndex].tick == 48,
            "the new note lands at tick 48");
      std::int32_t secondTick = -1;
      for (const auto& event : src.tracks[0].events) {
        if (event.category == Category::Note && event.key == 60) secondTick = event.tick;
      }
      check(secondTick == 96, "the later note stays at tick 96 (the timeline did not grow)");
      check(src.tracks[0].events[added.eventIndex].offset != 0,
            "the synthesized note has a non-zero unique offset");
    }
  }

  // ---- [12] The level-lane bake refuses byte-stream and loop-expanded documents -------------------------
  {
    std::printf("[12] bakeAkaoLevelLanes refuses byte-stream and loop-expanded documents\n");
    Sequence byteStream;
    byteStream.driver = SourceDriver::Akao;
    byteStream.size = 0x10;
    byteStream.length = 0x20;
    byteStream.tracks.resize(1);
    akseq::hub::HubScore score;
    score.tracks.resize(1);
    const auto refusedByteStream = akseq::hub::bakeAkaoLevelLanes(byteStream, score);
    check(!refusedByteStream.ok,
          "a byte-stream AKAO document is refused by the level-lane bake (native edit path)");

    Sequence looped;
    looped.driver = SourceDriver::Akao;
    looped.size = 0;
    looped.length = 0;
    Track t;
    Event c8 = makeControl(0, 0, 0xC8, {2}, "LoopStart");
    c8.category = Category::Loop;
    Event c9 = makeControl(1, 48, 0xC9, {2}, "LoopUntil");
    c9.category = Category::Loop;
    t.events.push_back(c8);
    t.events.push_back(makeModelNote(2, 0, 60, 48));
    t.events.push_back(c9);
    t.events.push_back(makeModelNote(3, 96, 64, 48));
    t.endTick = 144;
    looped.tracks.push_back(t);
    const auto refusedLoop = akseq::hub::bakeAkaoLevelLanes(looped, score);
    check(!refusedLoop.ok,
          "a loop-expanded AKAO projection is refused by the level-lane bake");
  }

  std::printf("music_editing_bughunt: %d check(s), %d failure(s)\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
