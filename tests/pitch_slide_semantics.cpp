// Akao Sequencer — `0xA4` PitchSlide is a DELTA, the player accumulates it, and a note-on clears it.
//
// WHY THIS TEST EXISTS. Reading the operand as an absolute target is the reading that looks obvious and
// is wrong, and it survived because every song in FF7's set slides once per note. docs/21 §17.1 traces
// the driver's own siren in `318` — operands `+7 +5 -4 -3 +2 -7` — and the pitch register lands at
// +7.00, +12.00, +8.00 semitones: each slide ADDS to the offset already in force. Three consumers read
// that operand (the player, the piano roll's note bends, the Pitch Wheel lane), and this pins the
// semantics for the player and for the model → target codec, so a later reader cannot quietly go back
// to the absolute reading:
//
//   * the player's cue ramps must END on +7, +12, +8 semitones for those three operands;
//   * the NES codec must emit the DIFFERENCE between the hub's absolute slide offsets, and restart at
//     zero on a new note (the driver clears its offset at a note-on).
//
// Fixture-free: both streams are built here, and the arithmetic they are checked against is docs/21's
// own measured endpoint table.
#include "akseq/codec/akao/akao_seq.h"
#include "akseq/edit/effect_lanes.h"
#include "akseq/edit/effect_nodes.h"
#include "akseq/codec/nes/nes_to_akao.h"
#include "akseq/play/player.h"

#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

namespace {

using akseq::codec::akao::Category;
using akseq::codec::akao::Event;
using akseq::codec::akao::Sequence;
using akseq::codec::akao::SourceDriver;
using akseq::codec::akao::Track;
using akseq::play::Player;
using akseq::play::PlayerOptions;

int g_checks = 0;
int g_failures = 0;

void check(bool condition, const std::string& what) {
  ++g_checks;
  if (!condition) {
    ++g_failures;
    std::printf("  FAIL: %s\n", what.c_str());
  }
}

Event slide(std::int32_t tick, std::uint8_t length, int semitones) {
  Event e;
  e.tick = tick;
  e.opcode = 0xA4;
  e.category = Category::Control;
  e.mnemonic = "PitchSlide";
  e.operandBytes = 2;
  e.raw[0] = length;
  e.raw[1] = static_cast<std::uint8_t>(semitones);
  e.operand = semitones;
  return e;
}

Event note(std::int32_t tick, std::int32_t span) {
  Event e;
  e.tick = tick;
  e.opcode = 96;  // key 60 with the delta table's index 8 (16 ticks)
  e.category = Category::Note;
  e.mnemonic = "Note";
  e.key = 60;
  e.deltaTime = span;
  e.duration = span;
  return e;
}

// A one-operand control event, for the standing pitch state (0xC0/0xC1/0xD8/0xD9).
Event control(std::uint8_t opcode, std::int32_t tick, std::uint32_t offset, int operand) {
  Event e;
  e.tick = tick;
  e.offset = offset;
  e.opcode = opcode;
  e.category = Category::Control;
  e.operandBytes = 1;
  e.operand = operand;
  e.raw[0] = static_cast<std::uint8_t>(operand);
  return e;
}

// Every PitchSlide cue's value, in sixteenths of a semitone, in the order they were applied.
std::vector<int> slideCueValues(const Sequence& seq) {
  PlayerOptions options;
  options.sampleRate = 8000;
  options.loop = false;
  Player player(seq, options);
  player.startCueTrace();
  std::vector<std::int16_t> block(1024 * 2, 0);
  std::vector<int> values;
  std::uint64_t cursor = 0;
  for (int i = 0; i < 64; ++i) {  // ~8 s at 8 kHz: far more than these fixtures need
    player.render(block.data(), 1024);
    for (;;) {
      Player::CueRecord record{};
      std::uint64_t next = cursor;
      std::uint64_t skipped = 0;
      if (player.peekCues(cursor, &record, 1, &next, &skipped) == 0) break;
      cursor = next;
      if (std::string(akseq::play::cueKindName(record.kind)) == "PitchSlide") {
        values.push_back(record.a);
      }
    }
  }
  return values;
}

}  // namespace

