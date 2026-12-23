// Unit test for the model → target codec (docs/40 §3's second hub commitment: "playback goes
// model → existing player, and any target emission is a separate model→target codec with tallies").
//
//  1. THE EMITTED BYTES ARE AKAO'S: notes are `pitchClass * 11 + deltaIndex`, a longer span is
//     carried by ties, a rest longer than the largest delta entry is two rests (a tie would extend a
//     note that is not there), and `0xA5`/`0xA3`/`0xE8`/`0xC8`/`0xC9`/`0xA0` appear where the model
//     said they would.
//  2. THE NES SPAN IS PRESERVED BY LEGATO, NOT SLUR: the track opens with `0xD0 LegatoOn`, so a
//     converted note sounds for its whole written span — AKAO's per-note -2 cut is suppressed — while
//     the note still RE-ATTACKS, which is what applies the volume macro at each note. Slur would keep
//     the span by removing the re-attack, which is the defect this replaced (and `noLegatoTests` below
//     pins what a target that cannot do it gets instead).
//  3. THE TALLY IS THE CONTRACT: the noise clock's narrowing, the folded state writes, the dropped
//     odd-pass break and the unbounded loop that became a 256-pass loop are all counted.
//
// Fixture-free: the sequences are decoded and landed inside the test.

#include "akseq/codec/nes/nes_bank.h"
#include "akseq/base/debug_env.h"
#include "akseq/codec/nes/nes_to_akao.h"
// The capability the legato path is gated on lives on the driver registry, so the test reads the
// registry's own answer rather than repeating "true".
#include "akseq/config/driver.h"

#include "akseq/codec/nes/nes_ff1.h"
#include "akseq/codec/nes/nes_ff3.h"
#include "akseq/codec/nes/nes_hub.h"
#include "akseq/codec/nes/nes_mapping.h"

#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <utility>
#include <vector>

