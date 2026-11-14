# 08 — Playback fidelity: what we simulate, and what we do not yet

> **Scope (2026-11-14).** This census measures the **AKAO-PSX (FF7) playback path**. Playback now
> follows the selected output driver: the PS1 SPU is one engine among several (S-DSP, N64 RSP, SPU2,
> and the IT/NDS software mixer; docs/189). The PS1 figures below are that engine's fidelity record,
> not a description of the whole product's playback.

This document exists because "as long as our playback is accurate" needs a number attached to it.
Every figure below is measured from the 90 FF7 fixtures with
`psfinfo --histogram FF7PSF`, so it is a census, not an estimate.

## 8.1 We are a re-synthesiser, not a PSF emulator

```
.minipsf + .psflib
  │  PSF container parse, zlib inflate, _lib overlay flatten      ← the real format
  ▼
AKAO sequence decoder → our own Sequence model                     ← re-implementation
  ▼
Player: events → cues → SPU voice registers                        ← re-implementation of the DRIVER
  ▼
SPU engine: ADPCM decode, ADSR, pitch counter, mixing              ← re-implementation of the CHIP
  ▼
PCM → WASAPI
```

The PSF's MIPS code is **never executed during playback**. The Qt shell (`ui/`) does not construct an
`emu::Machine`; for a PS1 target the Player drives `chip::spu::render()` directly, and every other
target runs its own selected output driver's engine (docs/189).

Why: a running MIPS program is opaque, and everything this application is *for* — the piano roll,
editing, surgical export — needs a decoded, structured model. You cannot drag a note in a `lw`/`sw`
stream.

The price: playback accuracy is bounded by how faithfully we reimplement Square's driver. Four
audible defects found by listening in one session were all in that gap — the tempo operand read as
a byte instead of a 16-bit period, the loop address never applied and then wiped by key-on, the
`AUTOCONVERTPCM` format mistake, and the sequence's own ADSR events ignored. An emulator would have
got all four right by accident.

## 8.2 The oracle, and why it matters more than it has been used

`core/src/emu/` implements an R3000 interpreter with an HLE kernel, interrupts, DMA and VBlank.
`Machine` records every SPU register access with its value and instruction index
(`spuAccesses()`), which its own header calls *"the raw material for oracle O-1: the driver's own
key-on/key-off and parameter writes."* `psfinfo --spu <file> [instructions]` now prints it.

### 8.2.1 What the driver actually does when run from a PSF, and why the oracle is not yet usable

Measured, not assumed. Running `107 Hurry!` for **20,000,000 instructions** (24,970,519 cycles,
44 VBlanks, 0 faults):

```
SPU accesses: 375 (183 writes)
SPU registers written (167 distinct)  — and every one is a VOICE register
  0x1F801C00 volL, 0x1F801C02 volR, 0x1F801C04 pitch, 0x1F801C06 startAddr,
  0x1F801C08 adsr1, 0x1F801C0A adsr2 ... and the same six for each of the 24 voices,
  each written exactly ONCE.
```

**Nothing else.** No `0x1F801D80` (main volume), no `0x1F801DAA` (control), no `0x1F801DC0..DFF`
(reverb configuration), no second write to any voice. The driver initialises the voices once and
then sits in a wait loop at `0x800294A8`, absorbing VBlanks.

Why: **a MiniPSF's own overlay is pure DATA.** For `107 Hurry!`, its first byte is `41 4B 41 4F`
("AKAO") and its initial PC (`0x80010000`) is not even inside its own text (`0x801D0000`+). The
psflib is the program, and its entry (`0x800110C0`) is the driver's *initialisation*. In the real
game, the **game code** calls the driver's "start sequence" entry with a sequence pointer. Nothing
in the PSF does that.

So the oracle currently answers "what does the driver's init do" and cannot yet answer "how does
the driver play this song". Before it can validate anything — vibrato's rate, the volume/pan
curves, the reverb preset — the driver's sequence-start entry has to be found and called with the
sequence address. That is the specific piece of work standing between this project and a reference
that can check our re-synthesis against the real thing, and it is worth its own round rather than
being assumed.

