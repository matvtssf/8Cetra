#include "akseq/edit/level_nodes.h"

#include <algorithm>
#include <cstddef>
#include <string_view>

#include "akseq/edit/volume_lane.h"

namespace akseq::edit {

namespace {

using akseq::codec::akao::Event;

constexpr std::uint32_t kNoOffset = 0xFFFFFFFFu;

// THE REGISTRY. The locale keys are the words the left pane shows; they are keys rather than text because
// core must not carry UI words and en/ja must describe the same kind. The opcode facts are untranslated
// identifiers, like every format identifier in this project ("0xA3 Volume").
constexpr LevelNodeInfo kInfos[] = {
    {LevelNodeKind::VolumeSet, LevelSink::ChannelVolume, "level.node.volumeSet.name",
     "level.node.volumeSet.explain", "level.node.volumeSet.edit", 0xA3, "Volume", false},
    {LevelNodeKind::ExpressionSet, LevelSink::Expression, "level.node.expressionSet.name",
     "level.node.expressionSet.explain", "level.node.expressionSet.edit", 0xA8, "Expression", false},
    {LevelNodeKind::ExpressionRamp, LevelSink::Expression, "level.node.expressionRamp.name",
     "level.node.expressionRamp.explain", "level.node.expressionRamp.edit", 0xA9, "ExpressionFade",
     false},
    {LevelNodeKind::DefaultLevel, LevelSink::Derived, "level.node.defaultLevel.name",
     "level.node.defaultLevel.explain", "level.node.defaultLevel.edit", 0, "", true},
    {LevelNodeKind::FadeCut, LevelSink::Derived, "level.node.fadeCut.name", "level.node.fadeCut.explain",
     "level.node.fadeCut.edit", 0, "", true},
};

// The node's kind when its point is a plain SET: the offset that CHANGED against the previous point names the
// operand that produced this point. A 0xA3 and a 0xA8 on the same tick are two points in `volumeLane()`, so
// they are two nodes here - never one merged point.
LevelNodeKind setKindFor(const VolumePoint& point, const VolumePoint* previous) {
  const bool volumeChanged =
      point.volumeOffset != kNoOffset && (previous == nullptr || point.volumeOffset != previous->volumeOffset);
  const bool expressionChanged = point.expressionOffset != kNoOffset &&
                                 (previous == nullptr || point.expressionOffset != previous->expressionOffset);
  if (volumeChanged && !expressionChanged) return LevelNodeKind::VolumeSet;
  if (expressionChanged && !volumeChanged) return LevelNodeKind::ExpressionSet;
  // Both cannot legitimately change on one point (one event per point). If it ever happened, the byte the
  // point carries in `volumeOffset` is the one an edit would write, so call it a volume set rather than
  // invent a merged kind.
  return LevelNodeKind::VolumeSet;
}

void applyKind(LevelNode& node, LevelNodeKind kind) {
  node.kind = kind;
  const LevelNodeInfo& info = levelNodeInfo(kind);
  node.sink = info.sink;
  node.readOnly = info.readOnly;
}

}  // namespace

std::span<const LevelNodeInfo> levelNodeInfos() noexcept {
  return {kInfos, sizeof(kInfos) / sizeof(kInfos[0])};
}

const LevelNodeInfo& levelNodeInfo(LevelNodeKind kind) noexcept {
  for (const LevelNodeInfo& info : kInfos) {
    if (info.kind == kind) return info;
  }
  // Out of range: DefaultLevel is read-only and honest, rather than a null dereference at a paint call.
  return kInfos[3];
}

LevelNodeShape levelRampShape(int fromExpression, int targetExpression) noexcept {
  if (targetExpression > fromExpression) return LevelNodeShape::RampUp;
  if (targetExpression < fromExpression) return LevelNodeShape::RampDown;
  return LevelNodeShape::RampFlat;
}

LevelExportOutcome levelExportOutcome(LevelNodeKind kind, LevelTargetFamily family) noexcept {
  // A derived node has no event; the events it is arithmetic over are exported by the same rules as the
  // nodes around it. Saying "Native" for the tick-0 default would be a claim about an event that does not
  // exist, which is the class of dishonesty this project keeps having to fix.
  switch (kind) {
    case LevelNodeKind::DefaultLevel:
    case LevelNodeKind::FadeCut:
      return LevelExportOutcome::DerivedOnly;
    case LevelNodeKind::Count:
      break;
    default:
      break;
  }
  switch (family) {
    case LevelTargetFamily::PlayStation:
      // The model's home format: 0xA3 / 0xA8 / 0xA9 are the events the target writes (ff7 identity).
      return LevelExportOutcome::Native;
    case LevelTargetFamily::SnesV1:
      // ff4: both 0xA3 and 0xA8 are written as the one `$F2` track-volume command, so the distinction is
      // lost; and the encoder can only write an 0xA9 as `$F2` when the fade is at the tick being written -
      // any other fade is dropped and COUNTED (ff4_spc_encode.cpp, measured). Say both, not one.
      return kind == LevelNodeKind::ExpressionRamp ? LevelExportOutcome::BakedOrDropped
                                                   : LevelExportOutcome::Baked;
    case LevelTargetFamily::SnesV3:
      // ff5: 0xA3 -> `$F8`, 0xA8 -> `$D2`, 0xA9 -> `$D3`.
      return LevelExportOutcome::Baked;
    case LevelTargetFamily::SnesV4:
      // ff6: 0xA3 -> `$F4`, 0xA8 -> `$C4`, 0xA9 -> `$C5`.
      return LevelExportOutcome::Baked;
    case LevelTargetFamily::Nes:
      // No NES output writer in this build; the level events would not be written.
      return LevelExportOutcome::Dropped;
  }
  return LevelExportOutcome::Dropped;
}

bool sequenceCameFromSnesDriver(const Sequence& sequence) noexcept {
  return sequence.snesEcho.present;
}

std::vector<LevelNode> levelNodes(const Sequence& sequence, std::uint8_t track) {
  std::vector<LevelNode> nodes;
  const std::vector<VolumePoint> points = volumeLane(sequence, track);
  // A Lufia document with no `$F1` volume command has no level nodes to offer (the historical empty-list
  // contract the Lufia audit pins); once a dialect volume command exists, volumeLane reports it and the
  // nodes below are its editable handles.
  if (sequence.driver == akseq::codec::akao::SourceDriver::LufiaSnes && points.size() <= 1) {
    return nodes;
  }
  nodes.reserve(points.size());

  // The index of the ramp the walk is inside, so its landing/cut can inherit its shape and length. -1 when no
  // fade is being closed.
  std::size_t rampStart = 0;
  bool inRamp = false;

  for (std::size_t i = 0; i < points.size(); ++i) {
    const VolumePoint& point = points[i];
    const VolumePoint* previous = i > 0 ? &points[i - 1] : nullptr;

    LevelNode node;
    node.tick = point.tick;
    node.volume = point.volume;
    node.expression = point.expression;
    // THE EFFECTIVE LEVEL, computed exactly as effect_lanes.cpp does for the lane the page draws: one
    // definition of "effective" in the model, so the node's number and the line's y cannot disagree.
    node.effective = (point.volume * point.expression) / 127;
    const bool isTickZeroDefault = i == 0 && !point.fadeStart && !point.fadeEnd &&
                                   point.volumeOffset == kNoOffset && point.expressionOffset == kNoOffset;
    if (isTickZeroDefault) {
      // The driver's starting state. Not a setting: the format has no event behind it.
      applyKind(node, LevelNodeKind::DefaultLevel);
      node.shape = LevelNodeShape::Default;
      node.offset = kNoOffset;
    } else if (point.fadeStart) {
      applyKind(node, LevelNodeKind::ExpressionRamp);
      node.sink = LevelSink::Expression;
      node.offset = point.expressionOffset;
      // The target is what the 0xA9 names (recorded by volumeLane on the fade's points); the landing point
      // that follows in the next index supplies the length. A fade at the end of a walk always has its end
      // point, but read defensively rather than indexing past the vector.
      node.targetExpression =
          point.fadeTarget >= 0 ? point.fadeTarget
                                : (i + 1 < points.size() ? points[i + 1].expression : point.expression);
      // The length the 0xA9 names (0 -> 256 handled by volumeLane), not the distance to the next node: a CUT
      // point is part-way through its fade and must still report the length it was GIVEN.
      node.lengthTicks = point.fadeLengthTicks > 0
                             ? point.fadeLengthTicks
                             : (i + 1 < points.size()
                                    ? std::max<std::int32_t>(0, points[i + 1].tick - point.tick)
                                    : 0);
      node.shape = levelRampShape(point.expression, node.targetExpression);
      rampStart = i;
      inRamp = true;
    } else if (point.fadeEnd) {
      // The ramp's LANDING: the second handle of the same 0xA9 (editing it edits the target).
      applyKind(node, LevelNodeKind::ExpressionRamp);
      node.sink = LevelSink::Expression;
      node.offset = point.expressionOffset;
      node.rampEnd = true;
      node.targetExpression = point.fadeTarget >= 0 ? point.fadeTarget : point.expression;
      node.lengthTicks = point.fadeLengthTicks;
      node.shape = inRamp ? nodes[rampStart].shape : levelRampShape(point.expression, node.targetExpression);
      inRamp = false;
    } else if (point.expressionOffset == kNoOffset && point.fadeTarget >= 0) {
      // closeFade's CUT point: a later event interrupted a fade, so the lane drew the interpolated level in
      // force there. It carries no operand (there is nothing to write back to), and it is NOT a landing.
      applyKind(node, LevelNodeKind::FadeCut);
      node.shape = LevelNodeShape::Cut;
      node.offset = kNoOffset;
      node.rampEnd = true;
      node.targetExpression = point.fadeTarget;
      node.lengthTicks = point.fadeLengthTicks;
      inRamp = false;
    } else {
      const LevelNodeKind kind = setKindFor(point, previous);
      applyKind(node, kind);
      node.shape = LevelNodeShape::Set;
      node.offset = kind == LevelNodeKind::VolumeSet ? point.volumeOffset : point.expressionOffset;
    }

    // A SOURCE DIALECT'S VOLUME OPERAND HAS ITS OWN SCALE (N-SPC 0..255, Capcom 0..255, Lufia 0..127).
    // `effective` stays in the drawn 0..127 cell so the glyph sits on the line; `volume` is the raw editable
    // operand the field editor shows and `setControlEventOperand` writes back. Find it by the event offset
    // the point already carries, so the node and the lane point cannot name different commands.
    if (sequence.driver != akseq::codec::akao::SourceDriver::Akao &&
        node.offset != kNoOffset && track < sequence.tracks.size()) {
      for (const Event& event : sequence.tracks[track].events) {
        if (event.offset != node.offset || event.mnemonic == nullptr) continue;
        const std::string_view mnemonic(event.mnemonic);
        if ((sequence.driver == akseq::codec::akao::SourceDriver::NinSnes ||
             sequence.driver == akseq::codec::akao::SourceDriver::SuzukiSnes) &&
            event.category == akseq::codec::akao::Category::Control && mnemonic == "Volume" &&
            event.operandBytes >= 1) {
          node.volume = sequence.driver == akseq::codec::akao::SourceDriver::SuzukiSnes
                            ? static_cast<int>(event.raw[0] & 0x7F)
                            : static_cast<int>(event.raw[0]);
        } else if (sequence.driver == akseq::codec::akao::SourceDriver::LufiaSnes &&
                   mnemonic == "vol" && event.operandBytes >= 2) {
          node.volume = static_cast<int>(event.raw[1]);
        } else if ((sequence.driver == akseq::codec::akao::SourceDriver::CapcomSnes ||
                    sequence.driver == akseq::codec::akao::SourceDriver::KonamiSnes) &&
                   mnemonic == "Volume" && event.operandBytes >= 1) {
          node.volume = static_cast<int>(event.raw[0]);
        }
        break;
      }
    }

    nodes.push_back(node);
  }

  // THE CONSECUTIVE-RAMP PROGRAMS. A Super Famicom import bakes a volume envelope into a chain of
  // back-to-back 0xA9s (FF4's `$DC` level program; FF5/FF6 swells - docs/77 §1). One glyph per event is
  // unreadable on those songs, so runs of >= 3 ramps whose landing meets the next start's tick are one
  // "level program": the curve still uses every node, but the view can draw one glyph and a count.
  //
  // WHY 3 AND NOT 2: a pair of ramps is an ordinary musical move (a swell up and back), and collapsing it
  // would hide the two handles a user may want to read. A program is a LONG run, which the threshold
  // distinguishes without needing to know which game the song came from.
  std::size_t i = 0;
  int programId = 0;
  while (i < nodes.size()) {
    if (nodes[i].kind != LevelNodeKind::ExpressionRamp || nodes[i].rampEnd) {
      ++i;
      continue;
    }
    const std::size_t runBegin = i;
    std::size_t cursor = i;
    std::size_t runLastEnd = i;
    int ramps = 1;
    while (true) {
      const std::size_t endIndex = cursor + 1;
      if (endIndex >= nodes.size() || nodes[endIndex].kind != LevelNodeKind::ExpressionRamp ||
          !nodes[endIndex].rampEnd) {
        break;  // the walk always closes a ramp, but do not index past the vector on a malformed model
      }
      runLastEnd = endIndex;
      const std::size_t nextStart = endIndex + 1;
      if (nextStart >= nodes.size() || nodes[nextStart].kind != LevelNodeKind::ExpressionRamp ||
          nodes[nextStart].rampEnd || nodes[nextStart].tick != nodes[endIndex].tick) {
        break;
      }
      ++ramps;
      cursor = nextStart;
    }
    if (ramps >= 3) {
      ++programId;
      for (std::size_t k = runBegin; k <= runLastEnd; ++k) {
        nodes[k].program = programId;
        nodes[k].programLength = ramps;
      }
    }
    i = runLastEnd + 1;
  }

  return nodes;
}

}  // namespace akseq::edit