namespace {

using akseq::codec::akao::Category;
using akseq::codec::akao::Event;
using akseq::codec::akao::SourceDriver;
using akseq::codec::nes::decodeFf1Song;
using akseq::codec::nes::decodeFf3Song;
using akseq::codec::nes::ff1ToHub;
using akseq::codec::nes::ff3ToHub;
using akseq::codec::nes::NesTargetOptions;
using akseq::codec::nes::NesTargetSong;
using akseq::codec::nes::nesToAkao;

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

const Event* at(const NesTargetSong& converted, std::size_t track, std::size_t index) {
  if (track >= converted.sequence.tracks.size()) return nullptr;
  const auto& events = converted.sequence.tracks[track].events;
  return index < events.size() ? &events[index] : nullptr;
}

void checkOpcode(const NesTargetSong& converted, std::size_t track, std::size_t index,
                 std::uint8_t opcode, const char* name) {
  const Event* event = at(converted, track, index);
  if (event == nullptr) {
    check(false, std::string(name) + ": no such event");
    return;
  }
  checkEq(event->opcode, opcode, std::string(name) + ": opcode");
}

// The FF1 shape fixture from nes_hub's own test: tempo table 0, octave 0, a 192-frame note, a
// 192-frame rest, envelope pattern 5, speed $0C, a counted `$D1` loop (2 plays), end.
NesTargetSong convertFf1() {
  auto bank = makeBank();
  place(bank, 0x100, {0xF9, 0xD8, 0x58, 0xC8, 0xE5, 0xF8, 0x0C, 0xD1, 0x02, 0x81, 0xFF});
  place(bank, 0x200, {0xFF});
  place(bank, 0x210, {0xFF});
  const auto song = decodeFf1Song(bank, {0x8100, 0x8200, 0x8210}, 0x01);
  if (!song.ok()) return NesTargetSong{};
  return nesToAkao(ff1ToHub(*song).sequence);
}

void ff1Tests() {
  std::printf(" ff1 -> ako\n");
  const NesTargetSong converted = convertFf1();
  // DIAGNOSTIC, kept because this block failed once without explanation: the first twelve events of the
  // FF1 conversion with opcode, mnemonic, tick and key, so an inserted or reordered event is SEEN rather
  // than inferred from shifted assertions. Run with AKSEQ_NES_ENV_DEBUG=1.
  if (akseq::base::debugEnvSet("AKSEQ_NES_ENV_DEBUG") && !converted.sequence.tracks.empty()) {
    const auto& events = converted.sequence.tracks[0].events;
    for (std::size_t i = 0; i < events.size() && i < 12; ++i) {
      std::printf("ff1-event %2zu  op 0x%02X  %-14s tick %d  key %d  operand %d\n", i, events[i].opcode,
                  events[i].mnemonic != nullptr ? events[i].mnemonic : "?", events[i].tick,
                  events[i].key, events[i].operand);
    }
  }
  check(converted.sequence.driver == SourceDriver::Akao,
        "the converted sequence is AKAO, which is what the player reads");
  checkEq(static_cast<long long>(converted.sequence.tracks.size()), 3, "three tracks survive");

  // LEGATO FIRST (0xD0), then the frame-law tempo. The source's own OCTAVE event is folded (every note
  // emits the octave it needs), so it is not a second event here.
  checkOpcode(converted, 0, 0, 0xD0, "sq1 legato ON: a NES note keeps its span and still re-attacks");
  checkOpcode(converted, 0, 1, 0xE8, "sq1 tempo");
  if (const Event* tempo = at(converted, 0, 1)) {
    checkEq(tempo->category == Category::Tempo, true, "the tempo event keeps its category");
    // THE PLAYER'S LAW (player.cpp): bpm = operand * 0.0046512 at ppqn 48, so 150 BPM is 32250.
    // docs/24 §5's 60000000/(bpm*48) gave 8333 and played every imported song 4x too slow.
    checkEq(tempo->operand, 32250, "150 BPM is the operand 150 / 0.0046512 = 32250");
    checkEq(tempo->raw[0], 32250 & 0xFF, "and the operand bytes are little-endian");
    checkEq(tempo->raw[1], (32250 >> 8) & 0xFF, "with the high byte second");
  }
  // LEGATO ON EVERY NON-EMPTY TRACK, NOT JUST THE FIRST. The user's instruction: *"we also have to
  // remember to treat FF1, FF2, and FF3 with Legato mode enabled because the notes are cutting just a
  // little short, which is fine for SNES and PSX music... but NES music doesn't do that."* AKAO's note
  // byte sounds for `delta - 2` unless the mode says otherwise, and a NES note sounds its whole written
  // span (the driver re-writes the channel's registers), so every track needs the switch — one missed
  // track is that track's notes two ticks short. Measured on the real ROMs' exports: all five FF3 tracks
  // of song 42, both FF1 Prelude tracks and FF2's each carry `D0` in the model AND in the file.
  {
    int nonEmpty = 0;
    int legatoTracks = 0;
    for (const auto& track : converted.sequence.tracks) {
      if (track.events.empty()) continue;
      ++nonEmpty;
      if (track.events.front().opcode == 0xD0) ++legatoTracks;
    }
    checkEq(legatoTracks, nonEmpty, "every non-empty FF1 track opens with LegatoOn (0xD0)");
    checkEq(converted.tally.legatoTracks, nonEmpty, "and the tally counts one per non-empty track");
  }

  // The loop opens before its body, so it comes next. FF1's base key is C3 (48), so pitch class 5 in
  // octave 0 is key 53.
  checkOpcode(converted, 0, 2, 0xC8, "sq1 loop start");
  // ============================================================================
  // THE ORDER OF A NOTE'S OWN CURVE, AND THE DEFECT IT USED TO PIN
  // ============================================================================
  //
  // The model emits a note's attack level BEFORE the note (the player's cue order inside a frame is
  // NoteOff, NoteOn, Volume, so a level emitted before the note-on is the level it keys on), and the
  // codec sorts a finished track by TICK. So the emitted stream is:
  //
  //   tick 0  : LegatoOn, Tempo, LoopStart, 0xA8 Expression 127, 0xA9 fade 2 -> 59, 0xA5 Octave, the note
  //   tick 4  : 0xA9 ExpressionFade -> 0
  //   tick 192: the tie that carries the rest of the span
  //
  // THE ATTACK MUST COME BEFORE THE NOTE AT THE SAME TICK, and a level change in the note's first two
  // ticks must be a FADE ON THE NOTE'S OWN TICK - `0xA9 len target` at tick T ramps to `target` over
  // `len` ticks, which is the same curve at a position the delta stream can write (a control 1 or 2
  // ticks after a note's start cannot be encoded: the note byte itself must hold a table entry and the
  // smallest is 3). Until an earlier round the landing truncated each envelope step's time to whole
  // frames, so a fast pattern's 15,8,0 all landed on the note's own tick and - because same-tick order
  // puts the curve before the note - the note keyed on with the curve's LAST level, which for every
  // decaying pattern is ZERO. The user heard that as "the attacks of notes is missing".
  checkOpcode(converted, 0, 3, 0xA8, "sq1 envelope attack level (the first level is an instant set)");
  if (const Event* attack = at(converted, 0, 3)) {
    checkEq(attack->operand, 127, "raw level 15 is full AKAO volume, scaled exactly once");
    checkEq(attack->tick, 0, "and the attack sits on the note's own tick");
  }
  // THE +2 STEP, WRITTEN AS A 2-TICK FADE AT THE NOTE'S TICK: pattern $E0 at speed index 0 runs
  // 16 steps per frame, so the model samples level 8 at tick 2 - and tick 2 is inside the window the
  // format cannot place a control in, so the fade starts at 0 and takes 2 ticks to get there.
  checkOpcode(converted, 0, 4, 0xA9, "sq1's first change is a fade starting on the note's tick");
  if (const Event* first = at(converted, 0, 4)) {
    checkEq(first->tick, 0, "on the note's own tick");
    checkEq(static_cast<int>(first->raw[0]), 2, "two ticks long, so it lands on the tick it belongs to");
    checkEq(first->operand, 59, "at the level the model holds there");
  }
  checkOpcode(converted, 0, 5, 0xA5, "sq1 octave for the note");
  if (const Event* octave = at(converted, 0, 5)) {
    checkEq(octave->operand, 4, "octave 4 for key 53");
  }
  // The note is 192 FRAMES = 384 master ticks: pitchClass 5, delta index 0 (the table's 192), so
  // 5*11 + 0 = 55, with a tie byte to carry the second 192.
  checkOpcode(converted, 0, 6, 55, "sq1 note byte");
  if (const Event* note = at(converted, 0, 6)) {
    checkEq(note->category == Category::Note, true, "and it is a note");
    checkEq(note->deltaTime, 192, "carrying the first half of the span");
    checkEq(note->key, 53, "with the absolute key");
    checkEq(note->tick, 0, "and it starts on the same tick as its own attack level");
  }
  // THE LATER RAMP IS ON ITS OWN TICK, past that three-tick window.
  checkOpcode(converted, 0, 7, 0xA9, "sq1 envelope curve change 2 is a FADE");
  if (const Event* tail = at(converted, 0, 7)) {
    checkEq(tail->operand, 0, "and the curve reaches the pattern's final level inside the note");
    checkEq(tail->tick, 4, "on its own tick, after the note has keyed on at full level");
  }
  // THE SQUARE'S 384-TICK REST IS PART OF ITS NOTE, NOT A REST BYTE. The landing extends the sounding
  // note's span by the rest (`nes_hub.cpp`'s rest branch: docs/36 §2.4, the hardware sustains through a
  // rest on the squares), so the model's one note is 768 ticks and the codec writes it as a note byte
  // plus ties - never as a rest, which would cut the tone the game holds. Measured across the corpus by
  // `tests/nes_volume_audit.exe --corpus`: 507 such rests, 24.7 s of full-level audio that used to be
  // missing. `tally.rests` for this fixture is therefore 0 and the ties carry both halves.
  checkOpcode(converted, 0, 8, 0x84, "sq1 tie for the note's second half");
  checkOpcode(converted, 0, 9, 0x84, "sq1 tie that carries the sustained rest");
  if (const Event* tie = at(converted, 0, 9)) {
    checkEq(tie->category == Category::Tie, true, "it is a TIE, not a rest: the tone keeps sounding");
  }
  checkOpcode(converted, 0, 10, 0x84, "sq1 tie for the last of the sustained span");
  checkOpcode(converted, 0, 11, 0xA1, "sq1 program change from the envelope pattern");
  // The counted loop's end: 0xC9 carries the play count.
  checkOpcode(converted, 0, 12, 0xC9, "sq1 loop until");
  if (const Event* loop = at(converted, 0, 12)) {
    checkEq(loop->operand, 2, "the normalized play count crosses as the operand");
  }
  // THE MODE CLOSES, AND IT CLOSES BEFORE THE TERMINATOR. This used to be pushed after the loop, i.e.
  // AFTER the `0xA0 End` the codec had already written, so a track's last event was a control byte —
  // and `layoutImageLessSequence` appends a terminator to any track that does not end on one, which put
  // a SECOND End in the exported stream plus a byte no reader reaches. Both halves are asserted: the
  // closing flag's position AND that the terminator is last.
  checkOpcode(converted, 0, 13, 0xD1, "sq1 legato OFF closes the mode");
  checkOpcode(converted, 0, 14, 0xA0, "sq1 end");
  {
    const auto& events = converted.sequence.tracks[0].events;
    check(!events.empty() && events.back().category == Category::End,
          "the track's LAST event is the terminator, so the exporter appends no second one");
    int legatoOn = 0;
    int legatoOff = 0;
    for (const Event& e : events) {
      if (e.opcode == 0xD0) ++legatoOn;
      if (e.opcode == 0xD1) ++legatoOff;
    }
    checkEq(legatoOn, 1, "one LegatoOn for the track");
    checkEq(legatoOff, 1, "and one LegatoOff");
  }
  check(converted.sequence.tracks[0].loops, "the track is marked as looping");
  // THE LOOP PAIRING THE PLAYER READS (player.cpp): `loopPoint`/`loopEnd` are compared against
  // `Event::offset`, so every event must carry its own offset and the loop fields must address the
  // events they name. Without this the player's probe found nothing, left its loop start at 0 and
  // looped the whole song from the first tick.
  {
    const auto& events = converted.sequence.tracks[0].events;
    bool offsetsAreTheirs = true;
    for (std::size_t i = 0; i < events.size(); ++i) {
      if (events[i].offset != i) offsetsAreTheirs = false;
    }
    check(offsetsAreTheirs, "every landed event carries its own offset");
    const std::uint32_t loopStart = converted.sequence.tracks[0].loopPoint;
    const std::uint32_t loopEnd = converted.sequence.tracks[0].loopEnd;
    // THE BODY, not the 0xC8 itself: the timeline expansion consumes the LoopStart, so the player's
    // probe looks up the first event AT OR AFTER `loopPoint` in the expanded stream — pointing at the
    // LoopStart found nothing and left the loop start at tick 0.
    check(loopStart > 0 && loopStart < events.size() && events[loopStart - 1].opcode == 0xC8,
          "loopPoint addresses the body the LoopStart opens");
    check(loopEnd < events.size() && events[loopEnd].opcode == 0xC9,
          "loopEnd addresses the LoopUntil event");
  }
  checkEq(converted.tally.tempoEvents, 1, "tally: one tempo event");
  checkEq(converted.tally.loopStarts, 1, "tally: one loop start");
  checkEq(converted.tally.loopUntils, 1, "tally: one loop end");
  checkEq(converted.tally.notes, 1, "tally: one note");
  checkEq(converted.tally.rests, 0,
          "tally: the square's rest is NOT a rest byte - the hardware sustains through it");
  checkEq(converted.tally.ties, 3,
          "tally: three ties carry the 768-tick note (192 + 192 + 192 + 192, one byte each)");
  checkEq(converted.tally.programChanges, 1, "tally: the envelope pattern became a program");
  // ALL THREE tracks open in legato mode, including the two whose data is a bare `$FF`: the source
  // events are not empty for them (they carry the End), so they get the flag too. That is also why the
  // count is 3 and not 1.
  checkEq(converted.tally.legatoTracks, 3, "tally: all three tracks opened with LegatoOn");
  for (const std::string& loss : converted.tally.losses) {
    std::printf("    tally note: %s\n", loss.c_str());
  }
}

// A TARGET THAT HAS NO LEGATO COMMAND. The user's request was conditional — "if the output driver
// supports it" — so the other branch is a real path and is pinned here rather than left to inspection:
// the track falls back to `0xCD SlurOff`, NO `0xD0` is emitted (writing an opcode a driver does not
// know is not harmless to the driver: docs/10 §10.5.3's method note), the fallback is NOT slur-on
// (slur would keep the span and lose the re-attack that applies the volume macros), and the tally says
// what the fallback costs.
void noLegatoTests() {
  std::printf(" target without legato\n");
  auto bank = makeBank();
  place(bank, 0x100, {0xF9, 0xD8, 0x58, 0xC8, 0xE5, 0xF8, 0x0C, 0xD1, 0x02, 0x81, 0xFF});
  place(bank, 0x200, {0xFF});
  place(bank, 0x210, {0xFF});
  const auto song = decodeFf1Song(bank, {0x8100, 0x8200, 0x8210}, 0x01);
  if (!song.ok()) {
    check(false, "the no-legato fixture decodes");
    return;
  }
  akseq::codec::nes::NesTargetOptions options;
  options.legatoMode = false;
  const NesTargetSong converted = nesToAkao(ff1ToHub(*song).sequence, {}, options);

  checkOpcode(converted, 0, 0, 0xCD, "without legato the track opens with SlurOff (the ordinary cut)");
  const auto& events = converted.sequence.tracks[0].events;
  bool anyLegato = false;
  bool anySlurOn = false;
  for (const Event& e : events) {
    if (e.opcode == 0xD0 || e.opcode == 0xD1) anyLegato = true;
    if (e.opcode == 0xCC) anySlurOn = true;
  }
  check(!anyLegato, "and not one legato byte is written to a driver that has no such command");
  check(!anySlurOn, "slur is not the fallback either: it would keep the span and lose the re-attack");
  checkEq(converted.tally.legatoTracks, 0, "tally: no track opened in legato mode");
  check(!events.empty() && events.back().category == Category::End,
        "the fallback track still ends on the terminator");
  bool saysWhy = false;
  for (const std::string& loss : converted.tally.losses) {
    if (loss.find("legato") != std::string::npos && loss.find("2 ticks") != std::string::npos) {
      saysWhy = true;
    }
    std::printf("    tally note: %s\n", loss.c_str());
  }
  check(saysWhy, "and the tally names the cost: every note 2 ticks short of its written span");
  // THE DEFAULT IS THE RUNNING DRIVER'S ANSWER, not a hardcoded true: that is what makes "if the output
  // driver supports it" a live gate rather than a comment.
  check(akseq::codec::nes::NesTargetOptions{}.legatoMode ==
            akseq::config::defaultDriver().legatoMode,
        "NesTargetOptions' default is config::defaultDriver()'s own answer");
  check(akseq::codec::nes::NesTargetOptions{}.legatoMode,
        "which is true today: FF7 has 0xD0 and the build plays FF7");
}

// The FF3 fixture from nes_hub's test: a square, two absent channels, the noise channel with two
// presets, and the kick.
NesTargetSong convertFf3() {
  auto bank = makeBank();
  place(bank, 0x100, {0xEF, 0x05, 0xFF});
  place(bank, 0x200, {0xEF, 0xF9, 0x50, 0xFA, 0x50, 0xFF});
  place(bank, 0x210, {0xEF, 0x05, 0x05, 0xFF});
  const std::array<std::uint16_t, 5> offsets = {0x8100, 0xFFFF, 0xFFFF, 0x8200, 0x8210};
  const auto song = decodeFf3Song(bank, offsets, 0x07);
  if (!song.ok()) return NesTargetSong{};
  return nesToAkao(ff3ToHub(*song).sequence);
}

void ff3Tests() {
  std::printf(" ff3 -> ako\n");
  const NesTargetSong converted = convertFf3();
  check(converted.sequence.driver == SourceDriver::Akao, "the FF3 conversion is AKAO too");

  // The noise channel: the flag becomes 0xC4 + 0xAC, and the period code narrows to a rate.
  const auto& noise = converted.sequence.tracks[3].events;
  bool sawNoiseOn = false;
  bool sawNoiseOff = false;
  std::vector<int> clockRates;
  for (const Event& event : noise) {
    if (event.opcode == 0xC4) sawNoiseOn = true;
    if (event.opcode == 0xAC) clockRates.push_back(static_cast<int>(event.raw[0]));
    if (event.opcode == 0xC5) sawNoiseOff = true;
  }
  check(sawNoiseOn, "the noise flag becomes NoiseOn (0xC4)");
  check(sawNoiseOff, "and NoiseOff (0xC5) where the channel stops");
  checkEq(static_cast<long long>(clockRates.size()), 2, "one NoiseClock per flag raise");
  if (clockRates.size() == 2) {
    // THE SPUCNT CLOCK FIELD, chosen by nearest rate. The 2A03's code 4 is 13767 Hz and the reachable
    // SPU rates are an octave apart, so the closest is 11025 Hz (clock 52) at -385 cents - the old
    // five-bucket `code / 3` mapping said 1, which is 1.35 Hz, four octaves and a fifth away.
    checkEq(clockRates[0], 52, "the hi-hat's code 4 takes clock 52 (11025 Hz, -385 cents)");
    // Code 11 is 1758 Hz; the nearest reachable rate is 1378 Hz (clock 40) at -422 cents.
    checkEq(clockRates[1], 40, "the snare's code 11 takes clock 40 (1378 Hz, -422 cents)");
  }
  checkEq(converted.tally.noiseOn, 2, "tally: the flag is raised for each row change");
  checkEq(converted.tally.noiseOff, 1, "tally: and lowered once");
  checkEq(converted.tally.noiseClockNarrowed, 2, "tally: both codes had to share a rate");

  // ITEM 4'S ACTUAL DEFECT, PINNED. A noise note's model key is a `$400E` PERIOD CODE, not a pitch:
  // 0..15 for the white-noise rows and 128..143 for the periodic rows. AKAO note bytes only run
  // 0x00..0x83 (`pitchClass * 11 + length`), so a periodic code built from `key % 12` put its
  // CONTINUATION bytes in the TIE family (0x84..0x8E) and the note vanished from the sequencer — the
  // user's "the track shows notes in the timeline but none of the notes display in the sequencer".
  // Every noise note must therefore be a legal note byte on the noise carrier's record, and the track
  // must name the noise voice, or the generator is never selected and a pulse plays instead.
  int noiseNotes = 0;
  bool noiseNotesLegal = true;
  bool noiseVoiceSeeded = false;
  for (const Event& event : noise) {
    if (event.category == Category::Note) {
      ++noiseNotes;
      if (event.opcode > 0x83 || event.key < 0 || event.key > 127) noiseNotesLegal = false;
    }
    if (event.opcode == 0xA1 &&
        event.operand == akseq::codec::nes::nesProgramNumber(
                             akseq::codec::nes::NesVoiceIndex::Noise, 0)) {
      noiseVoiceSeeded = true;
    }
  }
  checkEq(noiseNotes, 2, "the noise channel's two hits are NOTE events, not ties or rests");
  check(noiseNotesLegal, "and every one is a legal AKAO note byte (0x00..0x83), so it can be drawn");
  check(noiseVoiceSeeded, "the track names the noise voice, so the generator is what sounds");

  // The kick: a percussion voice emits notes on the drum record and says so in the tally.
  const auto& kick = converted.sequence.tracks[4].events;
  int kickNotes = 0;
  for (const Event& event : kick) {
    if (event.category == Category::Note) {
      ++kickNotes;
      // Octave 3's first record (key 36), not octave 2's (24): the FF7 driver transposes a drum note by
      // its key, and 24 makes it play the recording an octave low. See `kNesDrumPlayKey`.
      checkEq(event.key, akseq::codec::nes::kNesDrumPlayKey,
              "a percussion note lands on the key the driver plays at the drum's own rate");
    }
  }
  checkEq(kickNotes, 2, "both kick events became notes");
  checkEq(converted.tally.percussionNotes, 2, "tally: two percussion notes");
  // THE PERCUSSION AND NOISE TRACKS GET THE SAME MODE AS THE MELODIC ONES. Legato is a per-track
  // register and the 2A03's write-per-note reasoning is the same on a noise channel (the FF3 driver
  // re-writes `$400E`/`$400C`), so no voice class is exempt — and a track missed here would be the one
  // place a note still lost its tail.
  int nonEmptyTracks = 0;
  for (std::size_t t = 0; t < converted.sequence.tracks.size(); ++t) {
    const auto& events = converted.sequence.tracks[t].events;
    if (events.empty()) continue;
    ++nonEmptyTracks;
    checkEq(events.front().opcode, 0xD0, "every non-empty track opens with LegatoOn");
    check(events.back().category == Category::End, "and ends on the terminator");
  }
  // THREE, not five: this fixture's two absent channels (`$FFFF`) land as empty tracks, and an empty
  // track has nothing to which the mode could apply. The count is taken from the result rather than
  // hardcoded so the assertion cannot drift from the fixture.
  checkEq(nonEmptyTracks, 3, "this fixture has three non-empty tracks");
  checkEq(converted.tally.legatoTracks, nonEmptyTracks,
          "tally: every non-empty FF3 track opened with LegatoOn");
  bool kickLossStated = false;
  for (const std::string& loss : converted.tally.losses) {
    if (loss.find("drum RECORD") != std::string::npos) kickLossStated = true;
    std::printf("    tally note: %s\n", loss.c_str());
  }
  check(kickLossStated, "the tally says the drum record is the instrument map's choice");
  checkEq(converted.tally.notes, 5, "tally: five notes across the voices");
}

// EVERY ENDLESS TRACK CARRIES THE REPEATS THAT FILL THE SONG'S SHARED LOOP WINDOW.
//
// The user's report on FF2's Chocobo: "a problem with the sequence looping in track 2 and 3 ... in our MML
// it only shows a ]1 so it only loops once". The NES loops every channel INDEPENDENTLY (the ROM walk in
// scratch/nes/ff2_song3_walk.py measures Chocobo's cycles at 768, 192 and 192 master ticks), while the
// transport loops the whole song at ONE window — so a track whose cycle is a quarter of that window must
// repeat four times inside it, or it sounds once per pass and then sits silent. Measured on the real song:
// operand 1 on the long track and 4 on the two short ones, i.e. the MML now reads `]1` and `]4`.
//
// The fixture is hand-built for the reason this file's other fixtures are: the check fails for exactly one
// cause — the count not being filled — and nothing about a ROM has to be present for it to run.
void sharedWindowTests() {
  std::printf(" shared loop window\n");
  akseq::codec::akao::Sequence landed;
  landed.driver = SourceDriver::Nes;
  for (const std::int32_t cycle : {768, 192}) {
    akseq::codec::akao::Track track;
    // THE LoopStart COMES FIRST, as the hub lands it: it is placed when the walk reaches the cycle's
    // destination, which is the body's own first byte, so it precedes the body rather than following it.
    Event start;
    start.opcode = 0xC8;
    start.category = Category::Loop;
    start.mnemonic = "LoopStart";
    start.tick = 0;
    track.events.push_back(start);

    Event note;
    note.opcode = 0x02;
    note.category = Category::Note;
    note.key = 60;
    note.tick = 0;
    note.deltaTime = cycle;
    note.duration = cycle;
    track.events.push_back(note);

    Event close;
    close.opcode = 0xFE;
    close.category = Category::Jump;
    close.mnemonic = "LoopForever";
    close.tick = cycle;
    close.target = 0;  // the LoopStart's index
    track.events.push_back(close);
    landed.tracks.push_back(track);
  }

  const NesTargetSong converted = nesToAkao(landed);
  std::vector<int> plays;
  for (const auto& track : converted.sequence.tracks) {
    for (const Event& event : track.events) {
      if (event.opcode == 0xC9) plays.push_back(event.operand);
    }
  }
  if (plays.size() != 2) {
    check(false, "both endless tracks emit a closing LoopUntil (0xC9)");
    return;
  }
  checkEq(plays[0], 1, "the longest cycle keeps a single pass");
  checkEq(plays[1], 4, "a quarter-length cycle repeats four times in the shared window");
  checkEq(converted.tally.endlessLoopsFilled, 1, "tally: one track needed filling");
  bool saysWindow = false;
  for (const std::string& note : converted.sequence.diagnostics) {
    if (note.find("shared window") != std::string::npos && note.find("768") != std::string::npos) {
      saysWindow = true;
    }
  }
  check(saysWindow, "and the diagnostic names the window it filled them to");
  // AN INTRO BEFORE THE LOOP POINT DEFEATS A SHARED WINDOW, AND IS REFUSED RATHER THAN HALF-APPLIED.
  // `EndlessCycle::length` is measured FROM the LoopStart while `Track::endTick` is measured from tick 0, so a
  // track whose body starts at tick 12 plays `intro + count x body` where the fill solves `count x body =
  // window`. FF2 Chocobo's track 1 is the real case (endTick 780, body 768, twelve master ticks of intro) and it
  // was 12 ticks out of step with the two channels that have none - the user's "the psf exports but the song
  // breaks apart". This is that shape in miniature, with a control that must STILL fill.
  auto twoEndlessTracks = [](bool firstHasIntro) {
    akseq::codec::akao::Sequence seq;
    seq.driver = SourceDriver::Nes;
    // track A: an optional 12-tick pickup, then a 192-tick body that loops forever
    akseq::codec::akao::Track a;
    const std::int32_t intro = firstHasIntro ? 12 : 0;
    if (intro > 0) {
      Event pickup;
      pickup.opcode = 0x02;
      pickup.category = Category::Note;
      pickup.key = 60;
      pickup.tick = 0;
      pickup.deltaTime = intro;
      pickup.duration = intro;
      a.events.push_back(pickup);
    }
    Event start;
    start.opcode = 0xC8;
    start.category = Category::Loop;
    start.mnemonic = "LoopStart";
    start.tick = intro;
    a.events.push_back(start);
    Event body;
    body.opcode = 0x02;
    body.category = Category::Note;
    body.key = 62;
    body.tick = intro;
    body.deltaTime = 192;
    body.duration = 192;
    a.events.push_back(body);
    Event close;
    close.opcode = 0xFE;
    close.category = Category::Jump;
    close.mnemonic = "LoopForever";
    close.tick = intro + 192;
    close.target = intro > 0 ? 1 : 0;  // the LoopStart's index
    a.events.push_back(close);
    a.endTick = intro + 192;
    seq.tracks.push_back(a);

    // track B: half A's body, no intro - so without the guard the window (192) would fill it TWICE
    akseq::codec::akao::Track b;
    Event bStart;
    bStart.opcode = 0xC8;
    bStart.category = Category::Loop;
    bStart.mnemonic = "LoopStart";
    bStart.tick = 0;
    b.events.push_back(bStart);
    Event bBody;
    bBody.opcode = 0x02;
    bBody.category = Category::Note;
    bBody.key = 64;
    bBody.tick = 0;
    bBody.deltaTime = 96;
    bBody.duration = 96;
    b.events.push_back(bBody);
    Event bClose;
    bClose.opcode = 0xFE;
    bClose.category = Category::Jump;
    bClose.mnemonic = "LoopForever";
    bClose.tick = 96;
    bClose.target = 0;
    b.events.push_back(bClose);
    b.endTick = 96;
    seq.tracks.push_back(b);
    return seq;
  };
  const auto playsOf = [](const NesTargetSong& song) {
    std::vector<int> out;
    for (const akseq::codec::akao::Track& track : song.sequence.tracks) {
      for (const Event& event : track.events) {
        if (event.opcode == 0xC9) out.push_back(event.operand);
      }
    }
    return out;
  };
  {
    const NesTargetSong refused = nesToAkao(twoEndlessTracks(true));
    const std::vector<int> introPlays = playsOf(refused);
    checkEq(static_cast<int>(introPlays.size()), 2, "an intro case: both tracks still close with a LoopUntil");
    if (introPlays.size() == 2) {
      checkEq(introPlays[0], 1, "the track with an intro before its loop point keeps ONE pass");
      checkEq(introPlays[1], 1, "and the body-only track beside it does too, so the two cannot drift apart");
    }
    checkEq(refused.tally.endlessLoopsFilled, 0, "nothing is filled when the window cannot be tiled");
  }
  {
    // THE CONTROL: the same pair with no intro anywhere still fills, which is what keeps this guard from
    // silently disabling the feature it protects.
    const NesTargetSong filled = nesToAkao(twoEndlessTracks(false));
    const std::vector<int> controlPlays = playsOf(filled);
    checkEq(static_cast<int>(controlPlays.size()), 2, "the control pair closes with a LoopUntil each");
    if (controlPlays.size() == 2) {
      checkEq(controlPlays[0], 1, "the body-only 192-tick track keeps one pass");
      checkEq(controlPlays[1], 2, "and the 96-tick track repeats twice in the same window");
    }
    checkEq(filled.tally.endlessLoopsFilled, 1, "the control still fills exactly one track");
  }


  // A SINGLE ENDLESS TRACK IS LEFT ALONE: its cycle IS the window, so there is nothing to fill and the
  // pre-existing behaviour (one pass, the transport repeats it) stands.
  akseq::codec::akao::Sequence single;
  single.driver = SourceDriver::Nes;
  single.tracks.push_back(landed.tracks[1]);
  const NesTargetSong one = nesToAkao(single);
  int singlePlays = -1;
  for (const Event& event : one.sequence.tracks[0].events) {
    if (event.opcode == 0xC9) singlePlays = event.operand;
  }
  checkEq(singlePlays, 1, "one endless track needs no fill: its own cycle is the window");
  checkEq(one.tally.endlessLoopsFilled, 0, "and nothing is tallied as filled");
}

void guardTests() {
  std::printf(" guard\n");
  // Converting an AKAO sequence with this codec must not touch it.
  akseq::codec::akao::Sequence akao;
  akao.driver = SourceDriver::Akao;
  akseq::codec::akao::Track track;
  Event note;
  note.opcode = 0x02;
  note.category = Category::Note;
  track.events.push_back(note);
  akao.tracks.push_back(track);
  const NesTargetSong converted = nesToAkao(akao);
  checkEq(static_cast<long long>(converted.sequence.tracks[0].events.size()), 1,
          "an AKAO sequence is passed through, not re-converted");
  checkEq(converted.sequence.tracks[0].events[0].opcode, 0x02, "byte for byte");
  check(!converted.sequence.diagnostics.empty(), "and the refusal is explained in a diagnostic");
}

// AN ODD-BREAK MUST STILL CLOSE ITS LOOP (the user's "FF2's battle theme has loops that are supposed
// to be interrupted but they are not being interpreted"). `$FD` ends the loop and jumps when the pass
// counter is odd (docs/37 §2); the codec used to DROP it as "no AKAO counterpart", which left the loop
// with no closing 0xC9 so the phrase could never be left. This fixture is hand-built rather than taken
// from a ROM, so the check fails for exactly one reason: the terminator not being emitted.
// ===================== THE MAPPER: NES VOICES ONTO THE OUTPUT DRIVER'S BANK =====================
//
// The user: *"FF1/2/3 only ever replaces, can we enable the mapper for it too? (and also the closest match
// defaults should be the specs listed below)"* — pulse 12.5 -> moog, pulse 25 and 75 -> prophet, pulse 50 ->
// bsine, triangle -> tri5, kick -> kick — and the architectural note that the defaults belong to the OUTPUT
// DRIVER, "so we'll have to build into our instrument manifest defaults for each output driver".
//
// Two things are pinned here, and they are different claims:
//
//   1. THE TABLE'S NUMBERS. Every default is a program number in the FF7 manifest, so the check reads that
//      manifest and compares the NAME at the number the table chose. A typo in the table cannot pass.
//   2. THAT A MAPPED CONVERSION ACTUALLY EMITS THE DRIVER'S PROGRAMS, while an unmapped one keeps the NES
//      bank's numbers. Both run through `nesToAkao`, so the option is exercised rather than described.
void mapperTests() {
  std::printf(" mapper\n");
  using akseq::codec::nes::NesVoiceIndex;
  using akseq::codec::nes::nesProgramNumber;
  using akseq::codec::nes::NesTargetOptions;

  // ---- 1. the table, against the FF7 manifest itself ----
  struct Expected {
    NesVoiceIndex voice;
    std::int32_t program;
    const char* name;
  };
  // The names the user gave, and the program each resolves to in FF7PSF/instruments.json. `triS` is the
  // closest name to their "tri5", recorded here so the mapping is visible in the check as well as the code.
  const Expected expected[] = {
      {NesVoiceIndex::Pulse12, 3, "moog"},    {NesVoiceIndex::Pulse25, 2, "prophet"},
      {NesVoiceIndex::Pulse50, 1, "Bsine"},   {NesVoiceIndex::Pulse75, 2, "prophet"},
      {NesVoiceIndex::Triangle, 21, "triS"},  {NesVoiceIndex::Kick, 64, "kick"},
      // THE NOISE ROW IS MAPPED TOO, and its default is the driver's own sine: the user's *"noise shouldn't
      // have to be mapped by the way, it should stay the sine wave with the noise flag enabled"*, refined by
      // *"nah let it be mapped ... a little noise checkbox beside the instrument they choose"*.
      {NesVoiceIndex::Noise, 0, "Sine Wave Mid"},
      {NesVoiceIndex::NoisePeriodic, 0, "Sine Wave Mid"},
  };
  for (const Expected& want : expected) {
    const std::int32_t got = akseq::codec::nes::nesDefaultProgramFor(want.voice, "ff7");
    checkEq(got, want.program, std::string("the FF7 default for ") + want.name);
  }
  // A DRIVER WITH NO TABLE GETS NO DEFAULTS, which is what keeps replace mode the behaviour of every driver
  // this build does not ship a table for.
  checkEq(akseq::codec::nes::nesDefaultProgramFor(NesVoiceIndex::Triangle, "ff8"), -1,
          "a driver with no NES table has no defaults");
  // The map covers EVERY instrument of every voice, because the NES bank's program space is per instrument
  // and the output driver's is per role: sixteen rows per voice must all land on the one target.
  {
    const std::map<std::int32_t, std::int32_t> map = akseq::codec::nes::nesDefaultProgramMap("ff7");
    checkEq(static_cast<int>(map.size()), 8 * 16, "the FF7 map covers every (voice, instrument) program");
    int triangleRows = 0;
    for (int instrument = 0; instrument < 16; ++instrument) {
      const std::int32_t nes = akseq::codec::nes::nesProgramNumber(NesVoiceIndex::Triangle, instrument);
      const auto found = map.find(nes);
      if (found != map.end() && found->second == 21) ++triangleRows;
    }
    checkEq(triangleRows, 16, "all sixteen triangle programs map to triS");
  }
  // THE OCTAVE COPIES A REPLACE IMPORT BAKES INTO THE SEQUENCE. Program 97..106 live in the kick voice's
  // spare slots, so the instrument contract calls them kick; a mapper must read them back as the melodic
  // voice they were copied from, or an FF1/2/3 song arranged to FF7 sends its high notes to the kick row.
  {
    checkEq(static_cast<int>(akseq::codec::nes::nesMappedVoiceOfProgram(
                akseq::codec::nes::nesProgramNumber(NesVoiceIndex::Pulse12, 5))),
            static_cast<int>(NesVoiceIndex::Pulse12), "pulse12's program names pulse12");
    checkEq(static_cast<int>(akseq::codec::nes::nesMappedVoiceOfProgram(
                akseq::codec::nes::nesProgramNumber(NesVoiceIndex::Pulse25, 0))),
            static_cast<int>(NesVoiceIndex::Pulse25), "pulse25's program names pulse25");
    checkEq(static_cast<int>(akseq::codec::nes::nesMappedVoiceOfProgram(
                akseq::codec::nes::nesHighProgramNumber(NesVoiceIndex::Pulse12, 1))),
            static_cast<int>(NesVoiceIndex::Pulse12), "+1 pulse12 copy names pulse12, not kick");
    checkEq(static_cast<int>(akseq::codec::nes::nesMappedVoiceOfProgram(
                akseq::codec::nes::nesHighProgramNumber(NesVoiceIndex::Pulse25, 1))),
            static_cast<int>(NesVoiceIndex::Pulse25), "+1 pulse25 copy names pulse25, not kick");
    checkEq(static_cast<int>(akseq::codec::nes::nesMappedVoiceOfProgram(
                akseq::codec::nes::nesHighProgramNumber(NesVoiceIndex::Triangle, 2))),
            static_cast<int>(NesVoiceIndex::Triangle), "+2 triangle copy names triangle");
    checkEq(static_cast<int>(akseq::codec::nes::nesMappedVoiceOfProgram(
                akseq::codec::nes::nesProgramNumber(NesVoiceIndex::Kick, 0))),
            static_cast<int>(NesVoiceIndex::Kick), "the kick's own program still names kick");
    checkEq(static_cast<int>(akseq::codec::nes::nesMappedVoiceOfProgram(
                akseq::codec::nes::nesProgramNumber(NesVoiceIndex::NoisePeriodic, 15))),
            static_cast<int>(NesVoiceIndex::NoisePeriodic), "the periodic-noise block still names noiseperiodic");
  }
  // THE ROWS THE MAPPER IS BUILT FROM, and the two that carry the "noise" checkbox: eight voices are asked
  // about and exactly the two noise entries are flagged, so the checkbox appears on the right rows and nowhere
  // else. The shell builds its dialog from these lists rather than from one of its own.
  {
    const std::vector<const akseq::codec::nes::NesDefaultTarget*> rows =
        akseq::codec::nes::nesMapperRows("ff7");
    const std::vector<const akseq::codec::nes::NesDefaultTarget*> noiseRows =
        akseq::codec::nes::nesNoiseRows("ff7");
    checkEq(static_cast<int>(rows.size()), 8, "the mapper offers a row per 2A03 voice");
    checkEq(static_cast<int>(noiseRows.size()), 2, "and two of them carry a noise checkbox");
    int flagged = 0;
    for (const auto* row : rows) {
      if (row->noiseRow) ++flagged;
    }
    checkEq(flagged, 2, "the checkbox rows are the noise voices");
    checkEq(static_cast<int>(akseq::codec::nes::nesMapperRows("ff8").size()), 0,
            "a driver with no table offers no rows");
  }

  // ---- 2. a converted track, mapped and unmapped ----
  auto convertedWith = [](const std::map<std::int32_t, std::int32_t>& map) {
    akseq::codec::akao::Sequence landed;
    landed.driver = SourceDriver::Nes;
    akseq::codec::akao::Track track;
    Event instrument;
    instrument.opcode = 0x01;
    instrument.category = Category::Control;
    instrument.mnemonic = "Instrument";
    // The program the hub emits for the pulse-12.5 voice: the NES bank's own number for it.
    instrument.operand = akseq::codec::nes::nesProgramNumber(NesVoiceIndex::Pulse12, 0);
    track.events.push_back(instrument);
    Event note;
    note.opcode = 0x02;
    note.category = Category::Note;
    note.key = 60;
    note.duration = 12;
    track.events.push_back(note);
    landed.tracks.push_back(track);
    NesTargetOptions options;
    options.programMap = map;
    return nesToAkao(landed, {}, options);
  };

  const std::int32_t nesPulse12 = akseq::codec::nes::nesProgramNumber(NesVoiceIndex::Pulse12, 0);
  {
    const NesTargetSong mapped = convertedWith(akseq::codec::nes::nesDefaultProgramMap("ff7"));
    int program = -1;
    for (const Event& event : mapped.sequence.tracks[0].events) {
      if (event.opcode == 0xA1) program = event.operand;
    }
    checkEq(program, 3, "a mapped import emits the OUTPUT driver's program (pulse 12.5 -> moog)");
    check(mapped.tally.mappedPrograms >= 1, "and the tally counts the mapped program");
  }
  {
    const NesTargetSong replaced = convertedWith({});
    int program = -1;
    for (const Event& event : replaced.sequence.tracks[0].events) {
      if (event.opcode == 0xA1) program = event.operand;
    }
    checkEq(program, nesPulse12, "an unmapped import keeps the NES bank's own program (replace mode)");
    checkEq(replaced.tally.mappedPrograms, 0, "and nothing is counted as mapped");
  }

  // ---- 3. the noise channel's "noise" checkbox ----
  //
  // The user: *"you can put a little noise checkbox beside the instrument they choose and keep it enabled"*.
  // Checked — the default — the import keeps the target's noise behaviour; unchecked, the mapped instrument
  // plays as an ordinary tone. Both are measured on the events, not on the option.
  auto noiseConverted = [](bool keepNoiseFlag) {
    akseq::codec::akao::Sequence landed;
    landed.driver = SourceDriver::Nes;
    akseq::codec::akao::Track track;
    Event on;
    on.opcode = 0x01;
    on.category = Category::Control;
    on.mnemonic = "NoiseOn";
    on.operand = 4;  // a 2A03 period code
    track.events.push_back(on);
    landed.tracks.push_back(track);
    NesTargetOptions options;
    options.programMap = akseq::codec::nes::nesDefaultProgramMap("ff7");
    options.keepNoiseFlag = keepNoiseFlag;
    return nesToAkao(landed, {}, options);
  };
  {
    const NesTargetSong withFlag = noiseConverted(true);
    int noiseOn = 0;
    int clock = 0;
    int program = -1;
    for (const Event& event : withFlag.sequence.tracks[0].events) {
      if (event.opcode == 0xC4) ++noiseOn;
      if (event.opcode == 0xAC) ++clock;
      if (event.opcode == 0xA1) program = event.operand;
    }
    // The noise voice's mapped program is the FF7 sine, and the two events that make the SPU generate noise
    // are still there: "the sine wave with the noise flag enabled".
    checkEq(program, 0, "a mapped noise voice takes the driver's sine (program 0)");
    checkEq(noiseOn, 1, "the noise flag survives when the checkbox is on");
    checkEq(clock, 1, "and so does its clock");
    checkEq(withFlag.tally.noiseFlagsDropped, 0, "nothing is counted as dropped");
  }
  {
    const NesTargetSong withoutFlag = noiseConverted(false);
    int noiseOn = 0;
    int program = -1;
    for (const Event& event : withoutFlag.sequence.tracks[0].events) {
      if (event.opcode == 0xC4) ++noiseOn;
      if (event.opcode == 0xA1) program = event.operand;
    }
    checkEq(program, 0, "the program is mapped either way");
    checkEq(noiseOn, 0, "unchecking the box drops the noise flag, so the instrument sounds as a tone");
    checkEq(withoutFlag.tally.noiseFlagsDropped, 1, "and the drop is counted");
  }

  // ---- 4. the transpose column, and its defaults for FF123 only ----
  //
  // The user read the numbers off their own screenshot — *"based on this screenshot can you make these the
  // default transpose numbers?"* — with the condition *"default ONLY FOR FF123 PLEASE"*. Both halves are pinned
  // here: the table's numbers, and that a caller which passes no transpose map gets the pre-column conversion.
  {
    struct WantTranspose {
      NesVoiceIndex voice;
      int semitones;
    };
    const WantTranspose want[] = {{NesVoiceIndex::Pulse12, 0},   {NesVoiceIndex::Pulse25, -12},
                                  {NesVoiceIndex::Pulse50, -12}, {NesVoiceIndex::Pulse75, -12},
                                  {NesVoiceIndex::Triangle, -24}, {NesVoiceIndex::Noise, 0},
                                  {NesVoiceIndex::NoisePeriodic, 0}, {NesVoiceIndex::Kick, 24}};
    const std::vector<const akseq::codec::nes::NesDefaultTarget*> rows =
        akseq::codec::nes::nesMapperRows("ff7");
    for (const WantTranspose& wantRow : want) {
      int got = 12345;
      for (const auto* row : rows) {
        if (row->voice == wantRow.voice) got = row->transpose;
      }
      checkEq(got, wantRow.semitones,
              std::string("the default transpose for voice ") +
                  std::to_string(static_cast<int>(wantRow.voice)));
    }
  }
  // The transposition itself, on the emitted OCTAVE register: key 60 is 5, and 12 semitones down is 4.
  auto octaveOf = [](const std::map<std::int32_t, int>& transpose, int instrumentIndex = 0) {
    akseq::codec::akao::Sequence landed;
    landed.driver = SourceDriver::Nes;
    akseq::codec::akao::Track track;
    Event instrument;
    instrument.opcode = 0x01;
    instrument.category = Category::Control;
    instrument.mnemonic = "Instrument";
    instrument.operand = akseq::codec::nes::nesProgramNumber(NesVoiceIndex::Pulse25, instrumentIndex);
    track.events.push_back(instrument);
    Event note;
    note.opcode = 0x02;
    note.category = Category::Note;
    note.key = 60;  // C4 in the model's own key space (the FF2/FF3 base is MIDI 36)
    note.duration = 12;
    track.events.push_back(note);
    landed.tracks.push_back(track);
    NesTargetOptions options;
    options.transpose = transpose;
    const NesTargetSong converted = nesToAkao(landed, {}, options);
    int octave = -1;
    for (const Event& event : converted.sequence.tracks[0].events) {
      if (event.opcode == 0xA5) octave = event.operand;
    }
    return std::pair<int, int>(octave, converted.tally.transposedNotes);
  };
  {
    const std::map<std::int32_t, int> transpose = {
        {akseq::codec::nes::nesProgramNumber(NesVoiceIndex::Pulse25, 0), -12}};
    const auto moved = octaveOf(transpose);
    checkEq(moved.first, 4, "a -12 transpose moves the notation an octave down (octave 5 -> 4)");
    checkEq(moved.second, 1, "and the tally counts the note it moved");
  }
  {
    // THE INSTRUMENT INDEX IS PART OF THE PROGRAM, and this is the case that made the pulses look untransposed:
    // a NES track plays `voice * 16 + instrument`, the triangle always plays index 0, and a map that names only
    // the voice's BASE program moves the triangle and nothing else. The shell fills all sixteen; this check
    // pins the codec's half, which is that the program it looks up is the one the track actually sent.
    const std::map<std::int32_t, int> perInstrument = {
        {akseq::codec::nes::nesProgramNumber(NesVoiceIndex::Pulse25, 3), -12}};
    const auto byIndex = octaveOf(perInstrument, 3);
    checkEq(byIndex.first, 4, "a track playing instrument index 3 is transposed by its own program's entry");
    checkEq(byIndex.second, 1, "and counted");
    const auto missed = octaveOf({}, 3);
    checkEq(missed.first, 5, "with no entry for that program the note is left alone");
  }
  {
    // NO MAP, NO MOVEMENT: this is the FF4 path and every other caller, and it is the user's "ONLY FOR FF123".
    const auto untouched = octaveOf({});
    checkEq(untouched.first, 5, "an empty transpose map leaves the notation exactly where the source put it");
    checkEq(untouched.second, 0, "and nothing is counted as transposed");
  }

  // ---- 5. the reverb, and its FF123 defaults ----
  //
  // The user: *"please turn on the reverb for all 5 tracks and make the default reverb for FF123 reverb template
  // setting 2 (Studio Medium)"*. Both halves again: the PRESET (the header's `reverbType`) and the per-track
  // switch (`0xC2 ReverbOn`), measured on the converted sequence.
  {
    const akseq::codec::nes::NesImportDefaults defaults = akseq::codec::nes::nesImportDefaultsFor("ff7");
    checkEq(defaults.reverbType, 2, "the FF123 import asks for preset 2");
    check(defaults.reverbOnAllTracks, "and for reverb on every track");
    const akseq::codec::nes::NesImportDefaults none = akseq::codec::nes::nesImportDefaultsFor("ff8");
    checkEq(none.reverbType, -1, "a driver with no entry leaves the preset alone");
    check(!none.reverbOnAllTracks, "and switches nothing on");

    akseq::codec::akao::Sequence landed;
    landed.driver = SourceDriver::Nes;
    for (int i = 0; i < 3; ++i) landed.tracks.push_back({});
    NesTargetOptions options;
    options.reverbType = defaults.reverbType;
    options.reverbOnAllTracks = defaults.reverbOnAllTracks;
    const NesTargetSong converted = nesToAkao(landed, {}, options);
    checkEq(static_cast<int>(converted.sequence.reverbType), 2, "the converted sequence carries the preset");
    int on = 0;
    int depth = 0;
    int depthValue = -1;
    for (const akseq::codec::akao::Track& track : converted.sequence.tracks) {
      for (const Event& event : track.events) {
        if (event.opcode == 0xC2) ++on;
        if (event.opcode == 0xEA) {
          ++depth;
          depthValue = event.operand;
        }
      }
    }
    checkEq(on, 3, "every track opens with 0xC2 ReverbOn");
    // ...AND THE DEPTH, which is what actually feeds the effect: ReverbOn alone is a track allowed into a reverb
    // that receives nothing from it (docs/11 44.8, where the driver's own file writes `depth 10240`).
    checkEq(depth, 3, "and with 0xEA ReverbDepth, without which the track contributes nothing to it");
    checkEq(depthValue, 10240, "at the depth the driver's own files use");
    checkEq(converted.tally.reverbTracks, 3, "and the tally counts them");
    check(converted.tally.reverbPresetName == "Studio Medium", "preset 2 is Studio Medium by its own name");

    // NOTHING ASKED FOR, NOTHING CHANGED: the default an FF4 import and every other caller gets.
    const NesTargetSong plain = nesToAkao(landed);
    checkEq(static_cast<int>(plain.sequence.reverbType), static_cast<int>(landed.reverbType),
            "with no reverb asked for the header is untouched");
    checkEq(plain.tally.reverbTracks, 0, "and no track is switched on");
  }
}

void loopBreakTests() {
  std::printf(" loop break\n");
  akseq::codec::akao::Sequence landed;
  landed.driver = SourceDriver::Nes;
  akseq::codec::akao::Track track;

  Event on;
  on.opcode = 0x02;
  on.category = Category::Note;
  on.key = 60;
  on.duration = 12;
  track.events.push_back(on);

  Event start;
  start.opcode = 0xC8;
  start.category = Category::Loop;
  start.mnemonic = "LoopStart";
  track.events.push_back(start);

  Event body;
  body.opcode = 0x03;
  body.category = Category::Note;
  body.key = 62;
  body.duration = 12;
  track.events.push_back(body);

  Event brk;
  brk.opcode = 0xFD;  // FF2/FF3's odd loop break
  brk.category = Category::Loop;
  brk.mnemonic = "LoopBreak";
  brk.operand = 3;  // the count the source armed
  brk.target = 1;   // the LoopStart's index
  track.events.push_back(brk);
  landed.tracks.push_back(track);

  const NesTargetSong converted = nesToAkao(landed);
  const auto& events = converted.sequence.tracks[0].events;
  int closing = -1;
  for (std::size_t i = 0; i < events.size(); ++i) {
    if (events[i].opcode == 0xC9) closing = static_cast<int>(i);
  }
  check(closing >= 0, "an odd-break emits a closing LoopUntil (0xC9) instead of vanishing");
  if (closing >= 0) {
    checkEq(events[static_cast<std::size_t>(closing)].operand, 3,
            "and it carries the count the source armed");
    checkEq(converted.sequence.tracks[0].loopEnd, static_cast<std::uint32_t>(closing),
            "which is the track's loop end, so the phrase can be left");
  }
  bool saysParityIsLost = false;
  bool saysDropped = false;
  for (const std::string& loss : converted.tally.losses) {
    if (loss.find("parity") != std::string::npos) saysParityIsLost = true;
    if (loss.find("LoopBreak") != std::string::npos && loss.find("dropped") != std::string::npos) {
      saysDropped = true;
    }
  }
  check(saysParityIsLost, "the tally still says the parity rule itself is not expressible");
  check(!saysDropped, "and no longer claims the break was dropped, because it is not");
}

}  // namespace