The practical consequence for the ✗ column below: those items are blocked on **documented units I do
not have**, not on effort. AKAO's vibrato depth is documented precisely (two scales, ~50 or ~700
cents at maximum) but its **rate** has no stated unit anywhere; guessing a frequency would produce
something that sounds like vibrato and cannot be shown to be right.

**The vibrato operands, measured** (`psfinfo --vibrato`, over all 90 songs). 88 of the 90 use a vibrato
opcode, so this is a whole-soundtrack feature rather than a curiosity. The operand ROLES are now
identified from their distributions rather than assumed:

| opcode | operands | measured shape |
|---|---|---|
| `0xB4` Vibrato | 3 | `(delay, rate, depth)` — operand 0 is 96 in 1,372 of 1,463 events, which is two beats at ppqn 48; operand 1 takes 5 distinct values in 1..20 and operand 2 takes 4 in 1..12 |
| `0xB5` VibratoDepth | 1 | a 0..127 controller, 11 distinct values, most often 10 |
| `0xB6` VibratoOff | 0 | 44 events |
| `0xDD` VibratoDepthFade | 2 | `(36, 0)` in all 14 events |

So the first two operands of `0xB4` are a delay and a rate, and the third is a depth — and a `0xB4`
followed later by a `0xB5` is the "start it, then open it up" shape the census count shows (1,463
against 1,458).

**What is still missing is the rate's UNIT**, and the data cannot supply it: 1..20 could be ticks, a
divider, or an index into a driver table, and it is the most common value 1 that is fastest if the
music is anything to go by. That one mapping is what the oracle would settle, and it is worth being
explicit that the operand work did not settle it — a guessed vibrato would make the audio worse, which
is the opposite of the point.

## 8.3 The census

Status is what the **player** does, at 2026-10-04. `decoder` means the event's effect is already
folded into the model (note keys and durations), so the player needs to do nothing.

| opcode | event | count | status |
|---|---|---|---|
| 0xA0 | End | 119 | ✓ |
| 0xA1 | ProgramChange | 1,491 | ✓ |
| 0xA2 | OneTimeDuration | 1,565 | ✓ decoder |
| 0xA3 | Volume | 1,637 | ✓ |
| 0xA4 | PitchSlide | 78 | ✗ |
| 0xA5 | Octave | 1,707 | ✓ decoder |
| 0xA6 | IncrementOctave | 7,052 | ✓ decoder |
| 0xA7 | DecrementOctave | 6,960 | ✓ decoder |
| 0xA8 | Expression | 5,355 | ✓ |
| 0xA9 | ExpressionFade | 6,627 | ✓ stepped cues |
| 0xAA | Pan | 1,851 | ✓ |
| 0xAB | PanFade | 231 | ✓ stepped cues |
| 0xAD,0xAE,0xAF,0xB1,0xB2 | ADSR rates | 354 | ✓ |
| 0xB4 | Vibrato | 1,349 | ✗ pitch modulation |
| 0xB5 | VibratoDepth | 1,349 | ✗ pitch modulation |
| 0xB6 | VibratoOff | 29 | ✗ |
| 0xB8,0xB9 | Tremolo + depth | 16 | ✗ |
| 0xBB,0xB7,0xBF | ADSR modes | present | ✓ |
| 0xBC,0xBD | PanLFO + depth | 35 | ✗ |
| 0xC0,0xC1 | Transpose | 4 | ✗ (negligible) |
| 0xC2,0xC3 | ReverbOn/Off | 1,635 | ✗ no reverb engine |
| 0xC6,0xC7 | PitchModOn/Off | 2 | ✗ |
| 0xC8,0xC9 | LoopStart/LoopUntil | 806 | ✓ playback loops |
| 0xCC,0xCD | Slur on/off | 2,354 | ✓ decoder |
| 0xD0,0xD1 | Legato on/off | 92 | ✓ decoder |
| 0xD8,0xD9 | Tuning | 42 | ✗ |
| 0xE8 | Tempo | 224 | ✓ |
| 0xEA | ReverbDepth | 97 | ✗ |
| 0xEC,0xED | DrumOn/Off | 53 | ✓ percussion |
| 0xEE | Jump | 739 | ✓ decoder |
| 0xF0 | LoopBranch | 8 | ✓ decoder |
| 0xF2 | ProgramChangeNoAttack | 106 | ✓ |
| 0xF4..0xF7 | Overlay voice + balance | 118 | ✗ |
| 0xF8,0xF9 | AlternateVoice | 45 | ✗ |
| 0xFD,0xFE | TimeSignature / Measure | 334 | metadata only |

