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
//   * Length-changing edits ARE supported now, but only the ones that preserve the timeline:
//     `insertNote` subdivides and `deleteNote` merges, and both refuse when the format cannot express
//     the resulting durations. Arbitrary re-timing — moving a note to a different tick, changing
//     tempo, restructuring a track — is still not done, because those change the timeline rather than
//     the bytes and need a musical decision behind them.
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
#include <functional>
#include <span>
#include <string>
#include <utility>
#include <vector>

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

// The SOUNDING lengths this note can actually take, in ticks, ascending.
//
// The eleven table values are delta times, and the sounding length is the delta plus the note's own
// context adjustment - typically -2, and different under slur or legato. So the achievable set depends
// on the note, and a caller that clamps a request to the raw table is asking for 192 when only 190
// exists. That is exactly what the app's resize did, and the core rightly refused every drag past the
// maximum. Exposed so the UI snaps to the real set instead of re-deriving it and disagreeing.
[[nodiscard]] std::vector<int> achievableDurations(const Sequence& seq, std::size_t track,
                                                   std::size_t eventIndex);

// Transpose every note in one track by `semitones`, skipping (not clamping) notes that would leave
// their octave. Returns how many notes actually moved, so a caller can report the gap rather than
// imply the whole track moved.
[[nodiscard]] std::size_t transposeTrack(Sequence& seq, std::size_t track, int semitones);

// Transpose every track. Returns the number of notes moved; notes that would cross an octave are
// left alone and counted in `skipped`.
[[nodiscard]] std::size_t transposeAll(Sequence& seq, int semitones, std::size_t* skipped = nullptr);

// ---------------------------------------------------------------------------
// Meter
// ---------------------------------------------------------------------------

// A time signature change. Like a note edit this is LENGTH-PRESERVING: the 0xFD event carries
// (ticksPerBeat, beatsPerMeasure) in its two operand bytes, so only those bytes move and the pointer
// table, the overlays and the container header are untouched.
//
// The DENOMINATOR is not stored. The sequence stores ticks per beat and the denominator follows from
// it as `(ppqn * 4) / ticksPerBeat`, which is the reference implementation's formula. So a caller
// asks for 6/8 and this converts: ticksPerBeat = ppqn*4/8 = 24.
struct MeterChange {
  std::size_t track = 0;
  std::size_t eventIndex = 0;
  std::uint32_t offset = 0;
  int ticksPerBeatBefore = 0;
  int ticksPerBeatAfter = 0;
  int numeratorBefore = 0;
  int numeratorAfter = 0;
  int denominatorBefore = 0;
  int denominatorAfter = 0;
};

// Change the sequence's FIRST TimeSignature event, which is the one the transport displays.
//
// Fails with UnsupportedValue when the sequence declares no meter at all - there is no byte to edit
// and adding one would change the sequence's length - or when the denominator does not divide
// `ppqn * 4` evenly, because the format cannot express it.
[[nodiscard]] Result<MeterChange> setTimeSignature(Sequence& seq, int numerator, int denominator);

// What a sequence declares, for a transport that has to show it.
[[nodiscard]] bool findTimeSignature(const Sequence& seq, int* ticksPerBeat, int* numerator,
                                     int* denominator);

// The meters that actually occur across the fixture set, as (numerator, denominator) pairs, so a
// chooser offers real musical options rather than arbitrary numbers.
[[nodiscard]] std::span<const std::pair<int, int>> knownMeters() noexcept;

// ---------------------------------------------------------------------------
// Tempo
// ---------------------------------------------------------------------------

// The tempo is not stored as a BPM either. The 0xE8 event carries a 16-bit PERIOD, and the BPM
// follows from it through the SPU clock:
//
//   bpm = 60 / (ppqn * (65536 / period) * (freq / clock)),  freq = 0x43D1, clock = 33868800 / 8
//
// inverting that:
//
//   period = 65536 * ppqn * (freq / clock) * bpm / 60
//
// A period is a whole number, so a requested tempo is QUANTISED to the nearest one the format can
// express. `bpmAfter` reports what was actually achieved rather than what was asked for, because on a
// slow song one step of period is worth a noticeable fraction of a BPM and silently showing the
// request would be a lie.
struct TempoChange {
  std::size_t track = 0;
  std::size_t eventIndex = 0;
  std::uint32_t offset = 0;
  std::uint16_t periodBefore = 0;
  std::uint16_t periodAfter = 0;
  double bpmBefore = 0.0;
  double bpmAfter = 0.0;
  double bpmRequested = 0.0;
};

