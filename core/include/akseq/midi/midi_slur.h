// Akao Sequencer — AUTO-SLUR for imported MIDI source tracks (midi_slur.h).
//
// THE REQUEST (2026-11-04, the Cloud Smiles import round), verbatim:
//   "The strings / brass / winds should all be using Slur, but the piano has chords and slurring wouldn't
//    work for it so it should be split up.. and then the harp has overlapping notes but should not be
//    slurred as well.. it will be hard for our converter to know when to and when not to use slur."
//
// WHAT A SLUR DOES, from what this repo has MEASURED - the law below is built on these, not on a guess:
//   * 0xCC SlurOn / 0xCD SlurOff are per-track, STICKY state: the state at a note's own byte decides what
//     that note does (akao_seq.cpp:459-460 reads the opcodes; player.cpp:1328-1338 walks a track in order
//     and records the flag as of each note). A rest or 0xCD clears it (akao_effect_map.h:42-44, measured
//     on the real V3_2 driver; akao_effect_map.cpp:466-482 keeps 0xCD an identity byte because of that).
//   * A note STARTED with the flag set is RETUNED into the next note at its end - a PITCH write, no
//     KEYOFF and no KEYON, so the sample and its loop carry over (akao_effect_map.h:42-44). The editor's
//     player reimplements exactly that: a note is slurred when the flag is set AND the previous note's end
//     is at or after this note's tick (player.cpp:1353, `slurOfTrack[t] && prevNoteEndOfTrack[t] >=
//     e.tick`); the previous note-off is retargeted to this note's end and no second one is pushed
//     (player.cpp:1483-1498). `edit::slur_spans` is the same rule for the notation pane
//     (edit/slur_spans.cpp:44-54).
//   * While slur or legato is in force the driver's TWO-TICK NOTE CUT is suppressed (akao_seq.cpp:278-279
//     subtracts the 2 ticks only when `!slur && !legato`; tests/akao_encode.cpp:1077-1133 pins the bytes:
//     a single note after 0xCC sounds 4 ticks instead of 2, and 0xCD restores the cut).
//
// THE LAW THIS MODULE ENCODES (conservative, per SOURCE track, pure and deterministic):
//   1. GROUP BY SOURCE TRACK. A Format-1 MIDI file is a set of source tracks and each one is normally one
//      instrument's part - "the strings", "the piano" - which is the unit the request talks about. The
//      caller passes the SMF track index the parse already carries (`RawEvent::sourceTrack`, midi_smf.h).
//   2. A TRACK IS ELIGIBLE ONLY IF IT IS ONE SOUNDING VOICE. Two structures make a track polyphonic:
//        * two notes starting on the SAME tick - a chord: one voice cannot slur two simultaneous notes
//          (the user's Piano);
//        * a note still sounding when a LATER note starts, where the later note is not simply the next
//          note in tick order - a held voice under a moving line (the user's Harp, whose arpeggio notes
//          ring across the following notes).
//      A LEGATO OVERLAP between one note and the next is ALLOWED, and is not polyphony - it is the MIDI
//      sequencer's own way of writing legato, and the player already treats it as the slur condition
//      (`prevNoteEnd >= tick`, player.cpp:1353). THIS IS THE ONE RELAXATION FROM THE DRAFT LAW'S "refuse
//      any overlap", and measurement forces it: on the user's own file EVERY string, brass and wind part
//      overlaps itself somewhere (Flute: 9 legato overlaps, up to 21 model ticks; Strings 2: 78, up to 23;
//      Strings 1: 32, up to 17; Horn 1: 5, one of 291) while the Piano (529 same-tick notes, up to 4
//      voices sounding at once) and Harp (up to 4 sounding at once) fail the two structural tests.
//      Refusing legato overlaps would slur NONE of the parts the request names. The refusal is still
//      whole-track and conservative: one chord or one held voice anywhere drops the track's whole plan.
//   3. WITHIN AN ELIGIBLE TRACK a slur transition joins consecutive notes whose spans touch or overlap:
//      next.tick <= prev.tick + max(prev.duration, 1) + maxGapTicks. Both halves are the player's own
//      condition: the flag must be armed at the ONSET of the note being retuned INTO, and the PREVIOUS
//      note must still be sounding (or end exactly at) that tick (player.cpp:1351-1353; the same test in
//      edit/slur_spans.cpp:47). A positive gap breaks the chain - the player does not retune across air,
//      and the real driver clears the flag at a rest (akao_effect_map.h:44) - so maxGapTicks > 0 is only
//      meaningful for a caller that also CLOSES the gap in the model it writes (see SlurOptions).
//   4. A RUN IS MAXIMAL AND AT LEAST TWO NOTES. A single note is never slurred: there is nothing to retune
//      from, and the player requires the first note after SlurOn to play normally (player.cpp:810-814
//      records the bug where slurring the first note silenced it). A gap ends the run and is counted.
//   5. offTick IS THE END OF THE RUN'S LAST NOTE - `last.tick + max(last.duration, 1)` - NOT its start:
//        * every note after the first is retuned INTO, so the flag must be armed at its onset
//          (player.cpp:1353, 1470-1498). A SlurOff at the last note's own start would be ordered BEFORE
//          that note (the importer's rank puts controls before notes at one tick: midi_import.cpp:493
//          `eventRank`, applied in the stable sort at midi_import.cpp:2042-2046), which turns the last
//          note back into a re-attack and lets the previous note-off cut it.
//        * the run must be RELEASED after the last note has sounded, so following material does not
//          inherit the flag (akao_effect_map.h:44: the flag "persists across notes"). The repo's own
//          notation fixture writes the pair that way: 0xCC, note at tick 0, note at tick 48, 0xCD at
//          tick 96 - the CD sits at the LAST note's END (tests/slur_layout.cpp:141-145).
//        * encoder reason: a note byte owns the time of its own span (akao_encode.cpp:410-412,
//          `spanOfOwnTime`). An event dropped at a note's own tick after it is "inside" the sounding note
//          and makes the encoder shorten the note's byte and patch the rest with ties, changing the
//          articulation (akao_encode.cpp:795-838); at the note's END it is an ordinary boundary
//          (akao_encode.cpp:840-885) and the note is written at its full span.
//      The importer should emit 0xCC at `onTick` (same tick as the first note; rank 0 orders it before
//      the note) and 0xCD at `offTick` (the first tick at which nothing of the run sounds).
//   6. EVERY RUN IS SELF-CONTAINED: the plan gives both ticks for each run and the caller emits both
//      commands per run. No state is carried from one run to the next, which is what makes the plan safe
//      to apply per lane after the importer's (channel, source-track) lane split - a run whose notes land
//      on two lanes can be split at the program change without the two halves disagreeing about state.
//
// WHAT THIS DOES NOT DO. It does not look at programs, velocity, note keys, target capabilities or the
// patch choice. Targets whose row says Legato is Native can use the plan (the PS1 family,
// target_effects.cpp:50); a target that bakes legato into note lengths must not (target_effects.cpp:83).
// It does not rewrite durations or emit events - the importer owns that. For a run the importer should
// write each note's `deltaTime` as `next.tick - this.tick` (so the spans touch, which is the condition the
// player retunes on, player.cpp:1353) and NOT bake the 2-tick cut into a note inside the armed window,
// because the cut is suppressed there (akao_seq.cpp:278-279). It does not decide that a track SHOULD be
// slurred - only that the law makes a coherent slur chain out of what the file wrote.