// THE NOISE PITCH AGAINST THE 2A03'S OWN PERIODS, over the whole table rather than only the codes one
// fixture happens to carry. The user's report was "our synthesized noise doesn't match the pitch of the
// NES noise pitch ... the noise pitch needs to be calibrated to the 2A03 when these import", and what
// this replaced was `clamp(code / 3, 0, 4)` - five LINEAR buckets against sixteen octave-spaced rates,
// measured 11208 cents out on average over the codes Battle 2 uses, against 408 now.
void noiseCalibrationTests() {
  std::printf("\nnoise calibration\n");
  // 44100 * 2^((clock >> 2) - 15), nearest in log frequency to CPU / (2 * (period + 1)).
  const int expected[16] = {60, 60, 60, 56, 52, 52, 48, 48, 48, 44, 44, 40, 40, 36, 32, 28};
  bool matches = true;
  bool monotonic = true;
  int previous = 64;
  int withinHalfOctave = 0;
  for (int code = 0; code < 16; ++code) {
    const int clock = akseq::codec::nes::spuNoiseClockFor(code);
    if (clock != expected[code]) matches = false;
    if (clock > previous) monotonic = false;
    previous = clock;
    if (std::abs(akseq::codec::nes::spuNoiseErrorCents(code)) <= 600.0) ++withinHalfOctave;
  }
  check(matches, "every 2A03 code takes the nearest reachable SPU noise clock");
  check(monotonic, "and a slower NES code never gets a faster clock");
  // FOURTEEN OF THE SIXTEEN land inside half an octave. The exceptions are the two brightest: the NES's
  // fastest noise is 178977 Hz and the SPU's fastest rate is 44100 Hz, so nothing can reach them - which
  // is what per-code noise samples exist to fix, not the clock.
  checkEq(withinHalfOctave, 14, "fourteen codes are inside half an octave");
  check(akseq::codec::nes::spuNoiseErrorCents(0) < -1200.0, "code 0 is out of reach above the SPU's maximum rate");
  check(akseq::codec::nes::spuNoiseErrorCents(1) < -1200.0, "code 1 likewise");
  std::printf("    code  4: clock %2d  NES %8.1f Hz  %+6.0f cents\n", akseq::codec::nes::spuNoiseClockFor(4), akseq::codec::nes::nesNoiseHz(4),
              akseq::codec::nes::spuNoiseErrorCents(4));
  std::printf("    code 11: clock %2d  NES %8.1f Hz  %+6.0f cents\n", akseq::codec::nes::spuNoiseClockFor(11), akseq::codec::nes::nesNoiseHz(11),
              akseq::codec::nes::spuNoiseErrorCents(11));
  check(akseq::codec::nes::nesNoiseHz(15) > 200.0 && akseq::codec::nes::nesNoiseHz(0) > 100000.0,
        "the period table spans the 2A03's real ~220 Hz to ~179 kHz");
}