// Change the sequence's FIRST Tempo event, which is the one playback starts from.
//
// Fails with UnsupportedValue when the sequence declares no tempo - there is no byte to edit and
// adding one would change the sequence's length.
[[nodiscard]] Result<TempoChange> setTempo(Sequence& seq, double bpm);

// What a sequence declares, for a transport that has to show it.
[[nodiscard]] bool findTempo(const Sequence& seq, std::uint16_t* period, double* bpm);

// The period that produces a given BPM, and the BPM a period produces. One definition, used by the
// editor and by the playback map, so an edited tempo cannot mean one thing when written and another
// when played.
[[nodiscard]] std::uint16_t periodForBpm(double bpm, int ppqn) noexcept;
[[nodiscard]] double bpmForPeriod(std::uint16_t period, int ppqn) noexcept;

// ---------------------------------------------------------------------------
// Note insertion and deletion - the length-changing edits
// ---------------------------------------------------------------------------

// A note in AKAO VERSION_1_0 is ONE byte, and that byte carries its own duration: it is
// `pitchClass * 11 + durationIndex`, and the duration comes from a fixed 11-entry table. The tick of
// every later event is the running sum of those durations, so inserting a byte in the middle of a
// track would move every note after it.
//
// Both operations below therefore PRESERVE THE TIMELINE. A note is inserted by SUBDIVIDING its
// predecessor's time and deleted by MERGING into it, so the total across the edit is unchanged and
// every other event keeps the tick it had. That is the difference between "insert a note" and "move
// the rest of the song", and it is the invariant the verification asserts.
//
// The split is only possible when BOTH resulting durations are expressible in the table
// (192, 96, 48, 24, 12, 6, 3, 32, 16, 8, 4). When they are not, the operation is REFUSED rather than
// rounded, because a rounded duration silently retimes the track.
//
// Note the field that matters for timing is `deltaTime` (the tick advance the byte encodes), not
// `duration` (the sounding length, which is `deltaTime - 2` unless the track is slurred or legato).
struct NoteEdit {
  std::size_t track = 0;
  std::size_t eventIndex = 0;  // the event inserted, or the one removed
  std::uint32_t offset = 0;    // where it was inserted, or where the removed one was
  int delta = 0;               // +1 byte inserted, -1 removed
  int predecessorTicksBefore = 0;
  int predecessorTicksAfter = 0;
  int insertedTicks = 0;
  int key = -1;
};

// A length-changing edit moves every byte after `at`. Recorded so the export can move the source
// image in step with the sequence, keeping preserved (unmodelled) bytes pointing at the code they
// came from rather than at whatever slid into their place.
struct Shift {
  std::uint32_t at = 0;    // sequence-relative offset
  std::int32_t delta = 0;  // +1 or -1
};

// Insert a note of `key` immediately before event `eventIndex`, by halving its predecessor. The
// predecessor must be a note, tie or rest with enough time to split, and the key must land inside
// the octave in force at that point.
[[nodiscard]] Result<NoteEdit> insertNote(Sequence& seq, std::size_t track, std::size_t eventIndex,
                                          int key, std::vector<Shift>* shifts);

// Remove event `eventIndex` and give its time to its predecessor, so nothing after it moves. Only a
// note, tie or rest can be removed this way, and only when the merged duration is expressible.
[[nodiscard]] Result<NoteEdit> deleteNote(Sequence& seq, std::size_t track, std::size_t eventIndex,
                                          std::vector<Shift>* shifts);

// ---------------------------------------------------------------------------
// Moving a note IN TIME - what the sequencer tab's note drag needs
// ---------------------------------------------------------------------------

/// What a time move did, in the numbers the user can check: where the note was, where it landed, and
/// how far it actually travelled. `movedTicks` differing from the request is the normal case, not an
/// error - see the contract below.
struct NoteMove {
  std::size_t track = 0;
  std::size_t eventIndex = 0;   // the note's index AFTER the move, which can differ from before
  std::size_t wasEventIndex = 0;
  std::int32_t tickBefore = 0;
  std::int32_t tickAfter = 0;
  std::int32_t requestedTick = 0;
  // The signed distance actually achieved. Zero means the note could not move at all: the nearest
  // expressible position was the one it was already at.
  std::int32_t movedTicks = 0;
  // The events that had to move with the note (the control events that shared its tick), and how many.
  std::size_t carriedEvents = 0;
};