## 8.4 Priority

Ordered by (audible impact × count), not by count alone.

1. **Drum kits (0xEC).** ✅ **DONE.** The structure was confirmed by the data before a line was
   written: 23 songs, 50 kits, 290 non-empty records, and **290 of 290 articulation IDs inside the
   0..92 articulation space** where random bytes would land there only about a third of the time.
   `psfinfo --drums` prints it. Verified by counting rather than by listening: 107 Hurry! plays 161
   notes of which **45 come through a drum kit**, and 101 The Prelude — which has no `DrumOn` —
   parses zero kits and plays zero drum notes, so there are no false positives.
2. **Vibrato (0xB4/0xB5, 2,698).** The **pitch modulation** the format actually uses in FF7; the
   dedicated PitchMod events appear twice in the whole game.
3. **Reverb (0xC2/0xC3/0xEA, 1,732).** 1,600+ songs' worth of reverb sends into an engine that has
   none. Large perceived difference, and a real feature rather than a fix-up.
4. **Song looping (0xC8/0xC9, 806).** ✅ **DONE.** 62 of the 90 songs have a counted loop, but only
   **31 start at tick 0** — the rest loop from inside the song (The Prelude loops ticks 3072..6145 of
   10049), so a naive restart would be wrong for half of them. The player restores the per-track
   state that was in force *at the loop point* before re-entering, and the range is switchable (the
   `L` key in the app) because a sequencer user may want to hear a song through once. Verified by
   counting wraps, not by listening: for a loop of 47.1 s ending at 94.2 s, a 50 s render wraps
   **0** times, 110 s wraps **1**, 200 s wraps **2**, and with looping off **0**. Audio similarity
   could not have shown this — a repeating song correlates with itself whether or not it looped,
   which is exactly the trap the first attempt fell into.
5. **PitchSlide / Tuning / Tremolo / PanLFO.** Small counts, cheap once the LFO machinery exists.
6. **Overlay and alternate voices (0xF4..0xF9).** 163 events; a layering feature.

## 8.5 The rule this document exists to enforce

For anything in the ✗ column, the question is not "does it sound plausible" but **"does it match the
driver"** — and the driver is runnable. A feature marked ✓ above on the strength of reading a
reference implementation is a hypothesis; the ones marked "stepped cues" and "ADSR" are exactly
that, and they are switchable or measurable so they can be checked rather than believed.

## 8.6 When this goal is complete

Asked plainly, so the answer is a checklist and not a feeling. The goal is complete when all six
hold. Until then it stays open.

1. **Reading — DONE.** Every reachable byte of all 90 songs is modelled: 0 unmodelled, 90/90 fully
   modelled, 0 unknown reachable opcodes, with a 100% coverage floor so a regression fails a gate
   rather than passing quietly. (Was 78.8% when the encoder gate was written, then 21.2% unmodelled
   until the counted-loop fix in round 34.)

2. **Playback fidelity.** Every control event in the census above is either implemented, or
   declared out of scope in this document with a reason. Implemented events are validated against
   `emu::Machine` — the real driver — not only against the reference implementation. Concretely
   outstanding: **drum kits** (0xEC, percussion), **vibrato** (0xB4/0xB5, the pitch modulation FF7
   actually uses), **reverb** (0xC2/0xC3/0xEA), **song looping** (0xC8/0xC9 — songs currently play
   through and stop, which is wrong for FF7).

3. **Editing.** Transposition, duration and undo/redo work. Either note insertion and deletion land,
   or they are declared out of scope for v1 in writing and the interface says so instead of implying
   an editor that cannot add a note. Length-changing edits need the pointer table, the overlay
   extents and the container rebuilt together; that is a milestone, not an afternoon.

4. **Export.** Already verified surgical: the written file is reloaded and diffed, and the only bytes
   that change are the ones the edit intended. Must stay byte-exact (gate G2) and should grow a
   standalone export that does not depend on a `_lib` sitting next to it.

