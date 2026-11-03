#include "akseq/edit/undo.h"

namespace akseq::edit {

UndoStack::UndoStack(std::size_t capacity) : capacity_(capacity < 2 ? 2 : capacity) {
  entries_.reserve(capacity_);
}

void UndoStack::reset(const Sequence& baseline, const NoteVelocities& velocities) {
  entries_.clear();
  entries_.push_back(Entry{baseline, velocities, {}, std::string()});
  index_ = 0;
}

void UndoStack::commit(const Sequence& state, std::string label, const NoteVelocities& velocities) {
  commit(state, {}, std::move(label), velocities);
}

void UndoStack::commit(const Sequence& state, std::vector<Shift> shifts, std::string label,
                       const NoteVelocities& velocities) {
  if (entries_.empty()) {
    // commit() before reset(): treat the incoming state as the baseline rather than inventing a
    // history with no origin.
    entries_.push_back(Entry{state, velocities, std::move(shifts), std::move(label)});
    index_ = 0;
    return;
  }

  // Anything ahead of the current position is abandoned. This is what stops "undo, edit, redo"
  // from resurrecting a state the user moved away from.
  entries_.resize(index_ + 1);
  entries_.push_back(Entry{state, velocities, std::move(shifts), std::move(label)});
  index_ = entries_.size() - 1;

  // Drop the OLDEST entries when full, so recent work stays recoverable. The baseline is the first
  // thing to go, which is the honest trade: a bounded history that always loses its oldest step
  // rather than one that grows until it dies mid-session.
  while (entries_.size() > capacity_) {
    entries_.erase(entries_.begin());
    --index_;
  }
}

const Sequence* UndoStack::undo() noexcept {
  if (!canUndo()) return nullptr;
  --index_;
  return &entries_[index_].state;
}

const Sequence* UndoStack::redo() noexcept {
  if (!canRedo()) return nullptr;
  ++index_;
  return &entries_[index_].state;
}

std::size_t UndoStack::byteEstimate() const noexcept {
  std::size_t bytes = 0;
  for (const auto& entry : entries_) {
    // `length` IS NOT A BUFFER. A Sequence does not own a `length`-byte allocation: its bytes live in the
    // caller's image, and every event it does own is already counted below. Adding `length` here charged
    // the estimate for a copy of the song that does not exist.
    bytes += entry.state.tracks.size() * sizeof(codec::akao::Track);
    for (const auto& track : entry.state.tracks) {
      bytes += track.events.size() * sizeof(codec::akao::Event);
    }
    // The two string-bearing lists are state too, and they were the only part of a Sequence that went
    // uncounted. Capacity rather than size, because capacity is what was allocated.
    bytes += entry.state.markers.capacity() * sizeof(codec::akao::SequenceMarker);
    for (const auto& marker : entry.state.markers) {
      bytes += marker.name.capacity() + marker.description.capacity();
    }
    bytes += entry.state.diagnostics.capacity() * sizeof(std::string);
    for (const auto& diagnostic : entry.state.diagnostics) {
      bytes += diagnostic.capacity();
    }
    bytes += entry.label.size();
    bytes += entry.shifts.size() * sizeof(Shift);
    // The velocity table is small (one entry per edited note) but it is state, so it is counted rather
    // than pretended away.
    bytes += entry.velocities.size() * sizeof(std::uint64_t);
  }
  return bytes;
}

}  // namespace akseq::edit
