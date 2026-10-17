// Akao Sequencer — length-changing edits: failed inserts must not mutate, loop byte offsets must move
// (audit CORE-03 and CORE-04).
//
// Two invariants, both fixture-free:
//
//   * CORE-03: `shiftFrom` used to move every offset and then fail on the 16-bit size field. A refused
//     insert therefore left the model shifted with no event inserted. Here a 0xFFFE-byte sequence plus a
//     four-byte insert is refused, and every byte offset, the loop pair and the size are asserted unchanged.
//   * CORE-04: `Track::loopPoint` / `Track::loopEnd` are byte offsets. A successful insert before them must
//     move them by the same delta as the events, or the Player resolves the loop one event early.
//
// Both checks FAIL on the old code: the first because the offsets moved, the second because the loop pair
// stayed behind.

#include "akseq/edit/song_edit.h"

#include <cstdint>
#include <cstdio>
#include <span>
#include <string>
#include <vector>

using akseq::codec::akao::Category;
using akseq::codec::akao::Event;
using akseq::codec::akao::Sequence;
using akseq::codec::akao::Track;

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

// A structurally valid two-event track: a control event at `trackOffset`, then a note two bytes later.
// `loopPoint`/`loopEnd` point at byte offsets inside it, as a decoded 0xC8/0xC9 pair would.
Sequence makeSequence(std::uint16_t size, std::uint32_t trackOffset, std::uint32_t loopPoint,
                      std::uint32_t loopEnd) {
  Sequence seq;
  seq.ppqn = 48;
  seq.offset = 0;
  seq.vma = 0x80100000;
  seq.size = size;
  seq.length = static_cast<std::uint32_t>(size) + 0x10u;
  seq.trackBits = 1;
  Track track;
  track.offset = trackOffset;
  track.loopPoint = loopPoint;
  track.loopEnd = loopEnd;

  Event first;
  first.offset = trackOffset;
  first.tick = 0;
  first.opcode = 0xA5;  // SetOctave, one operand
  first.operandBytes = 1;
  first.category = Category::Control;
  first.mnemonic = "SetOctave";
  first.raw[0] = 4;
  track.events.push_back(first);

  Event note;
  note.offset = trackOffset + 2;
  note.tick = 24;
  note.opcode = 0x00;  // C, delta index 0
  note.operandBytes = 0;
  note.category = Category::Note;
  note.mnemonic = "Note";
  note.deltaTime = 24;
  note.duration = 22;
  note.key = 60;
  track.events.push_back(note);

  track.endTick = 24;
  seq.tracks.push_back(std::move(track));
  return seq;
}

}  // namespace

int main() {
  using akseq::edit::insertControlEventBytes;

  std::printf("edit_shift: length-changing insert invariants (audit CORE-03/CORE-04)\n");

  // ---- CORE-04: a successful insert moves the loop pair with the bytes --------------------------------
  {
    std::printf("[1] an insert before the loop pair shifts loopPoint and loopEnd\n");
    Sequence seq = makeSequence(0x200, 0x10, /*loopPoint=*/0x12, /*loopEnd=*/0x14);
    const std::uint8_t operand = 4;
    const auto result = insertControlEventBytes(seq, 0, 1, 0xA5,
                                                std::span<const std::uint8_t>(&operand, 1),
                                                "SetOctave", nullptr);
    check(result.ok(), "the insert succeeds");
    check(seq.size == 0x202, "the sequence grows by the two-byte span");
    check(seq.length == 0x212, "the length field follows the size");
    check(seq.tracks[0].offset == 0x10, "the track offset before the insertion point is unchanged");
    check(seq.tracks[0].events[0].offset == 0x10, "the event before the insertion point is unchanged");
    check(seq.tracks[0].events[1].offset == 0x12, "the inserted event sits at the insertion point");
    check(seq.tracks[0].events[2].offset == 0x14, "the split event moved by the span");
    check(seq.tracks[0].loopPoint == 0x14, "the loop start byte offset moved by the span (CORE-04)");
    check(seq.tracks[0].loopEnd == 0x16, "the loop end byte offset moved by the span (CORE-04)");
  }

  // ---- CORE-03: a refused insert leaves the model untouched -------------------------------------------
  {
    std::printf("[2] a size-field overflow refuses BEFORE mutating the model\n");
    Sequence seq = makeSequence(0xFFFE, 0x10, /*loopPoint=*/0x12, /*loopEnd=*/0x14);
    const std::uint8_t operands[3] = {1, 2, 3};
    const auto result = insertControlEventBytes(seq, 0, 1, 0xA5,
                                                std::span<const std::uint8_t>(operands, 3),
                                                "SetOctave", nullptr);
    check(!result.ok(), "the insert is refused when 0xFFFE + a four-byte span exceeds 0xFFFF");
    // THE NEGATIVE CONTROL: on the old code every one of these had already been shifted by +4 before the
    // size check failed. A test that only checked `!result.ok()` would have passed on the broken code.
    check(seq.size == 0xFFFE, "the size field is unchanged");
    check(seq.length == 0xFFFE + 0x10u, "the length field is unchanged");
    check(seq.tracks[0].offset == 0x10, "the track offset is unchanged");
    check(seq.tracks[0].events[0].offset == 0x10, "the first event offset is unchanged");
    check(seq.tracks[0].events[1].offset == 0x12, "the second event offset is unchanged");
    check(seq.tracks[0].events.size() == 2, "no event was inserted");
    check(seq.tracks[0].loopPoint == 0x12, "the loop start byte offset is unchanged");
    check(seq.tracks[0].loopEnd == 0x14, "the loop end byte offset is unchanged");
  }

  std::printf("edit_shift: %d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
