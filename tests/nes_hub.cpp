// Unit test for the FF1 → document model landing (docs/40 §3's first hub commitment).
//
//  1. NOTHING BESPOKE, NOTHING TARGET-SHAPED: the landed song is an `akao::Sequence` whose
//     `driver` is `Nes`, every event carries a canonical `Category` (never `Unknown`), the source's
//     own byte sits in `opcode`/`raw`, and a consumer switching on AKAO opcodes has been told not to.
//  2. THE TICKS ARE THE MASTER'S: one NES tick is two master ticks (docs/39 §1), so a note written
//     as 192 frames lands as a 384-tick span and the pass ends where the source's frame count says.
//  3. LOOPS ARE EDGES, NOT REPLAYS: the decoder's trace contains a counted loop's body once per
//     play; the landing keeps the first visit and closes the body with `LoopUntil` whose `operand`
//     is the NORMALIZED play count (n+1) and whose `target` is the `LoopStart`'s event index — and
//     an unbounded `$D0` becomes `LoopForever` onto the same index.
//  4. FF1's PER-CHANNEL TEMPO SURVIVES: each track keeps its own `TempoTable` events, and the tally
//     says how many tracks carried one.
//
// Fixture-free: every stream is built inside the test.

#include "akseq/codec/nes/nes_hub.h"

#include "akseq/chip/nes_apu.h"
#include "akseq/codec/nes/nes_bank.h"
#include "akseq/codec/nes/nes_ff1.h"
#include "akseq/codec/nes/nes_to_akao.h"
#include "akseq/hub/document.h"
#include "akseq/play/hub_schedule.h"
#include "akseq/play/nes_apu_renderer.h"

#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstdio>
#include <string>
#include <vector>