#ifndef AKSEQ_MIDI_MIDI_SLUR_H
#define AKSEQ_MIDI_MIDI_SLUR_H

#include <cstdint>
#include <string>
#include <vector>

namespace akseq::midi {

// One note to consider for slurring, in the model's tick domain (48 PPQN).
struct SlurNote {
  // The SMF MTrk this note came from (`RawEvent::sourceTrack`), 0-based in file order. Notes are grouped
  // and judged per source track: a channel can hold several parts in a Format-1 file, a source track
  // cannot (the user's file has Flute Alt, Trumpet and Harp all on channel 0).
  int sourceTrack = 0;
  std::int32_t tick = 0;  // note-on tick
  // The SOUNDING span, already holding any tie/pedal extension the caller applied. The player clamps it
  // with `std::max(e.duration, 1)` (player.cpp:1352), and so does this planner: a span of 0 costs one tick.
  std::int32_t duration = 1;
  int key = 60;        // diagnostic text only; the law is pitch-independent
  int velocity = 127;  // unused by the law; carried so a caller can pass its note record through
};

struct SlurOptions {
  // Largest GAP, in model ticks, between the previous note's end and the next note's onset at which the
  // two are still planned as one slur transition. Default 0 = the spans must touch or overlap.
  //
  // A POSITIVE VALUE ONLY MAKES SENSE WITH A CALLER THAT CLOSES THE GAP. The player's slur condition is
  // `prevNoteEnd >= e.tick` (player.cpp:1353) and the real driver clears the flag at a rest
  // (akao_effect_map.h:44), so a run that spans air will be ARMED but not retuned - no slide into the next
  // note, only the suppression of the 2-tick cut - unless the caller extends the earlier note's span to
  // the next onset before it writes the model. Measured on the user's Cloud Smiles file: its string,
  // brass and wind parts carry 1-tick notation gaps between otherwise legato notes (the notes are written
  // 1 model tick apart instead of touching); with the default 0 the file gets 176 short runs over 586 of
  // the 891 notes on eligible tracks, while maxGapTicks = 1 (with those 1-tick gaps closed) gets 73 long
  // runs over 786 notes. One tick at 48 PPQN is below the driver's own default articulation (a 2-tick
  // cut), which is why treating it as legato is defensible; that decision belongs to the importer.
  int maxGapTicks = 0;
  // The smallest run the plan will emit. A value below 2 is treated as 2: a one-note slur cannot exist
  // (there is nothing to retune from, player.cpp:810-814).
  int minRunNotes = 2;
};

// One planned slur: notes `noteIndexes` are connected, and the caller emits 0xCC SlurOn at `onTick` and
// 0xCD SlurOff at `offTick`.
struct SlurRun {
  int sourceTrack = 0;
  std::int32_t onTick = 0;   // first note's onset; emit SlurOn immediately before that note's event
  std::int32_t offTick = 0;  // LAST note's end (tick + max(duration,1)); emit SlurOff after the last note
  int notes = 0;             // == static_cast<int>(noteIndexes.size())
  // The indexes into the `notes` vector passed to planSlurs, in run (tick) order. The importer maps each
  // index to the model track that note was placed on; a run may need splitting there (a program change
  // mid-run can move later notes to another lane), and the indexes are what make that possible.
  std::vector<int> noteIndexes;
};

struct SlurPlan {
  // Runs in a deterministic order: source track ascending, then tick ascending.
  std::vector<SlurRun> runs;
  // Deterministic English lines for the import report: a summary first, then one line per source track
  // that carried notes (eligible or refused). The converter renders them; nothing here is parsed back.
  std::vector<std::string> lines;
  int tracksConsidered = 0;          // source tracks that carried at least one note
  int tracksSlurred = 0;             // tracks with at least one run
  int tracksRefusedPolyphonic = 0;   // whole track refused: a chord or a sustained voice under a line
  int transitionsRefusedGap = 0;     // adjacent note pairs on eligible tracks that air separates
  int notesSlurred = 0;              // notes inside a run
};

// Decide the slur runs for `notes`. Pure and deterministic: the same vector and options always produce
// the same plan, lines included. See the header comment for the law and its evidence.
[[nodiscard]] SlurPlan planSlurs(const std::vector<SlurNote>& notes, const SlurOptions& options);

}  // namespace akseq::midi

#endif  // AKSEQ_MIDI_MIDI_SLUR_H