5. **Localization.** English and Japanese, a Phase 1 requirement in the approved dossier (docs/07),
   currently untouched. Not optional, and not a Phase 2 nicety.

6. **The app.** A window that opens a song, shows the piano roll, plays, edits, undoes and exports —
   **all of which it does today**. This item is about the interface being honest: every capability
   present or explicitly marked absent, and a MIDI-sequencer-style editing surface once playback
   fidelity is settled.

### The honest estimate

We are at round 34 of a 60-round budget. On current evidence: playback fidelity 2–4 rounds, oracle
validation alongside it 1–2, localization 1–2, editing scope 1–3, interface work 2–4. That puts a
realistic completion around **round 45–50**, and the largest single risk to that estimate is not any
item above — it is that **every listening report so far has found a real defect**, four of them
major, none of which any gate would have caught. The bugs that mattered were heard, not asserted.


---

## 8.9 Tempo is a map, not a rate

Recorded here because it was listed as known debt for many rounds: the Player fixed the rate from the
FIRST tempo event and then scheduled every cue at an absolute frame computed from it. A song that
changes tempo therefore played correctly up to the change and then drifted further out of time the
longer it went.

**Measured: 16 of the 90 FF7 songs change tempo mid-song**, and the shapes are musical rather than
noise, which is why this was worth doing rather than tolerating:

| Song | Shape | Duration before → after |
|---|---|---|
| 203 Good Night, Until Tomorrow! | a ritardando, 61.1 → 51.9 BPM over ten steps | 7.98 → 8.49 s |
| 204 On That Day, 5 Years Ago | accelerando–decelerando swell, 69.3 → 85.6 → 65.2 | 94.42 → 95.99 s |
| 201 Main Theme of Final Fantasy VII | a four-step flourish, 86.6 → 74.4 → 86.6 | 343.72 → 366.26 s |
| 207 Electric de Chocobo | 178.3 → 163.0 | 87.52 → 95.60 s |
| 102a Opening ~ Bombing Mission | 99.8 → 135.5 | 276.49 → 222.07 s |
| 417 World Crisis | speeds up | 575.38 → 482.36 s |
| 418 Staff Roll | slows right down | 259.08 → 419.44 s |

`Player` now holds a tempo map of every `(tick, secondsPerTick)` point, and `frameAtTick`,
`tickAtFrame`, `secondsAtTick` and `bpmAtTick` all go through it. Every cue, the loop range, a seek and
the transport readouts use those. The app no longer has a "ticks per frame" constant at all — with a
tempo change in the song, that is not a property of the song, and leaving it in place would have been a
trap for the next person.

**The check that could have failed.** The 74 songs with a single tempo event have byte-identical
durations to before, and all 16 of the changing songs moved, each in a musically explicable direction.
A regression that quietly flattened the map would have changed all 90.

**How the bug was nearly shipped.** The first version of the map tested its plausibility range against
`60 / (bpm * ppqn)` — seconds per tick — while the expression under test *is* the BPM. Every tempo
event was therefore rejected as implausible and all 90 songs fell back to the 120 BPM default while
still reporting a period. It compiled, ran, and looked correct. `tools/psfinfo --tempo` now prints the
whole map and `tests/tempo_map.cpp` asserts the four conversions over a synthetic two-tempo sequence,
fixture-free.
---

## 8.10 The file's own playback window

Every one of the 90 songs declares a `length` tag and 80 declare a `fade`. Both were being ignored, so a
looping song played for ever instead of ending the way the file says. 101 The Prelude makes the point
exactly: it declares 4:19 against a 2:34 sequence, so it is meant to loop and then fade.

`psf::parseTagSeconds` reads the convention's forms — `ss`, `ss.xxx`, `mm:ss`, `mm:ss.xxx` — and reports
anything else as ABSENT rather than guessing. `std::stod` would accept `1e3` and ` 12abc`, and a misread
length plays a song for the wrong time or not at all. Zero stays a value, because zero is a real answer
("no fade") and treating it as an absence would be a different lie in the other direction.