/// Move a note's START to `newTick`, keeping the rest of the track's timeline exactly where it was.
///
/// WHY THIS IS A DELTA REDISTRIBUTION AND NOT A TICK ASSIGNMENT.
///
/// In AKAO VERSION_1_0 a note byte IS its duration: the byte is `pitchClass * 11 + deltaIndex`, and the
/// delta comes from a fixed ELEVEN-entry table (192, 96, 48, 24, 12, 6, 3, 32, 16, 8, 4). Every event's
/// tick is the running sum of those deltas. So a note cannot simply be given a new tick; its time has to
/// come from somewhere and go somewhere. This hands time between the note and the timed event BEFORE it:
/// a LATER move lengthens the predecessor's delta and shortens the note's, an EARLIER move shortens the
/// predecessor's and lengthens the note's. Either way the pair's sum is conserved, so every event after
/// the note keeps the tick it had - the same invariant `insertNote` and `deleteNote` hold. An edit that
/// retimes the rest of the track is not a move, it is a rewrite.
///
/// BOTH DIRECTIONS ARE EXPRESSIBLE AND SUPPORTED. The 2026-11-06 morning version swept only a shrinking
/// predecessor, so every candidate distance was negative: a drag to the right was refused, or snapped to
/// the nearest earlier position. That was reported by the owner as "I'll move a note and then it doesn't
/// actually move to where I moved it to" and is fixed here.
///
/// WHAT THAT COSTS, STATED PLAINLY. Only the eleven table values are expressible, so an arbitrary drag
/// distance cannot always be honoured. This SNAPS to the nearest expressible distance in the requested
/// direction and reports the result in `movedTicks` and `tickAfter` rather than rounding silently - a
/// caller that wants to know whether the pointer landed where the user aimed reads those two fields and
/// compares. When the format offers no non-zero distance at all (e.g. both deltas are the same single
/// table value, so the sum cannot be re-split), the move is REFUSED rather than reported as a successful
/// no-op: a gesture that changed nothing must not look like one that worked.
///
/// THE NOTE'S ARTICULATION ADJUSTMENT IS PRESERVED. The delta index changes (that is the movement) but the
/// duration adjustment the decoder applied - slur, legato, or a FixedDuration overwrite - is measured
/// from the note as decoded and re-applied, exactly as `setNoteDuration` does, so a move cannot silently
/// re-articulate a note. Because the note's own delta is the span to the NEXT event, the sounding END
/// stays where it was and the written length grows for an earlier move / shrinks for a later one.
///
/// THE NOTE'S OWN CONTROL EVENTS TRAVEL WITH IT. A volume, pan or envelope cue written on the same tick
/// as the note is part of that note's attack; leaving it behind would move a note out from under its own
/// expression. Every event that shares the note's tick and does not itself advance time is carried along
/// and reported in `carriedEvents`.
///
/// REFUSALS, each for a reason rather than for safety in general:
///   * the event is not a note - `Code::UnknownOpcode`;
///   * there is no preceding event that advances time, so the note is already at tick 0 and there is
///     nowhere for the time to come from - `Code::UnsupportedValue`;
///   * a branch or counted-loop marker (0xF0/0xEF/0xC8/0xC9) lies BETWEEN the predecessor and the note -
///     `Code::UnsupportedValue`. This edit never moves a byte (it swaps two delta VALUES, so every offset
///     and byte-addressed target stays valid); what it does change is the TICK of everything in that span,
///     so a loop/branch boundary inside it would be retimed. That is the narrow, real limitation, reported
///     rather than worked around. A marker anywhere else in the track does NOT refuse the move: the earlier
///     whole-track refusal made every note of every FF7 song immovable, which is why the UI bypassed this
///     primitive with a direct tick write - and that bypass is the user's "moving notes breaks later notes".
[[nodiscard]] Result<NoteMove> moveNoteStart(Sequence& seq, std::size_t track,
                                             std::size_t eventIndex, std::int32_t newTick);

// Move a note to ANY key, crossing octaves when it has to.
//
// `setNoteKey` is limited to the note's current octave because a note byte stores only a pitch class
// within an octave - the octave itself comes from the last 0xA5/0xA6/0xA7. Moving further therefore
// needs an octave event, and inserting one is safe for a reason worth stating:
//
//   ONLY NOTE, TIE AND REST BYTES ADVANCE THE TICK. Control events carry no timing, so inserting an
//   octave change before a note and restoring the previous octave after it moves nothing. The edit is
//   timeline-preserving by construction rather than by a duration split that could fail.
//
// It does change the sequence length, so the shifts are reported for the export and for undo.
[[nodiscard]] Result<NoteChange> setNoteKeyAcrossOctaves(Sequence& seq, std::size_t track,
                                                         std::size_t eventIndex, int newKey,
                                                         std::vector<Shift>* shifts);

