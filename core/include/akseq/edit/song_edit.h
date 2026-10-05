// Akao Sequencer — editing model and PSF export.
//
// The two halves of the objective that were still missing: change a note, and write the result out
// as a PSF another player will load.
//
// =============================================================================
// Why an edit is one byte, and what that buys
// =============================================================================
//
// A note is opcode bytes 0x00..0x99, and the byte carries BOTH the pitch and the duration:
//
//     op = noteInOctave * 11 + deltaIndex      noteInOctave 0..11, deltaIndex 0..10
//     key      = octave * 12 + op / 11         (`octave` comes from the last 0xA5 event)
//     delta    = kDeltaTimeTable[op % 11]      so the byte determines the timing too
//
// So changing a note's pitch to another note in the same octave, or changing its length to another
// delta index, is a **single-byte edit at a known offset**. The sequence length never changes, the
// track pointer table never moves, and `size` in the header never needs rewriting. That makes the
// whole edit surgical: re-encode, patch those bytes back into the song's own overlay, re-serialise
// the container.
//
// LIMITATIONS, stated rather than discovered later:
//   * A pitch change is limited to the note's current octave. Crossing an octave needs the 0xA5
//     OCTAVE event changed, which shifts every later note in that track — a musical decision, not a
//     byte edit, so it is not done silently here.
//   * Duration can only take the eleven values in the delta table.
//   * This is a *byte-level* editor. It does not restructure tracks, add or remove events, or
//     re-time anything, because all of those would change `size` and require the pointer table,
//     the overlays and the container to be rebuilt together. Keeping edits length-preserving is
//     what makes export trustworthy today.
//
// =============================================================================
// Why the export is safe to trust
// =============================================================================
//
// The re-encode goes through the gated encoder, with the unclaimed-byte overlay declared from the
// model by `measure()`. A byte no event determines is copied from the source and a byte an event
// determines is never overwritten, so a decoding regression cannot be masked by the copy — the same
// guarantee gate G2 asserts for all 90 songs, now applied to an edited one.

#pragma once

#include "akseq/base/error.h"
#include "akseq/codec/akao/akao_seq.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <span>
#include <string>

namespace akseq::edit {

using base::Code;
using base::Error;
using base::Result;
using codec::akao::Sequence;

// How far an edit moved a note. `eventIndex` indexes `Track::events`, not a byte offset.
struct NoteChange {
  std::size_t track = 0;
  std::size_t eventIndex = 0;
  std::uint32_t offset = 0;   // sequence byte the change was written to
  std::uint8_t before = 0;    // opcode byte before
  std::uint8_t after = 0;     // opcode byte after
  int keyBefore = -1;
  int keyAfter = -1;
};

// The eleven delta-time values, indexed by `op % 11`. Exposed so a caller can see the lengths a
// duration edit can actually choose, rather than guessing.
[[nodiscard]] std::span<const std::uint16_t> deltaTimeTable() noexcept;

// Set a note to `newKey`, if `newKey` is in the same octave as it already is. Returns the change,
// or an error explaining why not (`Code::UnsupportedValue` for an out-of-octave request, and
// `Code::UnknownOpcode` for an event that is not a note).
[[nodiscard]] Result<NoteChange> setNoteKey(Sequence& seq, std::size_t track,
                                            std::size_t eventIndex, int newKey);

// Set a note's length in ticks by choosing the delta index whose table value lands closest. Returns
// the change; `Code::UnsupportedValue` if no index is close enough to be honest about.
[[nodiscard]] Result<NoteChange> setNoteDuration(Sequence& seq, std::size_t track,
                                                 std::size_t eventIndex, int ticks);

// Transpose every note in one track by `semitones`, skipping (not clamping) notes that would leave
// their octave. Returns how many notes actually moved, so a caller can report the gap rather than
// imply the whole track moved.
[[nodiscard]] std::size_t transposeTrack(Sequence& seq, std::size_t track, int semitones);

// Transpose every track. Returns the number of notes moved; notes that would cross an octave are
// left alone and counted in `skipped`.
[[nodiscard]] std::size_t transposeAll(Sequence& seq, int semitones, std::size_t* skipped = nullptr);

// ---------------------------------------------------------------------------
// Export
// ---------------------------------------------------------------------------

struct ExportReport {
  std::filesystem::path path;
  std::size_t bytesWritten = 0;
  std::size_t sequenceBytes = 0;
  std::size_t eventBytesFromModel = 0;
  std::size_t preservedFromSource = 0;
  int eventCoveragePercent = 0;
  std::size_t sequenceOffsetInOverlay = 0;  // where the sequence sits in the song's own program
  bool programRecompressed = true;
};

// Re-encode `edited` and write a new PSF built from `sourcePath`'s container.
//
// `flattened` must be the flattened program the edited sequence was decoded from, so the overlay
// can supply the bytes the model does not determine. The container's tags, reserved bytes and
// version are preserved; the program is recompressed because it changed, and the CRC recomputed.
[[nodiscard]] Result<ExportReport> exportSong(const std::filesystem::path& sourcePath,
                                              const Sequence& edited,
                                              std::span<const std::uint8_t> flattened,
                                              const std::filesystem::path& outPath);

}  // namespace akseq::edit
