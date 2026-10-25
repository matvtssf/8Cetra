# 26 — Instrument tuning across the AKAO games (a global GM default)
> **PARTIALLY ACTED ON (verified 2026-10-25): the blanket "NOTES ONLY" framing is no longer exact - §6.6's loop extension shipped and the FF5/FF6 per-instrument tables were measured later (docs/44, docs/49). The GM-default proposal itself was never implemented.**


**STATUS: NOTES ONLY. Nothing in this document has been acted upon.** The user asked for the idea to be
recorded, not implemented: *"The samples should be tuned the way they were in FF4 ... we might need to make
a global GM default tuning and map FF4/5/6/7/8/9's instruments to it (at least for transpose, because I'm
noticing default octaves per sample might differ between games). This should be noted in an MD and not
acted upon yet."*

**§6 was added later and answers a different question** the user asked in the same round: *"Some of the
shorter samples are detuning ... I'm wondering if we resample the samples, if that will fix the detuning
issue?"* It is a measurement, not a change: no code was written from it either.

---

## 1. What the user is pointing at, in measurements

Two engines, two mechanisms, and their natural pitches are not on the same footing:

| | how a sample's natural pitch is expressed | measured values |
|---|---|---|
| **FF4** (SNES, AKAO V1) | one tuning byte per SAMPLE, from the ROM table at `0x02492B` (docs/24 §4.0). VGMTrans' derivation turns it into a unity key and a residual in cents. | all 22 instruments land on **unity key 69 or 71** (A4/B4), within ±8 cents of it. FF4's bank is tuned around A4. |
| **FF7** (PSX, AKAO V1.0) | twelve base pitches per ARTICULATION (C…B) in the `.psflib` record; the C entry gives the sample's natural rate. | as this repository currently reads them, the 99 articulations of the FF7 bank span **52…127**, with **81 of the 99 reading unity key 127** (`psfinfo --bank FF7PSF\101 The Prelude.minipsf`). |

So the same nominal instrument can sit an octave or more apart between the two games, which is exactly the
user's observation. **The FF7 figure is recorded with a caveat**: an instrument whose natural rate is key
127 (12.5 kHz) played by a sequence in the usual key range would be far below its recorded rate, and 81 of
99 landing on one value is the shape of a derivation that is reading a *rate* where it expects a *key*.
The FF7 side sounds right in practice — its playback has been measured repeatedly (docs/08, docs/11) — so
this is a question about our reader, not a claim that playback is broken. **It has to be settled before
any global tuning table is designed**, because the table would be built on these two numbers.

## 2. What the two engines do today, precisely

- **FF4.** `play::buildFf4Bank` reads one byte per sample and calls `ff4Tuning`, which sets the
  articulation's `unityKey` and `fineTuneCents`. Those are FF4's own numbers and they are what the PSX
  voice plays (docs/17 §17.9.53 added a *separate* term, `loopPitchCorrectionCents`, which cancels the
  encoder's block-snap error on the loop; it is not a retuning of the instrument, and it is reported
  separately for that reason).
- **FF7.** The articulation record's twelve base pitches are read per articulation; `pitchFor` turns
  `key - unityKey + fineTuneCents/100` into a step. There is no per-sample tuning table of FF4's kind.
- **FF5/FF6.** Not established here at all. Their drivers are in the same family, but the ROM locations of
  their per-sample tables have not been found, so nothing can be said about their tuning yet.

## 3. The proposal to consider later

**One reference pitch per General MIDI program**, so that "harp" means the same sounding note in every
game, with a per-game (and per-sample) **transpose/octave offset** applied on top. Scope is deliberately
narrow: *transpose only*. It does not remap timbre, does not touch looping, and does not rewrite a game's
own tuning — it adds one number per program that says "this instrument's natural pitch corresponds to GM
program P in octave N".

Three things have to be settled first, in order:

1. **The FF4 tuning table's indexing** (docs/17 §17.9.53, and `buildFf4Bank`'s own comment): read as
   `(id-1)` today, while the two tables beside it are indexed by sample id with an unused entry 0. The
   difference is up to ±208 cents on the instruments that read `0xE3`, i.e. it can change *which* samples
   are the transposed ones.
