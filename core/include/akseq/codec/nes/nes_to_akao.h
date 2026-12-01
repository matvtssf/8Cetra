// The model → target codec for an imported NES song — docs/40 §3's second hub commitment:
// "playback goes model → existing player, and any target emission is a separate model→target codec
// with tallies".
//
// =============================================================================
// WHY A CODEC AND NOT A PLAYER CHANGE
// =============================================================================
//
// A landed NES sequence (`nes_hub.h`) carries the 2A03's SOURCE bytes in `Event::opcode` and is
// marked `SourceDriver::Nes`, because the model's first commitment is that an import never lands in
// target opcodes. The player, the editor and the encoder all read AKAO opcodes. So the bridge is
// this: turn the landed model into an AKAO sequence, once, explicitly, with every fact that could
// not cross written into a tally — instead of teaching the player a second opcode set.
//
// The AKAO side is the real VERSION_1_0 vocabulary (`akao_seq.cpp`'s own table):
//
//   * notes are bytes 0x00-0x83 = `pitchClass * 11 + deltaIndex`, ties 0x84-0x8E and rests
//     0x8F-0x99 share the same 11-entry delta table
//     (`kDeltaTimeTable = {192, 96, 48, 24, 12, 6, 3, 32, 16, 8, 4}`);
//   * `0xA0` End, `0xA1` ProgramChange, `0xA3` Volume, `0xA5` Octave, `0xA8` Expression,
//     `0xAC` NoiseClock, `0xC4`/`0xC5` NoiseOn/Off, `0xC8` LoopStart, `0xC9` LoopUntil (operand 0
//     means 256 passes), `0xE8` Tempo (2 operands), `0xEE` Jump.
//
// A NES note sounds its WHOLE written span. The 2A03's driver re-writes the channel's registers per
// note ($4000 duty+volume, $4002/$4003 period), so the note runs until the next write and its envelope
// re-attacks at each one — there is no gap and no bend. AKAO's default is the opposite: a note byte
// sounds for `delta - 2` unless slur or legato is in force (`akao_seq.cpp:276`). The conversion
// therefore gives every note its full duration AND asks the target for LEGATO (`0xD0 LegatoOn`), not
// slur: legato suppresses the cut and still re-attacks, while slur suppresses the cut by never
// re-attacking — which is what silenced the NES volume macros when this codec used it (docs/10
// §10.5.3 measures both on the FF7 driver's own files).
//
// ...AND ONLY A TARGET THAT HAS THE COMMAND GETS IT. That is `NesTargetOptions::legatoMode`, which by
// default is the answer of the driver this build plays (`config::defaultDriver()`, config/driver.h).
// A target without it falls back to `0xCD SlurOff` — the format's ordinary per-note cut — and the loss
// is counted rather than hidden, because emitting an opcode a driver does not know is not harmless to
// the driver (docs/10 §10.5.3's method note).
//
// WHAT THE TALLY SAYS, and why it is not an apology: what the two engines cannot share — the odd-pass
// `LoopBreak` (docs/39 §6.3: "FF3's `FD` odd-break has no AKAO counterpart"), a resolved branch (an
// AKAO Jump names an ENCODED offset the encoder, not this codec, produces), the percussion record,
// the per-instrument program numbers, the noise clock's 14 codes against the SPU's 5 rates, and any
// span the delta table cannot sum to exactly.

#pragma once

#include "akseq/codec/akao/akao_seq.h"
#include "akseq/config/driver.h"  // NesTargetOptions' default: the driver THIS BUILD plays

#include <array>
#include <map>
#include <string>
#include <vector>

