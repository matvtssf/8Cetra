// Akao Sequencer - the modulation tabs' typed nodes (docs/93).
//
// Fixture-free: synthetic sequences in, typed nodes out. The point of these checks is that every glyph a tab
// draws is backed by an event the model actually stores, that a RAMP is two handles (start + landing) and
// never a landing that did not happen, that an interrupted ramp becomes a READ-ONLY CUT at the interrupting
// tick, and that the registry's keys resolve in both catalogues (so core holds keys, not words).
//
// Pan is the first modulation sink (docs/93 §7 increment 2). Tremolo, Vibrato and Pitch extend the same
// EffectNode model in the increments that follow; their tests are added with them.

#include "akseq/edit/effect_lanes.h"
#include "akseq/edit/effect_nodes.h"
#include "akseq/edit/node_shape.h"
#include "akseq/loc/loc.h"

#include <cstdio>
#include <string>

using akseq::codec::akao::Category;
using akseq::codec::akao::Event;
using akseq::codec::akao::Sequence;
using akseq::codec::akao::Track;
using akseq::edit::EffectKind;
using akseq::edit::EffectNode;
using akseq::edit::EffectNodeKind;
using akseq::edit::EffectNodeSink;
using akseq::edit::LevelExportOutcome;
using akseq::edit::LevelTargetFamily;
using akseq::edit::NodeLaw;
using akseq::edit::NodeShape;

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

Event control(std::uint8_t opcode, std::int32_t tick, std::uint32_t offset, int operands, int first,
              int second, int third = 0) {
  Event e;
  e.offset = offset;
  e.opcode = opcode;
  e.operandBytes = static_cast<std::uint8_t>(operands);
  e.category = Category::Control;
  e.tick = tick;
  e.operand = operands == 1 ? first : 0;
  e.raw[0] = static_cast<std::uint8_t>(first);
  e.raw[1] = static_cast<std::uint8_t>(second);
  e.raw[2] = static_cast<std::uint8_t>(third);  // 0xB4/0xB8 arms carry delay, rate AND form
  return e;
}

Event noteEvent(std::int32_t tick, std::int32_t delta, std::uint32_t offset) {
  Event e;
  e.offset = offset;
  e.opcode = 0x60;
  e.operandBytes = 0;
  e.category = Category::Note;
  e.mnemonic = "Note";
  e.tick = tick;
  e.deltaTime = delta;
  e.duration = delta - 2;
  e.key = 60;
  return e;
}

Sequence emptyTrack() {
  Sequence seq;
  seq.ppqn = 48;
  seq.length = 4096;
  Track track;
  track.endTick = 1024;
  seq.tracks.push_back(track);
  return seq;
}

std::vector<EffectNode> panNodes(const Sequence& seq) {
  return akseq::edit::effectNodes(seq, 0, EffectKind::Pan);
}

const EffectNode* findNode(const std::vector<EffectNode>& nodes, EffectNodeKind kind, std::int32_t tick,
                           bool rampEnd = false) {
  for (const EffectNode& node : nodes) {
    if (node.kind == kind && node.tick == tick && node.rampEnd == rampEnd) return &node;
  }
  return nullptr;
}

int countKind(const std::vector<EffectNode>& nodes, EffectNodeKind kind) {
  int count = 0;
  for (const EffectNode& node : nodes) count += node.kind == kind ? 1 : 0;
  return count;
}

}  // namespace

// THE HUB-DRIVEN LANES (2026-11-19, docs/194 §194.21): a GameCube JAI song plays from a hub score and has no AKAO
// effect stream, so the rack reads the hub. This pins the unit conversion: levels to 0..127 (pan 64 = centre), the
// pitch wheel in semitones against the note sounding at the slide, vibrato depth in cents, and the per-note
// velocity lane.
void checkHubLanes() {
  akseq::hub::HubTrack track;
  track.id = 0;
  akseq::hub::HubNote note;
  note.startTick = 0;
  note.durationTicks = 480;
  note.pitch = 60.0;
  note.velocity = 0.5;
  track.notes.push_back(note);
  akseq::hub::HubControlPoint volume;
  volume.tick = 96;
  volume.param = akseq::hub::HubLevelParam::Volume;
  volume.value = 0.5;
  volume.fadeTicks = 48;
  track.controls.push_back(volume);
  akseq::hub::HubControlPoint pan;
  pan.tick = 0;
  pan.param = akseq::hub::HubLevelParam::Pan;
  pan.value = 0.0;  // centre
  track.controls.push_back(pan);
  akseq::hub::HubControlPoint send;
  send.tick = 0;
  send.param = akseq::hub::HubLevelParam::ReverbSend;
  send.value = 0.5;
  track.controls.push_back(send);
  akseq::hub::HubVibrato vibrato;
  vibrato.tick = 64;
  vibrato.rateHz = 6.0;
  vibrato.depthCents = 40.0;
  track.vibratos.push_back(vibrato);
  akseq::hub::HubPitchSlide slide;
  slide.tick = 96;
  slide.durationTicks = 32;
  slide.endPitch = 62.0;  // two semitones above the note
  track.slides.push_back(slide);
  const auto lanes = akseq::edit::hubEffectLanes(track);
  const auto laneFor = [&](akseq::edit::EffectKind kind) -> const akseq::edit::EffectLane* {
    for (const auto& lane : lanes) {
      if (lane.kind == kind) return &lane;
    }
    return nullptr;
  };
  const auto* volumeLane = laneFor(akseq::edit::EffectKind::Volume);
  check(volumeLane != nullptr && volumeLane->points.size() == 2,
        "a volume ramp yields its start and end points");
  if (volumeLane != nullptr && volumeLane->points.size() == 2) {
    check(volumeLane->points[0].value == 127 && volumeLane->points[1].value == 64,
          "the volume ramp converts 1.0 -> 127 and 0.5 -> 64");
    check(volumeLane->points[1].tick == 144, "the ramp lands at its tick + fade");
  }
  const auto* panLane = laneFor(akseq::edit::EffectKind::Pan);
  check(panLane != nullptr && panLane->points.front().value == 64, "centred pan converts to the rack's 64");
  const auto* sendLane = laneFor(akseq::edit::EffectKind::ReverbDepth);
  check(sendLane != nullptr && sendLane->points.front().value == 64, "a 0.5 FX send converts to 64");
  const auto* vibratoLane = laneFor(akseq::edit::EffectKind::VibratoDepth);
  check(vibratoLane != nullptr && vibratoLane->points.front().value == 40 && vibratoLane->banded,
        "vibrato depth is carried in cents and marks the lane banded when it has a rate");
  const auto* wheelLane = laneFor(akseq::edit::EffectKind::PitchWheel);
  check(wheelLane != nullptr && wheelLane->points.front().value == 2,
        "the pitch slide is two semitones against the sounding note");
  const auto* velocityLane = laneFor(akseq::edit::EffectKind::Velocity);
  check(velocityLane != nullptr && velocityLane->points.front().value == 64,
        "the hub note velocity becomes a per-note velocity point");
  const auto rack = akseq::edit::hubEffectRack(track);
  int inUse = 0;
  for (const auto& row : rack) {
    if (!row.inUse) continue;
    ++inUse;
    check(row.kind == akseq::edit::EffectKind::Volume || row.kind == akseq::edit::EffectKind::Pan ||
              row.kind == akseq::edit::EffectKind::ReverbDepth ||
              row.kind == akseq::edit::EffectKind::VibratoDepth ||
              row.kind == akseq::edit::EffectKind::PitchWheel || row.kind == akseq::edit::EffectKind::Velocity,
          "the hub rack only offers the lanes it can be true about");
  }
  check(inUse == 6, "the hub rack reports all six used lanes as tabs");
}