// =====================================================================================================
// THE PITCH SLIDES AND THE DRY KICK (docs/56)
// =====================================================================================================
//
// Two claims the user asked for by name, both checked on the codec rather than on the landing:
//
//   1. a landed `PitchSlide` becomes an `0xA4` whose two operands are the model's own (so the player
//      glides, the piano roll bends and the exported PSF carries the same gesture);
//   2. the FF3 kick track gets NO `0xC2 ReverbOn` — "shut reverb off of the kick track" — while every
//      other track still does.
void pitchSlideAndReverbTests() {
  std::printf(" pitch slides and the dry kick\n");
  using akseq::codec::nes::NesTargetOptions;

  // --- 1. PitchSlide -> 0xA4 ------------------------------------------------------------------------
  {
    akseq::codec::akao::Sequence nes;
    nes.driver = SourceDriver::Nes;
    akseq::codec::akao::Track track;
    const auto slide = [](std::int32_t tick, std::uint8_t length, std::int8_t semitones) {
      Event event;
      event.category = Category::Control;
      event.mnemonic = "PitchSlide";
      event.tick = tick;
      event.raw[0] = length;
      event.raw[1] = static_cast<std::uint8_t>(semitones);
      event.operandBytes = 2;
      event.operand = semitones;
      event.signedOperand = semitones;
      return event;
    };
    const auto note = [](std::int32_t tick, std::int32_t span) {
      Event event;
      event.category = Category::Note;
      event.mnemonic = "Note";
      event.opcode = 0x21;
      event.key = 60;
      event.tick = tick;
      event.deltaTime = span;
      event.duration = span;
      return event;
    };
    track.events.push_back(slide(0, 24, -5));
    track.events.push_back(note(0, 48));
    track.events.push_back(slide(48, 12, 3));
    track.events.push_back(note(48, 24));
    Event end;
    end.category = Category::End;
    end.mnemonic = "End";
    end.opcode = 0xA0;
    end.tick = 72;
    end.operandBytes = 0;
    track.events.push_back(end);
    nes.tracks.push_back(track);

    const NesTargetSong converted = nesToAkao(nes);
    std::vector<const Event*> emitted;
    for (const Event& event : converted.sequence.tracks[0].events) {
      if (event.opcode == 0xA4) emitted.push_back(&event);
    }
    checkEq(static_cast<long long>(emitted.size()), 2, "both landed slides become 0xA4 events");
    checkEq(converted.tally.pitchSlides, 2, "and the tally counts them");
    if (emitted.size() == 2) {
      checkEq(emitted[0]->raw[0], 24, "the length operand is the model's own byte");
      checkEq(emitted[0]->raw[1], 0xFB, "and the SIGNED semitones are copied through untouched");
      checkEq(emitted[0]->operand, -5, "with the model's signed convenience field");
      checkEq(emitted[0]->operandBytes, 2, "a two-operand command says so");
      checkEq(emitted[0]->tick, 0, "stamped at the note's own tick");
      checkEq(emitted[1]->tick, 48, "and the second at its note's tick, not the first note's end");
      checkEq(emitted[1]->raw[1], 3, "a rising glide keeps its sign");
      check(std::string(emitted[0]->mnemonic) == "PitchSlide", "and it is named for the lane and roll");
    }
  }

  // --- 2. the kick track is left dry -----------------------------------------------------------------
  {
    auto bank = makeBank();
    place(bank, 0x100, {0xEF, 0x05, 0xFF});                     // square: octave 0, one note
    place(bank, 0x200, {0xEF, 0xF9, 0x50, 0xFA, 0x50, 0xFF});   // noise: hi-hat then snare
    place(bank, 0x210, {0xEF, 0x05, 0x05, 0xFF});               // KICK: two events
    const std::array<std::uint16_t, 5> offsets = {0x8100, 0xFFFF, 0xFFFF, 0x8200, 0x8210};
    const auto song = decodeFf3Song(bank, offsets, 0x0B);
    check(song.ok(), "the FF3 reverb fixture decodes");
    if (!song.ok()) return;

    NesTargetOptions options;
    options.reverbType = 2;          // Studio Medium, the FF123 default the user asked for
    options.reverbOnAllTracks = true;
    const NesTargetSong converted = nesToAkao(ff3ToHub(*song).sequence, {}, options);

    const auto countOpcode = [](const akseq::codec::akao::Track& track, std::uint8_t opcode) {
      int count = 0;
      for (const Event& event : track.events) {
        if (event.opcode == opcode) ++count;
      }
      return count;
    };
    checkEq(converted.sequence.reverbType, 2, "the preset reaches the sequence header");
    checkEq(converted.tally.reverbPercussionExcluded, 1, "tally: one percussion track left dry");
    // EVERY OTHER TRACK still gets the switch, empty channels included — that is the behaviour the
    // "turn on the reverb for all 5 tracks" request produced, and the kick is the one exception.
    checkEq(converted.tally.reverbTracks + converted.tally.reverbPercussionExcluded,
            static_cast<long long>(converted.sequence.tracks.size()),
            "every track but the kick is switched on");
    checkEq(countOpcode(converted.sequence.tracks[4], 0xC2), 0,
            "the KICK track (track 5) has no ReverbOn");
    checkEq(countOpcode(converted.sequence.tracks[4], 0xEA), 0, "and no reverb depth either");
    checkEq(converted.sequence.tracks[4].events.front().opcode, 0xA3,
            "but it keeps its own volume head, so its level is still set");
    checkEq(countOpcode(converted.sequence.tracks[0], 0xC2), 1, "the square keeps its ReverbOn");
    checkEq(countOpcode(converted.sequence.tracks[3], 0xC2), 1, "so does the noise channel");
    bool saidSo = false;
    for (const std::string& line : converted.sequence.diagnostics) {
      if (line.find("percussion (kick) track is left DRY") != std::string::npos) saidSo = true;
    }
    check(saidSo, "and the diagnostics say the kick is dry on purpose");
  }
}