namespace akseq::codec::nes {

// WHICH KEY EACH NOISE VOICE HAS TO GO OUT ON, as data rather than as a bank pointer: this header must
// not include the bank (the bank header includes this one), and the answer is a per-code key anyway.
// `AkaoBank::driverKeyFor` computes it from the record's own base-pitch table.
//
// `noiseKey[code]` is the key whose FF7-driver pitch is unity for that code's voice, or -1 to use the
// measured fallback rule (`kNesDrumKey + 12 + code`). The kick needs no entry: its key is the single
// constant `kNesDrumPlayKey` (nes_bank.h).
struct NesNoiseKeys {
  std::array<int, 16> noiseKey{};
  NesNoiseKeys() { noiseKey.fill(-1); }
};

// =============================================================================
// HIGHER-ROOTED SAMPLE COPIES — the sequence side of the one-sample-driver fix
// =============================================================================
//
// WHY THIS EXISTS. The pitch register tops out at 4x unity (see `NesTargetOptions::multisample`), so a
// sample rooted at unity key K cannot sound a note above K+24. The NES bank is built from ONE CYCLE PER
// VOICE, and its melodic roots (60 for the pulses, 48 for the triangle after its own octave-down law) are
// far below the sources' top notes — FF1/FF2/FF3 reach key 105/106/94 (docs/60 §2), and a note there pins
// at 0x4000 and sounds up to two octaves flat. The bank therefore carries the same waveform AGAIN, one and
// two octaves higher (a "higher sample"), and this is how the sequence asks for it.
//
//   * `baseCeiling[voice]` — the highest key the voice's ORDINARY articulation can play (its unity key
//     +24). A note at or below it needs no copy.
//   * `copies[voice]` — the higher-rooted copies, ascending by `lastKey`: program 97 selects the +1-octave
//     copy for the first five voices, 98 the second voice's, and so on (the exact numbering is
//     `nes_bank.h`'s `nesHighProgramNumber`, which is the ONE place it is defined).
//
// A MULTISAMPLE DRIVER DOES NOT NEED ANY OF THIS — one instrument would carry all three roots and pick by
// key. That is FF8/FF9, and docs/60 §5 keeps the note for when their drivers land.
struct NesHighCopy {
  int program = -1;   // the 0xA1 operand that selects this articulation
  int lastKey = -1;   // the highest key it can play: its own unity key + 24
};

struct NesHighPrograms {
  std::array<int, 8> baseCeiling{};                  // per NesVoiceIndex; -1 = no copy fan-out
  std::array<std::vector<NesHighCopy>, 8> copies{};  // ascending `lastKey`
  NesHighPrograms() { baseCeiling.fill(-1); }
  [[nodiscard]] bool empty() const noexcept {
    for (const auto& voice : copies) {
      if (!voice.empty()) return false;
    }
    return true;
  }
};

// WHAT A NOTE NEEDS: no copy (the track's own program is right), or one of the copies. `aboveAllCopies`
// means even the highest copy is below the key, so the note will still pin — counted rather than hidden.
struct NesHighChoice {
  int program = -1;
  bool aboveAllCopies = false;
};

[[nodiscard]] NesHighChoice nesHighChoiceForKey(const NesHighPrograms& high, int voice,
                                               int key) noexcept;

// WHAT THE TARGET DRIVER CAN EXPRESS THAT THIS CODEC WOULD LIKE TO SAY. One value rather than a chain
// of booleans, and the default is not a guess: it is the answer of the driver this build plays, so an
// import is gated on the real output driver's capability with no second place to keep in step
// (config/driver.h's `legatoMode`, whose own comment carries the evidence and the version law).
//
// The fallback when it is false is deliberately NOT slur: slur keeps the written span but removes the
// re-attack, and a NES import's volume macros are applied by the re-attack — that is the defect
// `nes_to_akao.cpp` records fixing once already. A target without legato gets the format's ordinary
// per-note cut (`0xCD SlurOff`) and a tally entry naming the notes it shortens.
struct NesTargetOptions {
  bool legatoMode = akseq::config::defaultDriver().legatoMode;
  // =========================================================================
  // THE HIGH NOTES, FOR A DRIVER THAT CANNOT MULTISAMPLE
  // =========================================================================
  //
  // THE CEILING THIS IS ABOUT. A PSX/S-DSP voice plays at `4096 * 2^((key - unityKey)/12)` and clips
  // above 4x — 0x4000 — in the hardware AND in this project's player (`AkaoBank::pitchFor`). So a note
  // more than +24 semitones above the articulation's unity key pins at the ceiling and sounds flat. The
  // faithful NES bank roots its pulses at key 60 and its triangle at 48, so its reach ends at key 84
  // (pulses) and 72 (triangle) while the sources go to 106 — measured over all three ROMs, docs/60 §2.
  //
  // THE TWO WAYS OUT, WHICH IS THE USER'S DISTINCTION:
  //   * a ONE-SAMPLE driver (FF4/FF5/FF6/FF7) gets the fix BAKED INTO THE SEQUENCE: the bank carries
  //     higher-rooted copies of the same voice, and this codec emits a `0xA1 ProgramChange` selecting the
  //     copy whose register range covers the note, then restores the voice's own program when the line
  //     comes back down. `highPrograms` is that contract, built by the bank that the same import hands
  //     to the player (`nes_bank.h`'s `nesHighProgramsForSpecs`); empty means "no copies, do not fold".
  //   * a MULTISAMPLE driver (FF8/FF9, VERSION_3_x) does not get anything baked: one instrument names
  //     several samples and the driver picks by key, so the note's key stays the whole story. This build
  //     has no such driver yet; `multisample` below is the switch the 2A03 import will read when one
  //     lands, and docs/60 §5 is the standing note for the bank side of that change.
  bool multisample = akseq::config::defaultDriver().multisample;
  // The octave-up copies the bank carries, per voice, with the highest key each one can play. Empty is
  // the pre-existing behaviour for every caller that does not build a bank (tests, the SNES paths).
  NesHighPrograms highPrograms;
  // NES PROGRAM -> OUTPUT DRIVER PROGRAM, and EMPTY MEANS "NO MAPPING": every program keeps the number the
  // NES bank gave it, which is replace mode — the behaviour every import had before the mapper existed. A
  // non-empty map is what makes an import MODE possible: the same landed model, emitted against the running
  // driver's own sample bank. `nes_mapping.h` builds it from the per-driver default table, and a driver with
  // no table yields an empty map and therefore replaces, not maps.
  std::map<std::int32_t, std::int32_t> programMap;
  // KEEP THE HARDWARE'S NOISE FLAG on the noise channel — the mapper's "noise" checkbox, on by default. Checked
  // (true), the codec emits `0xC4 NoiseOn` / `0xAC NoiseClock` as it always has, so the SPU's noise generator
  // replaces the mapped sample's data and the instrument the user chose on that row is the voice it is built
  // around. Unchecked, those two events are dropped and the mapped instrument sounds as an ordinary tone —
  // which is the user's *"let it be mapped ... a little noise checkbox beside the instrument they choose"*.
  bool keepNoiseFlag = true;
  // NES PROGRAM -> THE SEMITONES THE NOTATION IS TRANSPOSED BY, the mapper's transpose column. Empty (the
  // default) moves nothing, so the FF4 path and every caller that does not use the column convert exactly as
  // they did before — which is the user's condition: *"default ONLY FOR FF123 PLEASE"*. It is a placement of the
  // notation, not a retune: the input audition still plays the 2A03 voice at the chip's own pitch.
  std::map<std::int32_t, int> transpose;
  // THE REVERB THE IMPORT ASKS FOR: the sequence header's preset, and whether every track gets `0xC2 ReverbOn`.
  // -1 / false leave both exactly as they were, which is the default and the FF4 path — the values come from
  // `nes_mapping.h`'s per-driver entry (`nesImportDefaultsFor`), so a NES import is FF123's business alone.
  std::int32_t reverbType = -1;
  bool reverbOnAllTracks = false;
};

struct NesTargetTally {
  int tracks = 0;
  int notes = 0;
  int rests = 0;
  int ties = 0;                 // extra tie bytes, because the span exceeded one delta entry
  int octaveChanges = 0;
  int tempoEvents = 0;
  int volumeEvents = 0;
  // LEVELS ALREADY IN FORCE, so not written again. A number rather than a silent saving: the user asked whether
  // the excessive volume commands were the trouble, and this is how much of that traffic was repetition.
  int volumeRepeatsSkipped = 0;
  // LEVEL CHANGES DROPPED BECAUSE A NOTE STARTS ON THE SAME TICK: the attack supersedes them, and leaving them in
  // was what made every computed level inaudible (docs/11 44.16).
  int expressionCancelledByAttack = 0;
  // TICKS WHOSE EXPRESSION EVENTS HAD TO BE REORDERED so the attack precedes the decay tail (docs/11 44.16).
  int expressionTicksReordered = 0;
  int programChanges = 0;
  // THE HIGH-NOTE FAN-OUT (docs/60). `highNotesFolded` is how many notes were above their voice's
  // articulation reach and were re-homed onto a higher-rooted copy; `highProgramChanges` is the `0xA1`
  // events written to select those copies (and to restore the voice's own program afterwards) — the
  // number to read first, because it is ZERO when the fix is absent. `highNotesAboveCopies` counts notes
  // above even the highest copy's reach: they still pin at 4x, and saying so is the honest part.
  // `highNotesLeftToMultisample` is the same census on a multisample target: zero baked, and this many
  // notes left to the instrument's sample regions (FF8/FF9; docs/60 §5).
  int highNotesFolded = 0;
  int highProgramChanges = 0;
  int highNotesAboveCopies = 0;
  int highNotesLeftToMultisample = 0;
  // HOW MANY PROGRAM CHANGES WERE MAPPED onto the output driver's bank rather than left as the NES bank's own
  // numbers. Zero is replace mode; a mapped import reports its volume here so "did the mapper do anything" is
  // a number rather than an impression.
  int mappedPrograms = 0;
  // NOISE FLAGS THE MAPPER'S CHECKBOX TURNED OFF. Zero is the default and the behaviour every import had;
  // a positive number says how many `NoiseOn`/`NoiseClock` pairs were dropped because the user unchecked the
  // box on the noise row.
  int noiseFlagsDropped = 0;
  // NOTES THE TRANSPOSE MOVED, and notes it could not move all the way because the key space ends. Two numbers
  // rather than one because they are different facts: the first says the column did something, the second says
  // part of what it asked for was not available (the same distinction `akao_snes_v1.cpp` draws for FF4).
  int transposedNotes = 0;
  int transposesClamped = 0;
  // THE REVERB THE IMPORT SWITCHED ON. `reverbPresetName` is empty when no preset was asked for (or the build
  // carries none), and `reverbTracks` counts the tracks that got `0xC2 ReverbOn` — so "is the reverb on, and
  // what preset" is two facts a report can print rather than two things a reader has to assume.
  int reverbTracks = 0;
  // TRACKS LEFT DRY ON PURPOSE: the percussion (kick) track, which gets no `ReverbOn` because a DAC slam has
  // no pitch and no tail to sit in a reverb (the user's "shut reverb off of the kick track"). Zero when the
  // song has no percussion track, so a melodic-only import reads exactly as it did.
  int reverbPercussionExcluded = 0;
  std::string reverbPresetName;
  int noiseOn = 0;
  int noiseOff = 0;
  int noiseClockNarrowed = 0;   // period codes that had to share one of the SPU's five rates
  // THE PITCH MODULATION (FF2's `$F6` envelope, FF3's `$F5-$F7` third operand). `vibratoArms` is how
  // many `0xB4` events were emitted at all — the number that is ZERO when the vibrato is dropped, and
  // the one to read first. Only a shape that TURNS AROUND is armed: a one-shot or one-way NES pitch
  // envelope is a period-linear SLIDE, and AKAO's `0xB4` free-runs a square where the hardware moved
  // once — those land as `pitchSlides` below instead (docs/43 §5, docs/39 §4.2).
  int vibratoArms = 0;
  int vibratoOffs = 0;          // 0xB6 events: an instrument change with no pitch envelope after one
                                // that had it, because the player's vibrato is cleared only there
  // THE PITCH SLIDES EMITTED, as `0xA4` events. A NES pitch envelope whose offsets do not average out
  // over its cycle, and FF3's `$F8` hardware sweep, both land here — one event per source step when the
  // staircase is coarse, one per note when it is a slope (nes_hub.cpp's `pitchSlidesForNote`). This is
  // the number to read first: zero on a song that has a slide in the source is the defect.
  int pitchSlides = 0;
  // The LARGEST rate error of any armed vibrato, in percent: AKAO's rate operand is an integer
  // divisor on 6.53 Hz (docs/32 3.3) so a 5.008 Hz NES vibrato lands on 6.53 (+30.4%) and a 7.5 Hz
  // one on the same code (-12.9%). There is no operand that removes it; this is the size of it.
  double vibratoRateErrorPercent = 0.0;
  int loopStarts = 0;
  int loopUntils = 0;
  int infiniteLoopsAs256 = 0;   // an unbounded NES loop becomes 0xC9 with operand 0 (256 passes)
  // HOW MANY TRACKS OPENED IN LEGATO MODE (`0xD0`). One per non-empty track when the target answers
  // `NesTargetOptions::legatoMode`, and ZERO — with a loss entry — when it does not: the number to
  // read first when a song's notes come out 2 ticks short.
  int legatoTracks = 0;
  // HOW MANY ENDLESS TRACKS HAD THEIR `0xC9` OPERAND FILLED with the repeats that fit the song's shared
  // loop window. The NES loops each channel independently and the transport loops the song at one window,
  // so a track whose cycle is a fraction of that window needs its count raised or it sounds once per pass
  // (FF2 Chocobo: 4). Zero means every endless track already filled the window.
  int endlessLoopsFilled = 0;
  int percussionNotes = 0;
  int foldedStateEvents = 0;    // NES writes whose effect the articulation/bank absorbs
  // TICKS THE CODEC COULD NOT WRITE. Structurally ZERO: every span is now either an exact sum of
  // delta-table entries or is written through `0xA2` (`nextNoteLengthCues`), so a non-zero value is a codec
  // defect rather than a format limit - tests/nes_ff3_grace gates it at zero over the three ROMs.
  int ticksNotRepresentable = 0;
  // SPANS OF 1, 2 OR 5 TICKS - the three no sum of delta-table entries reaches - each written as
  // `0xA2 NextNoteLength` followed by the note/tie/rest byte. The table's smallest entry is 3 and a NES
  // one-frame note is TWO master ticks, so this is where FF3's grace notes live ("Elia, the Maiden of
  // Water": a G one frame long slurring into the F after it) and FF2's one-frame arpeggio. Before the cue
  // the codec dropped every one and counted the ticks; this says how many came back. Zero on a song with
  // no one-frame note is the ordinary reading.
  int nextNoteLengthCues = 0;
  std::vector<std::string> losses;