// Insert a control event (opcode plus up to two operand bytes) before `eventIndex`, keeping the
// timeline intact and shifting every later offset. Exposed because it is the primitive the octave
// crossing is built from, and it is worth being able to assert on its own.
[[nodiscard]] Result<NoteEdit> insertControlEvent(Sequence& seq, std::size_t track,
                                                  std::size_t eventIndex, std::uint8_t opcode,
                                                  std::uint8_t operand0, std::uint8_t operand1,
                                                  std::vector<Shift>* shifts);

// The same, with an EXPLICIT operand count and mnemonic, for the opcodes whose width the caller knows
// because it is writing them (the effect rack's own 0xC2/0xC3/0xEA/0xBC/0xBD/0xBE).
//
// WHY THE WIDTH IS A PARAMETER RATHER THAN LOOKED UP. `insertControlEvent` above refuses anything but
// 0xA5 precisely so it never GUESSES an operand count - the decoder has the table and the editor does
// not. This overload keeps that property: the caller states the count, and a caller that states it
// wrongly produces an event that overlaps its neighbour, which the encoder reports as "two events
// claiming one byte" rather than silently corrupting the stream. Zero operands is legal (0xC3 ReverbOff
// is a bare byte); the span shifted is 1 + operands, which is what the byte layout actually is.
[[nodiscard]] Result<NoteEdit> insertControlEventBytes(Sequence& seq, std::size_t track,
                                                       std::size_t eventIndex, std::uint8_t opcode,
                                                       std::span<const std::uint8_t> operands,
                                                       const char* mnemonic,
                                                       std::vector<Shift>* shifts);

// ---------------------------------------------------------------------------
// Editing ONE effect-control event: the effect rack's node gestures (2026-10-20)
// ---------------------------------------------------------------------------
//
// WHY THIS IS NOT "SET THE TICK". AKAO is a delta stream: the clock advances only at note/tie/rest bytes, so
// a control event's tick is a NOTE-BOUNDARY tick (the running total when the event sits in the stream), never
// a free number. Moving one therefore means REORDERING the event to another boundary. This primitive snaps to
// the nearest boundary (tick 0, the start of any timed event, the track's last tick) and reports where it
// landed, instead of inventing rests or splitting a note - both of which would change the timeline the user
// did not ask to change. The boundaries are the model's own, so a moved node lands where the audio can put it.
struct ControlEventEdit {
  std::size_t track = 0;
  std::uint32_t offset = 0;  // the event's offset before the edit
  int tickBefore = 0;
  int tickAfter = 0;
  int requestedTick = 0;
  bool deleted = false;
  int bytes = 0;             // the event's width: 1 + its operand count
  // The event's offset AFTER the edit. A move REORDERS the bytes (the moved event's offset is its new
  // byte position — 22df8bb), so a UI that remembers a selection by the old offset cannot follow it
  // without this: the rack's restore used to leave the editor on a different node after every drag.
  std::uint32_t offsetAfter = 0;
};

// Move the control event at `offset` to the nearest note-boundary tick to `newTick`. The event's bytes do not
// move, so no offset shifts are produced; the event is reordered in the track's event list and its tick is
// set to the snapped boundary. Refuses a non-control event (a note owns time; moveNoteStart is its gesture).
[[nodiscard]] Result<ControlEventEdit> moveControlEventToTick(Sequence& seq, std::size_t track,
                                                              std::uint32_t offset,
                                                              std::int32_t newTick);

// Delete the control event at `offset`. This is a LENGTH-CHANGING edit: every byte after the event moves down
// by the event's width, so every later offset, branch destination and loop point is shifted - the same
// bookkeeping every other length-changing edit does. The shifts are reported for undo and for the export
// (a preserved source byte must follow the model's own layout). Refused when a branch targets the removed
// bytes, rather than silently retargeting someone's jump.
[[nodiscard]] Result<ControlEventEdit> deleteControlEvent(Sequence& seq, std::size_t track,
                                                          std::uint32_t offset,
                                                          std::vector<Shift>* shifts);