// =============================================================================
// THE HIGH-NOTE FAN-OUT (docs/60): a note above the articulation's +24-semitone register reach is
// re-homed onto the bank's higher-rooted copy with a baked `0xA1 ProgramChange`, and restored when the
// line comes back down. The note's KEY IS NOT TOUCHED — that is the whole point of a higher sample: at
// the same key a copy one octave up asks for half the register and sounds at the same pitch.
//
// Fixture: an FF3 square track whose first note is key 96 (octave 5, pitch class 0; base C2 = 36) and
// whose second is key 41 (octave 0, pitch class 5). The pulse12 voice's base sample is rooted at key 60,
// so 96 is twelve semitones above its +24 reach (84) and 41 is well inside it.
void highNoteTests() {
  std::printf(" high notes -> octave copies (docs/60)\n");
  const auto convert = [](bool multisample) {
    auto bank = makeBank();
    place(bank, 0x100, {0xF4, 0x00, 0xEF, 0x50, 0xFF});  // octave 5 note (key 96), octave 0 note (key 41)
    place(bank, 0x200, {0xFF});
    place(bank, 0x210, {0xFF});
    const std::array<std::uint16_t, 5> offsets = {0x8100, 0xFFFF, 0xFFFF, 0x8200, 0x8210};
    const auto song = decodeFf3Song(bank, offsets, 0x0C);
    if (!song.ok()) return NesTargetSong{};
    std::vector<akseq::codec::nes::NesBankVoiceSpec> specs =
        akseq::codec::nes::nesImportVoiceSpecs();
    akseq::codec::nes::appendNesHighVoiceCopies(specs);
    akseq::codec::nes::NesTargetOptions options;
    options.multisample = multisample;
    options.highPrograms = akseq::codec::nes::nesHighProgramsForSpecs(specs);
    return nesToAkao(ff3ToHub(*song).sequence, {}, options);
  };

  const NesTargetSong converted = convert(false);
  check(converted.sequence.driver == SourceDriver::Akao,
        "the high-note fixture still converts to AKAO");
  if (converted.sequence.tracks.empty()) {
    check(false, "the high-note fixture produced no tracks");
    return;
  }
  const auto& events = converted.sequence.tracks[0].events;
  // THE ORDER MATTERS: the program change must arrive BEFORE the note it serves (the player applies a
  // Program cue before a NoteOn in the same frame — player.h's CueKind order).
  std::vector<std::pair<std::string, int>> trace;  // mnemonic/key in stream order
  for (const Event& event : events) {
    if (event.opcode == 0xA1) trace.emplace_back("program", event.operand);
    else if (event.category == Category::Note) trace.emplace_back("note", event.key);
  }
  // The seed names the channel's voice (pulse12 = program 0), then the copy for the high note (97), then
  // the restore for the low note (0).
  check(trace.size() >= 5, "the trace holds the seed, both notes, the copy and the restore");
  if (trace.size() >= 5) {
    const int copyProgram = akseq::codec::nes::kNesHighProgramBase;  // pulse12's +1 copy
    check(trace[0].first == "program" && trace[0].second == 0,
          "the track first names its own voice (pulse12's program 0)");
    check(trace[1].first == "program" && trace[1].second == copyProgram,
          "the high note is preceded by the +1 copy's program change");
    check(trace[2].first == "note" && trace[2].second == 96,
          "and the note's KEY IS UNCHANGED (96): a higher sample changes the register, not the note");
    check(trace[3].first == "program" && trace[3].second == 0,
          "coming back down restores the voice's own program");
    check(trace[4].first == "note" && trace[4].second == 41,
          "and the low note sits where it was written");
  }
  checkEq(converted.tally.highNotesFolded, 1, "tally: one note was above its voice's register reach");
  checkEq(converted.tally.highProgramChanges, 2,
          "tally: two 0xA1 events — one onto the copy, one back to the voice");
  checkEq(converted.tally.highNotesAboveCopies, 0, "and nothing was above even the highest copy");
  checkEq(converted.tally.highNotesLeftToMultisample, 0,
          "a single-sample target leaves nothing to a multisample driver");
  bool saidWhy = false;
  for (const std::string& line : converted.sequence.diagnostics) {
    if (line.find("single-sample target") != std::string::npos) saidWhy = true;
  }
  check(saidWhy, "the diagnostics name the fan-out rather than hiding it");

  // THE MULTISAMPLE TARGET BAKES NOTHING. FF8/FF9's instruments span samples by key, so the same import
  // must leave the note alone and only COUNT what it left to the driver — docs/60 §5's forward contract.
  const NesTargetSong multi = convert(true);
  checkEq(multi.tally.highProgramChanges, 0,
          "a multisample target writes no high-note ProgramChange");
  checkEq(multi.tally.highNotesFolded, 0, "and folds no notes");
  checkEq(multi.tally.highNotesLeftToMultisample, 1,
          "it counts the note it left to the instrument's sample regions instead");
  bool notesUnchanged = true;
  for (const Event& event : multi.sequence.tracks[0].events) {
    if (event.category == Category::Note && event.key != 96 && event.key != 41) notesUnchanged = false;
  }
  check(notesUnchanged, "and every note key is exactly what the source wrote");
}

int main() {
  noiseCalibrationTests();
  std::printf("nes_to_akao: the model -> target codec\n");
  ff1Tests();
  ff3Tests();
  noLegatoTests();
  sharedWindowTests();
  mapperTests();
  loopBreakTests();
  pitchSlideAndReverbTests();
  highNoteTests();
  guardTests();
  std::printf("nes_to_akao: %d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