2. **The FF7 base-pitch reading** (§1 above): 81 of 99 articulations at unity key 127 needs explaining
   before it can anchor anything.
3. **FF5/FF6's tables**: a cross-game default is only credible if at least the SNES trilogy is read the
   same way. That means locating their per-sample tuning tables, which nobody has done.

## 4. Risks and open questions

- **Percussion must be exempt.** FF4's ten drum instruments all read tuning `0x00` (untuned) and are played
  at fixed pitch; a transposition applied to a drum map is a wrong drum. The same is true of FF7's drum
  kits (`0xEC`), which are keyed by the kit's own layout.
- **Instruments shared between games may be deliberately detuned** — a slightly different copy of the same
  sample is a real thing in these soundtracks, and a "default" that overwrites a deliberate detune is a
  regression, not a normalisation.
- **A GM default assumes the soundtrack was written against GM.** FF4's bank predates any GM intent in
  places (its sample names are descriptive, see `FF4SNES/instruments.json`), so a GM reference may be a
  *convention* we impose rather than a fact we recover. That is acceptable for a default, but it should be
  labelled as ours.
- **Where the offset lives.** It belongs to the exported/converted bank (a per-articulation transpose), not
  to the sequence, so an exported PSF stays playable by the real driver.

## 5. What this document is not

It is not a plan with dates, and it is not a decision. No code, no table and no test was written from it.
The only thing added to the tree alongside it is the honesty of the existing comment in `buildFf4Bank`
about the FF4 indexing question.

--- 

### Sources for the measurements above

- FF4 tuning bytes and unity keys: `psfinfo --ff4-bank "I:\music work\spc\ff4\Final Fantasy II (USA).sfc"`
  (the `un` column), and `buildFf4Bank`'s `ff4Tuning`.
- FF7 articulation unity keys: `psfinfo --bank "FF7PSF\101 The Prelude.minipsf"` (the `unity` column).
- The FF4 table layout: docs/24 §4.0; the FF4 indexing question: docs/17 §17.9.53.

---

## 6. The short-sample detuning, and why resampling does not fix it

The user's report: *"Some of the shorter samples are detuning. This is probably expected because even
Squaresoft had trouble tuning SNES samples on PS1 when porting their games. I'm wondering if we resample
the samples, if that will fix the detuning issue?"*

### 6.1 The mechanism: the block grid is in the OUTPUT domain

A PSX repeat address is a **block** address (16 bytes = 28 samples), so an encoded loop's length is always a
whole number of output blocks — 0.635 ms each at 44.1 kHz. A looped tone's pitch is `periods / duration`, so
the grid quantises the loop's **duration**, and for a short loop half a block is a large fraction of it.
Measured per looped FF4 instrument (`scratch/ff4_detune_math.py`; loop lengths in 32 kHz source samples):

| id | instrument | loop (src smp) | ideal @44.1 kHz | snapped | error |
|---|---|---|---|---|---|
| 1 | strings | 10704 | 14751.5 | 14756 | **-0.5 cents** |
| 2 | guit | 32 | 44.1 | 56 | **-413.6** |
| 3 | piano | 128 | 176.4 | 168 | **+84.5** |
| 5 | organ | 5072 | 6989.9 | 7000 | -2.5 |
| 6 | trumpet | 64 | 88.2 | 84 | **+84.5** |
| 7 | flute | 32 | 44.1 | 56 | **-413.6** |
| 9 | dbass | 288 | 396.9 | 392 | +21.5 |
| 11 | bpianostr | 8016 | 11047.1 | 11060 | -2.0 |
| 16 | timpani | 6048 | 8334.9 | 8344 | -1.9 |
| 22 | whistle | 432 | 595.4 | 588 | +21.5 |

The ten short-loop cases are the ones the user hears; the long loops are already within a couple of cents.
The twelve one-shot instruments have no loop, so this error cannot reach them at all.

### 6.2 Why resampling cannot fix it