  [[nodiscard]] int totalLosses() const { return static_cast<int>(losses.size()); }
};

struct NesTargetSong {
  akseq::codec::akao::Sequence sequence;  // driver = Akao: this one the player understands
  NesTargetTally tally;
};

// Convert a landed NES sequence (driver = Nes) into the AKAO sequence the existing player,
// encoder and editor already consume. A sequence that is not `SourceDriver::Nes` is returned with a
// diagnostic and unchanged events, so a caller cannot accidentally double-convert.
//
// `keys` carries the per-code noise keys measured off the bank this sequence will play through
// (`NesNoiseKeys` above); the default uses the measured fallback rule.
//
// `options` carries what the OUTPUT driver can express (`NesTargetOptions` above), and its default is
// the running driver's own answer, so the ordinary call is `nesToAkao(landed)`.
[[nodiscard]] NesTargetSong nesToAkao(const akseq::codec::akao::Sequence& nesSequence,
                                      const NesNoiseKeys& keys = NesNoiseKeys{},
                                      const NesTargetOptions& options = NesTargetOptions{});

// THE NOISE CALIBRATION, exposed so it can be tested without a song in the way. `nesNoiseHz` is the
// 2A03's LFSR rate for a period code, `spuNoiseClockFor` the SPUCNT clock (bits 8..13) whose rate is
// nearest in log frequency - the SPU's sixteen rates are an OCTAVE apart, so this is as close as the
// shared generator can come - and `spuNoiseErrorCents` is the residual that remains.
[[nodiscard]] double nesNoiseHz(int periodCode);
[[nodiscard]] std::uint8_t spuNoiseClockFor(int periodCode);
[[nodiscard]] double spuNoiseErrorCents(int periodCode);

}  // namespace akseq::codec::nes
