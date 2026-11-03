// Akao Sequencer — undo history checks.
//
// Fixture-free on purpose: the stack is pure bookkeeping over `Sequence`, so it should be provable
// without a single song file, and it must run on any machine.

#include "akseq/edit/undo.h"

#include <cstdio>
#include <string>

using akseq::codec::akao::Category;
using akseq::codec::akao::Event;
using akseq::codec::akao::Sequence;
using akseq::codec::akao::Track;
using akseq::edit::UndoStack;

namespace {

int g_checks = 0;
int g_failures = 0;

void check(bool condition, const char* what) {
  ++g_checks;
  if (!condition) {
    ++g_failures;
    std::printf("  FAIL: %s\n", what);
  }
}

// A tiny but structurally real sequence: the stack must not care how big the song is.
Sequence makeSequence(int firstKey) {
  Sequence seq;
  seq.length = 64;
  seq.offset = 0;
  seq.vma = 0x80100000;
  seq.ppqn = 48;
  Track track;
  track.offset = 0x18;
  for (int i = 0; i < 4; ++i) {
    Event e;
    e.offset = static_cast<std::uint32_t>(0x18 + i);
    e.opcode = static_cast<std::uint8_t>(i * 11);  // four notes, one per delta index
    e.category = Category::Note;
    e.key = firstKey + i;
    e.duration = 10 + i;
    track.events.push_back(e);
  }
  seq.tracks.push_back(track);
  return seq;
}

}  // namespace

int main() {
  std::printf("edit_undo: undo/redo history over the edit model\n");

  // --- a fresh stack cannot undo or redo -------------------------------------------------
  {
    std::printf("[1] a fresh stack has nowhere to go\n");
    UndoStack stack;
    stack.reset(makeSequence(60));
    check(!stack.canUndo(), "cannot undo at the baseline");
    check(!stack.canRedo(), "cannot redo at the baseline");
    check(stack.undo() == nullptr, "undo() returns nullptr rather than a wrong state");
    check(stack.redo() == nullptr, "redo() returns nullptr at the baseline");
    check(stack.undoDepth() == 0, "undo depth is zero");
    check(stack.states() == 1, "exactly one state (the baseline)");
  }

  // --- commit, undo, redo ----------------------------------------------------------------
  {
    std::printf("[2] commit an edit, undo it, redo it\n");
    UndoStack stack;
    const Sequence baseline = makeSequence(60);
    stack.reset(baseline);
    stack.commit(makeSequence(62), "transpose +2");

    check(stack.canUndo(), "can undo after a commit");
    check(!stack.canRedo(), "nothing to redo after a commit");
    check(stack.undoDepth() == 1, "one step back");
    check(stack.label() == "transpose +2", "the label names the last edit");

    const Sequence* undone = stack.undo();
    check(undone != nullptr, "undo returns a state");
    check(undone->tracks[0].events[0].key == 60, "undo restored the baseline key");
    check(!stack.canUndo(), "now at the baseline, cannot undo further");
    check(stack.canRedo(), "can redo back to the edit");

    const Sequence* redone = stack.redo();
    check(redone != nullptr, "redo returns a state");
    check(redone->tracks[0].events[0].key == 62, "redo restored the edit");
    check(!stack.canRedo(), "at the tip, nothing further to redo");
  }

  // --- editing after an undo abandons the redo branch ------------------------------------
  {
    std::printf("[3] editing after an undo discards the abandoned future\n");
    UndoStack stack;
    stack.reset(makeSequence(60));
    stack.commit(makeSequence(62), "first");
    stack.commit(makeSequence(64), "second");
    check(stack.undoDepth() == 2, "two steps back");

    (void)stack.undo();
    check(stack.canRedo(), "the second edit is redoable");
    stack.commit(makeSequence(67), "third");
    check(!stack.canRedo(), "committing discarded the abandoned branch");
    check(stack.undoDepth() == 2, "the new edit is on the history");
    check(stack.current().tracks[0].events[0].key == 67, "current is the newest state");
  }

  // --- the history is bounded, and loses its OLDEST step ---------------------------------
  {
    std::printf("[4] the history is bounded and drops the oldest step first\n");
    UndoStack stack(4);
    stack.reset(makeSequence(60));
    for (int i = 1; i <= 10; ++i) stack.commit(makeSequence(60 + i), "step");
    check(stack.states() <= 4, "never exceeds its capacity");
    check(stack.states() == 4, "holds exactly its capacity when oversupplied");
    check(stack.canUndo(), "can still undo recent work");
    // The tip must be the LAST committed state, not an older one.
    check(stack.current().tracks[0].events[0].key == 70, "the newest edit survived");

    std::size_t steps = 0;
    while (stack.canUndo()) {
      (void)stack.undo();
      ++steps;
    }
    check(steps == 3, "three steps reachable inside a capacity of four");
  }

  // --- commit before reset is treated as a baseline, not a crash -------------------------
  {
    std::printf("[5] commit without reset does not invent a history\n");
    UndoStack stack;
    stack.commit(makeSequence(60), "orphan");
    check(!stack.canUndo(), "no undo from an orphaned first commit");
    check(stack.states() == 1, "one state");
    check(stack.label() == "orphan", "the label is kept");
  }

  // --- the stack holds values, not references -------------------------------------------
  {
    std::printf("[6] stored states are copies, immune to later mutation\n");
    UndoStack stack;
    Sequence working = makeSequence(60);
    stack.reset(working);
    working.tracks[0].events[0].key = 99;  // mutate the caller's object
    check(stack.current().tracks[0].events[0].key == 60,
          "the baseline did not change when the source did");
  }

  // --- byteEstimate counts state, not a header field that names no buffer -----------------
  {
    std::printf("[7] byteEstimate does not charge a buffer for `length`, and counts the string lists\n");
    // `Sequence::length` is a HEADER FIELD, not an allocation: the same four events with a 64-byte length
    // and with a 64000-byte length cost the same memory. The old estimate added `length` and differed by
    // 63936 - it charged for a song copy that does not exist.
    Sequence shortSequence = makeSequence(60);
    shortSequence.length = 64;
    UndoStack shortStack;
    shortStack.reset(shortSequence);

    Sequence longSequence = makeSequence(60);
    longSequence.length = 64000;
    UndoStack longStack;
    longStack.reset(longSequence);
    check(shortStack.byteEstimate() == longStack.byteEstimate(),
          "byteEstimate ignores the Sequence::length field");

    // Markers and diagnostics are the one part of a Sequence with heap strings, and the old estimate
    // counted neither. An annotated sequence must estimate larger.
    Sequence annotated = makeSequence(60);
    akseq::codec::akao::SequenceMarker marker;
    marker.name = std::string(40, 'm');
    marker.description = std::string(120, 'd');
    annotated.markers.push_back(marker);
    annotated.diagnostics.push_back(std::string(200, 'x'));
    annotated.diagnostics.push_back(std::string(200, 'y'));
    UndoStack annotatedStack;
    annotatedStack.reset(annotated);
    check(annotatedStack.byteEstimate() >= shortStack.byteEstimate() + 560,
          "marker and diagnostic strings are accounted for");
  }

  std::printf("\nchecks: %d passed, %d failed\n", g_checks - g_failures, g_failures);
  return g_failures == 0 ? 0 : 1;
}