// Set ONE operand byte of the control event at `offset` (0-based index). The caller owns the field's meaning
// and range; this writes the byte and keeps the event's `operand`/`signedOperand` convenience fields in step
// with the decoder's own layout (1 operand: raw[0]; 2: little-endian pair; 3: raw[0] plus le16 at +1).
// Refused past the event's operand count.
[[nodiscard]] Result<ControlEventEdit> setControlEventOperand(Sequence& seq, std::size_t track,
                                                              std::uint32_t offset, int operandIndex,
                                                              int value);

// Replace an existing control/tempo event's opcode and operand bytes at `offset` in place, shifting later
// offsets if the byte width changes.
[[nodiscard]] Result<ControlEventEdit> replaceControlEventBytes(Sequence& seq, std::size_t track,
                                                                std::uint32_t offset,
                                                                std::uint8_t newOpcode,
                                                                std::span<const std::uint8_t> newOperands,
                                                                const char* mnemonic,
                                                                std::vector<Shift>* shifts);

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
  // WHAT THE LAYOUT HAD TO SAY ABOUT ITSELF. An image-less model's layout can only report a problem
  // through `Sequence::diagnostics`, and those were dropped here - so a track whose timing could not be
  // expressed in AKAO's delta table was written with NO timing bytes at all and the export looked
  // successful. That is exactly how "the FF3 decay is still not working" stayed hidden: every
  // `0xA3 Volume` ended up adjacent, the stream's clock never advanced, and nothing told the caller.
  // The notes are carried verbatim so a caller, and the user, can see them.
  std::vector<std::string> layoutNotes;
};

// A CALLER-SUPPLIED REWRITE OF THE EXPORTED IMAGE, applied after the edited sequence has been patched
// into the flattened image and before the container is written.
//
// WHY IT EXISTS. One export cannot be expressed inside this file: replacing the SAMPLE BANK - the FF4
// import's "Replace Soundbank" - needs `akseq::play::AkaoBank` and the bank layout, and `edit` must not
// depend on `play` (the chip layer is optional, so a dependency here would break `AKSEQ_NO_CHIP`
// builds). The caller owns that knowledge; this is the seam it comes through.
//
// A rewrite forces the SELF-CONTAINED container, because a replaced bank lives in the merged program:
// an overlay that still names its `.psflib` would have the library's own bank overlaid back on top.
// Return false with a reason to abort the export; the reason reaches the user.
using ImageRewrite = std::function<bool(std::vector<std::uint8_t>& image, std::string* error)>;

// Re-encode `edited` and write a new PSF built from `sourcePath`'s container.
//
// `flattened` must be the flattened program the edited sequence was decoded from, so the overlay
// can supply the bytes the model does not determine. The container's tags, reserved bytes and
// version are preserved; the program is recompressed because it changed, and the CRC recomputed.
// Write `edited` back out as a PSF, patching the sequence into the song's OWN program (never a shared
// library) and re-serialising the container.
//
// `shifts` reports any length-changing edits made since the decode. A note inserted or removed moves
// every byte after it, so both the song's program and the flattened source it was decoded from must
// move by the same amount at the same relative position - otherwise an unmodelled byte preserved from
// the source would be read from wherever happened to slide into its place. Pass an empty list for a
// length-preserving edit.
// TAGS THE CALLER WANTS THE WRITTEN CONTAINER TO CARRY, in order, applied after the source's own tags are
// copied in. EMPTY IS THE DEFAULT AND MEANS "the source's tags are the song's", which is right for a pure FF7
// edit: the file being rewritten IS the song.
//
// IT IS NOT RIGHT FOR AN IMPORT, and that is the defect this parameter exists for. An FF4/FF5/FF6/NES import
// is written into an FF7 HOST container (`FF7PSF/101 The Prelude.minipsf`), so the export inherits the host's
// `title`, `length`, `fade` and `comment`: MEASURED on `218 The Silent Beyond`, the exported file came out
// titled "The Prelude" with `length = 4:19`, `fade = 9` and `comment = Opening Credits`, i.e. a 268-second
// playback window against the 304.7 seconds the application computes for the imported song. The Export
// dialog already collects the right values (its PSF tab is prefilled with the song's own title and the
// Player's own total), and nothing passed them here.
using ExportTagOverrides = std::vector<std::pair<std::string, std::string>>;

[[nodiscard]] Result<ExportReport> exportSong(const std::filesystem::path& sourcePath,
                                              const Sequence& edited,
                                              std::span<const std::uint8_t> flattened,
                                              const std::filesystem::path& outPath,
                                              std::span<const Shift> shifts = {},
                                              const ImageRewrite& rewriteImage = {},
                                              const ExportTagOverrides& tagOverrides = {});

}  // namespace akseq::edit