int main() {
  std::printf("pitch_slide_semantics: 0xA4 is a delta, and a note-on clears it\n");

  // ---- [1] docs/21 §17.1's measured siren, played back -------------------------------------------
  //
  // `318 You Can Hear the Cry of the Planet` track 8: one note, then `+7`, `+5`, `-4` over it. The
  // hardware's endpoints are +7.00, +12.00 and +8.00 semitones — 112, 192 and 128 in the player's own
  // sixteenths. An absolute reading would end the three ramps on 112, 80 and -64.
  {
    Sequence seq;
    seq.ppqn = 48;
    Track track;
    track.events.push_back(note(0, 24));
    track.events.push_back(slide(24, 12, 7));
    track.events.push_back(slide(48, 12, 5));
    track.events.push_back(slide(72, 12, -4));
    track.events.push_back(note(96, 24));
    Event end;
    end.category = Category::End;
    end.mnemonic = "End";
    end.opcode = 0xA0;
    end.tick = 120;
    end.operandBytes = 0;
    track.events.push_back(end);
    seq.tracks.push_back(track);

    const std::vector<int> values = slideCueValues(seq);
    check(values.size() >= 3, "the three slides emit ramp cues");
    // The ramps' ENDPOINTS, found by value rather than by index: the trace is ordered by the frame each
    // cue is applied at, and pinning indices would make this a test of the ramp's step count.
    const auto endsWith = [&values](int want) {
      for (const int value : values) {
        if (value == want) return true;
      }
      return false;
    };
    check(endsWith(7 * 16), "a ramp ends at +7 semitones (the driver measured +7.00)");
    check(endsWith(12 * 16), "one ends at +12 semitones (7 + 5, the measured +12.00)");
    check(endsWith(8 * 16), "one ends at +8 semitones (12 - 4, the measured +8.00)");
    // AND THE NEXT NOTE CLEARS IT: after the last bend's endpoint there must be a cue back to 0.
    bool cleared = false;
    bool sawLastEnd = false;
    for (const int value : values) {
      if (value == 8 * 16) sawLastEnd = true;
      else if (sawLastEnd && value == 0) cleared = true;
    }
    check(cleared, "the note after the bends resets the slide offset to 0 (the user's report)");
    std::printf("    cue values:");
    for (const int value : values) std::printf(" %+d", value);
    std::printf("\n");
  }

  // ---- [2] the NES codec emits DELTAS for the hub's absolute offsets -------------------------------
  //
  // The hub lands `PitchSlide` events whose `operand` is the ABSOLUTE semitone offset from the note's own
  // key (that is what the piano roll draws). The file is cumulative, so the codec must emit the
  // difference — and restart the accumulator at every note.
  {
    Sequence nes;
    nes.driver = SourceDriver::Nes;
    Track track;
    track.events.push_back(note(0, 48));
    auto first = slide(0, 8, -3);
    auto second = slide(8, 8, -5);   // absolute -5, so the emitted delta is -2
    track.events.push_back(first);
    track.events.push_back(second);
    auto nextNote = note(48, 24);
    track.events.push_back(nextNote);
    auto third = slide(48, 8, -4);   // a NEW note: absolute -4, so the delta is -4 again
    track.events.push_back(third);
    Event end;
    end.category = Category::End;
    end.mnemonic = "End";
    end.opcode = 0xA0;
    end.tick = 72;
    end.operandBytes = 0;
    track.events.push_back(end);
    nes.tracks.push_back(track);

    const akseq::codec::nes::NesTargetSong converted = akseq::codec::nes::nesToAkao(nes);
    std::vector<int> deltas;
    for (const Event& e : converted.sequence.tracks[0].events) {
      if (e.opcode == 0xA4) deltas.push_back(static_cast<int>(static_cast<std::int8_t>(e.raw[1])));
    }
    check(deltas.size() == 3, "three slides were emitted");
    if (deltas.size() == 3) {
      check(deltas[0] == -3, "the first slide carries its absolute offset (-3)");
      check(deltas[1] == -2, "the second carries the DIFFERENCE (-5 from -3)");
      check(deltas[2] == -4, "and the slide on the next note restarts from 0 (-4)");
      std::printf("    emitted deltas: %d %d %d\n", deltas[0], deltas[1], deltas[2]);
    }
  }

  // ---- [3] the Pitch Wheel LANE and the typed Pitch nodes are one curve -----------------------------
  //
  // The page's filled curve comes from `effectLanes` and its glyphs from `effectNodes`. Two readings that
  // disagree put a glyph somewhere the fill does not reach - the user's report: "the pitch wheel fills not
  // connecting with their nodes". This sequence forces both special cases:
  //
  //   * a slide INTERRUPTED by a note-on before it lands: the lane must cut it at the note (0 -> +7 over 12
  //     ticks, interrupted 6 ticks in, so the value is round(3.5) = 4) - the same read-only CUT glyph
  //     `extractPitch` emits - and must NOT keep the cancelled destination at tick 18;
  //   * a slide that lands before the next note (24, length 6, +5): the lane then HOLDS at +5 until the
  //     clearing note at 48. That hold is the segment the fill has to draw as a rectangle under the line,
  //     not as a slant towards the next point (the paint fix).
  {
    Sequence seq;
    seq.ppqn = 48;
    Track track;
    track.events.push_back(note(0, 30));
    track.events.push_back(slide(6, 12, 7));    // would land at 18, but ...
    track.events.push_back(note(12, 12));       // ... this note clears it first: cut at 12 with value 4
    track.events.push_back(slide(24, 6, 5));    // lands at 30, then holds at +5
    track.events.push_back(note(48, 12));       // clears the hold: +5 -> 0 at 48
    Event end;
    end.category = Category::End;
    end.mnemonic = "End";
    end.opcode = 0xA0;
    end.tick = 60;
    end.operandBytes = 0;
    track.events.push_back(end);
    seq.tracks.push_back(track);

    const auto lanes = akseq::edit::effectLanes(seq, 0, nullptr);
    const akseq::edit::EffectLane* wheel = nullptr;
    for (const auto& lane : lanes) {
      if (lane.kind == akseq::edit::EffectKind::PitchWheel) wheel = &lane;
    }
    check(wheel != nullptr, "the Pitch Wheel lane exists");
    if (wheel != nullptr) {
      const auto& pts = wheel->points;
      check(!pts.empty(), "and it has points");
      bool ordered = true;
      for (std::size_t i = 0; i + 1 < pts.size(); ++i) ordered = ordered && pts[i + 1].tick >= pts[i].tick;
      check(ordered, "the lane's points are in time order (a fill polygon needs monotonic ticks)");

      const akseq::edit::EffectPoint* cut = nullptr;
      bool hasCancelledDestination = false;
      for (const auto& pt : pts) {
        if (pt.tick == 12 && pt.cut) cut = &pt;
        if (pt.tick == 18) hasCancelledDestination = true;
      }
      check(cut != nullptr, "the interrupted slide is CUT at the note's own tick");
      check(cut != nullptr && cut->value == 4, "the cut carries the value the lane was inside (4 of 0 -> +7)");
      check(!hasCancelledDestination, "the cancelled destination (tick 18) is gone from the lane");

      const akseq::edit::EffectPoint* holdLanding = nullptr;
      const akseq::edit::EffectPoint* holdReset = nullptr;
      for (const auto& pt : pts) {
        if (pt.tick == 30) holdLanding = &pt;
        if (pt.tick == 48) holdReset = &pt;
      }
      check(holdLanding != nullptr && holdLanding->value == 5,
            "the landed slide sits at +5 at its landing tick (30)");
      check(holdReset != nullptr && holdReset->value == 0,
            "and the clearing note at 48 resets it to 0 - the HOLD segment the fill rectangles under the line");

      // NODE/LANE AGREEMENT: every glyph this page draws for a pitch slide or a slide reset must sit on a lane
      // point with the same tick and the same value, i.e. the filled curve passes through the glyph.
      const auto nodes = akseq::edit::effectNodes(seq, 0, akseq::edit::EffectKind::PitchWheel);
      int compared = 0;
      bool everyGlyphOnTheLane = true;
      for (const auto& node : nodes) {
        if (node.sink != akseq::edit::EffectNodeSink::Pitch) continue;
        if (node.kind != akseq::edit::EffectNodeKind::PitchSlide &&
            node.kind != akseq::edit::EffectNodeKind::PitchReset) {
          continue;
        }
        ++compared;
        bool found = false;
        for (const auto& pt : pts) {
          if (pt.tick == node.tick && pt.value == node.value) {
            found = true;
            break;
          }
        }
        everyGlyphOnTheLane = everyGlyphOnTheLane && found;
      }
      check(compared >= 5, "the typed pitch nodes for this fixture were read");
      check(everyGlyphOnTheLane,
            "every Pitch Slide/Reset glyph sits on a lane point (the fill meets its nodes)");
    }
  }

  // ---- [4] the standing pitch state: the tuning law the Pitch page's lane and glyphs share ----------------
  //
  // THE NDS IMPORT'S PITCH CONTENT IS 0xC0 + 0xD8 (docs/121 §6.3): a persistent transpose in whole semitones
  // plus a tuning residual in raw bytes. `effectLanes` synthesises the Pitch Wheel lane from that standing
  // state (there is no 0xA4 gesture), and the Pitch page's glyph layer converts each tuning node through the
  // model's own law before it normalises onto the +/-12 line:
  //
  //     semitones = int8(raw) x 0.09375        (the byte spans one octave, 2^(raw/128); player.cpp `case 0xD8`)
  //
  // That conversion is what stops a NEGATIVE detune being drawn at the TOP of the graph: raw 250 is int8 -6 =
  // -0.5625 st, BELOW centre, while raw 110 is +10.3125 st, ABOVE it.
  //
  // `LaneCanvas::yForEffectNode` is a private member of the Qt view and is not reachable from a core test, so
  // this pins the exact values the y function consumes: the lane point's value and the node's raw operand. On
  // the page's +/-12 scale y = mid - value/12 * (plotH/2), so the SIGN of the value is above/below centre; with
  // the transpose at zero (this fixture) the lane point is `round(glyph semitones)`, so the stroke the fill
  // draws and the glyph the pane labels are the same number to the lane's integer unit.
  {
    Sequence seq;
    seq.ppqn = 48;
    Track track;
    track.endTick = 64;
    track.events.push_back(control(0xD8, 10, 0x80, 110));  // +10.3125 st: ABOVE centre
    track.events.push_back(control(0xD8, 30, 0x81, 250));  // int8 -6 = -0.5625 st: BELOW centre
    seq.tracks.push_back(track);

    const auto lanes = akseq::edit::effectLanes(seq, 0, nullptr);
    const akseq::edit::EffectLane* wheel = nullptr;
    for (const auto& lane : lanes) {
      if (lane.kind == akseq::edit::EffectKind::PitchWheel) wheel = &lane;
    }
    check(wheel != nullptr, "the standing tuning state alone produces a Pitch Wheel lane to draw on");
    if (wheel != nullptr) {
      const akseq::edit::EffectPoint* positive = nullptr;
      const akseq::edit::EffectPoint* negative = nullptr;
      for (const auto& pt : wheel->points) {
        if (pt.tick == 10) positive = &pt;
        if (pt.tick == 30) negative = &pt;
      }
      check(positive != nullptr && positive->value == 10,
            "raw 110 is +10.3125 st, which is 10 on the lane's integer semitone scale");
      check(positive != nullptr && positive->value > 0,
            "so a positive tuning draws ABOVE centre (the value's sign is the y direction on the +/-12 scale)");
      check(negative != nullptr && negative->value == -1,
            "raw 250 is int8 -6 = -0.5625 st, one lane unit BELOW centre - not the raw byte normalised as "
            "semitones, which would clamp to the top of the graph");
      check(negative != nullptr && negative->value < 0,
            "so a negative detune draws BELOW centre: the glyph cannot sit at the top of the graph");

      // NODE/LANE AGREEMENT: the lane's integer value is the glyph's converted semitones rounded to the lane's
      // unit, so the filled curve passes through the glyph that names the same event.
      const auto nodes = akseq::edit::effectNodes(seq, 0, akseq::edit::EffectKind::PitchWheel);
      const int positiveLane = positive != nullptr ? positive->value : 0;
      const int negativeLane = negative != nullptr ? negative->value : 0;
      int tunedNodes = 0;
      bool everyTuningGlyphOnTheLane = true;
      for (const auto& node : nodes) {
        if (node.kind != akseq::edit::EffectNodeKind::TuningSet) continue;
        ++tunedNodes;
        const int glyphSemitones = static_cast<int>(
            std::lround(static_cast<double>(static_cast<std::int8_t>(node.value)) * 0.09375));
        const int laneValue = node.tick == 10 ? positiveLane : (node.tick == 30 ? negativeLane : 0);
        everyTuningGlyphOnTheLane = everyTuningGlyphOnTheLane && glyphSemitones == laneValue;
      }
      check(tunedNodes == 2 && everyTuningGlyphOnTheLane,
            "each tuning glyph sits on the lane point at its tick: int8(raw) x 0.09375 rounds to the lane value");
    }

    // AND A TRANSPOSE NEEDS NO LAW CROSSING: 0xC0's node value is already semitones, so its glyph is at the same
    // number as the lane point at that tick - the UI helper converts only TuningSet/TuningAdd.
    Sequence transposed;
    transposed.ppqn = 48;
    Track transposeTrack;
    transposeTrack.endTick = 64;
    transposeTrack.events.push_back(control(0xC0, 12, 0x90, 5));
    transposed.tracks.push_back(transposeTrack);
    const auto transposeLanes = akseq::edit::effectLanes(transposed, 0, nullptr);
    const auto transposeNodes =
        akseq::edit::effectNodes(transposed, 0, akseq::edit::EffectKind::PitchWheel);
    bool transposeLaneOk = false;
    for (const auto& lane : transposeLanes) {
      if (lane.kind != akseq::edit::EffectKind::PitchWheel) continue;
      for (const auto& pt : lane.points) {
        if (pt.tick != 12) continue;
        for (const auto& node : transposeNodes) {
          if (node.kind == akseq::edit::EffectNodeKind::TransposeSet && node.tick == 12) {
            transposeLaneOk = node.value == 5 && pt.value == node.value;
          }
        }
      }
    }
    check(transposeLaneOk, "a TransposeSet is already semitones: lane point and glyph value are the same 5");
  }

  // ---- [5] Land of Dwarves dbass shape: delayed slide ending on the next note's tick under snesAdditivePitchSlide ----
  //
  // FF4 "34 Land of Dwarves" track 0 (dbass): a 48-tick note with a 24-tick head and a 24-tick `-11` slide
  // at tick 24 (`24 + 24 == 48`, the exact start tick of the next note). Under `snesAdditivePitchSlide = true`
  // `snesAdditiveSlideSeries(-11, 24)` produces `24 + 1 = 25` steps (`k = 0..24`), whose last step would land
  // at `24 + 25 = 49` (one tick AFTER the next note's key-on reset at tick 48) and leave the next note bent
  // at `-11` semitones (-176 sixteenths).
  {
    Sequence seq;
    seq.ppqn = 48;
    Track track;
    track.events.push_back(note(0, 48));
    track.events.push_back(slide(24, 24, -11));
    track.events.push_back(note(48, 48));
    Event end;
    end.category = Category::End;
    end.mnemonic = "End";
    end.opcode = 0xA0;
    end.tick = 96;
    end.operandBytes = 0;
    track.events.push_back(end);
    seq.tracks.push_back(track);

    PlayerOptions options;
    options.sampleRate = 8000;
    options.loop = false;
    options.snesAdditivePitchSlide = true;
    Player player(seq, options);
    player.startCueTrace();
    std::vector<std::int16_t> block(1024 * 2, 0);
    std::vector<int> values;
    std::uint64_t cursor = 0;
    for (int i = 0; i < 16; ++i) {
      player.render(block.data(), 1024);
      for (;;) {
        Player::CueRecord record{};
        std::uint64_t next = cursor;
        std::uint64_t skipped = 0;
        if (player.peekCues(cursor, &record, 1, &next, &skipped) == 0) break;
        cursor = next;
        if (std::string(akseq::play::cueKindName(record.kind)) == "PitchSlide") {
          values.push_back(record.a);
        }
      }
    }
    check(!values.empty() && values.back() == 0,
          "a slide ending on the next note's tick under snesAdditivePitchSlide resets to 0 and is not overwritten by step L+1");
  }

  std::printf("pitch_slide_semantics: %d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
