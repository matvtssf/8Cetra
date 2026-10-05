// Akao Sequencer — undo history for the edit model.
//
// Snapshot-based, deliberately. The alternative — an inverse operation for every edit — is a second
// implementation of every edit, and the two can disagree; an inverse that is subtly wrong corrupts
// the song in a way the user cannot see. A snapshot cannot be wrong about what the previous state
// was. The cost is memory, and that is bounded by `capacity`.
//
// Bounded, not unbounded: a tool that grows without limit while someone works is a tool that
// eventually dies in the middle of their session. When the history is full the OLDEST entry is
// dropped, so recent work is always recoverable — which is the direction that matters.
//
// The stack holds states, not deltas, so `current()` is always exactly what the app should be
// showing; there is no replay to get out of step with.

#pragma once

#include "akseq/codec/akao/akao_seq.h"

#include <cstddef>
#include <string>
#include <vector>

namespace akseq::edit {

using codec::akao::Sequence;

class UndoStack {
 public:
  static constexpr std::size_t kDefaultCapacity = 24;

  explicit UndoStack(std::size_t capacity = kDefaultCapacity);

  // Begin a session on `baseline`: the state as loaded, which is the furthest back undo can go.
  // Clears any existing history.
  void reset(const Sequence& baseline);

  // Record a new state after an edit. Anything that was ahead of the current position is discarded
  // — the standard behaviour, and the one that stops "undo, edit, redo" from resurrecting a state
  // the user abandoned.
  void commit(const Sequence& state, std::string label);

  [[nodiscard]] bool canUndo() const noexcept { return index_ > 0; }
  [[nodiscard]] bool canRedo() const noexcept { return index_ + 1 < entries_.size(); }

  // Move one step and return the state to show, or nullptr when there is nowhere to go. Returning
  // nullptr rather than silently staying put lets a caller say "nothing to undo" honestly.
  [[nodiscard]] const Sequence* undo() noexcept;
  [[nodiscard]] const Sequence* redo() noexcept;

  [[nodiscard]] const Sequence& current() const noexcept { return entries_[index_].state; }

  // What the last committed edit did, for a status line. Empty at the baseline.
  [[nodiscard]] const std::string& label() const noexcept { return entries_[index_].label; }

  [[nodiscard]] std::size_t undoDepth() const noexcept { return index_; }
  [[nodiscard]] std::size_t redoDepth() const noexcept {
    return entries_.size() - index_ - 1;
  }
  [[nodiscard]] std::size_t states() const noexcept { return entries_.size(); }

  // Rough memory cost, so a caller can show it rather than guess. Counts the sequence bytes only;
  // string labels and vector overhead are small next to the event arrays.
  [[nodiscard]] std::size_t byteEstimate() const noexcept;

 private:
  struct Entry {
    Sequence state;
    std::string label;
  };

  std::vector<Entry> entries_;
  std::size_t index_ = 0;
  std::size_t capacity_ = kDefaultCapacity;
};

}  // namespace akseq::edit