namespace {

using akseq::codec::akao::Category;
using akseq::codec::akao::Event;
using akseq::codec::akao::SourceDriver;
using akseq::codec::nes::decodeFf1Song;
using akseq::codec::nes::decodeFf2Track;
using akseq::codec::nes::decodeFf3Song;
using akseq::codec::nes::ff1ToHub;
using akseq::codec::nes::ff2ToHub;
using akseq::codec::nes::ff3ToHub;
using akseq::codec::nes::Ff2Channel;
using akseq::codec::nes::Ff2Song;
using akseq::codec::nes::NesHubSong;

int g_checks = 0;
int g_failures = 0;

void check(bool condition, const std::string& message) {
  ++g_checks;
  if (!condition) {
    ++g_failures;
    std::printf("  FAIL: %s\n", message.c_str());
  }
}

void checkEq(long long actual, long long expected, const std::string& message) {
  ++g_checks;
  if (actual != expected) {
    ++g_failures;
    std::printf("  FAIL: %s (actual %lld, expected %lld)\n", message.c_str(), actual, expected);
  }
}

std::vector<std::uint8_t> makeBank() { return std::vector<std::uint8_t>(0x4000, 0x00); }

void place(std::vector<std::uint8_t>& bank, std::size_t at, std::vector<std::uint8_t> bytes) {
  for (std::size_t i = 0; i < bytes.size(); ++i) bank[at + i] = bytes[i];
}

// The landed event at `index`, or nullptr so a bad index fails a check instead of crashing.
const Event* at(const NesHubSong& landed, std::size_t track, std::size_t index) {
  if (track >= landed.sequence.tracks.size()) return nullptr;
  const auto& events = landed.sequence.tracks[track].events;
  return index < events.size() ? &events[index] : nullptr;
}

void checkEvent(const NesHubSong& landed, std::size_t track, std::size_t index, Category category,
                const char* mnemonic, long long tick, const std::string& what) {
  const Event* event = at(landed, track, index);
  if (event == nullptr) {
    check(false, what + ": no such event");
    return;
  }
  check(event->category == category, what + ": category");
  check(std::string(event->mnemonic) == mnemonic, what + ": mnemonic is " + event->mnemonic);
  checkEq(event->tick, tick, what + ": tick");
}

void shapeTests() {
  std::printf(" shape\n");
  auto bank = makeBank();
  // Square 1: tempo table 0, octave 0, a 192-frame note ($58), a 192-frame rest ($C8), envelope
  // pattern 5, envelope speed $0C, then a counted `$D1` loop back to the note, then $FF.
  place(bank, 0x100, {0xF9, 0xD8, 0x58, 0xC8, 0xE5, 0xF8, 0x0C, 0xD1, 0x02, 0x81, 0xFF});
  // Square 2: octave, one whole note (length code 0), end.
  place(bank, 0x200, {0xD8, 0x50, 0xFF});
  // Triangle: ends immediately.
  place(bank, 0x210, {0xFF});
  const auto song = decodeFf1Song(bank, {0x8100, 0x8200, 0x8210}, 0x01);
  check(song.ok(), "the fixture song decodes");
  if (!song.ok()) return;
  const NesHubSong landed = ff1ToHub(*song);

  check(landed.sequence.driver == SourceDriver::Nes,
        "the landed sequence says its events are NES source bytes, not AKAO opcodes");
  checkEq(landed.sequence.ppqn, 48, "the master runs at PPQN 48");
  checkEq(static_cast<long long>(landed.sequence.tracks.size()), 3, "three channels, three tracks");
  checkEq(static_cast<long long>(landed.sequence.noteCount), 2, "two notes survive to the model");

  // The command stream, in the model's own vocabulary. The loop's body is landed ONCE.
  checkEvent(landed, 0, 0, Category::Tempo, "TempoTable", 0, "sq1 tempo");
  checkEvent(landed, 0, 1, Category::Control, "Octave", 0, "sq1 octave");
  checkEvent(landed, 0, 2, Category::Loop, "LoopStart", 0, "sq1 loop start");
  checkEvent(landed, 0, 3, Category::Control, "Volume", 0, "sq1 envelope attack level");
  if (const Event* first = at(landed, 0, 3)) {
    checkEq(first->operand, 15, "the curve starts at full volume, as a RAW 0..15 level");
  }
  checkEvent(landed, 0, 4, Category::Control, "Volume", 2, "sq1 envelope curve change 1");
  checkEvent(landed, 0, 5, Category::Control, "Volume", 4, "sq1 envelope curve change 2");
  checkEvent(landed, 0, 6, Category::Note, "Note", 0, "sq1 note");
  // THE FF1 ENVELOPE EXPANSION, WHICH ROUND 23 LEFT UNCOVERED. `$E0-$EF` IS FF1's only volume, and the
  // landing turns (pattern, `$F8` speed) into one Volume event per MASTER TICK the level changes on. The
  // note here starts before the stream's `$E5`/`$F8 0C`, so the driver's defaults (pattern 0, speed
  // index 0 = rate 0x80 = 16 steps/frame) are in force: a master tick is half a frame, so the pattern
  // reads 15 at the note's tick, 8 one tick in and 0 two ticks in. The operands are the RAW 0..15 levels
  // the codec scales ONCE.
  //
  // THE TICKS ARE THE POINT. This used to assert all three at tick 0, which pinned a real defect: the
  // landing truncated each step's time to whole frames (`masterTick(int(step * 8 / rate))`), so a fast
  // pattern's whole curve collapsed onto the note's own tick and — with the codec's same-tick order
  // putting the curve before the note — the note keyed on with the curve's LAST value, i.e. silence.
  // The user heard it as "the attacks of notes is missing" and "the volumes still aren't 100%".
  // AN FF1 SQUARE'S REST SUSTAINS ITS NOTE, and this fixture is the measurement of that decision.
  // docs/36 §2.4: a rest silences only the TRIANGLE; for the squares the hardware keeps the tone and its
  // volume macro running (`Music_ApplyLength_Rest` is the note path with the envelope restart removed).
  // The landing used to emit `Category::Rest` here, cutting a note the game sustains - docs/67 §12.4 #3
  // measured 507 such rests and 24.7 s of full-level audio missing across the corpus, which is also how
  // a note/rest alternation (a repeated figure, a trill) became staccato.
  //
  // So a square's rest now emits NO event of its own: it EXTENDS the last note's duration by the rest's
  // span, and the note byte covers it (the driver never re-attacks). The envelope curve over the rest is
  // deliberately NOT emitted yet: the codec writes a note as one byte and then stands at the note's end,
  // so a control the hub places inside an extended note is dragged to the note's end - measured on FF1
  // Ship, that took the round-trip peak error from 4 to 65 units. Holding the last level is the
  // approximate that is worth having until the codec can split a note at its interior controls.
  checkEvent(landed, 0, 7, Category::Control, "EnvPattern", 768, "sq1 envelope pattern");
  checkEvent(landed, 0, 8, Category::Control, "EnvSpeed", 768, "sq1 envelope speed");
  checkEvent(landed, 0, 9, Category::Loop, "LoopUntil", 768, "sq1 loop end");
  checkEvent(landed, 0, 10, Category::End, "End", 768, "sq1 end");
  checkEq(static_cast<long long>(landed.sequence.tracks[0].events.size()), 11,
          "eleven landed events: no REST replaced a square's sustain, and no byte was invented for it");
  if (const Event* note = at(landed, 0, 6)) {
    checkEq(note->key, 53, "the note keeps its key (C3 + 5 = F3)");
    checkEq(note->deltaTime, 768,
            "192 source frames plus the 192-frame rest that sustains it = 768 master ticks");
    checkEq(note->duration, 768, "and the note sounds the whole sustained span");
    checkEq(note->raw[0], 0x58, "the source byte is preserved in raw[0]");
    checkEq(note->opcode, 0x58, "and in opcode");
    checkEq(note->operand, 8, "the length code is the operand");
  }
  if (const Event* tempo = at(landed, 0, 0)) {
    checkEq(tempo->operand, 0, "$F9 selects length table 0");
    checkEq(tempo->raw[0], 0xF9, "the tempo command keeps its source byte");
  }
  if (const Event* speed = at(landed, 0, 8)) {
    checkEq(speed->operand, 0x0C, "$F8's operand reaches the model");
  }
  if (const Event* pattern = at(landed, 0, 7)) {
    // THE PROGRAM IS THE VOICE, NOT THE ENVELOPE. This used to assert 1*16+5 - the envelope pattern
    // index OR'd into the instrument slot - which resolves correctly in replace mode (the bank maps all
    // sixteen slots of a voice onto that voice's one articulation) but is off the key the MAPPER and the
    // FF123 default TRANSPOSE table are addressed by (`nesProgramNumber(voice, 0)`). Measured across the
    // corpus by `tests/nes_notes.cpp`: before the fix every FF3 song and every FF1 pattern with a
    // non-zero index emitted an off-key program, so a mapped import chose the wrong FF7 instrument and
    // got no octave correction. The envelope index still travels in the event's own fields.
    checkEq(pattern->operand, 1 * 16,
            "the pattern lands as the VOICE's program number (Pulse25 = 1*16), envelope index separate");
  }
  // THE LOOP EDGE: normalized count (the source wrote 1, meaning 2 plays) and the destination as
  // the LoopStart's index in this track's events.
  if (const Event* loopEnd = at(landed, 0, 9)) {
    checkEq(loopEnd->operand, 2, "the play count is normalized to plays ($D1 = n+1 = 2)");
    checkEq(loopEnd->target, 2, "and the destination is the LoopStart's event index");
    checkEq(loopEnd->raw[0], 0xD1, "the loop command keeps its source byte");
  }
  check(landed.sequence.tracks[0].loops, "the track is marked as looping");
  checkEq(landed.sequence.tracks[0].loopPoint, 2, "loopPoint is the LoopStart's index");
  checkEq(landed.sequence.tracks[0].loopEnd, 9, "loopEnd is the LoopUntil's index");
  checkEq(landed.sequence.tracks[0].endTick, 768,
          "the pass is 384 source frames = 768 master ticks (the repeat is the edge's count)");
  check(landed.sequence.tracks[0].reachedEnd, "the channel ends at $FF");

  // Square 2 landed independently: its own note and its own timeline, and no tempo of its own. Like
  // square 1 it carries the driver's default envelope curve, sampled once per master tick.
  checkEvent(landed, 1, 0, Category::Control, "Octave", 0, "sq2 octave");
  checkEvent(landed, 1, 1, Category::Control, "Volume", 0, "sq2 envelope attack level");
  checkEvent(landed, 1, 2, Category::Control, "Volume", 2, "sq2 curve change 1");
  checkEvent(landed, 1, 3, Category::Control, "Volume", 4, "sq2 curve change 2");
  checkEvent(landed, 1, 4, Category::Note, "Note", 0, "sq2 note");
  checkEvent(landed, 1, 5, Category::End, "End", 384, "sq2 end");
  checkEq(landed.sequence.tracks[1].endTick, 384, "a whole note is 192 frames = 384 master ticks");
  // The triangle is one End event at tick 0.
  checkEq(static_cast<long long>(landed.sequence.tracks[2].events.size()), 1,
          "the triangle is a single End event");
  checkEq(landed.sequence.tracks[2].endTick, 0, "and spans nothing");

  // NO EVENT IS UNCLASSIFIED, and none is a target opcode wearing a category.
  int unclassified = 0;
  for (const auto& track : landed.sequence.tracks) {
    for (const Event& event : track.events) {
      if (event.category == Category::Unknown) ++unclassified;
    }
  }
  checkEq(unclassified, 0, "every landed event carries a canonical category");

  // The tally is the number the import can be held to.
  checkEq(landed.tally.tracks, 3, "tally: three tracks");
  checkEq(landed.tally.notes, 2, "tally: two notes");
  checkEq(landed.tally.rests, 0, "tally: no REST - the square's rest landed as a tie");
  checkEq(landed.tally.squareRestsAsTies, 1, "tally: one square rest landed as a tie");
  checkEq(landed.tally.tempoChanges, 1, "tally: one tempo change");
  checkEq(landed.tally.octaveChanges, 2, "tally: two octave changes");
  checkEq(landed.tally.instrumentChanges, 2, "tally: one pattern and one speed");
  checkEq(landed.tally.countableLoops + landed.tally.infiniteLoops, 1, "tally: one loop edge");
  checkEq(landed.tally.countableLoops, 1, "tally: one counted loop");
  checkEq(landed.tally.infiniteLoops, 0, "tally: no unbounded loop");
  checkEq(landed.tally.loopPlays, 2, "tally: two plays");
  checkEq(landed.tally.perTrackTempos, 1, "tally: one track carried a tempo of its own");
  checkEq(landed.tally.buggedOctaveNotes, 0, "tally: no bugged-octave notes");
  for (const std::string& loss : landed.tally.losses) {
    std::printf("    tally note: %s\n", loss.c_str());
  }
}

void infiniteLoopTests() {
  std::printf(" infinite loops\n");
  auto bank = makeBank();
  // Octave, a note, then `$D0` (unbounded) back to the note, then $FF (never reached).
  place(bank, 0x300, {0xD8, 0x58, 0xD0, 0x01, 0x83, 0xFF});
  place(bank, 0x310, {0xFF});
  place(bank, 0x320, {0xFF});
  const auto song = decodeFf1Song(bank, {0x8300, 0x8310, 0x8320}, 0x02);
  check(song.ok(), "the unbounded fixture decodes");
  if (!song.ok()) return;
  const NesHubSong landed = ff1ToHub(*song);

  checkEvent(landed, 0, 0, Category::Control, "Octave", 0, "unbounded: octave");
  checkEvent(landed, 0, 1, Category::Loop, "LoopStart", 0, "unbounded: loop start");
  checkEvent(landed, 0, 2, Category::Control, "Volume", 0, "unbounded: envelope attack level");
  // The note's own envelope attack level sits between the note and the wrap, and the rest of the curve
  // follows it one master tick apart (the note here is 192 frames long, so the curve inside it is
  // sampled at ticks 0, 2 and 4).
  checkEvent(landed, 0, 3, Category::Control, "Volume", 2, "unbounded: curve change 1");
  checkEvent(landed, 0, 4, Category::Control, "Volume", 4, "unbounded: curve change 2");
  checkEvent(landed, 0, 5, Category::Note, "Note", 0, "unbounded: note");
  checkEvent(landed, 0, 6, Category::Jump, "LoopForever", 384, "unbounded: the wrap is a jump");
  checkEq(static_cast<long long>(landed.sequence.tracks[0].events.size()), 7,
          "the replayed note is landed once, plus its attack level and curve");
  if (const Event* jump = at(landed, 0, 6)) {
    checkEq(jump->target, 1, "the jump points at the LoopStart");
    checkEq(jump->raw[0], 0xD0, "and keeps the source byte");
  }
  check(!landed.sequence.tracks[0].reachedEnd, "an unbounded loop never reaches $FF");
  check(landed.sequence.tracks[0].loops, "but the track is marked as looping");
  checkEq(landed.tally.infiniteLoops, 1, "tally: one unbounded loop");
  checkEq(landed.tally.countableLoops, 0, "tally: no counted loop");
  checkEq(landed.tally.countableLoops + landed.tally.infiniteLoops, 1, "tally: still one edge");
}

void buggedOctaveTests() {
  std::printf(" bugged octaves\n");
  auto bank = makeBank();
  // `$DC` is the driver's mask bug: it indexes past the four-octave table, so the note's key is
  // unknown (the decoder reports key = -1) but the byte is still transcribed.
  place(bank, 0x400, {0xDC, 0x58, 0xFF});
  place(bank, 0x410, {0xFF});
  place(bank, 0x420, {0xFF});
  const auto song = decodeFf1Song(bank, {0x8400, 0x8410, 0x8420}, 0x03);
  check(song.ok(), "the bugged-octave fixture decodes");
  if (!song.ok()) return;
  const NesHubSong landed = ff1ToHub(*song);

  checkEvent(landed, 0, 0, Category::Control, "OctaveBugged", 0, "bugged octave is named");
  checkEvent(landed, 0, 1, Category::Control, "Volume", 0, "and its envelope attack level");
  checkEvent(landed, 0, 2, Category::Control, "Volume", 2, "and its curve changes");
  checkEvent(landed, 0, 3, Category::Control, "Volume", 4, "and its second curve change");
  checkEvent(landed, 0, 4, Category::Note, "Note", 0, "and its note still lands");
  if (const Event* event = at(landed, 0, 0)) {
    checkEq(event->operand, 4, "$DC is octave index 4, past the table");
  }
  if (const Event* note = at(landed, 0, 4)) {
    checkEq(note->key, -1, "the model keeps the decoder's key = -1 for it");
    checkEq(note->raw[0], 0x58, "while the source byte is still exact");
  }
  checkEq(landed.tally.buggedOctaveNotes, 1, "tally: one bugged-octave note");
}

void ff2Tests() {
  std::printf(" ff2\n");
  // FF2's command set (docs/37 §2.3): `$F6` instrument (ctrl + two envelope addresses), `$F0`
  // octave, a note with a TIE, `$E3` volume, `$E0 tt` tempo (BPM = 2*tt), `$FA` loop x4, a note,
  // `$FC` back, `$FF`.
  auto bank = makeBank();
  place(bank, 0x100, {0xF6, 0x30, 0xFF, 0xFF, 0xFF, 0xFF,  // instrument: no envelopes
                      0xF0,                                 // octave 0
                      0x58,                                 // note: pitch 5, length code 8
                      0xD8,                                 // tie, same code: +12 ticks
                      0xE3,                                 // volume 3
                      0xE0, 0x4B,                           // tempo operand $4B = 75 -> 150 BPM
                      0xFA,                                 // loop x4
                      0x50,                                 // note: pitch 5, length code 0 (96 ticks)
                      0xFC, 0x0D, 0x81,                     // loop end -> $810D (the note)
                      0xFF});
  place(bank, 0x200, {0xFF});
  place(bank, 0x210, {0xFF});
  const auto sq1 = decodeFf2Track(bank, 0x8100, Ff2Channel::Square1);
  const auto sq2 = decodeFf2Track(bank, 0x8200, Ff2Channel::Square2);
  const auto tri = decodeFf2Track(bank, 0x8210, Ff2Channel::Triangle);
  check(sq1.ok() && sq2.ok() && tri.ok(), "the FF2 fixture decodes");
  if (!sq1.ok() || !sq2.ok() || !tri.ok()) return;
  Ff2Song song;
  song.trackNumber = 0;
  song.tracks.push_back(*sq1);
  song.tracks.push_back(*sq2);
  song.tracks.push_back(*tri);
  song.tracks[2].present = false;  // exercise the absent-channel path without a pointer table
  const NesHubSong landed = ff2ToHub(song);

  check(landed.sequence.driver == SourceDriver::Nes, "the FF2 landing is marked as NES source");
  checkEq(static_cast<long long>(landed.sequence.tracks.size()), 3,
          "three channels land as three tracks");
  checkEq(landed.tally.absentChannels, 1, "tally: one absent channel");
  checkEq(static_cast<long long>(landed.sequence.tracks[2].events.size()), 0,
          "an absent channel is an empty track, keeping the channel -> track map");

  checkEvent(landed, 0, 0, Category::Control, "Instrument", 0, "ff2 instrument");
  checkEvent(landed, 0, 1, Category::Control, "Octave", 0, "ff2 octave");
  checkEvent(landed, 0, 2, Category::Note, "Note", 0, "ff2 note");
  checkEvent(landed, 0, 3, Category::Control, "Volume", 48, "ff2 volume");
  checkEvent(landed, 0, 4, Category::Tempo, "TempoBpm", 48, "ff2 tempo");
  // THE COUNTED LOOP IS UNROLLED, NOT COLLAPSED INTO AN EDGE. FF2's `$FD` odd break makes the
  // passes contain different music, so AKAO's "repeat the same body N times" cannot express them;
  // the landing therefore reproduces the walk literally, and `$FA` (four plays) appears here as the
  // note four times, one per play, at the ticks the driver reaches them.
  checkEvent(landed, 0, 5, Category::Note, "Note", 48, "the loop's first play");
  checkEvent(landed, 0, 6, Category::Note, "Note", 240, "the loop's second play");
  checkEvent(landed, 0, 7, Category::Note, "Note", 432, "the loop's third play");
  checkEvent(landed, 0, 8, Category::Note, "Note", 624, "the loop's fourth play");
  checkEvent(landed, 0, 9, Category::End, "End", 816, "ff2 end");
  checkEq(static_cast<long long>(landed.sequence.tracks[0].events.size()), 10,
          "the tie is folded into its note, and the four plays are four events");

  if (const Event* note = at(landed, 0, 2)) {
    checkEq(note->key, 41, "the note's key is C2 + 5");
    checkEq(note->duration, 48, "the note plus its tie is 24 ticks = 48 master ticks");
    checkEq(note->operand, 8, "the length code is the operand");
    checkEq(note->raw[0], 0x58, "the source byte is preserved");
  }
  if (const Event* volume = at(landed, 0, 3)) {
    checkEq(volume->operand, 3, "$E3 is volume 3 (no +1 in FF2)");
  }
  if (const Event* tempo = at(landed, 0, 4)) {
    checkEq(tempo->operand, 150, "$E0 $4B is 150 BPM (BPM = 2 * operand)");
    checkEq(tempo->raw[1], 0x4B, "and the source operand is kept in raw");
    checkEq(tempo->operandBytes, 2, "a two-byte command says so");
  }
  if (const Event* instrument = at(landed, 0, 0)) {
    checkEq(instrument->signedOperand, 0xFFFF,
            "the volume envelope address is carried in the model's spare int32");
    checkEq(instrument->target, 0xFFFF, "and so is the pitch envelope address");
    checkEq(instrument->operand, 0,
            "the operand is the program the ctrl's duty bits select ($30 = 12.5%, instrument 0)");
    checkEq(instrument->raw[1], 0x30, "with the ctrl template in raw");
  }
  checkEq(landed.sequence.tracks[0].endTick, 816,
          "the walk's whole timeline: 24 ticks + four 96-tick plays = 408 source ticks = 816 master");
  check(landed.sequence.tracks[0].reachedEnd, "the FF2 channel ends at $FF");
  // This fixture has NO `$FE` cycle: it is a counted loop followed by `$FF`, so the track ends and
  // does not loop. The counted loop is recorded in the tally, not as a loop band.
  check(!landed.sequence.tracks[0].loops, "a track with no song cycle is not marked as looping");
  checkEq(landed.tally.notes, 5, "tally: five notes landed (the four plays are real music)");
  checkEq(landed.tally.countableLoops, 1, "tally: the `$FA` counter is recorded");
  checkEq(landed.tally.loopPlays, 4, "tally: with its four plays");
  checkEq(landed.tally.tiesFolded, 1, "tally: one tie folded into its note");
  checkEq(landed.tally.volumeChanges, 1, "tally: one volume change");
  checkEq(landed.tally.tempoChanges, 1, "tally: one tempo change");
  // Two: the square's `$F6`, and the SEEDED voice on the second square track, whose stream is a bare
  // `$FF` (no timbre at all). The seed is what stops such a track falling to program 0 = Pulse12.
  checkEq(landed.tally.instrumentChanges, 2, "tally: the timbre plus the seeded bare track");
  checkEq(landed.tally.octaveChanges, 1, "tally: one octave change");
  checkEq(landed.tally.countableLoops, 1, "tally: one counted loop");
  checkEq(landed.tally.loopPlays, 4, "tally: four plays");
  checkEq(landed.tally.tracks, 3, "tally: three tracks");
  for (const std::string& loss : landed.tally.losses) {
    std::printf("    tally note: %s\n", loss.c_str());
  }
}

void ff3Tests() {
  std::printf(" ff3\n");
  // FF3's five channels (docs/38 §2): a melodic square, two absent channels, the noise channel with
  // its two presets, and the kick channel.
  auto bank = makeBank();
  place(bank, 0x100, {0xEF, 0x05, 0xFF});              // octave 0, one 24-tick note, end
  place(bank, 0x200, {0xEF, 0xF9, 0x50, 0xFA, 0x50, 0xFF});  // hi-hat row, then snare row
  place(bank, 0x210, {0xEF, 0x05, 0x05, 0xFF});        // two kick events
  const std::array<std::uint16_t, 5> offsets = {0x8100, 0xFFFF, 0xFFFF, 0x8200, 0x8210};
  const auto song = decodeFf3Song(bank, offsets, 0x07);
  check(song.ok(), "the FF3 fixture decodes");
  if (!song.ok()) return;
  const NesHubSong landed = ff3ToHub(*song);

  check(landed.sequence.driver == SourceDriver::Nes, "the FF3 landing is marked as NES source");
  checkEq(static_cast<long long>(landed.sequence.tracks.size()), 5,
          "five NES voices land as five tracks");
  checkEq(landed.tally.absentChannels, 2, "tally: two absent channels");
  checkEq(static_cast<long long>(landed.sequence.tracks[1].events.size()), 0,
          "an absent channel is an empty track");

  // Square 1: THE SEEDED VOICE (its stream sends no `$F5-$F7`, so without the seed the track would
  // play program 0 = Pulse12 by accident), then octave, note, end.
  checkEvent(landed, 0, 0, Category::Control, "Instrument", 0, "ff3 square: the voice is seeded");
  checkEvent(landed, 0, 1, Category::Control, "Octave", 0, "ff3 octave");
  checkEvent(landed, 0, 2, Category::Note, "Note", 0, "ff3 note");
  checkEvent(landed, 0, 3, Category::End, "End", 48, "ff3 end");
  if (const Event* seed = at(landed, 0, 0)) {
    checkEq(seed->operand, nesProgramNumber(akseq::codec::nes::NesVoiceIndex::Pulse12, 0),
            "and it is the 12.5% default duty the hardware resets to");
  }
  if (const Event* note = at(landed, 0, 2)) {
    checkEq(note->key, 36, "the melodic note is C2");
    checkEq(note->duration, 48, "24 source ticks are 48 master ticks");
  }

  // THE NOISE CHANNEL: a placeholder program's notes with the FLAG in the sequence (the user's
  // design). The flag carries the period code the note selects, and follows the key changes.
  // Event 0 is the SEEDED PROGRAM: FF3's noise channel never sends `$F5-$F7`, so without this the
  // track would fall to program 0 = Pulse12 and the generator would never be selected. 80 is
  // `nesProgramNumber(NesVoiceIndex::Noise, 0)`.
  checkEvent(landed, 3, 0, Category::Control, "Instrument", 0, "noise: the voice is seeded");
  checkEvent(landed, 3, 1, Category::Control, "Octave", 0, "noise: octave");
  checkEvent(landed, 3, 2, Category::Control, "HiHatPreset", 0, "noise: the hi-hat preset");
  checkEvent(landed, 3, 3, Category::Control, "NoiseOn", 0, "noise: the flag goes on");
  // THE NOISE CHANNEL'S DEFAULT DECAY (docs/38 §4.2): with no volume envelope selected the driver fades the
  // channel's level to zero over 3/4 of the note (the table at 36:8815 is exactly 3/4 of each length code),
  // and the landing now writes that as a pair of Volume events per note - the level on the note's tick and
  // 0 at the 3/4 point, which the codec turns into ONE `0xA9 ExpressionFade`. The user: "Fanfare definitely
  // has an issue with the noise envelope, if you can't do it via ADSR then do it via the expression settings
  // and expression fades." Before this the six hits had no expression writer at all and simply stopped.
  checkEvent(landed, 3, 4, Category::Control, "Volume", 0, "noise: the decay's starting level");
  checkEvent(landed, 3, 5, Category::Control, "Volume", 144, "noise: the decay's 3/4 end point");
  if (const Event* decayEnd = at(landed, 3, 5)) {
    checkEq(decayEnd->operand, 0, "and it ends at silence");
  }
  checkEvent(landed, 3, 6, Category::Note, "Note", 0, "noise: the first hit");
  // The decay pair makes the second hit's indices depend on where its two writes sort against the preset
  // and the noise flag, so the rest of this track is asserted by SEARCH rather than by position.
  const auto findFrom = [&](std::size_t from, const std::string& mnemonic) -> const Event* {
    const auto& events = landed.sequence.tracks[3].events;
    for (std::size_t i = from; i < events.size(); ++i) {
      if (events[i].mnemonic != nullptr && mnemonic == events[i].mnemonic) return &events[i];
    }
    return nullptr;
  };
  if (const Event* snare = findFrom(6, "SnarePreset")) {
    checkEq(snare->tick, 192, "noise: the snare preset lands on the second row");
  } else {
    check(false, "noise: the snare preset is missing");
  }
  if (const Event* rearm = findFrom(6, "NoiseOn")) {
    checkEq(rearm->tick, 192, "noise: the flag re-arms on a new row");
  } else {
    check(false, "noise: the re-armed flag is missing");
  }
  if (const Event* second = findFrom(8, "Note")) {
    checkEq(second->tick, 192, "noise: the second hit");
    checkEq(second->key, 0x0B, "and it carries the snare row's value");
  } else {
    check(false, "noise: the second hit is missing");
  }
  if (const Event* off = findFrom(8, "NoiseOff")) {
    checkEq(off->tick, 384, "noise: the flag goes off");
  } else {
    check(false, "noise: the flag-off is missing");
  }
  if (const Event* seed = at(landed, 3, 0)) {
    checkEq(seed->operand, nesProgramNumber(akseq::codec::nes::NesVoiceIndex::Noise, 0),
            "the noise seed is the noise voice's own program (5 * 16)");
  }
  if (const Event* flag = at(landed, 3, 3)) {
    checkEq(flag->operand, 0x04, "the flag carries the hi-hat row's period code");
  }
  if (const Event* note = at(landed, 3, 6)) {
    checkEq(note->key, 0x04, "the noise note keeps the row's raw value, not a MIDI pitch");
  }

  // THE KICK: a percussion voice whose notes are events with no pitch, and — because FF3's kick
  // channel sends no timbre command — a SEEDED program too. 96 is `nesProgramNumber(Kick, 0)`; with
  // program 0 the kick played the Pulse12 articulation instead of the synthesized drum, which is the
  // user's "only a tone that sounds like a pulse".
  check(landed.sequence.tracks[4].voiceKind == akseq::codec::akao::VoiceKind::Percussion,
        "the kick track is a percussion voice");
  check(landed.sequence.tracks[0].voiceKind == akseq::codec::akao::VoiceKind::Melodic,
        "and a square track is not");
  checkEvent(landed, 4, 0, Category::Control, "Instrument", 0, "kick: the drum voice is seeded");
  checkEvent(landed, 4, 1, Category::Control, "Octave", 0, "kick: octave");
  checkEvent(landed, 4, 2, Category::Note, "Kick", 0, "kick: the first event");
  checkEvent(landed, 4, 3, Category::Note, "Kick", 48, "kick: the second event");
  checkEvent(landed, 4, 4, Category::End, "End", 96, "kick: end");
  if (const Event* seed = at(landed, 4, 0)) {
    checkEq(seed->operand, nesProgramNumber(akseq::codec::nes::NesVoiceIndex::Kick, 0),
            "the kick seed is the kick voice's own program (6 * 16)");
  }
  if (const Event* kick = at(landed, 4, 2)) {
    // THE KICK'S KEY IS THE ONE THE DRIVER PLAYS AT THE DRUM'S OWN RATE. The app's player ignores a
    // percussion note's key, but the exported sequence goes to the FF7 driver, which transposes by it:
    // key 24 gives 0x0800 (one octave low, a 56 ms thump) and key 36 gives 0x1000, unity, which is the
    // 28 ms recording at its own rate - what the app plays. See nes_bank.h's `kNesDrumPlayKey`.
    checkEq(kick->key, akseq::codec::nes::kNesDrumPlayKey,
            "a percussion event carries the key the DRIVER plays at unity");
    checkEq(kick->duration, 48, "but it owns its timeline");
  }

  checkEq(landed.tally.notes, 5, "tally: one square + two noise + two kick notes");
  checkEq(landed.tally.noiseFlags, 3, "tally: two flags on, one off");
  checkEq(landed.tally.percussionEvents, 2, "tally: two percussion events");
  checkEq(landed.tally.octaveChanges, 3, "tally: three octave changes");
  checkEq(landed.tally.instrumentChanges, 3,
          "tally: one seeded voice per channel that sends no timbre (square, noise, kick)");
  checkEq(landed.tally.tracks, 5, "tally: five tracks");
  for (const std::string& loss : landed.tally.losses) {
    std::printf("    tally note: %s\n", loss.c_str());
  }
}

void triangleOctaveTests() {
  std::printf(" triangle octave\n");
  // THE SAME BYTES DECODED ON TWO CHANNELS. docs/36 §4 and docs/37 §2.3 both state that the triangle
  // sounds an octave BELOW the squares for the same written octave. The decoders give every channel the
  // squares' key, so the landing has to drop channel 3 by an octave - and this is the check that would
  // have caught it: measured against the hardware's own APU register stream (FF3 Battle 2, first 60 s),
  // the imported triangle sat +15 semitones high until the landing subtracted 12.
  auto bank = makeBank();
  const std::vector<std::uint8_t> stream = {0xF6, 0x30, 0xFF, 0xFF, 0xFF, 0xFF,  // timbre, no envs
                                            0xF0,                                // octave 0
                                            0x05,                                // one note
                                            0xFF};
  place(bank, 0x100, stream);
  place(bank, 0x300, stream);
  const auto square = decodeFf2Track(bank, 0x8100, Ff2Channel::Square1);
  const auto triangle = decodeFf2Track(bank, 0x8300, Ff2Channel::Triangle);
  check(square.ok() && triangle.ok(), "the octave fixture decodes on both channels");
  if (!square.ok() || !triangle.ok()) return;

  Ff2Song song;
  song.trackNumber = 0;
  song.tracks.push_back(*square);
  song.tracks.push_back(*triangle);
  const NesHubSong landed = ff2ToHub(song);

  int squareKey = -1;
  int triangleKey = -1;
  for (const Event& event : landed.sequence.tracks[0].events) {
    if (event.category == Category::Note) squareKey = event.key;
  }
  for (const Event& event : landed.sequence.tracks[1].events) {
    if (event.category == Category::Note) triangleKey = event.key;
  }
  checkEq(squareKey, 36, "square 1 plays the written octave 0 note as C2");
  checkEq(triangleKey, 24, "and the SAME byte on channel 3 lands an octave lower (C1)");
  checkEq(triangleKey, squareKey - 12, "which is the documented octave between the channels");
}

// Every `PitchSlide` event of a track, in the order they landed. Scanning rather than indexing: the
// slides of the FIRST note come after the track's own instrument/octave events, and an index-based
// assertion would be a test of the fixture's preamble rather than of the slides.
std::vector<const Event*> slidesOf(const NesHubSong& landed, std::size_t track) {
  std::vector<const Event*> out;
  if (track >= landed.sequence.tracks.size()) return out;
  for (const Event& event : landed.sequence.tracks[track].events) {
    if (event.category == Category::Control && event.mnemonic != nullptr &&
        std::string(event.mnemonic) == "PitchSlide") {
      out.push_back(&event);
    }
  }
  return out;
}

// =====================================================================================================
// THE PITCH SLIDES (docs/56)
// =====================================================================================================
//
// A NES pitch envelope is a run of cumulative period-unit steps, and what it produces is either an LFO
// (the offsets average out over the cycle: AKAO's `0xB4`) or a SLIDE (they do not: AKAO's `0xA4`). This
// pins both halves of the split, per game, plus FF1's measured absence:
//
//   * FF2 one-shot `-4:4` x8            -> three `PitchSlide` steps, and NO `0xB4`;
//   * FF2 looping `-1:4 +1:4`           -> a `0xB4` and NO slide (its mean is half a unit);
//   * FF3 `$F8 $85` (sweep ENABLED)     -> a slide per note, falling (a growing period);
//   * FF3 `$F8 $08` (enable CLEAR)      -> NO slide: the state write the ROM is full of;
//   * FF3 one-shot pitch envelope       -> a slide, and NO `0xB4`;
//   * FF1                               -> nothing to slide: zero `PitchSlide` events, ever.
void pitchSlideTests() {
  std::printf(" pitch slides\n");

  // --- FF2: a ONE-SHOT envelope is a slide -----------------------------------------------------------
  {
    auto bank = makeBank();
    // The envelope sits at $BF00: eight steps of "hold offset -4 for 4 frames", then `00` ends it.
    // `4C` = wait 4 (high nibble), sign bit set (8) + magnitude 4 (4).
    place(bank, 0x3F00, {0x4C, 0x4C, 0x4C, 0x4C, 0x4C, 0x4C, 0x4C, 0x4C, 0x00});
    place(bank, 0x100, {0xF6, 0x30, 0xFF, 0xFF, 0x00, 0xBF,  // ctrl, no volume env, pitch env $BF00
                        0xF5,                                // octave 5: 4 period units are audible there
                        0x58, 0x58,                          // two notes: pitch 5, 24-tick length
                        0xFF});
    place(bank, 0x200, {0xFF});
    place(bank, 0x210, {0xFF});
    const auto sq1 = decodeFf2Track(bank, 0x8100, Ff2Channel::Square1);
    const auto sq2 = decodeFf2Track(bank, 0x8200, Ff2Channel::Square2);
    const auto tri = decodeFf2Track(bank, 0x8210, Ff2Channel::Triangle);
    check(sq1.ok() && sq2.ok() && tri.ok(), "the FF2 slide fixture decodes");
    if (sq1.ok() && sq2.ok() && tri.ok()) {
      Ff2Song song;
      song.trackNumber = 0;
      song.tracks.push_back(*sq1);
      song.tracks.push_back(*sq2);
      song.tracks.push_back(*tri);
      song.tracks[2].present = false;
      const NesHubSong landed = ff2ToHub(song);

      // The instrument event still carries the vibrato shape (the codec's `0xB4` payload), but
      // `hasVibrato` is FALSE: arming `0xB4` for a one-way envelope is the defect this fixes.
      const Event* instrument = at(landed, 0, 0);
      check(instrument != nullptr && !instrument->hasVibrato,
            "an FF2 one-shot pitch envelope does NOT arm a vibrato");
      checkEq(landed.tally.pitchSlides, 6,
              "tally: three slide steps for each of the two notes");

      // Frames 0, 4 and 8 of a 12-frame note; a frame is 2 master ticks at the frame law.
      const std::vector<const Event*> slides = slidesOf(landed, 0);
      checkEq(static_cast<long long>(slides.size()), 6,
              "three slide steps for each of the two notes");
      const long long wantTicks[] = {0, 8, 16};
      const long long wantSemis[] = {2, 4, 6};  // period -4, -8, -12 at key 101: pitch RISES
      bool stepsOk = slides.size() >= 3;
      for (std::size_t i = 0; stepsOk && i < 3; ++i) {
        const Event* event = slides[i];
        if (event->tick != wantTicks[i] || event->operand != wantSemis[i] || event->raw[0] != 2 ||
            event->raw[1] != static_cast<std::uint8_t>(wantSemis[i]) || event->operandBytes != 2 ||
            event->signedOperand != wantSemis[i]) {
          stepsOk = false;
          std::printf("    step %zu: tick %d operand %d raw0 %d raw1 %d\n", i, event->tick,
                      event->operand, event->raw[0], event->raw[1]);
        }
      }
      check(stepsOk,
            "the three steps land at frames 0/4/8 with the CUMULATIVE -4/-8/-12 as semitones, and the "
            "second note repeats them (a slide is per note: the envelope restarts at every note-on)");
      // The note the slides belong to is at the SAME tick as the first slide: that is what makes the
      // piano roll attach the bend to this note rather than to the one before it.
      bool noteAtFirstSlide = false;
      for (const Event& event : landed.sequence.tracks[0].events) {
        if (event.category == Category::Note && !slides.empty() && event.tick == slides.front()->tick) {
          noteAtFirstSlide = true;
        }
      }
      check(noteAtFirstSlide, "the note starts on the slide's own tick, so the bend belongs to it");
    }
  }

  // --- FF2: a LOOPING ZERO-MEAN envelope stays a vibrato, with no slide ------------------------------
  {
    auto bank = makeBank();
    // `-1:4 +1:4` then `02` = loop back two bytes (to the first entry). In the real ROM this is
    // `$BEDD`; its per-cycle mean is half a period unit, which is the source's own centre, and turning
    // that into a slide would bend every note of a song that has no slide in it.
    place(bank, 0x3F00, {0x49, 0x41, 0x02});
    place(bank, 0x100, {0xF6, 0x30, 0xFF, 0xFF, 0x00, 0xBF, 0xF0, 0x58, 0xFF});
    const auto sq1 = decodeFf2Track(bank, 0x8100, Ff2Channel::Square1);
    check(sq1.ok(), "the FF2 vibrato fixture decodes");
    if (sq1.ok()) {
      Ff2Song song;
      song.trackNumber = 0;
      song.tracks.push_back(*sq1);
      const NesHubSong landed = ff2ToHub(song);
      const Event* instrument = at(landed, 0, 0);
      check(instrument != nullptr && instrument->hasVibrato,
            "an FF2 looping two-level envelope still arms the vibrato");
      check(instrument != nullptr && instrument->vibrato.amplitude == 1,
            "with the source's own amplitude (one period unit)");
      checkEq(landed.tally.pitchSlides, 0, "and lands NO slide: half a unit of centre is not a gesture");
    }
  }

  // --- FF3: the `$F8` hardware sweep -----------------------------------------------------------------
  {
    auto bank = makeBank();
    // `$F6` = enabled, one update every 8 half-frames (period code 7), the period GROWS (negate 0),
    // shift 6: +1/64 of the period per update, six updates in a 24-frame note, so the glide spans the
    // whole note and does not reach the rail.
    place(bank, 0x100, {0xEF,            // octave 0
                        0xF8, 0xF6,      // sweep
                        0x05, 0x05,      // two notes: pitch 0, 24 source ticks each
                        0xFF});
    const std::array<std::uint16_t, 5> offsets = {0x8100, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF};
    const auto song = decodeFf3Song(bank, offsets, 0x08);
    check(song.ok(), "the FF3 sweep fixture decodes");
    if (song.ok()) {
      const NesHubSong landed = ff3ToHub(*song);
      checkEq(landed.tally.sweptNotes, 1, "tally: the `$F8` is landed as a source fact");
      checkEq(landed.tally.sweepSlides, 2, "and it makes each of the two notes glide");
      checkEq(landed.tally.sweepRailsHit, 0, "this sweep stays inside the APU's period rails");
      const Event* sweep = nullptr;
      for (const Event& event : landed.sequence.tracks[0].events) {
        if (std::string(event.mnemonic) == "Sweep") sweep = &event;
      }
      check(sweep != nullptr && sweep->operand == 0xF6, "the raw $4001 byte is preserved on the event");
      const std::vector<const Event*> slides = slidesOf(landed, 0);
      checkEq(static_cast<long long>(slides.size()), 2, "one glide per note while the sweep is on");
      if (!slides.empty()) {
        const Event* slide = slides.front();
        check(slide->tick == 0, "pushed at the note's own tick, ahead of the note bytes");
        check(slide->operand < 0, "with a NEGATIVE semitone count: a growing period is a falling pitch");
        checkEq(slide->raw[0], 48, "and a TICK length of the note's whole span (48 master ticks)");
      }
    }
  }

  // --- FF3: a sweep that runs past the APU's rail stops there ----------------------------------------
  {
    auto bank = makeBank();
    // `$85` = an update every half-frame at +1/32 of the period: from C2 the 11-bit period reaches its
    // $7FF ceiling in about three frames, and past it the hardware MUTES the channel. A `0xA4` cannot
    // switch a voice off, so the glide is shortened to the rail frame and the note holds the rail.
    place(bank, 0x100, {0xEF, 0xF8, 0x85, 0x05, 0xFF});
    const std::array<std::uint16_t, 5> offsets = {0x8100, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF};
    const auto song = decodeFf3Song(bank, offsets, 0x0C);
    check(song.ok(), "the railing sweep fixture decodes");
    if (song.ok()) {
      const NesHubSong landed = ff3ToHub(*song);
      checkEq(landed.tally.sweepRailsHit, 1, "tally: the sweep hits the APU's own rail");
      const std::vector<const Event*> slides = slidesOf(landed, 0);
      check(!slides.empty() && slides.front()->raw[0] < 48,
            "and the glide is shortened to the frame the rail is reached, not stretched over the note");
    }
  }

  // --- FF3: the same byte with the enable bit CLEAR is a state write, not a slide ---------------------
  {
    auto bank = makeBank();
    place(bank, 0x100, {0xEF, 0xF8, 0x08, 0x05, 0xFF});
    const std::array<std::uint16_t, 5> offsets = {0x8100, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF};
    const auto song = decodeFf3Song(bank, offsets, 0x09);
    check(song.ok(), "the sweep-state fixture decodes");
    if (song.ok()) {
      const NesHubSong landed = ff3ToHub(*song);
      checkEq(landed.tally.sweptNotes, 1, "the `$F8 $08` is still landed");
      checkEq(landed.tally.sweepSlides, 0,
              "but it slides nothing: `$08` is the disable-and-set-negate write the unit needs when its "
              "target computation is running (docs/38 2.5), and the ROM is full of it");
      checkEq(landed.tally.pitchSlides, 0, "so the note owes no slide at all");
    }
  }

  // --- FF3: a ONE-SHOT pitch envelope is a slide, and does not arm the vibrato ------------------------
  {
    std::vector<akseq::codec::nes::Ff3PitchEnvelope> envelopes(16);
    akseq::codec::nes::Ff3PitchEnvelope oneShot;
    oneShot.present = true;
    akseq::codec::nes::Ff3PitchEnvelope::Step step;
    step.frames = 1;
    step.offset = -10;
    oneShot.steps.push_back(step);
    oneShot.loopStep = -1;
    envelopes[3] = oneShot;

    auto bank = makeBank();
    place(bank, 0x100, {0xF7, 0x00, 0x03,  // duty 50%, volume env 0, PITCH ENV 3 (the one-shot)
                        0xF4,              // octave 5
                        0x05,              // one note
                        0xFF});
    const std::array<std::uint16_t, 5> offsets = {0x8100, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF};
    const auto song = decodeFf3Song(bank, offsets, 0x0A);
    check(song.ok(), "the FF3 pitch-envelope fixture decodes");
    if (song.ok()) {
      const NesHubSong landed = ff3ToHub(*song, nullptr, &envelopes);
      const Event* instrument = at(landed, 0, 0);
      check(instrument != nullptr && !instrument->hasVibrato,
            "a one-shot FF3 envelope does NOT arm a vibrato");
      checkEq(landed.tally.pitchSlides, 1, "it lands one slide for the note");
      const std::vector<const Event*> slides = slidesOf(landed, 0);
      check(!slides.empty() && slides.front()->operand > 0,
            "with a positive semitone count: the period fell, so the pitch rose");
      check(!slides.empty() && slides.front()->tick == 0, "at the note's own tick");
    }
  }

  // --- FF1: nothing to slide -------------------------------------------------------------------------
  {
    auto bank = makeBank();
    place(bank, 0x100, {0xD8, 0x58, 0xE5, 0xF8, 0x0C, 0x40, 0xFF});  // octave, note, envelope, speed, rest
    place(bank, 0x200, {0xFF});
    place(bank, 0x210, {0xFF});
    const auto song = decodeFf1Song(bank, {0x8100, 0x8200, 0x8210}, 0x04);
    check(song.ok(), "the FF1 slide fixture decodes");
    if (song.ok()) {
      const NesHubSong landed = ff1ToHub(*song);
      int slides = 0;
      for (const auto& track : landed.sequence.tracks) {
        for (const Event& event : track.events) {
          if (std::string(event.mnemonic) == "PitchSlide") ++slides;
        }
      }
      checkEq(slides, 0, "FF1 lands no slide at all: its engine disables the sweep and has no pitch command");
      checkEq(landed.tally.pitchSlides, 0, "tally: zero, which is the measured answer for FF1");
    }
  }
}

void centralFormatParityTests() {
  std::printf(" central format parity (2A03 duty, preset envelopes, renderer chunk invariance)\n");

  // 1. 2A03 50% duty symmetry & length-counter halt.
  {
    akseq::chip::NesApu apu(44100);
    apu.writeRegister(0x4015, 0x01);
    apu.writeRegister(0x4000, 0xB8);  // duty 2 (50%), length halt (0x20), constant volume (0x10), vol 8
    apu.writeRegister(0x4002, 100);
    apu.writeRegister(0x4003, 0x08);
    // Render 2 seconds (> 2 frames of 60 Hz length counter) and verify voice stays alive & symmetric.
    std::vector<float> left(88200, 0.0f), right(88200, 0.0f);
    apu.render(left.data(), right.data(), left.size());
    float minS = 1.0f, maxS = 0.0f;
    double sum = 0.0;
    for (std::size_t i = 44100; i < left.size(); ++i) {
      minS = std::min(minS, left[i]);
      maxS = std::max(maxS, left[i]);
      sum += left[i];
    }
    const double mean = sum / 44100.0;
    const double mid = 0.5 * (static_cast<double>(minS) + static_cast<double>(maxS));
    check(maxS > 0.05f, "2A03 pulse length-halt bit ($4000 bit 5) keeps sustained note alive past length counter");
    check(std::abs(mean - mid) < 0.002,
          "2A03 50% duty sub-sample integration has symmetric 50/50 high/low duty cycle");
  }

  // 2. FF3 $F9 (HiHatPreset) and $FA (SnarePreset) select volume envelopes 0 (vol 8) and 1 (vol 15).
  {
    std::vector<akseq::codec::nes::Ff3AsrEnvelope> envs(2);
    envs[0].attack = {15, 8, 2};
    envs[1].attack = {15, 12, 9, 6, 3};

    auto bank = makeBank();
    place(bank, 0x200, {0xEF, 0xF9, 0x50, 0xFA, 0x50, 0xFF});
    const std::array<std::uint16_t, 5> offsets = {0xFFFF, 0xFFFF, 0xFFFF, 0x8200, 0xFFFF};
    const auto song = decodeFf3Song(bank, offsets, 0x07);
    check(song.ok(), "FF3 noise preset envelope fixture decodes");
    if (song.ok()) {
      const NesHubSong landed = ff3ToHub(*song, &envs, nullptr);
      int firstHitMax = 0;
      int secondHitMax = 0;
      for (const Event& ev : landed.sequence.tracks[3].events) {
        if (ev.category == Category::Control && ev.mnemonic != nullptr &&
            std::string(ev.mnemonic) == "Volume") {
          if (ev.tick < 192) firstHitMax = std::max(firstHitMax, ev.operand);
          else secondHitMax = std::max(secondHitMax, ev.operand);
        }
      }
      checkEq(firstHitMax, (15 * 8 * 127) / (15 * 15),
              "HiHatPreset ($F9) scales envelope 0 by channelVolume=8");
      checkEq(secondHitMax, 127,
              "SnarePreset ($FA) scales envelope 1 by channelVolume=15 (full 127)");
    }
  }

  // 3. NesApuRenderer chunk-size invariance (render(1) == render(4096)) and expression fade.
  {
    akseq::play::HubSchedule plan;
    plan.sourceDriver = "ff1";
    plan.ticksPerQuarter = 48;
    plan.lengthTicks = 96;
    plan.tempoMap.push_back({0, 120.0});
    akseq::play::ScheduleTrack tr;
    tr.id = 0;
    tr.voiceKind = "melodic";
    tr.endTick = 96;
    akseq::play::ScheduleNote note;
    note.track = 0;
    note.startTick = 0;
    note.durationTicks = 96;
    note.pitch = 69.0;
    note.velocity = 1.0;
    note.program = 32;  // Pulse 50%
    tr.notes.push_back(note);
    tr.controls.push_back({0, akseq::hub::HubLevelParam::Expression, 1.0, 0});
    tr.controls.push_back({0, akseq::hub::HubLevelParam::Expression, 0.2, 48});
    plan.tracks.push_back(tr);

    akseq::play::NesApuRenderer r1(44100), r2(44100);
    std::string err;
    check(r1.configureFromPlan(plan, &err) && r2.configureFromPlan(plan, &err),
          "NesApuRenderer configures from central HubSchedule");
    constexpr std::size_t kFrames = 8192;
    std::vector<float> l1(kFrames, 0.0f), r1Buf(kFrames, 0.0f);
    std::vector<float> l2(kFrames, 0.0f), r2Buf(kFrames, 0.0f);
    for (std::size_t i = 0; i < kFrames; ++i) r1.render(&l1[i], &r1Buf[i], 1);
    r2.render(l2.data(), r2Buf.data(), kFrames);
    double maxDiff = 0.0;
    for (std::size_t i = 0; i < kFrames; ++i) {
      maxDiff = std::max(maxDiff, static_cast<double>(std::abs(l1[i] - l2[i])));
    }
    check(maxDiff < 1e-6, "NesApuRenderer is sample-accurate across buffer sizes: render(1) == render(8192)");
  }

  // 4. FF1 leading Square Rests preserve channel entry delay (e.g. Prelude Square 2 canon offset, Overworld pickup).
  {
    auto bank = makeBank();
    // Square 1 starts immediately at tick 0 with C4; Square 2 starts with two $C7 rests (9+9=18 frames = 36 ticks)
    // before playing C4 in canon.
    place(bank, 0x100, {0xFA, 0xDA, 0xE2, 0xF8, 0x05, 0x07, 0x07, 0xFF});
    place(bank, 0x200, {0xFA, 0xDA, 0xE2, 0xF8, 0x05, 0xC7, 0xC7, 0x07, 0xFF});
    place(bank, 0x300, {0xFA, 0xC0, 0xFF});
    const auto song = decodeFf1Song(bank, {0x8100, 0x8200, 0x8300}, 0x01);
    check(song.ok(), "FF1 leading Square 2 rest fixture decodes");
    if (song.ok()) {
      const NesHubSong landed = ff1ToHub(*song);
      const akseq::codec::nes::NesTargetSong target =
          akseq::codec::nes::nesToAkao(landed.sequence);
      std::int32_t sq1FirstTick = -1;
      std::int32_t sq2FirstTick = -1;
      for (const Event& ev : target.sequence.tracks[0].events) {
        if (ev.category == Category::Note) { sq1FirstTick = ev.tick; break; }
      }
      for (const Event& ev : target.sequence.tracks[1].events) {
        if (ev.category == Category::Note) { sq2FirstTick = ev.tick; break; }
      }
      checkEq(sq1FirstTick, 0, "Square 1 first note starts at tick 0");
      checkEq(sq2FirstTick, 80, "Square 2 first note starts at tick 80 after two $C7 rests in table $FA (not tick 0)");
    }
  }
}

}  // namespace

int main() {
  std::printf("nes_hub: FF1/FF2/FF3 landed in the document model\n");
  shapeTests();
  infiniteLoopTests();
  buggedOctaveTests();
  ff2Tests();
  triangleOctaveTests();
  ff3Tests();
  pitchSlideTests();
  centralFormatParityTests();
  std::printf("nes_hub: %d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
