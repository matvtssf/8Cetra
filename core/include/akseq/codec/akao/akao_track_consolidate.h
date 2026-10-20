// Akao Sequencer — bring a many-track song down to a target's channel count (docs/87 Section 3).
//
// THE USER'S QUESTION, verbatim (2026-10-18): "how do you bring a song that's 24 hardware channels down to 8?
// and 512kb to 64kb ... our sequencer should still allow these channels to be used. HOWEVER, we should tint
// the VU meters at the top, and the ARAM meter past hardware limitations ... If a song exports that is within
// memory limits, it should still work, but open a modal that warns that it cannot export more than 8 channels
// and it should only take the first 8 tracks. There can be an option that asks the user if they want to
// consolidate the tracks as best it can."
//
// This file is that option's engine. The editor keeps every track and plays them all; this helper is used only
// when the user has chosen to write a file for an output target whose hardware has fewer voices than the song
// has tracks (the Super Famicom's S-DSP sounds eight).
//
// =============================================================================
// WHAT "CONSOLIDATE" MEANS HERE
// =============================================================================
//
// One S-DSP voice sounds ONE note at a time. A track that is beyond the target's channel budget therefore
// cannot be given a voice of its own; the only honest way to keep its music is to merge it into a track that
// is already going to be written, and that destination can only accept a note where its own notes are not
// sounding. So:
//
//   1. The first `maxTracks` tracks are the DESTINATIONS. Their own notes are all kept — a destination is
//      never asked to give up music — and a note is never moved, shortened or transposed.
//   2. Every note of every later SOURCE track is offered to the destinations in tick order. It is placed on a
//      destination whose occupied sounding spans do not intersect the note's span
//      `[tick, tick + audibleTicks)` — where `audibleTicks` is the full sounding span including the ties
//      that follow the note (the same quantity `audibleTicksOfNote` returns and the Player sounds).
//   3. When several destinations can take it, the one whose notes STOP SOUNDING EARLIEST wins (the smallest
//      end tick over its occupied spans, then the lowest track index). That is the deterministic reading of
//      the task's "otherwise assign to the destination with the earliest free time": the voice that has been
//      free the longest is the least likely to be interrupted again by its own next note.
//   4. A note that fits nowhere is DROPPED, and counted and named per source track in `ConsolidateReport`.
//      "Preserve every note that can be preserved" is the rule; pretending a dropped note is there is not.
//   5. A placed note carries the TIE events that follow it (the format's way of holding a voice past the note
//      byte's own length code), so its sounding duration survives exactly. Rest events are not copied: the
//      encoder fills silence between a stream's events with its own rests, and a rest copied into a merged
//      stream would silence the destination's voice where the source was merely quiet.
//
// =============================================================================
// NON-NOTE EVENTS: THE DETERMINISTIC RULE
// =============================================================================
//
// A merged destination is ONE voice with ONE instrument, one volume, one pan, one envelope and one echo
// send. Two source streams that both write the same voice parameter cannot both be honoured; the rule this
// header documents, and the test pins, is:
//
//   * END (`0xA0`): never copied. Each destination keeps its own terminator, which stays the last byte.
//   * LOOP / JUMP (`0xC8`/`0xC9`, `0xEE`/`0xEF`, `0xF0`/`0xF1`): never copied. Their destinations are
//     byte offsets (or event indexes) inside the SOURCE stream, and a destination's own loop structure must
//     stay authoritative. Dropped and counted in `controlEventsDropped`.
//   * TEMPO (`0xE8`/`0xE9`) and METER (`0xFD`/`0xFE`): SONG-level, so they are copied into destination 0,
//     de-duplicated on (opcode, tick, operands) across the whole output. This is what keeps a converted
//     song's tempo map intact when the track that states it was the one being consolidated away.
//   * EVERY OTHER CONTROL EVENT: a destination accepts a source's control events for one OPCODE only if the
//     destination does not already carry that opcode anywhere in its stream — from its own track or from an
//     earlier merged source. The destination's own writer for a parameter wins; a source's writes to a
//     parameter the destination never touches are carried. Dropped writes are counted; nothing is silently
//     interleaved into a fight over one voice.
//
// Everything is deterministic: the same sequence and `maxTracks` always produce the same tracks, the same
// event order and the same report (the test runs the same input twice and compares).
//
// =============================================================================
// WHAT THE RESULT IS, AND IS NOT
// =============================================================================
//
// The returned `Sequence` is an image-less model: `Track::offset`, `Event::offset`, `Sequence::size` and
// `Sequence::length` describe the ORIGINAL image and are stale after the merge, exactly as they are for every
// imported model — `layoutImageLessSequence` recomputes them before an export writes bytes. The
// sequence-level facts the encoders read (track count, note count, track bits) ARE updated here.
//
// `maxTracks <= 0` or a song that already fits returns the input UNCHANGED, field for field: the helper is
// only allowed to act when the user's choice requires it (the test's negative control asserts this
// note-for-note).

#pragma once

#include "akseq/codec/akao/akao_seq.h"

#include <cstdint>
#include <string>
#include <vector>

namespace akseq::codec::akao {

// WHAT HAPPENED TO ONE SOURCE TRACK, so the export report can name the loss rather than count a total.
struct TrackConsolidation {
  int track = 0;              // 0-based SOURCE track index
  int destination = -1;       // 0-based destination track that received its first note, or -1 if none
  int noteEvents = 0;         // notes the source track held
  int notesKept = 0;          // notes placed on a destination (or kept in place, for a destination track)
  int notesDropped = 0;       // notes that fit on no destination
  int tiesCopied = 0;         // tie events carried with the placed notes
  int controlEventsCopied = 0;
  int controlEventsDropped = 0;  // conflicting per-voice writes, plus every loop/jump event
  // PROGRAM CHANGES WRITTEN FOR MERGED NOTES on this source track: a PSX track carries its instrument as a
  // 0xA1 command on its own stream, and a note moved onto another track's voice would otherwise sound with
  // the destination's instrument. Each insertion is counted here AND in `controlEventsCopied`, because the
  // source track's program change was carried - just as an inserted command rather than a copied one.
  int programChangesInserted = 0;
};

// THE WHOLE MERGE. `notesKept + notesDropped` equals the source's note count; `perSourceTrack` is one entry
// per source track in track order, destinations included (with `notesDropped == 0`).
struct ConsolidateReport {
  int sourceTracks = 0;
  int outputTracks = 0;
  int maxTracks = 0;
  int noteEvents = 0;
  int notesKept = 0;
  int notesDropped = 0;
  int tiesCopied = 0;
  int controlEventsCopied = 0;
  int controlEventsDropped = 0;
  // PROGRAM CHANGES INSERTED SO MERGED NOTES KEEP THEIR OWN INSTRUMENT (see TrackConsolidation).
  int programChangesInserted = 0;
  std::vector<TrackConsolidation> perSourceTrack;
  // Printable lines (ASCII, untranslated diagnostics like the importers' reports). Empty is the clean case.
  std::vector<std::string> diagnostics;
};

// THE HELPER. `maxTracks` is the target's hardware channel count (8 for the S-DSP, 24 for the SPU); the rule
// above runs only when `source.tracks.size() > maxTracks`. `out` may be null.
[[nodiscard]] Sequence consolidateTracks(const Sequence& source, int maxTracks, ConsolidateReport* out);

}  // namespace akseq::codec::akao
