// Akao Sequencer — repeated-bar folding for MIDI import (docs/153 §153.6).
//
// The user's third example: "for some drivers that allow repeating/loops of the channel itself, would we
// detect bars (not notes) of repeated sounds and give the user the option to have the sequence imported
// with them, or bake the notation without measure looping". This module is the "with them" half: it finds
// consecutive identical BAR BLOCKS on a track and replaces the copies after the first with the AKAO counted
// loop (0xC8 LoopStart + 0xC9 LoopUntil count), so the model states the repeat once instead of writing the
// music out N times.
//
// WHY BARS AND NOT NOTES. A repeat is a musical unit; matching arbitrary note runs would fold a repeated
// rhythm and hide a differing melody. Bars come from the file's own time signature (a meter change starts a
// new bar and a new segment; folding never crosses one).
//
// EXACTNESS. v1 folds only when the blocks are exactly equal (same events, same relative ticks, same
// operands, same durations/keys) — `exactOnly` is the only mode; a tolerant mode is a later increment and
// must be surfaced as such. A block with no events is never folded (there is nothing to save).
//
// The caller decides whether the TARGET can carry a counted loop: this module never consults capability
// data, it just does the compression and reports what it did.

#ifndef AKSEQ_MIDI_MIDI_REPEATS_H
#define AKSEQ_MIDI_MIDI_REPEATS_H

#include "akseq/codec/akao/akao_seq.h"

#include "akseq/midi/midi_import.h"  // MidiMeterPoint

#include <string>
#include <vector>

namespace akseq::midi {

struct MidiRepeatOptions {
  int minPasses = 2;  // total plays of the block (1 = no loop)
  int minBars = 1;    // smallest foldable block, in bars
  bool exactOnly = true;
};

struct MidiRepeatReport {
  int folds = 0;
  int barsFolded = 0;     // sum of block bars over folds
  int passesFolded = 0;   // sum of passes over folds
  int eventsRemoved = 0;
  std::vector<std::string> lines;  // deterministic English diagnostics
};

// Fold repeated bar blocks in `sequence`'s tracks in place. `meters` must be in tick order (the analysis's
// own list); an empty list means 4/4 throughout. Returns what it did.
[[nodiscard]] MidiRepeatReport foldRepeatedBars(codec::akao::Sequence& sequence,
                                                const std::vector<MidiMeterPoint>& meters,
                                                const MidiRepeatOptions& options);

}  // namespace akseq::midi

#endif  // AKSEQ_MIDI_MIDI_REPEATS_H
