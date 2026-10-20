// Akao Sequencer — the typed breakdown of the volume lane (docs/91).
//
// The Volume tab draws one effective curve, but the canonical format has three different level events plus
// two points the lane DERIVES. This test pins the classification: which event a node came from, the shape
// vocabulary (set / ramp up / ramp down / flat / default / cut), the ramp's target and length, the read-only
// rules, the consecutive-ramp "level program" grouping that keeps an FF4 import readable, the export outcome
// per target family, and the locale registry the left pane resolves.
//
// Fixture-free: hand-built sequences are the oracle. The volume lane's own tricky cases (combined tick,
// interrupted fade, tick-0 default) are already exercised in tests/volume_lane.cpp; here the question is what
// KIND each of those points is and what the user may edit, so the tests build the same shapes again.

#include "akseq/edit/level_nodes.h"
#include "akseq/edit/volume_lane.h"

#include "akseq/codec/akao/akao_seq.h"
#include "akseq/loc/loc.h"

#include <cstdio>
#include <cstdint>
#include <set>
#include <string>
#include <vector>

using akseq::codec::akao::Category;
using akseq::codec::akao::Event;
using akseq::codec::akao::Sequence;
using akseq::codec::akao::Track;
using akseq::edit::LevelExportOutcome;
using akseq::edit::LevelNode;
using akseq::edit::LevelNodeKind;
using akseq::edit::LevelNodeShape;
using akseq::edit::LevelSink;
using akseq::edit::LevelTargetFamily;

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
              int second) {
  Event e;
  e.offset = offset;
  e.opcode = opcode;
  e.operandBytes = static_cast<std::uint8_t>(operands);
  e.category = Category::Control;
  e.tick = tick;
  e.operand = operands == 1 ? first : 0;
  e.raw[0] = static_cast<std::uint8_t>(first);
  e.raw[1] = static_cast<std::uint8_t>(second);
  return e;
}

Sequence emptyTrack() {
  Sequence seq;
  seq.ppqn = 48;
  seq.length = 4096;
  seq.size = 4096 - 0x10;
  Track track;
  track.offset = 0x20;
  seq.tracks.push_back(std::move(track));
  return seq;
}

std::size_t defaultNodeCount(const std::vector<LevelNode>& nodes) {
  std::size_t count = 0;
  for (const LevelNode& node : nodes) {
    if (node.kind == LevelNodeKind::DefaultLevel) ++count;
  }
  return count;
}

}  // namespace

