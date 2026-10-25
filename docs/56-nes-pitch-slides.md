# Pitch slides in Final Fantasy 1, 2 and 3 on the NES

**Round: 2026-10-16.** The request, verbatim: *"Final Fantasy 1 2 and 3 need pitch slide support, please
implement."* Two things were asked for and both are here:

1. **the slides themselves** — each source's own pitch movement imported, played, drawn and exported;
2. **the kick track out of the reverb** — *"shut reverb off of the kick track (track 5)"*, which is the
   FF3 percussion channel.

The user also raised the design question that decides the whole conversion, and §2 answers it with the
arithmetic rather than with an opinion:

> *"I don't know how pitch sweeps will work, they're logarithmic but Akao's drivers are all linear. I
> guess we'll have to hardcode them with detune or specific pitch settings."*

No detune table and no per-note hardcoding is needed. The next section says why, in one line: **`0xA4` is
linear in *semitones*, which is logarithmic in frequency — the same domain the 2A03's sweep works in.**

---

## 1. What the sources actually contain, measured over the real ROMs

`build-nes\tests\nes_slide_diag.exe` walks every song of the three ROMs in `FF123NES\` and counts what
each source holds and what this importer makes of it. The ROMs are copyrighted fixtures and are never
committed (dossier D9), so the benchmark is a diagnostic with the paths as arguments, not a gate.

```
build-nes\tests\nes_slide_diag.exe [ff1.nes] [ff2.nes] [ff3.nes] [--samples N] [--envelopes]
```

| game | songs | notes | `$F8` sweep writes | landed `PitchSlide`s | emitted `0xA4` | vibrato arms (`0xB4`) |
|---|---|---|---|---|---|---|
| **FF1** | 24 | 4,289 | 0 | **0** | **0** | 0 |
| **FF2** | 31 | 6,880 | 0 | **2** | **2** | 81 |
| **FF3** | 65 | 21,831 | 24 | **95** (85 of them from the sweep) | **95** | 146 |

Per-song detail, the lines the diagnostic prints:

```
FF2  song 20 Sound Effect 4       2 slides   track 0: 0xA4 tick 0 len 192 st -17;  track 1: -18
FF3  song  9 Good Ol' Fellows     4 slides   track 0/1: 0xA4 tick 1092 len 7 st +7; tick 1860 st +7
FF3  song 10 Go Above the Clouds  1 slide    0xA4 tick 240 len 67 st +18
FF3  song 32 Battle 1             6 slides   track 1: 0xA4 len 6 st -6, six of them
FF3  song 40 This is the Last Battle -3-  25 slides   -24, -17 semitones
FF3  song 42 Battle 2            16 slides   -12, -23 semitones
FF3  song 48 The Everlasting World (Ending Theme) -1-  2 slides   -50 semitones
FF3  song 49 Hazardous Short Music 1  17 slides   +9 semitones
FF3  song 51 This is the Last Battle -2-  10 slides   +1/+2 semitones
FF3  song 52 Let's Play the Piano!  6 slides   -9/-10/-13
FF3  song 53 Parting with a Companion  8 slides  -2/-6
```

**FF1's zero is structural, not a gap in the importer**, and it has a byte-level witness rather than a
recollection: FF1's engine writes `#$7F` to `$4001`/`$4005` on every period write
(`scratch/ff1dis/bank_0D.asm:1454-1455`, `:1499`, `:1515` — the disassembly's own comment says "disable
sweep unit"), and its command set (`$D0-$FF`, docs/36 §2.2) contains no pitch-modifying code at all. The
only `$4001` write outside that is the world-map error sound effect (`:1075-1076`). So "pitch slide
support for FF1" is the shared machinery — the Pitch Wheel lane, the note bends, the `0xA4` export —
being present for FF1 songs with nothing in the source to feed it; the diagnostic prints zero, and
`tests/nes_hub.cpp` pins zero.

**FF2's two slides are in a sound effect, not a song**: `Sound Effect 4`, both square tracks, a −17/−18
semitone fall over 192 ticks. The candidate envelope is `$BEFB` (`+1:1 →0`, a continuous period rise =
a pitch fall), and no *music* track in FF2 selects a one-way envelope at all — FF2's nine envelopes are
seven vibratos, a `$BEC4` one-shot rise and the `$BEF9`/`$BEFB`/`$BEFD` slides, and the songs use the
vibratos.

**FF3's slides are mostly the hardware sweep**, and they land on the famous tracks: Battle 1, Battle 2,
two of the Last Battle pieces, the Ending Theme, Hazardous Short Music. That is the audible half of this
round.

### 1.1 The `$F8` bytes, and why 24 sweep writes produced 85 slides

`$F8 eppp nsss` writes `$4001`: `e` enable, `p` = one update every `p+1` half-frames, `n` direction,
`s` shift. The census shows both uses:

* `$08` (enable **clear**, negate set) is the common write — **not a slide**. The sweep unit computes its
  target even while disabled, so the driver has to keep the negate bit set to avoid the target-period
  mute (docs/38 §2.5). This is why a naive "count the `$F8` commands" reading would have reported 24
  slides where there are none.
* the enabled writes are `$85`, `$8D`, `$8F`, `$9E`, `$B5`, `$C4`, and they are what the 85 sweep slides
  come from.

---

## 2. The domain question: `0xA4` is not the wrong shape for a logarithmic source

The user's concern is the right one to raise, and it resolves in favour of using `0xA4` as it is:

| quantity | domain | per unit of time |
|---|---|---|
| AKAO `0xA4` | **linear in semitones** (`player.cpp` ramps `2^(slide/12)`, and the FF7 driver's accumulator multiplies a semitone table) | constant semitones — i.e. **geometric in frequency** |
| 2A03 sweep unit | `period += period >> shift` every `p+1` half-frames | **constant fraction of the period**, so constant *semitones per update* |
| 2A03 pitch envelopes | `period_low += offset`, held for each step's frames | a staircase of period units, ≈ constant semitones per step for small offsets |

So a semitone-linear ramp **is** the sweep's own law, exactly; the only residual is the sweep's integer
`period >> shift` quantisation (sub-semitone). For the envelopes, one period unit is 6.8–13.8 cents at
these pitches (docs/43 §2.5 measures 13.79 c p-p at `$7D`, 10.92 c at `$9E`), so a linear semitone ramp
matches one step to within half a step.

Where a single ramp is genuinely wrong is a **coarse staircase**, and that case is handled by emitting
**one `0xA4` per source step** instead of one per note:

* **fine staircase = constant slope** (FF2 `$BEFB` `+1` every frame; FF3 env 8 `−1` every 4 frames) →
  a single glide across the note. The ramp is the limit those steps approach, and it is exact for a
  constant slope.
* **coarse staircase = the gesture** (FF2 `$BEC4` `+0:4 +1:15`; a stepped figure) → one glide per step,
  each as short as the format can say. This is the run of `0xA4`s that the piano roll's per-note slide
  *list* (`NoteRect::PitchSlidePoint`) and the Pitch Wheel lane were already built to draw — the siren in
  docs/21 §17.4 is the same shape.
* **drifting LFO** (an envelope that wobbles *and* moves, e.g. FF3 env 12 or env 2's 50-frame lead-in) →
  the wobble is `0xB4`, and one glide carries the **centre** it moves to. The threshold is a whole period
  unit: every two-level NES vibrato sits half a unit below its written pitch (docs/43 §2.5's trace holds
  `$7D`/`$7E` for a note written at `$7E`), and turning that half unit into a slide would put a permanent
  detune and a visible bend on every note of a song that contains no slide at all.

The step count decides between the last two: **eight or fewer movements inside the note is a gesture**
(each is reproduced); more is a slope (one glide), because 60+ events per note would be a file rather
than a gesture.

### 2.1 The sign, stated once

The driver adds the offset to the period **low byte** and never writes the high byte, so the offset
saturates at `$00`/`$FF` — the source's own "a slide abruptly stops at the nearest boundary". **A
positive offset RAISES the period, which LOWERS the pitch**, so a positive period offset becomes a
negative semitone count in `0xA4`. `pitchSlideSemitones` (`nes_hub.cpp`) is the one place that sign is
applied, and `tests/nes_hub.cpp` pins both directions.

---

## 3. What the implementation is

### 3.1 The landed event (the hub → model contract)

`nes_hub.cpp` lands one `Category::Control`, mnemonic `"PitchSlide"` event per glide, **before** the note
it belongs to (so the codec's cursor is still on the note's own tick and the piano roll attaches the bend
to the note that *starts* there, not to the one whose span ends there):

| field | meaning |
|---|---|
| `tick` | where the glide starts: the note's own tick, or a later source step of a coarse staircase |
| `raw[0]` | its length in **master ticks** (1..255; the format's 0-means-256 is never produced) |
| `raw[1]` / `operand` / `signedOperand` | the **signed semitones** the glide lands on, from the note's own key |
| `operandBytes` | 2 |

`kPitchSlideMnemonic` (`nes_hub.h`) is the one copy of the name, used by both the producer and the codec.

### 3.2 The classifiers (`nes_hub.cpp`)

| function | what it decides |
|---|---|
| `pitchStepsFromFf2` / `pitchStepsFromFf3` | the two decoders' step arrays, in one shape (`frames[]`, `offsets[]`, `loopStep`) |
| `runPitchEnvelope` | one note's pass: the cumulative state per frame, its average, the last frame that moved, and how many times it turned around |
| `pitchEnvelopeIsVibrato` | the arm event's `hasVibrato`: a probe run that turns around at least twice. A one-way envelope does not, which is exactly the distinction `0xB4` cannot make |
| `pitchMoves` / `pitchSlidesForNote` | the glides a note owes: per step when the staircase is coarse, one ramp when it is a slope, the centre when it wobbles |
| `pitchSlideSemitones` | period units → semitones, with the low-byte rail and the signed-byte range counted |
| `landPitchSlides` | pushes the events and counts them |
| `landSweepSlide` | the `$F8` law (`ratio = 1 ± 2^-shift` per update, `updates = frames × 2 / (p+1)`, the APU's `8..2047` rails) |

A `$F8` byte with the enable bit clear is deliberately **not** a slide, and the trace
(`AKSEQ_NES_SLIDE_DEBUG=1`) prints the byte, the enable bit and the computed endpoint so that decision is
checkable rather than assumed.

### 3.3 The codec (`nes_to_akao.cpp`)

A landed `PitchSlide` becomes `0xA4` with its two operands copied through untouched, counted in
`NesTargetTally::pitchSlides`. No re-derivation, so the landed event and the emitted opcode cannot drift
apart. The player's `PitchSlide` cue, `buildPianoRollLayout`'s note bends and `effectLanes`' Pitch Wheel
row all read that opcode, so **import, playback, notation, lane, MML and the exported PSF all see the
same gesture**.

### 3.4 The dry kick

`nesToAkao`'s reverb sweep (`options.reverbOnAllTracks`) now skips `Track::voiceKind ==
VoiceKind::Percussion` — which these imports set for FF3's kick and nothing else. `0xC2 ReverbOn` is the
per-track register that decides whether a voice is sent to the reverb, so leaving it off **is** "the kick
is dry"; no `0xC3 ReverbOff` is needed, and the track keeps its `0xA3 Volume` head so its level is still
set. Counted in `reverbPercussionExcluded`, and said in the diagnostics. Every other track — empty
channels included, which is what "turn on the reverb for all 5 tracks" produced — is unchanged.

---

## 4. Verification

| what | how | result |
|---|---|---|
| the landing | `tests/nes_hub.cpp` `pitchSlideTests()` | 2 FF2 envelope cases (one-shot → 3 cumulative steps per note, zero-mean loop → no slide), the enabled and disabled `$F8` bytes, an FF3 one-shot envelope, and FF1's zero — **all green** |
| the codec | `tests/nes_to_akao.cpp` `pitchSlideAndReverbTests()` | `0xA4` operands/length/tick copied through, count tallied; the kick track has no `0xC2`/`0xEA` while the melodic tracks do, and the diagnostics say so — **all green** |
| the corpus | `nes_slide_diag.exe` over the three ROMs (§1) | the table above |
| the whole core suite | `tools/build_nes.ps1` (build + `ctest`, no warnings) | see §6 |

The check that would fail if the fix were absent is the first row: before this round `hasVibrato` was
`amplitude > 0 || loops`, so an FF2 one-shot `$BEC4` armed a free-running `0xB4` square and landed **no**
`PitchSlide` at all — `tests/nes_hub.cpp`'s "an FF2 one-shot pitch envelope does NOT arm a vibrato" and
"the three steps land ... with the CUMULATIVE −4/−8/−12" both go red on the old code.

---

## 5. Open items, stated rather than implied

1. **The FF3 pitch-envelope table is read three ways.** `nes_slide_diag --envelopes` prints all sixteen as
   the shipped decoder reads them; **docs/38 §4.1 and docs/43 §2.3 each disagree with it on several
   rows** (env 3, 9, 10, 11, 12, 13, 14, 15 differ from at least one of the two documents, and docs/43's
   §2.3 "role" column was already flagged as wrong by that document's own §2.3). The conversion follows
   the decoder, because that is what the app plays and what the vibrato has always been built on. **The
   dominant envelope (env 7, two thirds of all selections) is verified against the hardware** — 24 frames
   of `$7E`, then 6-frame `$7D`/`$7E` alternation, `scratch/nes/ff3_battle2_song.jsonl`, docs/43 §2.5 —
   and the disputed rows have no trace. *What would settle it:* the same register-level trace for one song
   that selects env 9 or env 12 (`scratch/nes/mesen_apu_trace.py`, then
   `vibrato_trace_stats.py`).
2. **One `0xA4` per coarse step is the staircase, but not the exact curve.** The source's steps are
   period-unit jumps; `0xA4` interpolates in semitones. For one step the two agree; across a long glide
   the interior differs by at most the step size (a few cents). The alternative — a run of `0xD8 Tuning`
   events — was considered and rejected: tuning is a *separate* driver register from the slide, and
   composing them would put the gesture in two places for no measurable gain.
3. **A sweep that runs past the APU's rails keeps sounding in the target.** Past period `$7FF` (54.6 Hz)
   the hardware mutes the channel; a sequence cannot switch a voice off mid-note from a slide, so the
   glide lands at the rail (~54.6 Hz) and holds. Songs 48 and 52 are where this is visible (−50 and −13
   semitones). The rail hit is counted in `pitchSlidePeriodClamps` for the envelopes; the sweep's own rail
   is the `std::clamp(..., 8.0, 2047.0)` in `landSweepSlide`.
4. **FF2's slide is a sound effect.** If the user expected slides in FF2's *music*, the measurement says
   the music does not contain any: its one-way envelopes are `$BEC4`/`$BEF9`/`$BEFB`/`$BEFD` and no music
   track selects one.

---

## 6. How to reproduce

```
pwsh -File tools\build_nes.ps1                      # configure + build + ctest, core tree (no Qt shell)
build-nes\tests\nes_slide_diag.exe --samples 4      # the census in §1
build-nes\tests\nes_slide_diag.exe --envelopes      # the decoder's own 16 FF3 pitch envelopes (§5.1)
$env:AKSEQ_NES_SLIDE_DEBUG='1'                      # per-note: the envelope, the steps, the law
build-nes\tests\nes_slide_diag.exe
pwsh -File tools\build_nes.ps1 -Target nes_slide_diag
scratch\nes\a2_probe.exe                            # §7.2's filler probe (compile line in the file)
```

This is the 2026-10-16 recipe. `build-nes` no longer exists (deleted 2026-10-25); use `build-ui` (all tests
registered) and keep `tools/build_nes.ps1` only for a core-only tree.

---

## 7. The PSF EXPORT: the user's three reports, measured and repaired

The user's message while this round was running: *"if you get to the point where you verify the PSF
export, please ensure you correct the output. FF1/2/3 do not export their volumes, pitches, and the
sequences fall out of sync."* This section is that work, in the order the measurements forced.

### 7.1 What the export actually contained, and what was wrong with it

`build-ui\ui\akseq-qt.exe --nes-rom "FF123NES\Final Fantasy III (Japan).nes" --nes-song 42
--export-psf scratch\nesexport\ff3_42.psf --exit-after 30000`, then `psfinfo --disasm` on the file and
`--nes-notes` on the app's own sequence (FF3 song 42, "Battle 2", 5 tracks, 1024 notes).

**The opcodes were all there.** `A3 Volume` x5, `A8 Expression` x3, `A9 ExpressionFade` x2307, `A4`
PitchSlide x16 (this round's slides), `B4` x3 / `B5` x76 / `B6` x3, `A5 Octave` x142, and 1024 note
bytes — every one of them equal to the model's own count. So nothing was *dropped*; the file's **times**
were wrong, and the two symptoms the user named are what that sounds like.

**The sync break, measured.** The model's five tracks all end at tick 6156. The exported file's tracks
ended at **6259, 6198, 6156, 6156, 6156**, and the notes of track 1 landed **22 ticks late and drifting**
(36 → 58, 60 → 82, …), reaching 103 ticks by the end. The export's own diagnostics said it:
`re-grid track with 1284 event(s): moved 1265 (pass 1 1229), 265 by more than half a second, worst 103
tick(s)`.

**Cause, isolated.** `--nes-notes` on the model shows the codec's event list was **not in tick order**:
track 0 had 138 events out of order with a worst backward jump of 103 ticks, track 1 had 256 with 46 —
and those numbers are *exactly* the two tracks that stretched (6259−6156 = 103, 6198−6156 = 42). AKAO is
a delta stream, so the encoder walks a cursor: an event behind it cannot be written and the re-grid's
pass 1 pushes it forward to the cursor. The NES landing emits a note's own volume macro (and, this round,
its pitch-slide steps) **before** the note — which the model's own readers want (`nes_hub.cpp`: the level
that belongs at the note's tick precedes it, because the player's cue order in a frame is NoteOff,
NoteOn, Volume) but a delta stream cannot express.

**Fix 1 (codec, `nes_to_akao.cpp`): emit each track in tick order.** A stable sort by tick, with the two
loop indices (`loopPoint`, `loopEnd`) re-found by name because sorting moves event indices. Measured
after: **0 events out of order on all five tracks**, and tracks 1 and 2 back to 6156.

**The volume collapse, measured.** With the order fixed, pass 1 still clamped **848 events (worst 188
ticks)** — every one of them a macro step *inside* its own note. A note event owns its whole written span
as far as the encoder's cursor is concerned, so a control inside it is behind the cursor and gets pushed
to the note's END: a per-frame volume curve collapses onto the note boundaries, which is what "the
volumes do not export" means in the bytes.

**Fix 2 (encoder, `akao_encode.cpp`): stop widening a note to make its gap writable.** The re-grid's
pass 2 used to move a time-owner's tick forward to the next writable one for an unwritable gap before it
("the one case where the track does get longer, and it is counted"). `insertTimingFiller` can already
cover a 1-, 2- or 5-tick gap exactly with `0xA2 NextNoteLength` + a note-like byte, so the move is
unnecessary — and it is a second way the export's time differed from the model's. Removed, and verified
with `scratch/nes/a2_probe.cpp`: a 2-tick gap before a note is written as `A2 02` + `91` and the note is
read back **at its own tick** (12, not 13).

**Fix 3 (encoder, `akao_encode.cpp`): the note is carried by TIES under its own curve — and the first
attempt at this double-counted, which is why the probe exists.**

A per-frame volume macro step that lands *inside* a note was still clamped forward to the note's end by
pass 1, because a note event owns its whole written span and the step is "behind the cursor". The repair
has three parts, and the **first** of them is the one the first attempt missed:

* **a note's span lives in its OPCODE'S LENGTH CODE**, not in `deltaTime`. The writer emits the byte; the
  decoder reads the delta from the byte's table entry. So ending a note early means *rewriting its
  length code* — my first attempt set `deltaTime`/`duration`, which the writer ignores, and the note's
  byte still carried its full span while the added ties carried the span a second time: FF3 song 42 went
  from 6156 ticks to **10764**. This is why `scratch/nes/a2_probe.cpp` exists.
* **the ticks the note gives up are TIES**, never rests (a rest is note-like and would silence the
  voice). `pushFiller` covers them, in either family, using `0xA2 NextNoteLength` for the 1-, 2- and
  5-tick spans the delta table cannot sum.
* **a control closer than three ticks to its note's start is moved to the first placeable tick** and
  counted: the note's byte must hold a table entry and 3 is the smallest, so a step 1 or 2 ticks in has
  nowhere to land. Reaching this in the filler is what made two FF3 tracks fall back to "no timing bytes"
  (a `WARNING` in the export) before the re-grid learned to coarsen it.

Two more re-grid corrections came out of the same measurements, both about *not* moving what the model
placed:

* the resample's window now ends at the note a run lives in — but **only for the part of the run that
  lives in it**. Bounding the whole run pulled FF3 song 42 track 1's closing `LoopUntil`, `VibratoOff`
  and `LegatoOff` from tick 6156 back to 6096-6104 and shortened the track by 44 ticks.
* the resample's **last event keeps its own tick**, which the pass's own comment always claimed and the
  code did not do (it laid every event at `runStart + i*chosen`, so a window that was not exactly filled
  left its tail short).

Measured after all of it (`scratch/nes/export_check.cpp`, which runs the exporter's own three calls —
`decodeNesRomSong` → `layoutImageLessSequence` → `encode` → `decode` — without the GUI):

| song | note-ons moved | tracks whose end differs | re-grid pass 1 | A9 worst move |
|---|---|---|---|---|
| FF3 song 42 "Battle 2" (1024 notes) | **0** (worst 0 ticks) | **0 of 5** | **0 moved** | 68 ticks (inside its note) |
| FF3 song 9 "Good Ol' Fellows" (205 notes) | **0** | 0 of 5 | 0 | 32 |
| FF3 song 51 "This is the Last Battle -2-" (24) | **0** | 0 of 5 | 0 | 3 |
| FF1 song 0 "Prelude" (384 notes) | **0** | 0 of 3 | 0 | **1** |
| FF2 song 20 "Sound Effect 4" (2 notes) | **0** | 0 of 3 | 0 | 141 |

Before this round, the same measurement was **138 and 256 events out of tick order**, tracks ending at
6259/6198 against the model's 6156, notes 22 ticks late and drifting to 103, and 848 in-note events
pushed to their note's end.

### 7.2 The probe, and why it exists

`scratch/nes/a2_probe.cpp` builds one image-less track (`Rest 0..6`, `Rest 6..10`, `Volume@10`,
`Note@12`), lays it out, encodes it, decodes the bytes and prints the ticks. It is the check for the
claim the encoder's `0xA2` filler rests on, and it is what showed that the widening — not the filler —
was moving the notes. Compile and run it with:

```
cl /nologo /std:c++20 /EHsc /O2 /MD /I core\include /I build-nes\_deps\zlib-build ^
   /I build-nes\_deps\zlib-src scratch\nes\a2_probe.cpp /Fe:scratch\nes\a2_probe.exe ^
   /Fo:scratch\nes\ build-nes\core\akseq_core.lib
```

### 7.3 What is verified, and what is still open

**The end-to-end measurement, after the fixes, on the shipped binary**
(`build-ui\ui\akseq-qt.exe --nes-rom <rom> --nes-song N --export-psf …`, then `psfinfo --disasm` on the
file and the app's own `tracks (notes/ties/rests/endTick)` line):

| song | model end ticks | exported end ticks |
|---|---|---|
| **FF3 song 42** "Battle 2" (5 tracks) | 6156 6156 6156 6156 6156 | **6156 6156 6156 6156 6156** |
| **FF3 song 9** "Good Ol' Fellows" (5 tracks, 4 sweep slides) | 2496 2496 2496 0 0 | **2496 2496 2496 0 0** |
| **FF1 song 0** (3 channels) | 3456 3492 18 | **3456 3492 18** (the source's own spread, preserved) |
| **FF2 song 0** (3 channels, empty) | 0 0 0 | **0 0 0** |

and for FF3 song 42, **every note of every track lands on the model's own tick** — model track 0 → export
track 1: 138 notes, 0 differing, worst 0 ticks; 1→2: 256/0/0; 2→3: 235/0/0; 3→4: 271/0/0; 4→5: 124/0/0.
The pitch slides are in the files (`A4` x16 in song 42, x4 in song 9, 0 in FF1 which has none), and the
note *keys* match the model event for event (75 76 72 69 68 69 72 76 … against the model's own).

| claim | evidence |
|---|---|
| the model is tick-ordered | `--nes-notes` on FF3 song 42: 0 out of order on all five tracks (was 138 and 256, worst backward jump 103 ticks) |
| the exported tracks end where the model says | the table above: every track of three games, exact (was 6259/6198 against 6156) |
| every note keeps its own tick | the 1024-note diff above: 0 differences, worst 0 ticks (was +22 drifting to +103) |
| a note survives an unwritable gap at its own tick | `a2_probe`: `Note tick 12` in, `Note tick 12` out (was 13) |
| the slides reach the exported file | `psfinfo --disasm`: 16 `A4` in FF3 song 42 (equal to the model's), 4 in song 9 |
| the kick is dry | 4 `C2 ReverbOn` for 5 tracks, and the diagnostic says the percussion track is left dry |

**Still open, and named rather than implied:**
1. **Pass 2 still coarsens in-note control runs** where the gaps are unwritable: the AKAO delta table's
   smallest wait is 3 ticks and a NES frame is 2 master ticks, so a per-frame macro cannot be written at
   its own rate. Every step keeps its own event and stays inside its note; where the gaps cannot be
   written it is respaced within that note (FF3 song 42: 1372 of 2307 `A9` events moved, worst 68 ticks —
   all inside their notes). The alternative — the model landing on a 3-tick grid from the start — would
   change every NES import's tick base, the frame law and the PPQN, and is a product decision rather than
   a bug fix.
2. **`nextWritableTick` is now unused** in `akao_encode.cpp` (its only caller was the widening removed
   above). It compiles `/W4`-clean; it is left in place as the documented repair for a case the filler
   now owns.

---

## 8. `0xA4`'s operand is a DELTA — the user's "bends don't reset the pitch"

The user's report, after the export work landed: *"remember to reset the pitch when the bends are done
please, the notes after the bends in battle 2 in FF3 are an octave lower because the bends don't reset the
pitch when the new notes play."*

**The measurement that settles it was already in the dossier, and three consumers were ignoring it.**
docs/21 §17.1 traces the FF7 driver's own siren in `318 You Can Hear the Cry of the Planet` — one note
carrying `0xA4` operands `+7 +5 −4 −3 +2 −7` — and the pitch register's endpoints are:

| step | register | ratio | semitones | the sequence's operand |
|---|---|---|---|---|
| start | 992 | 1.000 | 0.00 | — |
| slide 1 end | 1486 | 1.498 | **+7.00** | `+7` |
| slide 2 end | 1983 | 1.999 | **+12.00** | `+5` cumulative |
| slide 3 end | 1575 | 1.588 | **+8.00** | `−4` cumulative |

So the driver **ADDS** each operand to the offset already in force, and a note-on clears it. This round's
NES slides are absolute offsets from the note's key (the model's vocabulary, and what the piano roll
draws), and FF3's `$F8` sweeps reach **−24 semitones** — with an absolute sequence written straight out,
the driver accumulated every one of them and never gave any back, which is heard as "the notes after the
bends are an octave lower".

The fix is in the three places that read the operand, so that all of them agree with the measurement:

| consumer | was | now |
|---|---|---|
| `nes_to_akao.cpp` (codec) | copied the hub's absolute offset into `raw[1]` | emits the **difference** from the offset in force, and restarts the accumulator at every note |
| `player.cpp` (`0xA4`) | `target = operand` (absolute) | `target = current + operand`; the note-on reset (which this round's sibling work added) clears it |
| `view/piano_roll.cpp` (note bends) | drew the operand as the note's target row | accumulates per track, cleared at a note and at a rest |
| `edit/effect_lanes.cpp` (Pitch Wheel) | same absolute reading | accumulates, and a note adds a point back to 0 |

`0xC0 Transpose` is the **absolute** member of the pair and is unchanged (it "jumps TO" an offset rather
than gliding by one), and `$D6` — FF5's own opcode in the model — is left as its importer wrote it, since
its driver's convention is not the one measured here.

**The app's audio for the NES slides is unchanged by construction**: the codec now emits a delta and the
player accumulates it, which is the same absolute target the hub asked for. Measured with
`scratch/nes/pitch_after_bend.cpp`, which plays FF3 song 42 through the Player twice — once as imported,
once with every `0xA4` removed — and compares the SPU pitch register at each note-on
(`CueRecord::pitch`): **869 note-ons, 0 differing by more than 40 cents, worst 0 cents.** What changed is
the *exported file*, which now means what the driver does.

`tests/pitch_slide_semantics.cpp` pins both halves: the player's ramps must end on **+112, +192, +128**
sixteenths of a semitone for docs/21's three operands (a wobble around the note and not the measured
staircase would fail), the note after them must cue back to **0**, and the codec must emit `−3, −2, −4`
for hub offsets of `−3, −5, −4`.

### 8.1 Legato for FF1/2/3 — already in force, now pinned

The user: *"we also have to remember to treat FF1, FF2, and FF3 with Legato mode enabled because the notes
are cutting just a little short, which is fine for SNES and PSX music... but NES music doesn't do that."*
The codec has done this since the legato round: `NesTargetOptions::legatoMode` defaults to the running
driver's own answer (FF7 has `0xD0`), and every non-empty track opens with `LegatoOn` — one missed track
would be that track's notes two ticks short. Verified per track on the real exports
(`nes_export_check` prints `LegatoOn model 1 file 1` for every non-empty track of all three games) and
pinned in `tests/nes_to_akao.cpp` for FF1 (and already for FF3), so the switch cannot be lost silently.