**The three properties cannot all hold at once**: (a) the loop contains the source's number of periods,
(b) the loop's duration in seconds is the source's, (c) the loop's length in output samples is a multiple of
28. Resampling with a per-sample ratio `r` can satisfy (c) — pick `r` so `L_src · r = 28k` — but then
(b) fails by exactly the amount the fixed ratio produced, because the grid is in the **output** domain: the
duration error is `(28k − L_src · r_true) / 44100`, whose worst case is half a block whatever `r` is.
Resampling moves which grid cell you land in; it does not shrink the cell.

### 6.3 What does help

1. **A longer loop.** Repeat the loop `k` times (the material is periodic by construction, so the sustained
   waveform is identical) and both the ideal and the grid error scale, so the *bound* falls as `1/k`:

   | loop length | worst-case error |
   |---|---|
   | 2 blocks (1.3 ms) | ±386 cents |
   | 4 blocks (2.5 ms) | ±204 |
   | 8 blocks (5.1 ms) | ±105 |
   | 16 blocks (10.2 ms) | ±53 |
   | 32 blocks (20.3 ms) | ±27 |
   | 64 blocks (40.6 ms) | ±13 |
   | 128 blocks (81.3 ms) | ±7 |

   And the *chosen* `k` should minimise the residual, not just be larger: the flute's `-413.6` becomes
   `+14` cents at 16 repeats (6.4 KB of ARAM), the piano's `+84.5` becomes `-3` cents at 16 repeats.
2. **The residual pitch correction that is already in place** (`loopPitchCorrectionCents`, §17.9.53), which
   is exact for the loop.

### 6.4 The caveat that probably explains what the user is hearing

The correction shifts the **pitch register for the whole voice**, so everything *before* the loop — the
attack — plays at the corrected rate. For these short wavetables the loop is a small tail of the sample:

| id | instrument | loop is | of the sample | attack detune from the correction |
|---|---|---|---|---|
| 7 | flute | 32 smp | 688 (5 %) | **+418 cents on 95 % of the sample** |
| 2 | guit | 32 | 480 (7 %) | **+414 cents on 93 %** |
| 6 | trumpet | 64 | 768 (8 %) | +85 cents on 92 % |
| 3 | piano | 128 | 1376 (9 %) | +85 cents on 91 % |

So the previous round's fix **traded a detuned loop for a detuned attack**: the loop now plays in tune, and
the attack (most of a short sample, and all of a staccato note) plays sharp by up to four semitones. That is
a real audible defect and it matches "some of the shorter samples are detuning". It is also why §6.3's first
option is the better fix: making the loop long enough that the correction is a few cents keeps *both* the
attack and the loop in tune.

### 6.5 The other candidate, and how to tell them apart

The unresolved tuning-table indexing of §1 is worth up to ±208 cents, and the short wavetables are exactly
where the two readings disagree: under id-indexing all four (guit, piano, trumpet, flute) read `0xE3`
(-208 cents); under the `(id-1)` read in the code only two do. Predictions that separate the two causes:

- **sustain flat by about two semitones**, on the short wavetables, with a clean attack → the tuning table;
- **attack sharp, worst on short/staccato notes**, sustain in tune → the loop compensation of §6.4.

Not sources of this detune, for completeness: the resampler (it is rate-preserving — the bank measures
31.65 dB SNR, a level error, not a pitch one), the pitch register's LSB (0.42 cents at unity), and the
integer rounding of `fineTuneCents` (±0.5 cents).

### 6.6 What was implemented from this section

The loop extension is **in the build** (docs/17 section 17.9.55): `chooseLoopRepeats` repeats a short loop
body until the snapped length is close to the ideal one, six of the ten looped instruments are extended,
the flute's residual goes from −413.6 to −6.3 cents, the long loops are untouched, and the bank grows
104 KB → 113,648 bytes. What that fixes is not only the loop's pitch but the ATTACK's: the pitch-register
correction retunes the whole voice, so removing the need for it is what puts the 95 % of a short wavetable
that is its attack back in tune. The tuning-table indexing question of section 1 is still open, and section
6.5's two predictions are still the way to tell the two possible causes apart.

### Sources for section 6

`scratch/ff4_detune_math.py` reads the ROM's BRR and loop tables directly and computes every number above;
the attack fractions are `(blocks×16 − loopBytes/9×16) / (blocks×16)`.