`PlayerOptions::playbackSeconds` and `fadeSeconds` give the Player a window that REPLACES the sequence's
own end, a linear fade applied to the finished mix, and silence past it. The counted loop only runs
inside the window: past it the song is fading, and wrapping back would contradict the file's own length
tag.

### 8.10.1 A note-off that silenced the rest of a track

The test for the above failed with the level fine for three tenths of a second and then zero, which
reads like a fade bug and was not one. The sweep it prints located it in one line:

```
rms per 0.1 s: 987 2629 2743 0 0 0 0 ...
```

The synthetic notes had their off and the next on at the SAME tick. The cue sort's final key is the cue
kind's **enum order**, and that enum had `NoteOn` before `NoteOff` — so the new note started and was
immediately stopped, and the line went silent from there on.

The comment above that sort claimed the opposite:

> "A NoteOff that shares a frame with a NoteOn must not silence the new note, so NoteOff is emitted
> before NoteOn for equal frames"

**The comment described the intent and the code encoded its negation.** The enum now matches the
comment, so `NoteOff` precedes `NoteOn` while `Adsr` and `Drum` still precede both. The decoder's
`delta - 2` normally keeps off and on apart, but at tempo two ticks can round to the same frame, so this
was reachable in real songs at speed.

After, with the same sequence: `987 2629 2765 1787 3478 987 2629 2765 1787 3478 | 840 1789 1506 489 349 |
0 0 0 0 0` — every note fires, the fade falls monotonically, and past the window it is silence. The
repeat of the first ten windows is the point: the pattern is identical twice because all of its notes
now fire, where before only the first did.
### 8.10.2 The fade was in the wrong place

The first WAV export was the right length — 268.10 s, the declared 4:19 plus 9 s — and ended at full
volume, with the fade somewhere else entirely. The cause is one line, read at the END of `render()`:

```cpp
const std::uint64_t start = framesRendered_;
```

`framesRendered_` is **rewound by a loop length on every wrap during the call**, so reading it
afterwards gives the position *inside the loop* rather than the position *in the buffer*. A window
longer than the sequence is exactly the case that wraps, so the fade's origin was wrong for every song
that loops — which is most of them. Captured at the top of the call instead.

Measured on the real export afterwards:

| second | rms |
|---|---|
| 259..260 | 1378.3 |
| 263..264 | 881.1 |
| 266..267 | 281.3 |
| 267..268 | 87.1 |
| 268..269 | **0.0**, and the last frames are exactly `0 0` |

`tests/playback_window.cpp` [6] renders a **looping** sequence with a window longer than its loop and
asserts the envelope falls and the tail is silent — the case that was broken, and one the earlier tests
could not reach because their sequences did not loop.
### 8.10.3 Two clocks

The live path renders in device-sized chunks; the WAV export renders the whole song in one call. Test
[7] in `tests/playback_window.cpp` asks whether the result depends on the chunk size — because if it
does, the exported file is not what the user heard.

**It did.** The first difference was at frame 176411 of 264600: **4.000 s in**, which is exactly the
fade's start, and 168400 samples differed.

The cause is one variable doing two jobs:

| | `framesRendered_` | `elapsedFrames_` |
|---|---|---|
| what it means | position on the **cue timeline** | how much has been **played** |
| a loop wrap | **rewinds** it — the notes after a wrap are the ones at the loop point | must **not** rewind |
| used by | cue scheduling, loop detection | the declared length, the fade, the end of the song, the chunk budget |

The declared `length` and `fade` are wall-clock properties of the song, not of where the sequencer's
cursor happens to be, so every wrap was moving the fade. The fix before this one captured the buffer's
start frame at the top of the call — right for one big render, still wrong for a chunked one, since each
chunk then takes its own incorrect origin.

A seek sets **both**: it moves the playhead *and* uses up that much of the window. Moving only one would
make the ending depend on where the user clicked.

The lesson generalises past this bug: *a variable that means "a position" is not always a variable that
means "elapsed time"*, and the two only coincide when nothing ever rewinds. This is the same family as
the loop point that was a byte offset in a tick variable and the auto-scroll that compared ticks to
pixels — three times now, the units or the clock, not the arithmetic.
---

## 8.11 Vibrato and tremolo