int main() {
  std::printf("level nodes: the typology of the volume lane\n");

  // --- 1. A track with no level events: the driver's starting state, and nothing else -------------------
  {
    const Sequence seq = emptyTrack();
    const auto nodes = akseq::edit::levelNodes(seq, 0);
    check(nodes.size() == 1, "a track with no level events has exactly the tick-0 default node");
    if (nodes.size() == 1) {
      const LevelNode& node = nodes[0];
      check(node.kind == LevelNodeKind::DefaultLevel, "which is DefaultLevel");
      check(node.sink == LevelSink::Derived, "a derived sink: no driver command produced it");
      check(node.shape == LevelNodeShape::Default, "drawn with the default shape");
      check(node.readOnly, "and read-only: the format has no operand behind it");
      check(node.offset == 0xFFFFFFFFu, "it carries no event offset");
      check(node.tick == 0 && node.volume == 127 && node.expression == 127 && node.effective == 127,
            "its values are the driver's start: 127 x 127 = 127 effective");
      check(defaultNodeCount(nodes) == 1, "and it is the only default node");
    }
  }

  // --- 2. A 0xA3 and a 0xA8 on the SAME tick MUST become TWO nodes ------------------------------------
  //
  // This is the trap the brief names: the existing effective lane merges volume x expression into one point,
  // so a view that drew "the point" would hide one of the two events and one of the two edit handles.
  {
    Sequence seq = emptyTrack();
    seq.tracks[0].events.push_back(control(0xA3, 48, 0x30, 1, 100, 0));
    seq.tracks[0].events.push_back(control(0xA8, 48, 0x31, 1, 50, 0));
    const auto points = akseq::edit::volumeLane(seq, 0);
    const auto nodes = akseq::edit::levelNodes(seq, 0);
    check(nodes.size() == points.size(),
          "one node per volume-lane point, even where two events share a tick (" +
              std::to_string(nodes.size()) + " node(s), " + std::to_string(points.size()) + " point(s))");
    check(nodes.size() == 3, "default + the volume set + the expression set = three nodes");
    if (nodes.size() == 3) {
      check(nodes[1].kind == LevelNodeKind::VolumeSet, "the first is the VolumeSet (0xA3)");
      check(nodes[1].offset == 0x30, "and names the 0xA3's offset");
      check(nodes[1].volume == 100 && nodes[1].expression == 127, "its expression is the one in force");
      check(nodes[2].kind == LevelNodeKind::ExpressionSet, "the second is the ExpressionSet (0xA8)");
      check(nodes[2].offset == 0x31, "and names the 0xA8's offset");
      check(nodes[2].volume == 100 && nodes[2].expression == 50, "its volume is the one in force");
      check(nodes[1].kind != nodes[2].kind, "the two nodes are NOT merged into one kind");
      check(nodes[1].effective == 100 && nodes[2].effective == 39,
            "the effective level is volume x expression / 127, the number the lane draws");
    }
  }

  // --- 3. A fade is a RAMP: direction derived from start vs target, length as written, two handles ------
  {
    Sequence seq = emptyTrack();
    seq.tracks[0].events.push_back(control(0xA8, 0, 0x40, 1, 50, 0));
    seq.tracks[0].events.push_back(control(0xA9, 96, 0x41, 2, 96, 20));  // 50 -> 20, 96 ticks
    const auto nodes = akseq::edit::levelNodes(seq, 0);
    check(nodes.size() == 4, "default, the expression set, the ramp start and its landing = four");
    if (nodes.size() == 4) {
      check(nodes[2].kind == LevelNodeKind::ExpressionRamp && !nodes[2].rampEnd,
            "the fade's start is an ExpressionRamp");
      check(nodes[2].shape == LevelNodeShape::RampDown, "the shape is derived: target 20 < start 50");
      check(nodes[2].offset == 0x41, "the start names the 0xA9, so editing it (length) writes that event");
      check(nodes[2].targetExpression == 20 && nodes[2].lengthTicks == 96,
            "the target and the length it was given are carried (20 over 96 ticks)");
      check(nodes[2].readOnly == false, "a fade start is editable: its length is a setting");
      check(nodes[3].kind == LevelNodeKind::ExpressionRamp && nodes[3].rampEnd,
            "the landing is the same ramp's end handle");
      check(nodes[3].tick == 192 && nodes[3].shape == LevelNodeShape::RampDown,
            "it sits at start + length, with the ramp's own shape");
      check(nodes[3].offset == 0x41 && nodes[3].targetExpression == 20,
            "and names the same 0xA9: editing the landing edits the target");
      check(nodes[3].lengthTicks == 96, "the landing reports the same length, not the elapsed 0");
    }
  }

  {
    // The direction is DERIVED, not a kind: the same 0xA9 ramp opcode can go up, down or nowhere.
    check(akseq::edit::levelRampShape(20, 90) == LevelNodeShape::RampUp, "a ramp to a higher target is up");
    check(akseq::edit::levelRampShape(90, 20) == LevelNodeShape::RampDown,
          "a ramp to a lower target is down");
    check(akseq::edit::levelRampShape(50, 50) == LevelNodeShape::RampFlat,
          "a ramp to its own level is flat, not up or down");
  }

  // --- 4. An interrupted fade: the cut point is read-only, and still knows the target it was aiming at --
  //
  // The volume lane already tests the SHAPE of this (the cut carries the interpolated level 35, no handle).
  // Here the question is the NODE: what kind is it, may it be edited, and - the reason volumeLane now records
  // the target and the length on its points - can the left pane say "aimed at 20 over 192 ticks, cut at 96".
  {
    Sequence seq = emptyTrack();
    seq.tracks[0].events.push_back(control(0xA8, 0, 0x50, 1, 50, 0));
    seq.tracks[0].events.push_back(control(0xA9, 0, 0x51, 2, 192, 20));  // 50 -> 20 over 192
    seq.tracks[0].events.push_back(control(0xA8, 96, 0x52, 1, 50, 0));   // cancelled 96 ticks in
    const auto nodes = akseq::edit::levelNodes(seq, 0);
    check(nodes.size() == 5, "default, 50, ramp start, cut, and the interrupting event = five nodes");
    if (nodes.size() == 5) {
      check(nodes[3].kind == LevelNodeKind::FadeCut, "the point where the fade was cut is a FadeCut node");
      check(nodes[3].readOnly, "it is read-only, because no operand is behind it");
      check(nodes[3].offset == 0xFFFFFFFFu, "and carries no event offset");
      check(nodes[3].tick == 96 && nodes[3].expression == 35,
            "it draws the level in force at the cut (35), not the target");
      check(nodes[3].targetExpression == 20,
            "but records the target the 0xA9 was aiming at (20), which no interpolated value could recover");
      check(nodes[3].lengthTicks == 192,
            "and the length the fade was given (192), not how far it ran");
      check(nodes[3].program == 0, "a single interrupted fade is not a level program");
      check(nodes[4].kind == LevelNodeKind::ExpressionSet && nodes[4].expression == 50,
            "the interrupting 0xA8 becomes an ordinary expression set at the same tick");
    }
  }

  // --- 5. A raw length of 0 means 256 ticks, the player's own rule -------------------------------------
  {
    Sequence seq = emptyTrack();
    seq.tracks[0].events.push_back(control(0xA9, 0, 0x60, 2, 0, 0));
    const auto nodes = akseq::edit::levelNodes(seq, 0);
    bool rampStartSeen = false;
    for (const LevelNode& node : nodes) {
      if (node.kind == LevelNodeKind::ExpressionRamp && !node.rampEnd) {
        rampStartSeen = true;
        check(node.lengthTicks == 256, "a raw length of 0 gives a 256-tick ramp");
      }
    }
    check(rampStartSeen, "the fade produced a ramp start");
  }

  // --- 6. Consecutive ramps group into ONE level program, so an FF4 $DC chain is readable ---------------
  //
  // FF4's $DC software level program bakes into one 0xA9 per tick-step (docs/77 §1). The curve still uses
  // every node; only the GLYPHS collapse, so the grouping is a core fact the view can trust.
  auto chainOf = [](int ramps, std::int32_t step, int start) {
    Sequence seq = emptyTrack();
    int level = start;
    std::uint32_t offset = 0x70;
    for (int i = 0; i < ramps; ++i) {
      seq.tracks[0].events.push_back(
          control(0xA9, static_cast<std::int32_t>(i) * step, offset++, 2, static_cast<int>(step),
                  level));
      level = std::max(0, level - 10);
    }
    return seq;
  };
  {
    const Sequence twoRamps = chainOf(2, 16, 120);
    const auto nodes = akseq::edit::levelNodes(twoRamps, 0);
    bool anyProgram = false;
    for (const LevelNode& node : nodes) anyProgram = anyProgram || node.program != 0;
    check(!anyProgram, "two back-to-back ramps are an ordinary musical move, not a level program");

    const Sequence fourRamps = chainOf(4, 16, 120);
    const auto longNodes = akseq::edit::levelNodes(fourRamps, 0);
    int programCount = 0;
    int lengthSeen = 0;
    for (const LevelNode& node : longNodes) {
      if (node.kind != LevelNodeKind::ExpressionRamp) continue;
      if (node.program == 0) continue;
      check(lengthSeen == 0 || lengthSeen == node.programLength,
            "every node of one program reports the same ramp count");
      lengthSeen = node.programLength;
      ++programCount;
    }
    check(programCount == 8, "four ramps = eight nodes belong to one program");
    check(lengthSeen == 4, "and the program says it is four ramps long");
  }

  // --- 7. The REGISTRY: one row per kind, complete words, and both locales resolve ----------------------
  {
    const auto infos = akseq::edit::levelNodeInfos();
    check(infos.size() == static_cast<std::size_t>(LevelNodeKind::Count),
          "the registry has one row per node kind");
    std::set<int> kinds;
    for (const auto& info : infos) {
      kinds.insert(static_cast<int>(info.kind));
      check(info.nameKey != nullptr && info.nameKey[0] != '\0', "every kind has a name key");
      check(info.explainKey != nullptr && info.explainKey[0] != '\0',
            "every kind has an explanation key (the left pane's sentence)");
      check(info.editKey != nullptr && info.editKey[0] != '\0',
            "every kind says what a user may change - or why not");
      const bool derived = info.kind == LevelNodeKind::DefaultLevel || info.kind == LevelNodeKind::FadeCut;
      check(info.readOnly == derived, "the derived kinds are the read-only ones");
      check(derived == (info.opcode == 0), "only a derived kind has no opcode behind it");
    }
    check(kinds.size() == static_cast<std::size_t>(LevelNodeKind::Count),
          "no kind is missing or duplicated in the registry");
    check(std::string(akseq::edit::levelNodeInfo(LevelNodeKind::VolumeSet).opcodeName) == "Volume",
          "the volume set's canonical opcode is the decoder's Volume");
    check(std::string(akseq::edit::levelNodeInfo(LevelNodeKind::ExpressionRamp).opcodeName) ==
              "ExpressionFade",
          "the ramp's canonical opcode is the decoder's ExpressionFade");

    // Both catalogues must resolve every key; a missing Japanese entry falls back to a bracketed key, which
    // is exactly the failure this checks for. The tag is U+27E6 / U+27E7.
    for (const auto& locale : {akseq::loc::Locale::English, akseq::loc::Locale::Japanese}) {
      akseq::loc::setLocale(locale);
      for (const auto& info : infos) {
        for (const char* key : {info.nameKey, info.explainKey, info.editKey}) {
          const std::string text = akseq::loc::tr(key);
          check(text != key && text.find("\xE2\x9F\xA6") == std::string::npos,
                std::string("the catalogue resolves ") + key + " (" +
                    (locale == akseq::loc::Locale::Japanese ? "ja" : "en") + ")");
        }
      }
    }
    akseq::loc::setLocale(akseq::loc::Locale::English);
  }

  // --- 8. EXPORT OUTCOMES: what the event behind each kind becomes, per target family -------------------
  {
    using akseq::edit::levelExportOutcome;
    for (const LevelNodeKind kind :
         {LevelNodeKind::VolumeSet, LevelNodeKind::ExpressionSet, LevelNodeKind::ExpressionRamp}) {
      check(levelExportOutcome(kind, LevelTargetFamily::PlayStation) == LevelExportOutcome::Native,
            "a PS1 target writes the three level events natively");
      check(levelExportOutcome(kind, LevelTargetFamily::Nes) == LevelExportOutcome::Dropped,
            "this build has no NES writer, so the events are dropped there");
    }
    check(levelExportOutcome(LevelNodeKind::ExpressionRamp, LevelTargetFamily::SnesV1) ==
              LevelExportOutcome::BakedOrDropped,
          "ff4 can write a fade at its own tick as $F2 and must drop+count any other - both, not one");
    check(levelExportOutcome(LevelNodeKind::VolumeSet, LevelTargetFamily::SnesV1) ==
              LevelExportOutcome::Baked,
          "ff4 writes 0xA3 as $F2");
    for (const LevelTargetFamily family :
         {LevelTargetFamily::SnesV3, LevelTargetFamily::SnesV4}) {
      check(levelExportOutcome(LevelNodeKind::ExpressionRamp, family) == LevelExportOutcome::Baked,
            "ff5/ff6 write a fade as their own length+target command");
    }
    for (const LevelTargetFamily family :
         {LevelTargetFamily::PlayStation, LevelTargetFamily::SnesV1, LevelTargetFamily::SnesV3,
          LevelTargetFamily::SnesV4, LevelTargetFamily::Nes}) {
      check(levelExportOutcome(LevelNodeKind::DefaultLevel, family) ==
                LevelExportOutcome::DerivedOnly &&
                levelExportOutcome(LevelNodeKind::FadeCut, family) == LevelExportOutcome::DerivedOnly,
            "a derived node has no event to export, whatever the target");
    }
  }

  // --- 9. The provenance this build DOES keep is the SNES echo state, not a per-event source command ----
  {
    Sequence seq = emptyTrack();
    check(!akseq::edit::sequenceCameFromSnesDriver(seq),
          "an ordinary AKAO model does not claim a Super Famicom origin");
    seq.snesEcho.present = true;
    check(akseq::edit::sequenceCameFromSnesDriver(seq),
          "a model carrying S-DSP echo state does: the import came from a SNES driver");
  }

  // --- 10. In every shape above, the node list and the volume lane stay index-for-index paired ----------
  {
    Sequence seq = emptyTrack();
    seq.tracks[0].events.push_back(control(0xA3, 0, 0x20, 1, 100, 0));
    seq.tracks[0].events.push_back(control(0xA8, 24, 0x21, 1, 80, 0));
    seq.tracks[0].events.push_back(control(0xA9, 48, 0x22, 2, 24, 60));
    seq.tracks[0].events.push_back(control(0xA3, 120, 0x23, 1, 40, 0));
    const auto points = akseq::edit::volumeLane(seq, 0);
    const auto nodes = akseq::edit::levelNodes(seq, 0);
    check(nodes.size() == points.size(), "the node list is the same length as the lane's points");
    bool paired = nodes.size() == points.size();
    for (std::size_t i = 0; paired && i < nodes.size(); ++i) {
      if (nodes[i].tick != points[i].tick || nodes[i].volume != points[i].volume ||
          nodes[i].expression != points[i].expression) {
        paired = false;
      }
    }
    check(paired, "and node i describes point i: the view may pair them by index");
  }

  std::printf("checks: %d passed, %d failed\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
