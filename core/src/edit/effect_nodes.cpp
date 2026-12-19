#include "akseq/edit/effect_nodes.h"

#include <algorithm>
#include <cmath>
#include <cstddef>

namespace akseq::edit {

using akseq::codec::akao::Event;

namespace {

constexpr std::uint32_t kNoOffset = 0xFFFFFFFFu;

// Linear interpolation between a ramp's start and its target at a tick inside it. The same arithmetic the
// volume lane's cut uses: a point the interface draws is a value the audio was in at that tick.
int valueAt(std::int32_t startTick, int from, std::int32_t landTick, int to, std::int32_t tick) {
  if (landTick <= startTick) return to;
  const double fraction =
      std::clamp(static_cast<double>(tick - startTick) / static_cast<double>(landTick - startTick), 0.0, 1.0);
  return from + static_cast<int>(std::lround((to - from) * fraction));
}

NodeShape rampShape(int from, int target) noexcept {
  if (target > from) return NodeShape::RampUp;
  if (target < from) return NodeShape::RampDown;
  return NodeShape::RampFlat;
}

constexpr EffectNodeInfo kInfos[] = {
    {EffectNodeKind::PanSet, EffectNodeSink::Pan, "effect.node.panSet.name", "effect.node.panSet.explain",
     NodeLaw::Measured, "docs/77 §1", 0xAA, "Pan", false},
    {EffectNodeKind::PanRamp, EffectNodeSink::Pan, "effect.node.panRamp.name",
     "effect.node.panRamp.explain", NodeLaw::Inferred,
     "docs/77 §1, docs/24 §13.9",
     0xAB, "PanFade", false},
    {EffectNodeKind::PanLfoArm, EffectNodeSink::PanLfo, "effect.node.panLfoArm.name",
     "effect.node.panLfoArm.explain", NodeLaw::Inferred,
     "docs/32 §2.2 (rate [C]/[U])", 0xBC,
     "PanLfo", false},
    {EffectNodeKind::PanLfoDepth, EffectNodeSink::PanLfo, "effect.node.panLfoDepth.name",
     "effect.node.panLfoDepth.explain", NodeLaw::Inferred,
     "docs/32 §2.2 (depth [C]/[U])", 0xBD, "PanLfoDepth", false},
    {EffectNodeKind::PanLfoOff, EffectNodeSink::PanLfo, "effect.node.panLfoOff.name",
     "effect.node.panLfoOff.explain", NodeLaw::Inferred,
     "docs/32 §2.2 (off [C])", 0xBE,
     "PanLfoOff", false},
    // THE PAN LFO'S DEPTH SLIDE (docs/118 §12.3). 0xDF is the PS1 driver's own depth-fade command; the pan
    // LFO's rate law is still open (docs/118 §13 U-2), so the row carries the same INFERRED status as the
    // arm/depth nodes it modulates.
    {EffectNodeKind::PanLfoSlide, EffectNodeSink::PanLfo, "effect.node.panLfoSlide.name",
     "effect.node.panLfoSlide.explain", NodeLaw::Inferred,
     "docs/118 §7.12/§13 U-2 (pan LFO rate [U]); docs/32 §2.2", 0xDF, "PanLfoFade", false},
    {EffectNodeKind::TremoloArm, EffectNodeSink::Tremolo, "effect.node.tremoloArm.name",
     "effect.node.tremoloArm.explain", NodeLaw::Inferred,
     "docs/32 §2.2, §2.1", 0xB8, "Tremolo", false},
    {EffectNodeKind::TremoloDepth, EffectNodeSink::Tremolo, "effect.node.tremoloDepth.name",
     "effect.node.tremoloDepth.explain", NodeLaw::Inferred, "docs/32 §2.2", 0xB9,
     "TremoloDepth", false},
    {EffectNodeKind::TremoloSlide, EffectNodeSink::Tremolo, "effect.node.tremoloSlide.name",
     "effect.node.tremoloSlide.explain", NodeLaw::Inferred, "docs/77 §1", 0xDE,
     "TremoloDepthFade", false},
    {EffectNodeKind::TremoloOff, EffectNodeSink::Tremolo, "effect.node.tremoloOff.name",
     "effect.node.tremoloOff.explain", NodeLaw::Inferred, "docs/32 §2.2", 0xBA, "TremoloOff",
     false},
    {EffectNodeKind::VibratoArm, EffectNodeSink::Vibrato, "effect.node.vibratoArm.name",
     "effect.node.vibratoArm.explain", NodeLaw::Measured,
     "docs/32 §2.2/§3", 0xB4,
     "Vibrato", false},
    {EffectNodeKind::VibratoDepth, EffectNodeSink::Vibrato, "effect.node.vibratoDepth.name",
     "effect.node.vibratoDepth.explain", NodeLaw::Measured, "docs/32 §2.2/§3", 0xB5,
     "VibratoDepth", false},
    {EffectNodeKind::VibratoSlide, EffectNodeSink::Vibrato, "effect.node.vibratoSlide.name",
     "effect.node.vibratoSlide.explain", NodeLaw::Inferred, "docs/77 §1 (0xDD length, depth)", 0xDD,
     "VibratoDepthFade", false},
    {EffectNodeKind::VibratoOff, EffectNodeSink::Vibrato, "effect.node.vibratoOff.name",
     "effect.node.vibratoOff.explain", NodeLaw::Inferred, "docs/32 §2.2", 0xB6, "VibratoOff", false},
    {EffectNodeKind::PitchSlide, EffectNodeSink::Pitch, "effect.node.pitchSlide.name",
     "effect.node.pitchSlide.explain", NodeLaw::Inferred,
     "docs/77 §1 (0xA4 length, signed semitones); docs/21 §17.1: the operand is a DELTA, and a note-on clears "
     "the offset", 0xA4, "PitchSlide", false},
    {EffectNodeKind::PitchReset, EffectNodeSink::Pitch, "effect.node.pitchReset.name",
     "effect.node.pitchReset.explain", NodeLaw::Inferred,
     "docs/21 §17.1 (a note-on clears the accumulated slide offset); derived - no operand of its own", 0x00,
     "", true},
    // THE PERSISTENT PITCH STATE (docs/118 §12.3): transpose and tuning are standing registers, not gestures;
    // the value applies from the next note on and stays until the next command changes it.
    {EffectNodeKind::TransposeSet, EffectNodeSink::Pitch, "effect.node.transposeSet.name",
     "effect.node.transposeSet.explain", NodeLaw::Measured,
     "docs/118 §7.4/§12.2 (persistent pitch state; applies at the next note-on)", 0xC0, "Transpose", false},
    {EffectNodeKind::TransposeAdd, EffectNodeSink::Pitch, "effect.node.transposeAdd.name",
     "effect.node.transposeAdd.explain", NodeLaw::Measured,
     "docs/118 §7.4/§12.2 (relative form of the standing transpose)", 0xC1, "TransposeRel", false},
    {EffectNodeKind::TuningSet, EffectNodeSink::Pitch, "effect.node.tuningSet.name",
     "effect.node.tuningSet.explain", NodeLaw::Measured,
     "docs/118 §7.4/§12.2 (playback-rate multiplier amount/128, NOT cents)", 0xD8, "Tuning", false, 255},
    {EffectNodeKind::TuningAdd, EffectNodeSink::Pitch, "effect.node.tuningAdd.name",
     "effect.node.tuningAdd.explain", NodeLaw::Measured,
     "docs/118 §7.4/§12.2 (signed step on the standing tuning)", 0xD9, "TuningRel", false},
    {EffectNodeKind::PortamentoArm, EffectNodeSink::Pitch, "effect.node.portamentoArm.name",
     "effect.node.portamentoArm.explain", NodeLaw::Inferred,
     "docs/77 §1 (0xDA portamento speed; speed 0 means 0x100)", 0xDA, "PortamentoOn", false},
    {EffectNodeKind::PortamentoOff, EffectNodeSink::Pitch, "effect.node.portamentoOff.name",
     "effect.node.portamentoOff.explain", NodeLaw::Inferred, "docs/77 §1 (0xDB)", 0xDB, "PortamentoOff",
     false},
    // THE ADSR COMMAND RAIL (2026-10-20). The values are the driver's own envelope fields, applied to the
    // sounding articulation one field at a time by the Player (player.cpp `case CueKind::Adsr`), so the
    // numbers are MEASURED hardware fields; the three mode selectors are a code reading of the driver's
    // dispatch table (docs/77 §2 lists them as `$B7` attack mode 1/5, `$BB` sustain mode 1/3/5/7, `$BF`
    // release mode 3/7) and are marked INFERRED. `valueMax` is the field's own width, so the pane can say
    // "value 3 (0..15)" and a decay rate cannot be mistaken for an attack rate.
    {EffectNodeKind::AdsrAttackRate, EffectNodeSink::Adsr, "effect.node.adsrAttackRate.name",
     "effect.node.adsrAttackRate.explain", NodeLaw::Measured,
     "docs/77 §2 (0xAD); docs/46 §3 (the PS1 SPU ADSR field the envelope steps by)", 0xAD,
     "AdsrAttackRate", false, 127},
    {EffectNodeKind::AdsrDecayRate, EffectNodeSink::Adsr, "effect.node.adsrDecayRate.name",
     "effect.node.adsrDecayRate.explain", NodeLaw::Measured,
     "docs/77 §2 (0xAE); docs/46 §3 (the PS1 SPU decay rate field)", 0xAE, "AdsrDecayRate", false, 15},
    {EffectNodeKind::AdsrSustainLevel, EffectNodeSink::Adsr, "effect.node.adsrSustainLevel.name",
     "effect.node.adsrSustainLevel.explain", NodeLaw::Measured,
     "docs/77 §2 (0xAF); docs/46 §3 (the PS1 SPU sustain level field)", 0xAF, "AdsrSustainLevel", false, 15},
    {EffectNodeKind::AdsrDecayAndSustain, EffectNodeSink::Adsr, "effect.node.adsrDecayAndSustain.name",
     "effect.node.adsrDecayAndSustain.explain", NodeLaw::Measured,
     "docs/77 §2 (0xB0 packs decay rate and sustain level); player.cpp `case 0xB0`", 0xB0,
     "AdsrDecaySustain", false, 15},
    {EffectNodeKind::AdsrSustainRate, EffectNodeSink::Adsr, "effect.node.adsrSustainRate.name",
     "effect.node.adsrSustainRate.explain", NodeLaw::Measured,
     "docs/77 §2 (0xB1); docs/46 §3 (the PS1 SPU sustain rate field)", 0xB1, "AdsrSustainRate", false, 127},
    {EffectNodeKind::AdsrReleaseRate, EffectNodeSink::Adsr, "effect.node.adsrReleaseRate.name",
     "effect.node.adsrReleaseRate.explain", NodeLaw::Measured,
     "docs/77 §2 (0xB2); docs/46 §3 (the PS1 SPU release rate field)", 0xB2, "AdsrReleaseRate", false, 127},
    {EffectNodeKind::AdsrReset, EffectNodeSink::Adsr, "effect.node.adsrReset.name",
     "effect.node.adsrReset.explain", NodeLaw::Measured,
     "docs/77 §2 (0xB3); player.cpp `case 0xB3` restores the articulation's fields", 0xB3, "ResetAdsr",
     false, 0},
    {EffectNodeKind::AdsrAttackMode, EffectNodeSink::Adsr, "effect.node.adsrAttackMode.name",
     "effect.node.adsrAttackMode.explain", NodeLaw::Inferred,
     "docs/77 §2 (0xB7 attack mode 1/5)", 0xB7, "AdsrAttackMode", false, 7},
    {EffectNodeKind::AdsrSustainMode, EffectNodeSink::Adsr, "effect.node.adsrSustainMode.name",
     "effect.node.adsrSustainMode.explain", NodeLaw::Inferred,
     "docs/77 §2 (0xBB sustain mode 1/3/5/7)", 0xBB, "AdsrSustainMode", false, 7},
    {EffectNodeKind::AdsrReleaseMode, EffectNodeSink::Adsr, "effect.node.adsrReleaseMode.name",
     "effect.node.adsrReleaseMode.explain", NodeLaw::Inferred,
     "docs/77 §2 (0xBF release mode 3/7)", 0xBF, "AdsrReleaseMode", false, 7},
    // THE CROSSFADE / OVERLAY LAYER. 0xF4's two operands are PROGRAM NUMBERS (primary voice, overlay voice) - the
    // articulation each set of notes plays - so a user can pick the sample behind the repeated hardware channels.
    // The event semantics are the Player's own OverlayOn/Balance/Fade cues (player.cpp), a code reading, hence
    // INFERRED. Values are 0..127 (program numbers / balance); 0xF5 carries none.
    {EffectNodeKind::CrossfadeArm, EffectNodeSink::Crossfade, "effect.node.crossfadeArm.name",
     "effect.node.crossfadeArm.explain", NodeLaw::Inferred,
     "docs/77 §1 (0xF4); player.cpp OverlayOn (two program operands)", 0xF4, "OverlayVoiceOn", false, 127},
    {EffectNodeKind::CrossfadeOff, EffectNodeSink::Crossfade, "effect.node.crossfadeOff.name",
     "effect.node.crossfadeOff.explain", NodeLaw::Inferred, "docs/77 §1 (0xF5)", 0xF5, "OverlayVoiceOff",
     false, 0},
    {EffectNodeKind::CrossfadeBalance, EffectNodeSink::Crossfade, "effect.node.crossfadeBalance.name",
     "effect.node.crossfadeBalance.explain", NodeLaw::Inferred, "docs/77 §1 (0xF6)", 0xF6,
     "OverlayVoiceBalance", false, 127},
    {EffectNodeKind::CrossfadeBalanceFade, EffectNodeSink::Crossfade,
     "effect.node.crossfadeBalanceFade.name", "effect.node.crossfadeBalanceFade.explain",
     NodeLaw::Inferred, "docs/77 §1 (0xF7)", 0xF7, "OverlayVoiceBalanceFade", false, 127},
};

}  // namespace

std::span<const EffectNodeInfo> effectNodeInfos() noexcept { return kInfos; }

const EffectNodeInfo& effectNodeInfo(EffectNodeKind kind) noexcept {
  for (const EffectNodeInfo& info : kInfos) {
    if (info.kind == kind) return info;
  }
  return kInfos[0];
}

const char* nodeLawKey(NodeLaw law) noexcept {
  switch (law) {
    case NodeLaw::Measured:
      return "effect.node.law.measured";
    case NodeLaw::Inferred:
      return "effect.node.law.inferred";
    case NodeLaw::Unmeasured:
      break;
  }
  return "effect.node.law.unmeasured";
}

bool tabHasEffectNodes(EffectKind kind) noexcept {
  // The modulation tabs grow one increment at a time (docs/93 §7/§8). A tab with no model yet must not be
  // drawn with an empty glyph layer as though the song had no nodes.
  return kind == EffectKind::Pan || kind == EffectKind::TremoloDepth ||
         kind == EffectKind::VibratoDepth || kind == EffectKind::PitchWheel ||
         kind == EffectKind::Adsr || kind == EffectKind::Crossfade;
}

namespace {

// The pan sinks' extraction. `nodes` is filled in event order; the caller sorts by tick afterwards because a
// ramp's LANDING is appended after the walk (its landing tick is in the future, so it cannot be emitted
// before the events that follow it).
void extractPan(const Sequence& sequence, std::uint8_t track, std::vector<EffectNode>& nodes) {
  int panValue = 64;  // the driver's own centre default
  bool lfoArmed = false;
  int lfoDepth = 0;
  std::size_t openArm = static_cast<std::size_t>(-1);

  struct PendingPanFade {
    bool active = false;
    std::int32_t startTick = 0;
    int from = 0;
    std::int32_t landTick = 0;
    int target = 0;
    std::int32_t length = 0;
    std::uint32_t offset = kNoOffset;
  };
  PendingPanFade panFade;

  // The landing node of the ramp in flight. Emitted when the walk reaches or passes its landing tick; a cut
  // replaces it when the ramp is interrupted before then. The node is APPENDED here rather than at the end of
  // the walk for every ramp, so a ramp followed by another pan event gets exactly ONE closing node - landed or
  // cut - and the counts in the pane cannot disagree with the lane.
  const auto emitPanLanding = [&]() {
    EffectNode land;
    land.kind = EffectNodeKind::PanRamp;
    land.sink = EffectNodeSink::Pan;
    land.shape = rampShape(panFade.from, panFade.target);
    land.tick = panFade.landTick;
    land.value = panFade.target;
    land.target = panFade.target;
    land.lengthTicks = panFade.length;
    land.rampEnd = true;
    land.offset = panFade.offset;
    nodes.push_back(land);
  };
  const auto cutPanFadeAt = [&](std::int32_t tick) {
    if (!panFade.active) return;
    if (tick >= panFade.landTick) {
      // It landed BEFORE the event that arrives now: the landing is real, so draw it and close the ramp.
      emitPanLanding();
      panFade.active = false;
      return;
    }
    // A LANE POINT THAT NEVER HAPPENED IS NOT DRAWN: the ramp is cut where the interrupting event arrives,
    // read-only, with the value the audio was inside at that tick. The target is kept so the pane can say
    // what it was aiming at.
    EffectNode cut;
    cut.kind = EffectNodeKind::PanRamp;
    cut.sink = EffectNodeSink::Pan;
    cut.shape = NodeShape::Cut;
    cut.tick = tick;
    cut.value = valueAt(panFade.startTick, panFade.from, panFade.landTick, panFade.target, tick);
    cut.target = panFade.target;
    cut.lengthTicks = panFade.length;
    cut.rampEnd = true;
    cut.readOnly = true;  // arithmetic on a cancelled fade - there is no operand behind this point
    nodes.push_back(cut);
    panFade.active = false;
  };

  // The pan LFO's depth slide is the same two-handle shape as the pan ramp, over the LFO depth sink.
  struct PendingDepthFade {
    bool active = false;
    std::int32_t startTick = 0;
    int from = 0;
    std::int32_t landTick = 0;
    int target = 0;
    std::int32_t length = 0;
    std::uint32_t offset = kNoOffset;
  };
  PendingDepthFade depthFade;
  const auto emitDepthLanding = [&]() {
    EffectNode land;
    land.kind = EffectNodeKind::PanLfoSlide;
    land.sink = EffectNodeSink::PanLfo;
    land.shape = rampShape(depthFade.from, depthFade.target);
    land.tick = depthFade.landTick;
    land.value = depthFade.target;
    land.target = depthFade.target;
    land.lengthTicks = depthFade.length;
    land.rampEnd = true;
    land.offset = depthFade.offset;
    nodes.push_back(land);
    depthFade.active = false;
  };
  const auto cutDepthFadeAt = [&](std::int32_t tick) {
    if (!depthFade.active) return;
    if (tick >= depthFade.landTick) {
      emitDepthLanding();
      return;
    }
    EffectNode cut;
    cut.kind = EffectNodeKind::PanLfoSlide;
    cut.sink = EffectNodeSink::PanLfo;
    cut.shape = NodeShape::Cut;
    cut.tick = tick;
    cut.value = valueAt(depthFade.startTick, depthFade.from, depthFade.landTick, depthFade.target, tick);
    cut.target = depthFade.target;
    cut.lengthTicks = depthFade.length;
    cut.rampEnd = true;
    cut.readOnly = true;  // arithmetic on a cancelled fade - there is no operand behind this point
    nodes.push_back(cut);
    depthFade.active = false;
  };

  std::int32_t lastTick = 0;
  for (const Event& e : sequence.tracks[track].events) {
    lastTick = std::max(lastTick, e.tick);
    switch (e.opcode) {
      case 0xDF: {  // Pan LFO depth fade: length, target depth
        cutDepthFadeAt(e.tick);
        const std::int32_t length = e.raw[0] == 0 ? 256 : static_cast<std::int32_t>(e.raw[0]);
        EffectNode start;
        start.kind = EffectNodeKind::PanLfoSlide;
        start.sink = EffectNodeSink::PanLfo;
        start.shape = rampShape(lfoDepth, static_cast<int>(e.raw[1]) & 0x7F);
        start.tick = e.tick;
        start.value = lfoDepth;
        start.target = static_cast<int>(e.raw[1]) & 0x7F;
        start.lengthTicks = length;
        start.offset = e.offset;
        nodes.push_back(start);
        depthFade.active = true;
        depthFade.startTick = e.tick;
        depthFade.from = lfoDepth;
        depthFade.landTick = e.tick + length;
        depthFade.target = start.target;
        depthFade.length = length;
        depthFade.offset = e.offset;
        lfoDepth = start.target;
        break;
      }
      case 0xAA: {  // Pan set
        cutDepthFadeAt(e.tick);
        cutPanFadeAt(e.tick);
        panValue = static_cast<int>(e.operand) & 0x7F;
        EffectNode node;
        node.kind = EffectNodeKind::PanSet;
        node.sink = EffectNodeSink::Pan;
        node.shape = NodeShape::Set;
        node.tick = e.tick;
        node.value = panValue;
        node.target = panValue;
        node.offset = e.offset;
        nodes.push_back(node);
        break;
      }
      case 0xAB: {  // Pan fade: length, target
        cutPanFadeAt(e.tick);
        const std::int32_t length =
            e.raw[0] == 0 ? 256 : static_cast<std::int32_t>(e.raw[0]);
        const int target = static_cast<int>(e.raw[1]) & 0x7F;
        EffectNode start;
        start.kind = EffectNodeKind::PanRamp;
        start.sink = EffectNodeSink::Pan;
        start.shape = rampShape(panValue, target);
        start.tick = e.tick;
        start.value = panValue;
        start.target = target;
        start.lengthTicks = length;
        start.offset = e.offset;
        nodes.push_back(start);
        panFade.active = true;
        panFade.startTick = e.tick;
        panFade.from = panValue;
        panFade.landTick = e.tick + length;
        panFade.target = target;
        panFade.length = length;
        panFade.offset = e.offset;
        panValue = target;
        break;
      }
      case 0xBC: {  // Pan LFO: switches the modulator ON (rate, form)
        EffectNode arm;
        arm.kind = EffectNodeKind::PanLfoArm;
        arm.sink = EffectNodeSink::PanLfo;
        arm.shape = NodeShape::Arm;
        arm.tick = e.tick;
        arm.value = panValue;  // the centre the wobble sits around when it starts
        arm.offset = e.offset;
        arm.settings.rate = static_cast<int>(e.raw[0]);
        arm.settings.form = static_cast<int>(e.raw[1]) & 0x0F;
        arm.settings.depth = lfoDepth;
        nodes.push_back(arm);
        openArm = nodes.size() - 1;
        lfoArmed = true;
        break;
      }
      case 0xBD: {  // Pan LFO depth: a Step inside the armed region (optional raw[1]: fade-in in 10 ms units)
        cutDepthFadeAt(e.tick);  // a depth set interrupts an in-flight depth fade (same sink)
        EffectNode depth;
        depth.kind = EffectNodeKind::PanLfoDepth;
        depth.sink = EffectNodeSink::PanLfo;
        depth.shape = NodeShape::Step;
        depth.tick = e.tick;
        depth.value = static_cast<int>(e.operand) & 0x7F;
        depth.offset = e.offset;
        depth.settings.depth = depth.value;
        const int fadeCs = e.raw.size() >= 2 ? static_cast<int>(e.raw[1]) : 0;
        if (fadeCs > 0) depth.settings.fadeCs = fadeCs;
        nodes.push_back(depth);
        lfoDepth = depth.value;
        if (openArm != static_cast<std::size_t>(-1)) {
          // The pane must show the depth IN FORCE, not the value at the instant 0xBC happened: a song usually
          // writes 0xBD on the same tick, so the arm's initial 0 would be a misleading "depth 0".
          nodes[openArm].settings.depth = lfoDepth;
          if (fadeCs > 0) nodes[openArm].settings.fadeCs = fadeCs;
        }
        break;
      }
      case 0xBE: {  // Pan LFO off
        cutDepthFadeAt(e.tick);
        EffectNode off;
        off.kind = EffectNodeKind::PanLfoOff;
        off.sink = EffectNodeSink::PanLfo;
        off.shape = NodeShape::Off;
        off.tick = e.tick;
        off.offset = e.offset;
        nodes.push_back(off);
        if (openArm != static_cast<std::size_t>(-1)) {
          nodes[openArm].regionEndTick = e.tick;
          nodes[openArm].regionStillOn = false;
          openArm = static_cast<std::size_t>(-1);
        }
        lfoArmed = false;
        break;
      }
      default:
        break;
    }
  }
  (void)lfoArmed;

  // The last ramp of the track: the walk ended before its landing tick, so it closes through the same helper
  // the interrupting cases use (a landed ramp gets its landing node, never a cut).
  if (panFade.active) {
    emitPanLanding();
  }
  if (depthFade.active) {
    emitDepthLanding();
  }
  if (openArm != static_cast<std::size_t>(-1)) {
    nodes[openArm].regionEndTick = std::max(lastTick, nodes[openArm].tick);
    nodes[openArm].regionStillOn = true;
  }
}

// The tremolo sink: a depth lane with an arm (delay/rate/form), depth sets, and depth slides. A depth slide is
// the same promise as a pan fade, so an interrupted one is CUT exactly the same way - the node list and the
// lane (which shares the cut rule) can never disagree.
void extractTremolo(const Sequence& sequence, std::uint8_t track, std::vector<EffectNode>& nodes) {
  int depthValue = 0;
  std::size_t openArm = static_cast<std::size_t>(-1);

  struct PendingSlide {
    bool active = false;
    std::int32_t startTick = 0;
    int from = 0;
    std::int32_t landTick = 0;
    int target = 0;
    std::int32_t length = 0;
    std::uint32_t offset = kNoOffset;
  };
  PendingSlide slide;

  const auto emitSlideLanding = [&]() {
    EffectNode land;
    land.kind = EffectNodeKind::TremoloSlide;
    land.sink = EffectNodeSink::Tremolo;
    land.shape = rampShape(slide.from, slide.target);
    land.tick = slide.landTick;
    land.value = slide.target;
    land.target = slide.target;
    land.lengthTicks = slide.length;
    land.rampEnd = true;
    land.offset = slide.offset;
    nodes.push_back(land);
  };
  const auto settleSlideAt = [&](std::int32_t tick) {
    if (!slide.active) return;
    if (tick >= slide.landTick) {
      emitSlideLanding();
      slide.active = false;
      return;
    }
    EffectNode cut;
    cut.kind = EffectNodeKind::TremoloSlide;
    cut.sink = EffectNodeSink::Tremolo;
    cut.shape = NodeShape::Cut;
    cut.tick = tick;
    cut.value = valueAt(slide.startTick, slide.from, slide.landTick, slide.target, tick);
    cut.target = slide.target;
    cut.lengthTicks = slide.length;
    cut.rampEnd = true;
    cut.readOnly = true;
    nodes.push_back(cut);
    slide.active = false;
  };

  std::int32_t lastTick = 0;
  for (const Event& e : sequence.tracks[track].events) {
    lastTick = std::max(lastTick, e.tick);
    switch (e.opcode) {
      case 0xB8: {  // Tremolo arm: delay, rate, form
        EffectNode arm;
        arm.kind = EffectNodeKind::TremoloArm;
        arm.sink = EffectNodeSink::Tremolo;
        arm.shape = NodeShape::Arm;
        arm.tick = e.tick;
        arm.value = depthValue;
        arm.offset = e.offset;
        arm.settings.delay = static_cast<int>(e.raw[0]);
        arm.settings.rate = static_cast<int>(e.raw[1]);
        arm.settings.form = static_cast<int>(e.raw[2]) & 0x0F;
        arm.settings.depth = depthValue;
        nodes.push_back(arm);
        openArm = nodes.size() - 1;
        break;
      }
      case 0xB9: {  // TremoloDepth: a Set
        settleSlideAt(e.tick);
        depthValue = static_cast<int>(e.operand) & 0x7F;
        EffectNode depth;
        depth.kind = EffectNodeKind::TremoloDepth;
        depth.sink = EffectNodeSink::Tremolo;
        depth.shape = NodeShape::Set;
        depth.tick = e.tick;
        depth.value = depthValue;
        depth.offset = e.offset;
        nodes.push_back(depth);
        if (openArm != static_cast<std::size_t>(-1)) {
          nodes[openArm].settings.depth = depthValue;
          nodes[openArm].value = depthValue;  // the tremolo lane's value IS the depth parameter
        }
        break;
      }
      case 0xDE: {  // TremoloDepthFade: length, target
        settleSlideAt(e.tick);
        const std::int32_t length = e.raw[0] == 0 ? 256 : static_cast<std::int32_t>(e.raw[0]);
        const int target = static_cast<int>(e.raw[1]) & 0x7F;
        EffectNode start;
        start.kind = EffectNodeKind::TremoloSlide;
        start.sink = EffectNodeSink::Tremolo;
        start.shape = rampShape(depthValue, target);
        start.tick = e.tick;
        start.value = depthValue;
        start.target = target;
        start.lengthTicks = length;
        start.offset = e.offset;
        nodes.push_back(start);
        slide.active = true;
        slide.startTick = e.tick;
        slide.from = depthValue;
        slide.landTick = e.tick + length;
        slide.target = target;
        slide.length = length;
        slide.offset = e.offset;
        depthValue = target;
        break;
      }
      case 0xBA: {  // Tremolo off
        settleSlideAt(e.tick);
        EffectNode off;
        off.kind = EffectNodeKind::TremoloOff;
        off.sink = EffectNodeSink::Tremolo;
        off.shape = NodeShape::Off;
        off.tick = e.tick;
        off.offset = e.offset;
        nodes.push_back(off);
        if (openArm != static_cast<std::size_t>(-1)) {
          nodes[openArm].regionEndTick = e.tick;
          nodes[openArm].regionStillOn = false;
          openArm = static_cast<std::size_t>(-1);
        }
        break;
      }
      default:
        break;
    }
  }
  if (slide.active) emitSlideLanding();
  if (openArm != static_cast<std::size_t>(-1)) {
    nodes[openArm].regionEndTick = std::max(lastTick, nodes[openArm].tick);
    nodes[openArm].regionStillOn = true;
  }
}

// The vibrato sink: the same arm/depth/slide/off shape as tremolo (0xB4/0xB5/0xDD/0xB6), with one extra fact
// the driver stores in the depth byte: bit 7 selects the WIDE cents range instead of the narrow one. The law is
// genuinely MEASURED here (docs/32 §2.2/§3: rate 6.53/code, depth ~10 c p-p at depth 10), unlike tremolo.
void extractVibrato(const Sequence& sequence, std::uint8_t track, std::vector<EffectNode>& nodes) {
  int depthValue = 0;
  std::size_t openArm = static_cast<std::size_t>(-1);

  struct PendingSlide {
    bool active = false;
    std::int32_t startTick = 0;
    int from = 0;
    std::int32_t landTick = 0;
    int target = 0;
    std::int32_t length = 0;
    std::uint32_t offset = kNoOffset;
  };
  PendingSlide slide;

  const auto emitSlideLanding = [&]() {
    EffectNode land;
    land.kind = EffectNodeKind::VibratoSlide;
    land.sink = EffectNodeSink::Vibrato;
    land.shape = rampShape(slide.from, slide.target);
    land.tick = slide.landTick;
    land.value = slide.target;
    land.target = slide.target;
    land.lengthTicks = slide.length;
    land.rampEnd = true;
    land.offset = slide.offset;
    nodes.push_back(land);
  };
  const auto settleSlideAt = [&](std::int32_t tick) {
    if (!slide.active) return;
    if (tick >= slide.landTick) {
      emitSlideLanding();
      slide.active = false;
      return;
    }
    EffectNode cut;
    cut.kind = EffectNodeKind::VibratoSlide;
    cut.sink = EffectNodeSink::Vibrato;
    cut.shape = NodeShape::Cut;
    cut.tick = tick;
    cut.value = valueAt(slide.startTick, slide.from, slide.landTick, slide.target, tick);
    cut.target = slide.target;
    cut.lengthTicks = slide.length;
    cut.rampEnd = true;
    cut.readOnly = true;
    nodes.push_back(cut);
    slide.active = false;
  };

  std::int32_t lastTick = 0;
  for (const Event& e : sequence.tracks[track].events) {
    lastTick = std::max(lastTick, e.tick);
    switch (e.opcode) {
      case 0xB4: {  // Vibrato arm: delay, rate, form
        EffectNode arm;
        arm.kind = EffectNodeKind::VibratoArm;
        arm.sink = EffectNodeSink::Vibrato;
        arm.shape = NodeShape::Arm;
        arm.tick = e.tick;
        arm.value = depthValue;
        arm.offset = e.offset;
        arm.settings.delay = static_cast<int>(e.raw[0]);
        arm.settings.rate = static_cast<int>(e.raw[1]);
        arm.settings.form = static_cast<int>(e.raw[2]) & 0x0F;
        arm.settings.depth = depthValue;
        nodes.push_back(arm);
        openArm = nodes.size() - 1;
        break;
      }
      case 0xB5: {  // VibratoDepth: depth + bit 7's cents range
        settleSlideAt(e.tick);
        const int raw = static_cast<int>(e.operand);
        depthValue = raw & 0x7F;
        EffectNode depth;
        depth.kind = EffectNodeKind::VibratoDepth;
        depth.sink = EffectNodeSink::Vibrato;
        depth.shape = NodeShape::Set;
        depth.tick = e.tick;
        depth.value = depthValue;
        depth.offset = e.offset;
        depth.settings.depth = depthValue;
        depth.settings.depthRange = (raw & 0x80) != 0 ? 1 : 0;
        nodes.push_back(depth);
        if (openArm != static_cast<std::size_t>(-1)) {
          nodes[openArm].settings.depth = depthValue;
          nodes[openArm].settings.depthRange = depth.settings.depthRange;
          nodes[openArm].value = depthValue;
        }
        break;
      }
      case 0xDD: {  // VibratoDepthFade: length, target
        settleSlideAt(e.tick);
        const std::int32_t length = e.raw[0] == 0 ? 256 : static_cast<std::int32_t>(e.raw[0]);
        const int target = static_cast<int>(e.raw[1]) & 0x7F;
        EffectNode start;
        start.kind = EffectNodeKind::VibratoSlide;
        start.sink = EffectNodeSink::Vibrato;
        start.shape = rampShape(depthValue, target);
        start.tick = e.tick;
        start.value = depthValue;
        start.target = target;
        start.lengthTicks = length;
        start.offset = e.offset;
        nodes.push_back(start);
        slide.active = true;
        slide.startTick = e.tick;
        slide.from = depthValue;
        slide.landTick = e.tick + length;
        slide.target = target;
        slide.length = length;
        slide.offset = e.offset;
        depthValue = target;
        break;
      }
      case 0xB6: {  // Vibrato off
        settleSlideAt(e.tick);
        EffectNode off;
        off.kind = EffectNodeKind::VibratoOff;
        off.sink = EffectNodeSink::Vibrato;
        off.shape = NodeShape::Off;
        off.tick = e.tick;
        off.offset = e.offset;
        nodes.push_back(off);
        if (openArm != static_cast<std::size_t>(-1)) {
          nodes[openArm].regionEndTick = e.tick;
          nodes[openArm].regionStillOn = false;
          openArm = static_cast<std::size_t>(-1);
        }
        break;
      }
      default:
        break;
    }
  }
  if (slide.active) emitSlideLanding();
  if (openArm != static_cast<std::size_t>(-1)) {
    nodes[openArm].regionEndTick = std::max(lastTick, nodes[openArm].tick);
    nodes[openArm].regionStillOn = true;
  }
}

// The pitch sink. The typed nodes are the PITCH GESTURES: 0xA4 one-shot slides (with the accumulated offset and
// its note-on reset) and 0xDA/0xDB portamento state. Octave/transpose/tuning are STATE CHANGES whose units are
// not semitone excursions on this lane (octave is a count, tuning is a playback multiplier, transpose is a
// constant), so they are recorded as lane annotations in docs/93 §3 rather than drawn as if they were slides.
void extractPitch(const Sequence& sequence, std::uint8_t track, std::vector<EffectNode>& nodes) {
  int pitchOffset = 0;
  // THE STANDING PITCH STATE (docs/118 §12.3): transpose in semitones, tuning as a raw multiplier step
  // (the model's 0xD8 operand; 128 = unity). Both persist across notes, so their nodes accumulate.
  int transpose = 0;
  int tuning = 128;

  struct PendingSlide {
    bool active = false;
    std::int32_t startTick = 0;
    int from = 0;
    std::int32_t landTick = 0;
    int target = 0;
    std::int32_t length = 0;
    std::uint32_t offset = kNoOffset;
  };
  PendingSlide slide;

  const auto emitLanding = [&]() {
    EffectNode land;
    land.kind = EffectNodeKind::PitchSlide;
    land.sink = EffectNodeSink::Pitch;
    land.shape = rampShape(slide.from, slide.target);
    land.tick = slide.landTick;
    land.value = slide.target;
    land.target = slide.target;
    land.lengthTicks = slide.length;
    land.rampEnd = true;
    land.offset = slide.offset;
    nodes.push_back(land);
  };
  const auto settleAt = [&](std::int32_t tick) {
    if (!slide.active) return;
    if (tick >= slide.landTick) {
      emitLanding();
      slide.active = false;
      return;
    }
    EffectNode cut;
    cut.kind = EffectNodeKind::PitchSlide;
    cut.sink = EffectNodeSink::Pitch;
    cut.shape = NodeShape::Cut;
    cut.tick = tick;
    cut.value = valueAt(slide.startTick, slide.from, slide.landTick, slide.target, tick);
    cut.target = slide.target;
    cut.lengthTicks = slide.length;
    cut.rampEnd = true;
    cut.readOnly = true;
    nodes.push_back(cut);
    slide.active = false;
  };

  std::int32_t lastTick = 0;
  for (const Event& e : sequence.tracks[track].events) {
    lastTick = std::max(lastTick, e.tick);
    if (e.category == akseq::codec::akao::Category::Note) {
      // A NOTE-ON CLEARS THE ACCUMULATED OFFSET (docs/21 §17.1): close an in-flight slide and, when an offset was
      // actually in force, mark the reset as a READ-ONLY derived node so the lane cannot claim a pitch it lost.
      settleAt(e.tick);
      if (pitchOffset != 0) {
        EffectNode reset;
        reset.kind = EffectNodeKind::PitchReset;
        reset.sink = EffectNodeSink::Pitch;
        reset.shape = NodeShape::Default;
        reset.tick = e.tick;
        reset.value = 0;
        reset.readOnly = true;
        nodes.push_back(reset);
        pitchOffset = 0;
      }
      continue;
    }
    switch (e.opcode) {
      case 0xA4: {  // PitchSlide: length, signed semitones (a DELTA, not a target)
        settleAt(e.tick);
        const std::int32_t length = e.raw[0] == 0 ? 256 : static_cast<std::int32_t>(e.raw[0]);
        const int target = pitchOffset + static_cast<int>(static_cast<std::int8_t>(e.raw[1]));
        EffectNode start;
        start.kind = EffectNodeKind::PitchSlide;
        start.sink = EffectNodeSink::Pitch;
        start.shape = rampShape(pitchOffset, target);
        start.tick = e.tick;
        start.value = pitchOffset;
        start.target = target;
        start.lengthTicks = length;
        start.offset = e.offset;
        nodes.push_back(start);
        slide.active = true;
        slide.startTick = e.tick;
        slide.from = pitchOffset;
        slide.landTick = e.tick + length;
        slide.target = target;
        slide.length = length;
        slide.offset = e.offset;
        pitchOffset = target;
        break;
      }
      case 0xC0: {  // Transpose: signed semitones, persistent
        transpose = static_cast<int>(static_cast<std::int8_t>(e.raw[0]));
        EffectNode node;
        node.kind = EffectNodeKind::TransposeSet;
        node.sink = EffectNodeSink::Pitch;
        node.shape = NodeShape::Set;
        node.tick = e.tick;
        node.value = transpose;
        node.offset = e.offset;
        nodes.push_back(node);
        break;
      }
      case 0xC1: {  // TransposeRel: adds to the transpose in force
        transpose += static_cast<int>(static_cast<std::int8_t>(e.raw[0]));
        EffectNode node;
        node.kind = EffectNodeKind::TransposeAdd;
        node.sink = EffectNodeSink::Pitch;
        node.shape = NodeShape::Step;
        node.tick = e.tick;
        node.value = transpose;
        node.offset = e.offset;
        nodes.push_back(node);
        break;
      }
      case 0xD8: {  // Tuning: the playback-rate multiplier's raw operand (128 = unity)
        tuning = static_cast<int>(e.raw[0]);
        EffectNode node;
        node.kind = EffectNodeKind::TuningSet;
        node.sink = EffectNodeSink::Pitch;
        node.shape = NodeShape::Set;
        node.tick = e.tick;
        node.value = tuning;
        node.offset = e.offset;
        nodes.push_back(node);
        break;
      }
      case 0xD9: {  // TuningRel: a signed step on the multiplier in force
        tuning += static_cast<int>(static_cast<std::int8_t>(e.raw[0]));
        EffectNode node;
        node.kind = EffectNodeKind::TuningAdd;
        node.sink = EffectNodeSink::Pitch;
        node.shape = NodeShape::Step;
        node.tick = e.tick;
        node.value = tuning;
        node.offset = e.offset;
        nodes.push_back(node);
        break;
      }
      case 0xDA: {  // Portamento on, speed (0 means 0x100)
        EffectNode arm;
        arm.kind = EffectNodeKind::PortamentoArm;
        arm.sink = EffectNodeSink::Pitch;
        arm.shape = NodeShape::Arm;
        arm.tick = e.tick;
        arm.value = pitchOffset;
        arm.offset = e.offset;
        arm.settings.rate = e.raw[0] == 0 ? 0x100 : static_cast<int>(e.raw[0]);
        nodes.push_back(arm);
        break;
      }
      case 0xDB: {  // Portamento off
        EffectNode off;
        off.kind = EffectNodeKind::PortamentoOff;
        off.sink = EffectNodeSink::Pitch;
        off.shape = NodeShape::Off;
        off.tick = e.tick;
        off.offset = e.offset;
        nodes.push_back(off);
        break;
      }
      default:
        break;
    }
  }
  if (slide.active) emitLanding();
  (void)lastTick;
}

// The ADSR sink: the sequence's own envelope edits. One node per command at the command's tick, carrying the
// raw operand so the glyph sits at the value the driver writes. There is no ramp and no region: the fields
// are absolute registers, and 0xB3 (reset) has no operand at all. The kinds are separate so the pane can
// print each field's own range (a decay rate of 3 is not an attack rate of 3, and a sustain level of 3 is
// not a rate). The ABSOLUTE envelope is not synthesised here: it is the articulation's fields, which live in
// the bank, overridden one field at a time by these events - so this tab shows the EDITS and says so.
void extractAdsr(const Sequence& sequence, std::uint8_t track, std::vector<EffectNode>& nodes) {
  std::int32_t lastTick = 0;
  for (const Event& e : sequence.tracks[track].events) {
    lastTick = std::max(lastTick, e.tick);
    EffectNode node;
    node.sink = EffectNodeSink::Adsr;
    node.shape = NodeShape::Set;
    node.tick = e.tick;
    node.offset = e.offset;
    switch (e.opcode) {
      case 0xAD:  // Attack rate 0..127
        node.kind = EffectNodeKind::AdsrAttackRate;
        node.value = static_cast<int>(e.raw[0]) & 0x7F;
        break;
      case 0xAE:  // Decay rate 0..15
        node.kind = EffectNodeKind::AdsrDecayRate;
        node.value = static_cast<int>(e.raw[0]) & 0x0F;
        break;
      case 0xAF:  // Sustain level 0..15
        node.kind = EffectNodeKind::AdsrSustainLevel;
        node.value = static_cast<int>(e.raw[0]) & 0x0F;
        break;
      case 0xB0:  // Decay rate low byte, sustain level high byte
        node.kind = EffectNodeKind::AdsrDecayAndSustain;
        node.value = static_cast<int>(e.raw[0]) & 0x0F;
        node.secondValue = static_cast<int>(e.raw[1]) & 0x0F;
        break;
      case 0xB1:  // Sustain rate 0..127
        node.kind = EffectNodeKind::AdsrSustainRate;
        node.value = static_cast<int>(e.raw[0]) & 0x7F;
        break;
      case 0xB2:  // Release rate 0..127
        node.kind = EffectNodeKind::AdsrReleaseRate;
        node.value = static_cast<int>(e.raw[0]) & 0x7F;
        break;
      case 0xB3:  // Reset to the articulation's fields: no operand
        node.kind = EffectNodeKind::AdsrReset;
        node.value = 0;
        break;
      case 0xB7:  // Attack mode selector
        node.kind = EffectNodeKind::AdsrAttackMode;
        node.value = static_cast<int>(e.raw[0]);
        break;
      case 0xBB:  // Sustain mode selector
        node.kind = EffectNodeKind::AdsrSustainMode;
        node.value = static_cast<int>(e.raw[0]);
        break;
      case 0xBF:  // Release mode selector
        node.kind = EffectNodeKind::AdsrReleaseMode;
        node.value = static_cast<int>(e.raw[0]);
        break;
      default:
        continue;
    }
    nodes.push_back(node);
  }
  (void)lastTick;
}

// The CROSSFADE sink: the overlay voice's two programs and the balance that fades between them. The balance
// events (0xF6 set, 0xF7 fade) are one lane; the pair rule is the same as every other ramp - a 0xF7 is ONE event
// with a start node (the balance in force, owning the length) and a landing node (owning the target), and an
// interrupting balance event cuts the landing instead of drawing a destination that never happened.
void extractCrossfade(const Sequence& sequence, std::uint8_t track, std::vector<EffectNode>& nodes) {
  int balance = 64;  // the model's default balance
  std::int32_t lastTick = 0;
  struct Fade {
    bool active = false;
    std::size_t landingIndex = 0;
    std::int32_t startTick = 0;
    int from = 64;
    std::int32_t landTick = 0;
    int target = 64;
  };
  Fade fade;
  std::size_t lastArmIndex = static_cast<std::size_t>(-1);
  const auto pushNode = [&nodes](EffectNodeKind kind, NodeShape shape, std::int32_t tick,
                                 std::uint32_t offset, int value) -> EffectNode& {
    EffectNode node;
    node.kind = kind;
    node.sink = EffectNodeSink::Crossfade;
    node.shape = shape;
    node.tick = tick;
    node.offset = offset;
    node.value = value;
    nodes.push_back(node);
    return nodes.back();
  };
  const auto cutFade = [&](std::int32_t tick) {
    if (!fade.active) return;
    fade.active = false;
    if (tick >= fade.landTick) return;
    EffectNode& landing = nodes[fade.landingIndex];
    const double fraction = fade.landTick > fade.startTick
                                ? std::clamp(static_cast<double>(tick - fade.startTick) /
                                                 static_cast<double>(fade.landTick - fade.startTick),
                                             0.0, 1.0)
                                : 1.0;
    landing.tick = tick;
    landing.value = fade.from + static_cast<int>(std::lround((fade.target - fade.from) * fraction));
    landing.shape = NodeShape::Cut;
    landing.readOnly = true;
  };
  for (const Event& e : sequence.tracks[track].events) {
    lastTick = std::max(lastTick, e.tick);
    switch (e.opcode) {
      case 0xF4: {  // overlay on: primary program, overlay program
        EffectNode& arm = pushNode(EffectNodeKind::CrossfadeArm, NodeShape::Arm, e.tick, e.offset,
                                   static_cast<int>(e.raw[0]) & 0x7F);
        arm.secondValue = static_cast<int>(e.raw[1]) & 0x7F;
        arm.regionEndTick = e.tick;
        arm.regionStillOn = true;
        lastArmIndex = nodes.size() - 1;
        break;
      }
      case 0xF5: {  // overlay off
        cutFade(e.tick);
        pushNode(EffectNodeKind::CrossfadeOff, NodeShape::Off, e.tick, e.offset, 0);
        if (lastArmIndex != static_cast<std::size_t>(-1)) {
          nodes[lastArmIndex].regionEndTick = e.tick;
          nodes[lastArmIndex].regionStillOn = false;
          lastArmIndex = static_cast<std::size_t>(-1);
        }
        break;
      }
      case 0xF6:  // balance set
        cutFade(e.tick);
        balance = static_cast<int>(e.raw[0]) & 0x7F;
        pushNode(EffectNodeKind::CrossfadeBalance, NodeShape::Set, e.tick, e.offset, balance);
        break;
      case 0xF7: {  // balance fade: length, target
        cutFade(e.tick);
        const int target = static_cast<int>(e.raw[1]) & 0x7F;
        const std::int32_t length = e.raw[0] == 0 ? 256 : static_cast<std::int32_t>(e.raw[0]);
        const NodeShape shape = target > balance ? NodeShape::RampUp
                                : target < balance ? NodeShape::RampDown
                                                   : NodeShape::RampFlat;
        EffectNode& start = pushNode(EffectNodeKind::CrossfadeBalanceFade, shape, e.tick, e.offset, balance);
        start.target = target;
        start.lengthTicks = length;
        EffectNode& landing = pushNode(EffectNodeKind::CrossfadeBalanceFade, NodeShape::Step,
                                       e.tick + length, e.offset, target);
        landing.rampEnd = true;
        landing.target = target;
        landing.lengthTicks = length;
        fade.active = true;
        fade.landingIndex = nodes.size() - 1;
        fade.startTick = e.tick;
        fade.from = balance;
        fade.landTick = e.tick + length;
        fade.target = target;
        balance = target;
        break;
      }
      default:
        break;
    }
  }
  if (lastArmIndex != static_cast<std::size_t>(-1)) {
    nodes[lastArmIndex].regionEndTick = lastTick;
    nodes[lastArmIndex].regionStillOn = true;
  }
}

}  // namespace

std::vector<EffectNode> effectNodes(const Sequence& sequence, std::uint8_t track, EffectKind tabKind) {
  std::vector<EffectNode> nodes;
  if (track >= sequence.tracks.size() || !tabHasEffectNodes(tabKind)) return nodes;
  // NO TYPED NODES FOR A SOURCE-BYTE DOCUMENT (2026-10-25 N-SPC, extended to Neverland 2026-11-12). Every
  // extractor below switches on the AKAO opcode bytes (0xAA pan, 0xB4 vibrato, 0xA4 pitch slide, ...). Those
  // documents carry the SOURCE driver's own bytes — N-SPC's `$F4` tuning is AKAO `$F4` OverlayVoiceOn, and a
  // Lufia short note is stored as `0x80 | note` so 0xAA/0xAB/0xB4/0xC4 are ordinary notes — so running the
  // extractors here would put FF7 typed nodes on their pages, the same defect as the FF7 tabs the
  // driver-aware lane work removed. Those pages draw the LANES (derived from their own dialect in
  // effect_lanes.cpp); an editor for their commands is a separate, sized piece of work, and an empty node
  // list is honest in the meantime. Other drivers are unchanged.
  if (sequence.driver == akseq::codec::akao::SourceDriver::NinSnes ||
      sequence.driver == akseq::codec::akao::SourceDriver::LufiaSnes) {
    return nodes;
  }
  if (tabKind == EffectKind::Pan) extractPan(sequence, track, nodes);
  if (tabKind == EffectKind::TremoloDepth) extractTremolo(sequence, track, nodes);
  if (tabKind == EffectKind::VibratoDepth) extractVibrato(sequence, track, nodes);
  if (tabKind == EffectKind::PitchWheel) extractPitch(sequence, track, nodes);
  if (tabKind == EffectKind::Adsr) extractAdsr(sequence, track, nodes);
  if (tabKind == EffectKind::Crossfade) extractCrossfade(sequence, track, nodes);
  std::stable_sort(nodes.begin(), nodes.end(),
                   [](const EffectNode& a, const EffectNode& b) { return a.tick < b.tick; });
  return nodes;
}

LevelExportOutcome effectNodeExportOutcome(EffectNodeKind kind, LevelTargetFamily family) noexcept {
  // A DERIVED node (a note-on reset) is arithmetic over events that DO export; it has no event of its own.
  if (kind == EffectNodeKind::PitchReset) return LevelExportOutcome::DerivedOnly;
  if (family == LevelTargetFamily::Nes) return LevelExportOutcome::Dropped;
  const EffectNodeInfo& info = effectNodeInfo(kind);
  if (info.sink == EffectNodeSink::Crossfade && family != LevelTargetFamily::PlayStation) {
    // The 0xF4/0xF6/0xF7 overlay layer is the PS1 driver's own: no SNES writer in this build expresses a second
    // chip voice's program and balance, so those targets drop the events rather than pretending to convert them.
    return LevelExportOutcome::Dropped;
  }
  // THE STANDING PITCH STATE AND THE PAN-LFO DEPTH SLIDE ARE PLAYSTATION VOCABULARY. No SNES AKAO writer in
  // this build has a transpose/tuning register or a pan-LFO depth fade, so claiming a conversion would be a
  // false export sentence (docs/118 §12.3).
  const bool standingPitch = kind == EffectNodeKind::TransposeSet || kind == EffectNodeKind::TransposeAdd ||
                             kind == EffectNodeKind::TuningSet || kind == EffectNodeKind::TuningAdd;
  if (standingPitch && family != LevelTargetFamily::PlayStation) return LevelExportOutcome::Dropped;
  if (kind == EffectNodeKind::PanLfoSlide && family != LevelTargetFamily::PlayStation) {
    return LevelExportOutcome::Dropped;
  }
  const bool panLfo = info.sink == EffectNodeSink::PanLfo;
  const bool adsr = info.sink == EffectNodeSink::Adsr;
  // NOT EVERY ADSR KIND CONVERTS, EVEN ON THE SNES DRIVERS THAT HAVE THE FAMILY (review 2026-10-20). The
  // per-kind answer is the writers' own: ff5's $EB/$EC/$ED/$EE/$EF carry attack/decay/sustain-level/sustain-
  // rate/reset but its release is the hardwired KOFF and it has no mode command (ff5_spc_encode.cpp
  // 1589-1614, 1635-1638, 1658-1660, 1679-1681: release rate 0xB2, modes 0xB7/0xBB/0xBF are dropped); ff6's
  // $DD-$E1 carry the same six and drop 0xB2 with no release operand while the modes have no register to
  // write (ff6_spc_encode.cpp 1595-1652). Calling the whole sink "Baked" would tell the pane a release rate
  // survives an ff5/ff6 export when the writer counts it as dropped.
  const bool adsrNoCommandOnSnes = kind == EffectNodeKind::AdsrReleaseRate ||
                                   kind == EffectNodeKind::AdsrAttackMode ||
                                   kind == EffectNodeKind::AdsrSustainMode ||
                                   kind == EffectNodeKind::AdsrReleaseMode;
  switch (family) {
    case LevelTargetFamily::PlayStation:
      return LevelExportOutcome::Native;
    case LevelTargetFamily::SnesV1:  // ff4: $F3 pan set/fade, $D9/$E9 pan LFO (its delay is dropped)
      // FF4 HAS NO ADSR COMMAND AT ALL. `foldAdsrIntoBank` folds the field events into the instrument bank's
      // GAIN envelopes; the release rate (0xB2) is kept as the one legal per-note override (`$DD
      // GainRelease`); 0xB3 ResetAdsr and the release MODE have no counterpart and are dropped; the attack
      // and sustain MODES only affect how the fold shapes the bank, and an unrepresentable one is dropped
      // (target_bake_ff4.cpp 181-292).
      if (adsr) {
        if (kind == EffectNodeKind::AdsrReset || kind == EffectNodeKind::AdsrReleaseMode) {
          return LevelExportOutcome::Dropped;
        }
        if (kind == EffectNodeKind::AdsrAttackMode || kind == EffectNodeKind::AdsrSustainMode) {
          return LevelExportOutcome::BakedOrDropped;
        }
        return LevelExportOutcome::Baked;
      }
      return LevelExportOutcome::Baked;
    case LevelTargetFamily::SnesV3:  // ff5: $D4/$D5 pan, $DB/$DC pan LFO
      if (adsr) return adsrNoCommandOnSnes ? LevelExportOutcome::Dropped : LevelExportOutcome::Baked;
      return LevelExportOutcome::Baked;
    case LevelTargetFamily::SnesV4:  // ff6: $C6/$C7 pan set/fade; NO pan LFO (docs/77 section 1)
      // FF6's $DD-$E1 are the same ADSR family (docs/77 section 1), so those convert; only the pan LFO is
      // the V4 family's genuine absence, plus the four ADSR kinds its writer drops by name.
      if (adsr) return adsrNoCommandOnSnes ? LevelExportOutcome::Dropped : LevelExportOutcome::Baked;
      if (panLfo) return LevelExportOutcome::Dropped;
      return LevelExportOutcome::Baked;
    case LevelTargetFamily::Nes:
      return LevelExportOutcome::Dropped;
  }
  return LevelExportOutcome::Native;
}

}  // namespace akseq::edit