88 of the 90 songs use vibrato (`0xB4`, 1,463 events; `0xB5` depth, 1,458; `0xB6` off, 44) and
tremolo uses the same shape at `0xB8`/`0xB9`/`0xBA`. Neither affected the audio.

**Vibrato** moves the voice's pitch; **tremolo** moves its per-side volume. Both are applied once per
64-frame step and both are computed from the note's *own* pitch and volumes, captured at key-on, so a
step is recomputed from scratch rather than compounding on its own last output.

### The units are the one inference in the Player

The operands are documented: VGMTrans names them delay, rate and depth, and the observed ranges are
1..20 and 1..12. What the driver *does* with them is not, because VGMTrans converts to MIDI, where
pitch bend and volume are different quantities — so it confirms the operands and not the arithmetic.

What is used here, and why:

| operand | reading | evidence |
|---|---|---|
| **rate** | cycles per second | the range 1..20 is where a vibrato lives |
| **depth** | sixteenths | 10, by far the most common `VibratoDepth`, is 0.63 of a semitone; 6, the most common `Vibrato` depth, is 0.38. Both are sizes a string section actually uses, and no other simple divisor puts the common values in a musical range |
| **delay** | ticks before the LFO starts | the common value 96 is about 1.5 s |

`kModulationDepth` (in the divisor) is the single number to change if it sounds wrong.

### The step had to be absolute

A test asserts the modulated output is identical whether the caller renders it in one call or in
1,021-frame pieces, because that is what makes the exported WAV the same as what the device played.
It failed twice:

| difference | cause |
|---|---|
| 5,646 samples | step boundaries relative to each call's start |
| 1,940 samples | steps made absolute, but still applied off-boundary |
| **0** | applied only when the frame is a multiple of the step |

The second failure is the one worth keeping: a caller's chunk can end mid-step, and applying the LFO
there samples it at a point that depends on where the call happened to stop. The first difference was
at frame 1029 — one chunk past the 1,021-frame boundary. This is the same shape as §8.10.3: the
modulation has a clock, and it must not be the caller's.
---

## 8.12 Reverb — solved from the data, not inferred

### The preset is in the file, and the values are in the driver

Reverb was recorded here as blocked because AKAO has no preset-selection opcode: only `0xC2 ReverbOn`,
`0xC3 ReverbOff`, `0xEA ReverbDepth` (2 operands) and `0xEB ReverbDepthFade`. That is true, and it
does not matter — **the preset is in the sequence header**. `Sequence::reverbType` is parsed from it
already, and across the FF7 set it is:

| type | songs | preset |
|---|---|---|
| 1 | 45 | Studio Small |
| 2 | 3 | Studio Medium |
| 3 | 33 | Studio Large |
| 4 | 9 | Hall |

**And the register values are in the driver image**, in a table of seven standard presets, found by
searching the psflib for the known patterns:

| preset | offset in the flattened image |
|---|---|
| Room | 0x3B3F4 |
| Studio Small | 0x3B438 |
| Studio Medium | 0x3B47C |
| Studio Large | 0x3B4C0 |
| Hall | 0x3B504 |
| Space Echo | 0x3B548 |
| Half Echo | 0x3B614 |

Each entry is 0x44 bytes — 32 halfwords and padding — and the order matches the standard PSX preset
order, so `reverbType` indexes it directly. This is a **read of the game's own data**, not a guess:
the driver ships the table and the sequence names the entry.

### The algorithm