int main() {
  checkHubLanes();
  std::printf("modulation nodes: the typed breakdown of pan/panbrello (docs/93)\n");

  // ---- Pan set and a completed pan ramp: two handles on the ramp, and no invented landing ----------------
  {
    Sequence seq = emptyTrack();
    seq.tracks[0].events.push_back(control(0xAA, 0, 0x20, 1, 20, 0));    // pan left
    seq.tracks[0].events.push_back(control(0xAB, 48, 0x21, 2, 48, 100));  // ramp to 100 over 48 ticks
    const auto nodes = panNodes(seq);
    check(nodes.size() == 3, "a set and a ramp make three nodes: the set, the start and the landing");

    const EffectNode* set = findNode(nodes, EffectNodeKind::PanSet, 0);
    check(set != nullptr, "the 0xAA is a PanSet node at its own tick");
    if (set != nullptr) {
      check(set->shape == NodeShape::Set, "and its shape is Set");
      check(set->value == 20 && set->offset == 0x20, "carrying the value and the source offset");
      check(!set->readOnly, "a set is a setting, not a derived point");
    }

    const EffectNode* start = findNode(nodes, EffectNodeKind::PanRamp, 48);
    check(start != nullptr, "the 0xAB is a PanRamp start node at its own tick");
    if (start != nullptr) {
      check(start->value == 20 && start->target == 100 && start->lengthTicks == 48,
            "the start carries the level in force, the target and the length");
      check(start->shape == NodeShape::RampUp, "the direction is DERIVED from start vs target (up)");
      check(!start->rampEnd && !start->readOnly, "the start handle is not the landing and is editable-in-principle");
    }

    const EffectNode* landing = findNode(nodes, EffectNodeKind::PanRamp, 96, true);
    check(landing != nullptr, "the ramp lands at tick+length and that node exists");
    if (landing != nullptr) {
      check(landing->value == 100 && landing->target == 100, "the landing is the target that arrived");
      check(landing->shape == NodeShape::RampUp && !landing->readOnly, "a landed ramp is real, so not read-only");
    }
  }

  // ---- An interrupted pan ramp: a CUT, not a destination -----------------------------------------------
  {
    Sequence seq = emptyTrack();
    seq.tracks[0].events.push_back(control(0xAA, 0, 0x20, 1, 64, 0));      // centre
    seq.tracks[0].events.push_back(control(0xAB, 0, 0x21, 2, 240, 120));   // ramp to 120 over 240 ticks
    seq.tracks[0].events.push_back(control(0xAA, 100, 0x22, 1, 10, 0));    // interrupted at tick 100
    const auto nodes = panNodes(seq);
    check(countKind(nodes, EffectNodeKind::PanRamp) == 2,
          "the interrupted ramp leaves a start and a CUT - and NO landing at tick 240");
    const EffectNode* cut = findNode(nodes, EffectNodeKind::PanRamp, 100, true);
    check(cut != nullptr, "the cut node sits at the interrupting event's tick");
    if (cut != nullptr) {
      check(cut->shape == NodeShape::Cut, "its shape is Cut");
      check(cut->readOnly, "and it is READ-ONLY: there is no operand behind a cancelled fade");
      // 64 + (120-64) * 100/240 = 87.33 -> 87.
      check(cut->value == 87, "its height is the interpolated value the audio was inside at the cut");
      check(cut->target == 120, "and it keeps the aim, so the pane can say what the fade never reached");
    }
    const EffectNode* interrupted = findNode(nodes, EffectNodeKind::PanSet, 100);
    check(interrupted != nullptr && interrupted->value == 10,
          "the interrupting 0xAA is its own PanSet node at the same tick");

    // THE LANE ITSELF carries the same cut, so the node list and the drawn curve tell one story.
    const auto lanes = akseq::edit::effectLanes(seq, 0);
    bool laneCut = false;
    for (const auto& lane : lanes) {
      if (lane.kind != EffectKind::Pan) continue;
      for (const auto& pt : lane.points) {
        if (pt.cut && pt.tick == 100 && pt.value == 87) laneCut = true;
      }
    }
    check(laneCut, "effect_lanes' Pan lane marks the same point as a cut (no destination that never happened)");
  }

  // ---- Panbrello: arm -> depth step -> off, with the settings and the region ---------------------------
  {
    Sequence seq = emptyTrack();
    seq.tracks[0].events.push_back(control(0xAA, 0, 0x20, 1, 64, 0));      // centre
    seq.tracks[0].events.push_back(control(0xBC, 96, 0x21, 2, 10, 6));     // PanLfo rate 10, form 6
    seq.tracks[0].events.push_back(control(0xBD, 192, 0x22, 1, 40, 0));    // depth 40
    seq.tracks[0].events.push_back(control(0xBE, 480, 0x23, 0, 0, 0));     // off
    const auto nodes = panNodes(seq);
    check(nodes.size() == 4, "set, arm, depth step and off are four nodes");

    const EffectNode* arm = findNode(nodes, EffectNodeKind::PanLfoArm, 96);
    check(arm != nullptr, "the 0xBC is a PanLfoArm node");
    if (arm != nullptr) {
      check(arm->shape == NodeShape::Arm, "its shape is Arm: it switches a modulator on and it runs");
      check(arm->settings.rate == 10 && arm->settings.form == 6, "carrying the rate and the LFO form");
      check(arm->settings.delay == -1, "the PS1 pan LFO has NO delay operand, so the settings say -1, not 0");
      check(arm->regionEndTick == 480 && !arm->regionStillOn,
            "the arm's region runs to the 0xBE off command");
    }
    const EffectNode* depth = findNode(nodes, EffectNodeKind::PanLfoDepth, 192);
    check(depth != nullptr && depth->shape == NodeShape::Step && depth->value == 40,
          "0xBD is a Step inside the region carrying the depth");

    // A REGION STILL ON AT THE END OF THE TRACK: the arm is not closed by an off, so the pane must be able to
    // say so rather than pretend it ended.
    Sequence open = emptyTrack();
    open.tracks[0].events.push_back(control(0xBC, 48, 0x30, 2, 6, 1));
    const auto openNodes = panNodes(open);
    const EffectNode* openArm = findNode(openNodes, EffectNodeKind::PanLfoArm, 48);
    check(openArm != nullptr && openArm->regionStillOn,
          "an arm with no off command reports a region that is still on");
  }

  // ---- Tremolo: arm -> depth -> depth slide -> off, with the settings and the slide's landing/cut ------
  {
    Sequence seq = emptyTrack();
    seq.tracks[0].events.push_back(control(0xB9, 0, 0x20, 1, 20, 0));     // depth 20
    seq.tracks[0].events.push_back(control(0xB8, 100, 0x21, 3, 5, 3, 2)); // arm: delay 5, rate 3, form 2
    seq.tracks[0].events.push_back(control(0xDE, 200, 0x22, 2, 48, 80));  // slide to 80 over 48 ticks
    seq.tracks[0].events.push_back(control(0xBA, 480, 0x23, 0, 0, 0));    // off
    const auto nodes = akseq::edit::effectNodes(seq, 0, EffectKind::TremoloDepth);
    check(nodes.size() == 5, "depth, arm, slide start, slide landing and off are five nodes");
    const EffectNode* arm = findNode(nodes, EffectNodeKind::TremoloArm, 100);
    check(arm != nullptr, "the 0xB8 is a TremoloArm node");
    if (arm != nullptr) {
      check(arm->shape == NodeShape::Arm, "its shape is Arm");
      check(arm->settings.delay == 5 && arm->settings.rate == 3 && arm->settings.form == 2,
            "carrying delay, rate and LFO form - the three operands a 0xB8 really has");
      check(arm->regionEndTick == 480 && !arm->regionStillOn, "the region runs to the 0xBA off");
      check(akseq::edit::effectNodeInfo(EffectNodeKind::TremoloArm).law == NodeLaw::Inferred,
            "the tremolo rate law is INFERRED (docs/32 section 2.2 flags the Player's literal-Hz read)");
    }
    const EffectNode* landing = findNode(nodes, EffectNodeKind::TremoloSlide, 248, true);
    check(landing != nullptr && landing->value == 80 && !landing->readOnly,
          "a depth slide that was not interrupted lands on its target at its own tick");
  }

  {
    // AN INTERRUPTED DEPTH SLIDE IS A CUT, not a depth that arrived late: 0xB9 at tick 200 inside a
    // 0xDE running from depth 0 to 120 over 240 ticks. 120 * 100/240 = 50.
    Sequence seq = emptyTrack();
    seq.tracks[0].events.push_back(control(0xDE, 100, 0x20, 2, 240, 120));
    seq.tracks[0].events.push_back(control(0xB9, 200, 0x21, 1, 10, 0));
    const auto nodes = akseq::edit::effectNodes(seq, 0, EffectKind::TremoloDepth);
    check(countKind(nodes, EffectNodeKind::TremoloSlide) == 2, "start + cut; NO landing at tick 340");
    const EffectNode* cut = findNode(nodes, EffectNodeKind::TremoloSlide, 200, true);
    check(cut != nullptr && cut->shape == NodeShape::Cut && cut->readOnly,
          "the interrupting 0xB9 cuts the slide and the cut is read-only");
    if (cut != nullptr) check(cut->value == 50 && cut->target == 120, "with the interpolated value and the aim kept");
  }

  // ---- Vibrato: arm -> depth (with the cents-range bit) -> slide -> off ----------------------------------
  {
    Sequence seq = emptyTrack();
    seq.tracks[0].events.push_back(control(0xB4, 96, 0x20, 3, 2, 1, 6));   // arm: delay 2, rate 1, form 6
    seq.tracks[0].events.push_back(control(0xB5, 96, 0x21, 1, 0x8A, 0));    // depth 10, bit 7 = wide cents
    seq.tracks[0].events.push_back(control(0xDD, 200, 0x22, 2, 48, 40));    // slide to depth 40 over 48 ticks
    seq.tracks[0].events.push_back(control(0xB6, 480, 0x23, 0, 0, 0));      // off
    const auto nodes = akseq::edit::effectNodes(seq, 0, EffectKind::VibratoDepth);
    check(nodes.size() == 5, "arm, depth, slide start, slide landing and off are five nodes");
    const EffectNode* arm = findNode(nodes, EffectNodeKind::VibratoArm, 96);
    check(arm != nullptr, "the 0xB4 is a VibratoArm node");
    if (arm != nullptr) {
      check(arm->settings.delay == 2 && arm->settings.rate == 1 && arm->settings.form == 6,
            "carrying delay, rate and LFO form");
      check(arm->settings.depth == 10 && arm->settings.depthRange == 1,
            "its depth and the WIDE cents range (0xB5 bit 7) are synced onto the arm in force");
      check(arm->regionEndTick == 480 && !arm->regionStillOn, "the region runs to the 0xB6 off");
      check(akseq::edit::effectNodeInfo(EffectNodeKind::VibratoArm).law == NodeLaw::Measured,
            "the vibrato rate/depth laws are MEASURED (docs/32 section 2.2/3), unlike tremolo's");
    }
    const EffectNode* depth = findNode(nodes, EffectNodeKind::VibratoDepth, 96);
    check(depth != nullptr && depth->settings.depthRange == 1, "the 0xB5 node carries the wide-range bit");
    const EffectNode* landing = findNode(nodes, EffectNodeKind::VibratoSlide, 248, true);
    check(landing != nullptr && landing->value == 40 && !landing->readOnly,
          "the depth slide lands on its target at its own tick");
  }
  {
    // Interrupted 0xDD: a disabled vibrato must not be drawn landing where it never did.
    Sequence seq = emptyTrack();
    seq.tracks[0].events.push_back(control(0xDD, 100, 0x30, 2, 240, 120));
    seq.tracks[0].events.push_back(control(0xB5, 200, 0x31, 1, 10, 0));
    const auto nodes = akseq::edit::effectNodes(seq, 0, EffectKind::VibratoDepth);
    check(countKind(nodes, EffectNodeKind::VibratoSlide) == 2, "start + cut, no landing at tick 340");
    const EffectNode* cut = findNode(nodes, EffectNodeKind::VibratoSlide, 200, true);
    check(cut != nullptr && cut->shape == NodeShape::Cut && cut->readOnly && cut->value == 50,
          "the interrupting 0xB5 cuts the slide at 200 with the interpolated value 50");
  }

  // ---- Pitch: a one-shot slide, its note-on reset, and portamento state ----------------------------------
  {
    Sequence seq = emptyTrack();
    seq.tracks[0].events.push_back(control(0xDA, 0, 0x20, 1, 0, 0));     // portamento on, speed 0 => 0x100
    seq.tracks[0].events.push_back(control(0xA4, 100, 0x21, 2, 48, 12)); // slide +12 over 48 ticks
    seq.tracks[0].events.push_back(noteEvent(200, 24, 0x22));            // a note-on clears the offset
    seq.tracks[0].events.push_back(control(0xDB, 300, 0x23, 0, 0, 0));   // portamento off
    const auto nodes = akseq::edit::effectNodes(seq, 0, EffectKind::PitchWheel);
    check(nodes.size() == 5, "portamento, slide start, slide landing, note reset and portamento off make five nodes");
    const EffectNode* arm = findNode(nodes, EffectNodeKind::PortamentoArm, 0);
    check(arm != nullptr && arm->settings.rate == 0x100,
          "0xDA speed 0 means 0x100, which is what the node carries");
    const EffectNode* start = findNode(nodes, EffectNodeKind::PitchSlide, 100);
    check(start != nullptr && start->value == 0 && start->target == 12 && start->lengthTicks == 48,
          "the 0xA4 slide carries the offset in force, the target and the length");
    if (start != nullptr) check(start->shape == NodeShape::RampUp, "and its direction is derived (up)");
    const EffectNode* landing = findNode(nodes, EffectNodeKind::PitchSlide, 148, true);
    check(landing != nullptr && landing->value == 12 && !landing->readOnly,
          "the slide lands on +12 at tick 148 (it was not interrupted)");
    const EffectNode* reset = findNode(nodes, EffectNodeKind::PitchReset, 200);
    check(reset != nullptr && reset->readOnly && reset->shape == NodeShape::Default,
          "the note-on produces a READ-ONLY derived reset node at its own tick");
    check(akseq::edit::effectNodeExportOutcome(EffectNodeKind::PitchReset, LevelTargetFamily::PlayStation) ==
              LevelExportOutcome::DerivedOnly,
          "a derived reset has no event of its own to export");
  }
  {
    // An interrupted slide: 0xA4 at tick 0 targeting +5 over 240, cut by another 0xA4 at 100.
    Sequence seq = emptyTrack();
    seq.tracks[0].events.push_back(control(0xA4, 0, 0x30, 2, 240, 5));
    seq.tracks[0].events.push_back(control(0xA4, 100, 0x31, 2, 48, 2));
    const auto nodes = akseq::edit::effectNodes(seq, 0, EffectKind::PitchWheel);
    const EffectNode* cut = findNode(nodes, EffectNodeKind::PitchSlide, 100, true);
    check(cut != nullptr && cut->shape == NodeShape::Cut && cut->readOnly,
          "the interrupting slide cuts the one in flight, read-only");
    if (cut != nullptr) check(cut->value == 2 && cut->target == 5, "with the interpolated offset and the aim kept");
  }

  // ---- ADSR: the sequence's own envelope edits ---------------------------------------------------------
  //
  // The ADSR tab's nodes are the commands, not a synthesised envelope: each one names its field, and the
  // registry carries the field's OWN range so a decay rate of 3 cannot be read as an attack rate of 3.
  {
    Sequence seq = emptyTrack();
    seq.tracks[0].events.push_back(control(0xAD, 0, 0x40, 1, 65, 0));    // attack rate
    seq.tracks[0].events.push_back(control(0xB0, 48, 0x41, 2, 3, 12));   // decay rate + sustain level packed
    seq.tracks[0].events.push_back(control(0xB1, 96, 0x42, 1, 40, 0));   // sustain rate
    seq.tracks[0].events.push_back(control(0xB3, 144, 0x43, 0, 0, 0));   // reset: no operand
    seq.tracks[0].events.push_back(control(0xBB, 192, 0x44, 1, 6, 0));   // sustain mode
    const auto nodes = akseq::edit::effectNodes(seq, 0, EffectKind::Adsr);
    check(nodes.size() == 5, "each ADSR command is one node, in tick order");
    const EffectNode* attack = findNode(nodes, EffectNodeKind::AdsrAttackRate, 0);
    check(attack != nullptr && attack->value == 65 && attack->offset == 0x40 &&
              attack->shape == NodeShape::Set && attack->secondValue == -1,
          "0xAD is an AdsrAttackRate node carrying its operand and source byte");
    const EffectNode* packed = findNode(nodes, EffectNodeKind::AdsrDecayAndSustain, 48);
    check(packed != nullptr && packed->value == 3 && packed->secondValue == 12,
          "0xB0 carries BOTH fields: decay rate 3 and sustain level 12");
    const EffectNode* reset = findNode(nodes, EffectNodeKind::AdsrReset, 144);
    check(reset != nullptr && reset->value == 0 && reset->secondValue == -1,
          "0xB3 reset carries no operand, so it has no second value to show");
    const EffectNode* mode = findNode(nodes, EffectNodeKind::AdsrSustainMode, 192);
    check(mode != nullptr && mode->value == 6, "0xBB is an AdsrSustainMode node at its operand");

    // THE FIELD RANGES the pane prints, from the registry the view reads.
    check(akseq::edit::effectNodeInfo(EffectNodeKind::AdsrAttackRate).valueMax == 127,
          "the attack rate is a 0..127 field");
    check(akseq::edit::effectNodeInfo(EffectNodeKind::AdsrDecayRate).valueMax == 15,
          "the decay rate is a 0..15 field, not a 0..127 one");
    check(akseq::edit::effectNodeInfo(EffectNodeKind::AdsrSustainLevel).valueMax == 15,
          "the sustain level is 0..15");
    check(akseq::edit::effectNodeInfo(EffectNodeKind::AdsrSustainRate).valueMax == 127,
          "the sustain rate is 0..127");
    check(akseq::edit::effectNodeInfo(EffectNodeKind::AdsrSustainMode).valueMax == 7,
          "the mode selectors are 0..7 fields");
    check(akseq::edit::effectNodeInfo(EffectNodeKind::AdsrAttackRate).law == NodeLaw::Measured,
          "the field values are the driver's own envelope registers, so the law is measured");
    check(akseq::edit::effectNodeInfo(EffectNodeKind::AdsrAttackMode).law == NodeLaw::Inferred,
          "the mode SELECTOR's meaning is a code reading, so its badge is inferred");
    check(akseq::edit::effectNodeInfo(EffectNodeKind::AdsrDecayAndSustain).opcode == 0xB0,
          "the packed command names its own opcode");
  }

  // ---- CROSSFADE: the overlay layer's typed nodes -------------------------------------------------------
  //
  // 0xF4 carries TWO program numbers (primary voice, overlay voice) - the samples the repeated notes play - and
  // 0xF6/0xF7 are the balance set and the balance fade whose start/landing are one event.
  {
    Sequence seq = emptyTrack();
    seq.tracks[0].events.push_back(control(0xF4, 0, 0x10, 2, 18, 48));   // primary 18, overlay 48
    seq.tracks[0].events.push_back(control(0xF6, 48, 0x11, 1, 64, 0));   // balance set to 64
    seq.tracks[0].events.push_back(control(0xF7, 96, 0x12, 2, 24, 100)); // fade: length 24, target 100
    seq.tracks[0].events.push_back(control(0xF5, 192, 0x13, 0, 0, 0));   // overlay off
    const auto nodes = akseq::edit::effectNodes(seq, 0, EffectKind::Crossfade);
    check(nodes.size() == 5, "crossfade: arm, balance, fade start, fade landing, off - five nodes");
    const EffectNode* arm = findNode(nodes, EffectNodeKind::CrossfadeArm, 0);
    check(arm != nullptr && arm->value == 18 && arm->secondValue == 48 && arm->shape == NodeShape::Arm,
          "0xF4 is an arm node carrying BOTH programs (primary 18, overlay 48)");
    check(arm != nullptr && arm->regionEndTick == 192 && !arm->regionStillOn,
          "the overlay region ends at the 0xF5 that closes it");
    const EffectNode* balance = findNode(nodes, EffectNodeKind::CrossfadeBalance, 48);
    check(balance != nullptr && balance->value == 64 && balance->shape == NodeShape::Set,
          "0xF6 is a balance set node");
    const EffectNode* start = findNode(nodes, EffectNodeKind::CrossfadeBalanceFade, 96);
    check(start != nullptr && start->value == 64 && start->target == 100 && start->lengthTicks == 24 &&
              start->shape == NodeShape::RampUp && !start->rampEnd,
          "the 0xF7 start node owns the length (24) and the balance in force (64)");
    const auto landing = std::find_if(nodes.begin(), nodes.end(), [](const EffectNode& node) {
      return node.kind == EffectNodeKind::CrossfadeBalanceFade && node.rampEnd;
    });
    check(landing != nodes.end() && landing->tick == 120 && landing->value == 100 && landing->offset == 0x12,
          "the landing is the SAME event's second glyph: same offset, tick = start + length, value = target");
    check(findNode(nodes, EffectNodeKind::CrossfadeOff, 192) != nullptr, "0xF5 is an off node");
    check(akseq::edit::tabHasEffectNodes(EffectKind::Crossfade),
          "the Crossfade tab has typed nodes, so its nodes can be edited like any other tab's");
    check(akseq::edit::effectNodeInfo(EffectNodeKind::CrossfadeArm).opcode == 0xF4 &&
              akseq::edit::effectNodeInfo(EffectNodeKind::CrossfadeArm).valueMax == 127,
          "the arm row names 0xF4 and a 0..127 program range");
    check(akseq::edit::effectNodeExportOutcome(EffectNodeKind::CrossfadeArm, LevelTargetFamily::PlayStation) ==
              LevelExportOutcome::Native,
          "the overlay layer is native on the PlayStation target");
    check(akseq::edit::effectNodeExportOutcome(EffectNodeKind::CrossfadeArm, LevelTargetFamily::SnesV1) ==
              LevelExportOutcome::Dropped,
          "no SNES writer in this build expresses a second chip voice, so the overlay row is dropped by name");
  }

  // ---- The registry: keys (not words), law status, opcodes ----------------------------------------------
  {
    const auto infos = akseq::edit::effectNodeInfos();
    check(infos.size() == 36,
          "six Pan (the 0xDF depth slide included), four Tremolo, four Vibrato, eight Pitch (the four "
          "standing transpose/tuning kinds included), ten ADSR and four Crossfade registry rows");
    bool allNamesResolve = true;
    bool allExplainsResolve = true;
    for (const auto& info : infos) {
      const std::string name = akseq::loc::tr(info.nameKey);
      const std::string explain = akseq::loc::tr(info.explainKey);
      if (name.empty() || name == info.nameKey) allNamesResolve = false;
      if (explain.empty() || explain == info.explainKey) allExplainsResolve = false;
      // A DERIVED row (the note-on reset) has no opcode of its own by definition; every event-backed row must.
      check(info.opcode != 0 || info.readOnly, "every event-backed row names the canonical opcode it reads");
      check(info.citation[0] != '\0', "every row carries its docs citation");
    }
    check(allNamesResolve, "every kind's name key resolves in the catalogue");
    check(allExplainsResolve, "every kind's explanation key resolves in the catalogue");

    // The two PAN kinds are position facts ([C]/[M] opcode semantics); the pan LFO's rate is the documented
    // wrong-as-coded path, so the registry must not call it measured.
    check(akseq::edit::effectNodeInfo(EffectNodeKind::PanSet).law == NodeLaw::Measured,
          "the pan set's value law is measured (0..127, 64 centre)");
    check(akseq::edit::effectNodeInfo(EffectNodeKind::PanLfoArm).law == NodeLaw::Inferred,
          "the pan LFO arm's rate law is INFERRED, not measured");
    check(std::string(akseq::edit::nodeLawKey(NodeLaw::Inferred)) == "effect.node.law.inferred",
          "the law badge key is the shared one the pane resolves");
  }

  // ---- Export outcomes: native on PS1, converted on SNES, dropped where the target has no pan LFO -------
  {
    check(akseq::edit::effectNodeExportOutcome(EffectNodeKind::TremoloArm, LevelTargetFamily::SnesV4) ==
              LevelExportOutcome::Baked,
          "ff6 has its own tremolo commands ($CB/$CC), so a tremolo arm is converted, not dropped");
    check(akseq::edit::effectNodeExportOutcome(EffectNodeKind::TremoloSlide, LevelTargetFamily::SnesV1) ==
              LevelExportOutcome::Baked,
          "ff4 converts the depth slide with the rest of the tremolo");
    check(akseq::edit::effectNodeExportOutcome(EffectNodeKind::VibratoArm, LevelTargetFamily::SnesV4) ==
              LevelExportOutcome::Baked,
          "ff6 $C9/$CA converts the vibrato, so it is baked rather than dropped");
    check(akseq::edit::effectNodeExportOutcome(EffectNodeKind::PitchSlide, LevelTargetFamily::SnesV1) ==
              LevelExportOutcome::Baked,
          "ff4 converts the one-shot slide to its own $D6 gesture");
    check(akseq::edit::effectNodeExportOutcome(EffectNodeKind::PanSet, LevelTargetFamily::PlayStation) ==
              LevelExportOutcome::Native,
          "a pan set is a native PS1 event");
    check(akseq::edit::effectNodeExportOutcome(EffectNodeKind::PanRamp, LevelTargetFamily::SnesV1) ==
              LevelExportOutcome::Baked,
          "ff4 converts a pan fade to its own $F3");
    check(akseq::edit::effectNodeExportOutcome(EffectNodeKind::PanLfoArm, LevelTargetFamily::SnesV4) ==
              LevelExportOutcome::Dropped,
          "ff6 has NO pan LFO, so a panbrello arm is dropped there (docs/77 section 1)");
    check(akseq::edit::effectNodeExportOutcome(EffectNodeKind::PanLfoDepth, LevelTargetFamily::SnesV3) ==
              LevelExportOutcome::Baked,
          "ff5 converts the pan LFO to $DB/$DC");
    check(akseq::edit::effectNodeExportOutcome(EffectNodeKind::PanSet, LevelTargetFamily::Nes) ==
              LevelExportOutcome::Dropped,
          "no NES writer in this build: pan is dropped");
    // ADSR: native on every PS1 driver. ON SNES THE ANSWER IS PER-KIND, not per-tab: ff5/ff6 carry the six
    // field commands 0xAD/0xAE/0xAF/0xB0/0xB1/0xB3 but DROP the release rate (their release is the hardwired
    // KOFF) and the three mode selectors (no register to write) - so those four must say Dropped, not Baked.
    // FF4 has no ADSR command at all: its bake folds the fields into the GAIN envelope, keeps the release as
    // $DD GainRelease, and drops the reset and the release mode. Pinned here because the first version of
    // this function returned one Baked for the whole sink, which the pane then worded as "converts it".
    check(akseq::edit::effectNodeExportOutcome(EffectNodeKind::AdsrAttackRate, LevelTargetFamily::PlayStation) ==
              LevelExportOutcome::Native,
          "the PS1 drivers carry 0xAD natively");
    check(akseq::edit::effectNodeExportOutcome(EffectNodeKind::AdsrAttackRate, LevelTargetFamily::SnesV4) ==
              LevelExportOutcome::Baked,
          "ff6's $DD/$DE/$DF carry the field commands, so those are converted");
    check(akseq::edit::effectNodeExportOutcome(EffectNodeKind::AdsrSustainRate, LevelTargetFamily::SnesV3) ==
              LevelExportOutcome::Baked,
          "ff5's $EC/$ED/$EE carry the field commands");
    check(akseq::edit::effectNodeExportOutcome(EffectNodeKind::AdsrReset, LevelTargetFamily::SnesV4) ==
              LevelExportOutcome::Baked,
          "ff6 converts the reset to its own default reload (0xE1)");
    check(akseq::edit::effectNodeExportOutcome(EffectNodeKind::AdsrReleaseRate, LevelTargetFamily::SnesV3) ==
              LevelExportOutcome::Dropped,
          "ff5 has no release command: the release rate is dropped by name");
    check(akseq::edit::effectNodeExportOutcome(EffectNodeKind::AdsrReleaseRate, LevelTargetFamily::SnesV4) ==
              LevelExportOutcome::Dropped,
          "ff6 has no release operand either: the release rate is dropped by name");
    check(akseq::edit::effectNodeExportOutcome(EffectNodeKind::AdsrAttackMode, LevelTargetFamily::SnesV3) ==
              LevelExportOutcome::Dropped,
          "ff5 has no ADSR mode command: the mode selector is dropped");
    check(akseq::edit::effectNodeExportOutcome(EffectNodeKind::AdsrSustainMode, LevelTargetFamily::SnesV4) ==
              LevelExportOutcome::Dropped,
          "ff6 has no register for a sustain mode: the mode selector is dropped");
    check(akseq::edit::effectNodeExportOutcome(EffectNodeKind::AdsrAttackRate, LevelTargetFamily::SnesV1) ==
              LevelExportOutcome::Baked,
          "ff4 folds the attack field into the bank's GAIN envelope");
    check(akseq::edit::effectNodeExportOutcome(EffectNodeKind::AdsrReleaseRate, LevelTargetFamily::SnesV1) ==
              LevelExportOutcome::Baked,
          "ff4 keeps the release as $DD GainRelease, the one legal per-note envelope override");
    check(akseq::edit::effectNodeExportOutcome(EffectNodeKind::AdsrReset, LevelTargetFamily::SnesV1) ==
              LevelExportOutcome::Dropped,
          "ff4 cannot restore an instrument's own envelope, so the reset is dropped");
    check(akseq::edit::effectNodeExportOutcome(EffectNodeKind::AdsrReleaseMode, LevelTargetFamily::SnesV1) ==
              LevelExportOutcome::Dropped,
          "ff4 has no release mode, so that selector is dropped");
    check(akseq::edit::effectNodeExportOutcome(EffectNodeKind::AdsrAttackMode, LevelTargetFamily::SnesV1) ==
              LevelExportOutcome::BakedOrDropped,
          "ff4 folds an attack mode into the bank's instant-attack shape, dropping an unrepresentable one");
    check(akseq::edit::effectNodeExportOutcome(EffectNodeKind::AdsrReset, LevelTargetFamily::Nes) ==
              LevelExportOutcome::Dropped,
          "no NES writer: the envelope edit is dropped");
  }

  // ---- The Pan LFO depth slide: the same two-handle shape as a pan ramp, over the depth sink ---------------
  {
    Sequence seq = emptyTrack();
    seq.tracks[0].events.push_back(control(0xBD, 0, 0x10, 1, 20, 0));       // depth 20
    seq.tracks[0].events.push_back(control(0xDF, 10, 0x11, 2, 48, 80));     // fade over 48 to depth 80
    const auto nodes = panNodes(seq);
    const EffectNode* start = findNode(nodes, EffectNodeKind::PanLfoSlide, 10);
    check(start != nullptr, "a 0xDF produces a PanLfoSlide start node at its own tick");
    if (start != nullptr) {
      check(start->sink == EffectNodeSink::PanLfo, "the depth slide belongs to the pan-LFO sink");
      check(start->value == 20 && start->target == 80 && start->lengthTicks == 48,
            "carrying the depth in force, the target and the length");
      check(start->shape == NodeShape::RampUp && !start->rampEnd, "and its direction is derived up");
    }
    const EffectNode* landing = findNode(nodes, EffectNodeKind::PanLfoSlide, 58, true);
    check(landing != nullptr, "the depth slide lands at tick+length and that node exists");
    if (landing != nullptr) {
      check(landing->value == 80 && landing->target == 80, "the landing is the depth that arrived");
      check(!landing->readOnly, "a landed depth slide is real, so not read-only");
    }
    check(countKind(nodes, EffectNodeKind::PanLfoSlide) == 2,
          "and the slide is exactly two handles (start and landing)");
    check(akseq::edit::effectNodeExportOutcome(EffectNodeKind::PanLfoSlide,
                                               LevelTargetFamily::PlayStation) == LevelExportOutcome::Native,
          "the depth slide exports natively to the PlayStation family");
    check(akseq::edit::effectNodeExportOutcome(EffectNodeKind::PanLfoSlide,
                                               LevelTargetFamily::SnesV4) == LevelExportOutcome::Dropped,
          "and an SNES target drops it rather than pretending a depth fade exists");
  }

  // ---- The standing pitch state: transpose (0xC0/0xC1) and tuning (0xD8/0xD9) ------------------------------
  {
    Sequence seq = emptyTrack();
    seq.tracks[0].events.push_back(control(0xC0, 0, 0x40, 1, -5, 0));    // transpose -5
    seq.tracks[0].events.push_back(control(0xC1, 10, 0x41, 1, 2, 0));    // +2 -> -3
    seq.tracks[0].events.push_back(control(0xD8, 20, 0x42, 1, 100, 0));  // tuning multiplier 100
    seq.tracks[0].events.push_back(control(0xD9, 30, 0x43, 1, 10, 0));   // +10 -> 110
    const auto nodes = akseq::edit::effectNodes(seq, 0, EffectKind::PitchWheel);
    const EffectNode* set = findNode(nodes, EffectNodeKind::TransposeSet, 0);
    check(set != nullptr && set->value == -5 && set->shape == NodeShape::Set,
          "0xC0 is a TransposeSet carrying signed semitones");
    const EffectNode* add = findNode(nodes, EffectNodeKind::TransposeAdd, 10);
    check(add != nullptr && add->value == -3 && add->shape == NodeShape::Step,
          "0xC1 is a TransposeAdd whose value is the accumulated state (-5 + 2)");
    const EffectNode* tune = findNode(nodes, EffectNodeKind::TuningSet, 20);
    check(tune != nullptr && tune->value == 100 && tune->shape == NodeShape::Set,
          "0xD8 is a TuningSet carrying the raw multiplier operand");
    const EffectNode* tuneAdd = findNode(nodes, EffectNodeKind::TuningAdd, 30);
    check(tuneAdd != nullptr && tuneAdd->value == 110,
          "0xD9 is a TuningAdd whose value is the accumulated multiplier (100 + 10)");
    check(akseq::edit::effectNodeExportOutcome(EffectNodeKind::TransposeSet,
                                               LevelTargetFamily::PlayStation) == LevelExportOutcome::Native,
          "transpose exports natively to the PlayStation family");
    check(akseq::edit::effectNodeExportOutcome(EffectNodeKind::TuningSet,
                                               LevelTargetFamily::SnesV3) == LevelExportOutcome::Dropped,
          "and an SNES target drops the tuning rather than claiming a conversion");
  }

  // ---- The standing pitch state ALONE: the rack row and the synthesised lane (docs/121 §6.4.1) -----------
  //
  // The NDS import's pitch content is 0xC0 + 0xD8 and nothing else - no 0xA4 slide, no 0xDA portamento. The four
  // typed nodes above exist either way, but on this shape they used to be unreachable (no rack row, so no Pitch
  // tab) and undrawable (no Pitch lane, so the tab said "no values"). This pins both, from the same accumulated
  // state the nodes carry:
  //   * rack:  PitchWheel.inUse is true from the standing commands alone;
  //   * lane:  one PitchWheel lane, a tick-0 anchor when the first command is later, then one HOLD point per
  //            command in semitones = transpose + tuning raw byte x 0.09375 (the model's own tuning law);
  //   * nodes: still the RAW operands (raw 250 stays 250; the glyph layer crosses the law, not this model).
  {
    Sequence seq = emptyTrack();
    seq.tracks[0].events.push_back(control(0xC0, 10, 0x50, 1, 5, 0));    // transpose +5 at tick 10
    seq.tracks[0].events.push_back(control(0xD8, 20, 0x51, 1, 40, 0));   // tuning raw 40 = +3.75 st
    bool pitchInUse = false;
    bool pitchOn = true;
    for (const auto& row : akseq::edit::effectRack(seq, 0)) {
      if (row.kind != EffectKind::PitchWheel) continue;
      pitchInUse = row.inUse;
      pitchOn = row.on;
    }
    check(pitchInUse, "0xC0/0xD8 alone put the Pitch row in use, so the tab exists for an NDS-shaped track");
    check(!pitchOn, "but the row's on state stays the gestures' answer: the Pitch page is a curve, not a switch");

    const auto lanes = akseq::edit::effectLanes(seq, 0);
    const akseq::edit::EffectLane* wheel = nullptr;
    for (const auto& lane : lanes) {
      if (lane.kind == EffectKind::PitchWheel) wheel = &lane;
    }
    check(wheel != nullptr, "effectLanes builds the PitchWheel lane for the standing state alone");
    if (wheel != nullptr) {
      const auto& pts = wheel->points;
      check(pts.size() == 3, "the lane is a tick-0 anchor plus one HOLD point per state command");
      if (pts.size() == 3) {
        check(pts[0].tick == 0 && pts[0].value == 0 && pts[0].offset == 0xFFFFFFFFu,
              "the anchor is the driver's default (no transpose, tuning unity) and owns no operand");
        check(pts[1].tick == 10 && pts[1].value == 5 && pts[1].offset == 0x50,
              "0xC0 contributes one point at its tick, at the transpose in semitones, owning its event");
        // round(5 + 40 * 0.09375) = round(8.75) = 9. The lane's unit is a semitone, so the tuning's 0.09375-st
        // steps survive exactly only in the node's raw byte and the glyph/pane; the lane draws the rounded value.
        check(pts[2].tick == 20 && pts[2].value == 9 && pts[2].offset == 0x51,
              "0xD8 contributes a point at transpose + raw x 0.09375 semitones (rounded to the lane's unit)");
      }
    }

    const auto nodes = akseq::edit::effectNodes(seq, 0, EffectKind::PitchWheel);
    const EffectNode* transposeSet = findNode(nodes, EffectNodeKind::TransposeSet, 10);
    const EffectNode* tuningSet = findNode(nodes, EffectNodeKind::TuningSet, 20);
    check(transposeSet != nullptr && transposeSet->value == 5,
          "the TransposeSet node still carries semitones");
    check(tuningSet != nullptr && tuningSet->value == 40,
          "and the TuningSet node still carries the RAW byte (40), not the lane's rounded semitone value");

    // THE RAW BYTE ABOVE 127 IS KEPT AS WRITTEN. The model stores the OPERAND; the UI converts int8(raw) x
    // 0.09375 for the glyph (pinned in tests/pitch_slide_semantics.cpp), so raw 250 is -6 st there and 250 here -
    // it must never be rewritten to -6 in the event.
    Sequence high = emptyTrack();
    high.tracks[0].events.push_back(control(0xD8, 0, 0x70, 1, 250, 0));
    const auto highNodes = akseq::edit::effectNodes(high, 0, EffectKind::PitchWheel);
    const EffectNode* highTune = findNode(highNodes, EffectNodeKind::TuningSet, 0);
    check(highTune != nullptr && highTune->value == 250,
          "a TuningSet of raw 250 keeps 250: the model stores the byte and only the glyph crosses the law");
    const auto highLanes = akseq::edit::effectLanes(high, 0);
    bool highLaneOk = false;
    for (const auto& lane : highLanes) {
      if (lane.kind != EffectKind::PitchWheel) continue;
      // round(int8(250) * 0.09375) = round(-0.5625) = -1, i.e. BELOW centre: the lane uses the same law.
      highLaneOk = lane.points.size() == 1 && lane.points[0].tick == 0 && lane.points[0].value == -1;
    }
    check(highLaneOk, "the lane reads raw 250 as int8 -6 (-0.56 st, -1 on the integer lane), not as +250");

    // A track that DOES write a slide keeps its gesture lane unchanged: the synthesis is only for a track with no
    // 0xA4/0xDA, otherwise the lane would stack two descriptions of one pitch register.
    Sequence mixed = emptyTrack();
    mixed.tracks[0].events.push_back(control(0xA4, 100, 0x60, 2, 48, 12));  // a real slide
    mixed.tracks[0].events.push_back(control(0xC0, 160, 0x61, 1, 5, 0));    // standing transpose after it
    const auto mixedLanes = akseq::edit::effectLanes(mixed, 0);
    const akseq::edit::EffectLane* mixedWheel = nullptr;
    for (const auto& lane : mixedLanes) {
      if (lane.kind == EffectKind::PitchWheel) mixedWheel = &lane;
    }
    check(mixedWheel != nullptr && mixedWheel->points.size() == 2 && mixedWheel->points.front().tick == 100,
          "a track with a real 0xA4 keeps its gesture lane and gets no synthetic standing-state points");
  }

  // ---- Tab guard ----------------------------------------------------------------------------------------
  {
    Sequence seq = emptyTrack();
    seq.tracks[0].events.push_back(control(0xAA, 0, 0x20, 1, 64, 0));
    check(akseq::edit::tabHasEffectNodes(EffectKind::Pan), "the Pan tab has a typed-node model");
    check(akseq::edit::tabHasEffectNodes(EffectKind::TremoloDepth),
          "the Tremolo tab has a typed-node model too");
    check(akseq::edit::tabHasEffectNodes(EffectKind::VibratoDepth),
          "and the Vibrato tab has one");
    check(akseq::edit::tabHasEffectNodes(EffectKind::PitchWheel), "and the Pitch tab has one");
    check(akseq::edit::tabHasEffectNodes(EffectKind::Adsr), "and the ADSR tab has one");
    Sequence adsrSeq;
    adsrSeq.tracks.resize(1);
    adsrSeq.tracks[0].events.push_back(control(0xAD, 0, 0x60, 1, 40, 0));
    check(!akseq::edit::effectNodes(adsrSeq, 0, EffectKind::Adsr).empty(),
          "asking the model for the ADSR tab returns its typed nodes");
    check(akseq::edit::effectNodes(seq, 0, EffectKind::Adsr).empty(),
          "and a track that never edits its envelope yields no ADSR nodes");
    Sequence trem;
    trem.tracks.resize(1);
    trem.tracks[0].events.push_back(control(0xB9, 0, 0x30, 1, 10, 0));
    check(!akseq::edit::effectNodes(trem, 0, EffectKind::TremoloDepth).empty(),
          "asking the model for the Tremolo tab returns its typed nodes");
    check(akseq::edit::effectNodes(seq, 0, EffectKind::TremoloDepth).empty(),
          "and a Pan-only track yields no tremolo nodes rather than invented ones");
    check(!akseq::edit::tabHasEffectNodes(EffectKind::Volume),
          "the Volume tab's nodes come from docs/91's model, not this one");
    check(akseq::edit::effectNodes(seq, 0, EffectKind::Volume).empty(),
          "asking this model for the Volume tab returns nothing rather than a second classification");
  }

  std::printf("checks: %d passed, %d failed\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
