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
#include "akseq/codec/nes/nes_to_akao.h"
#include "akseq/play/player.h"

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

  std::printf("pitch_slide_semantics: %d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