The SPU's reverb is public hardware, fully specified, and implemented in the open source
[lv2-psx-reverb](https://github.com/ipatix/lv2-psx-reverb) by Michael Panzlaff (ISC). Per sample:

```
mem(idx) = buffer[(idx + address) & mask]

Lin = vLIN * left;  Rin = vRIN * right

mem(mLSAME) = (Lin + mem(dLSAME) * vWALL - mem(mLSAME - 1)) * vIIR + mem(mLSAME - 1)
mem(mRSAME) = (Rin + mem(dRSAME) * vWALL - mem(mRSAME - 1)) * vIIR + mem(mRSAME - 1)
mem(mLDIFF) = (Lin + mem(dRDIFF) * vWALL - mem(mLDIFF - 1)) * vIIR + mem(mLDIFF - 1)
mem(mRDIFF) = (Rin + mem(dLDIFF) * vWALL - mem(mRDIFF - 1)) * vIIR + mem(mRDIFF - 1)

Lout = vCOMB1*mem(mLCOMB1) + vCOMB2*mem(mLCOMB2) + vCOMB3*mem(mLCOMB3) + vCOMB4*mem(mLCOMB4)
Rout = ... same with the R fields

Lout -= vAPF1 * mem(mLAPF1 - dAPF1); mem(mLAPF1) = Lout; Lout = Lout*vAPF1 + mem(mLAPF1 - dAPF1)
Lout -= vAPF2 * mem(mLAPF2 - dAPF2); mem(mLAPF2) = Lout; Lout = Lout*vAPF2 + mem(mLAPF2 - dAPF2)
(and the same pair for R)

out = Lout * wet + Lin * dry
```

**The reverb runs at 22050 Hz in hardware, not 44100** — the SPU spends one 44100-cycle on left and
the next on right. The delay and address fields are in halfwords and have to be scaled if the
implementation runs at a different rate.

### What is still unknown, and is written down rather than guessed

- **How `0xEA`'s depth maps to wet/dry.** The observed value is 10240 for every song seen so far;
  the operand pair needs a census before it can be trusted.
- **Whether `vIIR` is pre-corrected.** The reference implementation converts it to the host rate;
  at 44100 with a 22050 reverb the conversion is part of getting the decay right.
- **The main-volume routing.** The reverb is fed from the same voices, and how much of each voice
  reaches it is a separate question from how much reaches the dry output.
### 8.12.1 The DSP is IMPLEMENTED — and the diagnosis recorded here first was wrong

**This section used to say the reverb could not be built.** It said the algorithm reads four comb
addresses (`mLCOMB1..4`) that are never written, so the network is silent. That observation was
**wrong**, and the reverb is now built, tested and audible.

The correction, which matters more than the feature: **`mLCOMB1..4` are not comb *taps*, they are the
accumulator SOURCES** (`ACC_SRC_A0..D1`). What fills them is the `MIX_DEST` accumulators — which in the
preset table are the fields this project happens to call `mLAPF1/2` and `mRAPF1/2`. Both register lists
are in register order, so a preset field maps to a register **by position**, and once that mapping is
written down the algorithm is Corlett's, verbatim.

| preset field | psx-spx register | | preset field | psx-spx register |
|---|---|---|---|---|
| `dAPF1`, `dAPF2` | `FB_SRC_A`, `FB_SRC_B` | | `dLSAME`, `dRSAME` | `IIR_SRC_A0/A1` |
| `vIIR` | `IIR_ALPHA` | | `mLDIFF`, `mRDIFF` | `IIR_DEST_B0/B1` |
| `vCOMB1..4` | `ACC_COEF_A..D` | | `dLDIFF`, `dRDIFF` | `IIR_SRC_B1/B0` |
| `vWALL` | `IIR_COEF` | | `mLAPF1/2`, `mRAPF1/2` | **`MIX_DEST_A0..B1`** |
| `vAPF1`, `vAPF2` | `FB_ALPHA`, `FB_X` | | `vLIN`, `vRIN` | `IN_COEF_L/R` |
| `mLSAME`, `mRSAME` | `IIR_DEST_A0/A1` | | `mLCOMB1..4` | `ACC_SRC_A0..D1` |

The buffer is **one mono delay line** in halfwords wrapping over the SPU's reverb region — psx-spx's
"end address is fixed at 7FFFEh" — with the work address advancing two halfwords per 22050 Hz step
while the output runs at twice that. Two things about it are easy to get wrong and both are
load-bearing: it is **not** a stereo pair, and the **wrap is what makes the reads see the writes**.

**Implementation**: `SpuReverb` in `core/include/akseq/chip/spu_reverb.h`, a port of Corlett's PeOPS
reverb. Configured from `Sequence::reverbType` on every player build, switched on by `0xC2` and off by
`0xC3`, with the depth from `0xEA`.

**Verified**: `tests/spu_reverb.cpp` (71 checks) runs every preset and requires each to be finite, not
to blow up, to **produce sound**, and to decay — the non-silence check exists because silence is what
the first attempt produced and silence passes every stability check. `tests/playback_window.cpp` then
checks the **wiring**: a song with `0xC2` renders differently from the same song without it
(174188 of 176400 samples), the reverb **adds** energy rather than replacing the signal, and an
unresolvable reverb type falls back to dry rather than failing.

**The downsample filter is a guess.** Corlett's own eight coefficients, which he states are his
approximation because he could not derive the SPU's bandlimiting. Everything downstream of it is his
algorithm. If the reverb sounds wrong, that filter is the first thing to suspect.

**What is still an inference**: how `0xEA`'s depth maps to wet level. The code treats the observed
10240 as full wet. Listening is the only way to settle it.

### 8.12.2 Two properties of the reverb worth knowing

**It does not depend on how the caller chops the render.** The reverb carries a downsampler position
and a fractional step accumulator across calls, so a step could land on a different sample depending on
where the caller stopped — the same failure that made the modulated output chunk-dependent once
already. `tests/playback_window.cpp` renders the same reverb-laden song in one call and in chunks of 1,
7, 64, 1000 and 4096 frames, and requires the samples to be identical. They are. It also builds two
players from the same sequence and requires them to agree, which a static or shared buffer would break.

**Its AUDIO state is deliberately not rewound on a seek, but its SETTING is.** These are two different
things and only one of them should be restored:

- the **setting** — whether reverb is on, and at what depth — is replayed by `resetToFrame`, because the
  `Reverb` cue is in the same dispatcher as the modulation cues. A seek lands with the right reverb
  switched on.
- the **delay line** is not rewound. A reverb tail is history: on hardware, seeking into the middle of a
  song does not silence the room, and a loop point does not cut the tail that crosses it. Restoring the
  buffer would be the wrong answer, and it also means the samples after a seek are **not** expected to
  match a fresh play-through. Any future test asserting play-vs-replay equality for a song with reverb
  is asserting something false; the modulation has that equality test and the reverb deliberately does
  not.
## 8.13 The output rate is one number, and every live Player must be built at it

The Preferences pane can set the WASAPI/ASIO stream to 44100, 48000 or 96000 Hz. The engine resolves that
to one number - `Playback::audioRate_`, exposed as `Playback::audioSampleRate()` - and uses it for both
halves of the contract: the rate the Player is constructed with, and the rate the device is opened at.
`Playback::kSampleRate` (48000) remains only as the MCP offline render's rate; it is not the live rate.

The Song List's four sandbox previews (NES, SNES, the FF7 folder branch and the FF8/FF9 branch) did not
follow that rule: each built its Player at `Playback::kSampleRate`. With the output configured at 44100 Hz
every preview rendered at 48000 and was replayed at 44100 - **8.84 % slow and flat**, reported as *"it's
playing slower as if playing a 44100Hz song while the driver is 48000Hz"*. A sandbox Player's PCM is sent
to the device with no resampling, so this is a pitch/tempo error, not a quality setting; and because the
preview is still audible, no silence check could see it.

Fixed by reading `playback_.audioSampleRate()` once at the top of `previewPlaySong` and building all four
Players with it. `Player::sampleRate()` and `Playback::sandboxSampleRate()` expose the rate a preview
*actually* renders at, and `--selftest-songlist-preview` asserts preview == engine rate for FF7, FF8 and
FF9. The check pins 44100 Hz when the settings happen to say 48000, so it is falsifiable on any machine.
Measured against the pre-fix build (`build-ui\ui\akseq-qt.exe`):

| Configuration | Document | Before the fix | After the fix |
|---|---|---|---|
| 44100 Hz output | FF7 Prelude | `peak=4560 rate=48000/44100` **FAIL** | `peak=4591 rate=44100/44100` PASS |
| 44100 Hz output | FF8 102 Balamb Garden | `peak=5433 rate=48000/44100` **FAIL** | `peak=5408 rate=44100/44100` PASS |
| 44100 Hz output | FF9 105 Vivi's Theme | `peak=2362 rate=48000/44100` **FAIL** | `peak=2358 rate=44100/44100` PASS |
| 96000 Hz output | all three | - | `rate=96000/96000` PASS |
