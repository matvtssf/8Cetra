# 67 — The pulse and noise volume audit (FF1 / FF2 / FF3 NES import)

**Status:** measurement round, 2026-10-17. **No product behaviour was changed** to produce this
document: `core/` and `ui/` are untouched by this round. One diagnostic program was added
(`tests/nes_volume_audit.cpp`, registered as `nes_volume_audit`) and nothing was committed.

**The question this document answers**, in the user's words:

> "if I play the game and the NSF version of the music, I expect the PSF output conversion in FF7's
> driver to sound near identical as much as a sample-based NES music player/editor can sound. We need
> to spend extra time and care on the volume macros!"

**What was already known, and what this round adds.** `tests/nes_volume.cpp` measures one function:
does the *export* reproduce the *import's model*, tick by tick, through the encoded bytes. Its corpus
result is mean peak 1.99 of 127, mean rms 0.12, worst FF3 song 29 peak 17 (reproduced here: `C`).
That is necessary, and it is **blind to the question** — because the model it compares against is
itself the import's output. A codec that scales a level wrongly produces a wrong model and a perfect
round trip. This document measures the *other* half: the model against the hardware's own level law,
in the landing's domain, for every song of all three games. **All four of the largest defects below
are invisible to the round-trip test** — each one is applied before the model it compares against is
produced.

---

## 1. How to reproduce every number

Build once (the ROMs are D9 fixtures and are never committed; without them the program still runs and
prints SKIP lines for the ROM-based sections):

```
. C:\AI_Work\Akao_Sequencer\tools\devshell.ps1
ninja -C build-ui nes_volume_audit
```

Then, from the **repository root** (the image paths are relative to it):

| measurement | command | section |
|---|---|---|
| the level-law tables, the two ROM tables | `build-ui\tests\nes_volume_audit.exe --scale` | §3 |
| the corpus in the landing's domain | `build-ui\tests\nes_volume_audit.exe --corpus` | §4 |
| the round trip per channel + near-start profile | `build-ui\tests\nes_volume_audit.exe --roundtrip` | §5 |
| the noise channel rendered | `build-ui\tests\nes_volume_audit.exe --noise` | §6 |
| the witness (one track, both domains, 12 noise songs) | `build-ui\tests\nes_volume_audit.exe --witness` | §7 |
| one track at one tick, model vs export | `build-ui\tests\nes_volume_audit.exe --dump 2 59 0 22659` | §5.2 |
| everything | `build-ui\tests\nes_volume_audit.exe --all` | all |
| the existing gate | `ctest --test-dir build-ui -R nes_volume` | §5 |

`--dump`'s four operands are `game(0=FF1,1=FF2,2=FF3) song track(0-based) tick`.

**Units used throughout.** One 4-bit NES level step = 127/15 = **8.4667** AKAO expression units
(0.578 dB). One NES frame = 1/60.0988 s = **16.639 ms**; a master tick is half a frame (8.32 ms). The
figures "u" are `0xA8 Expression` units (0..127) and "steps" are that error divided by 8.4667.

**Tree state at the time of measurement.** Every number below was produced by the binary built from
the working tree at **git `093c759`, 2026-10-17 02:32** (the full output is saved as
`scratch/nes_volume_audit_output.txt`). The tree was **not** static during the round: another agent
was editing `core/src/codec/nes/nes_hub.cpp`, `core/src/play/player.cpp`,
`core/src/codec/akao/akao_seq.cpp` and the SNES files. The one change that reached this audit's
inputs is `nes_hub.cpp`'s instrument-index fix (`EnvPattern`'s operand stopped carrying the pattern
number, which is why §7's listener reads the pattern from the event's **opcode**). Re-run the
commands above before quoting a number after the tree moves again.

---

## 2. The three laws, and where each one lives

The pulse's whole expression is its macro: a 4-bit level per frame, restarted at every note-on, over a
fixed-amplitude square wave. Between the ROM and the SPU that level passes three places, and only the
middle one had ever been measured:

| game | law in the LANDING (measured against the ROM table) | law in the CODEC (`nes_to_akao.cpp`) | ideal |
|---|---|---|---|
| FF1 | raw 4-bit level 0..15 on a `Volume` event (`landTrack`), **not** `level*127/15` as the brief for this audit assumed | `level <= 15 ? level*127/15 : level` → 0..127 | `level*127/15` |
| FF2 | `floor(channelVolume * value / 15)` (docs/37 §3.1) on a `Volume` event | same range test → `level*127/15` | same |
| FF3 | `(level * channelVolume * 127) / 225`, **already scaled** into 0..127 (`landFf3Track`) | same range test → **the `operand <= 15` branch re-scales it** | `floor(level*cv/15) * 127/15` |
| noise (FF3) | no level events at all: the level curve lives in the articulation's ADSR (`adsrForFf3Envelope`); the track's only volume is `0xA3 64` plus `(cv*127/15+1)/2` expressions | `(volume+1)/2` on a noise track | `cv/15 * 0.5 * generator` |

So the FF1 pulse's `level*127/15` is in the **codec**, not the landing. The audit brief's premise is
wrong on that point; the conclusion it was after (extremes) still holds and is measured in §3.1.

---

## 3. A — the level law, measured arithmetically

### 3.1 FF1 pulse: `level*127/15`, floor vs exact (`--scale`, A1)

| level | exact | emitted | err (u) | err (steps) | err (dB) |
|---|---|---|---|---|---|
| 0 | 0.000 | 0 | 0.000 | 0.0000 | 0.00 |
| 1 | 8.467 | 8 | −0.467 | −0.0551 | −0.49 |
| 2 | 16.933 | 16 | −0.933 | −0.1102 | −0.49 |
| 3 | 25.400 | 25 | −0.400 | −0.0472 | −0.14 |
| 4 | 33.867 | 33 | −0.867 | −0.1024 | −0.23 |
| 5 | 42.333 | 42 | −0.333 | −0.0394 | −0.07 |
| 6 | 50.800 | 50 | −0.800 | −0.0945 | −0.14 |
| 7 | 59.267 | 59 | −0.267 | −0.0315 | −0.04 |
| 8 | 67.733 | 67 | −0.733 | −0.0866 | −0.09 |
| 9 | 76.200 | 76 | −0.200 | −0.0236 | −0.02 |
| 10 | 84.667 | 84 | −0.667 | −0.0787 | −0.07 |
| 11 | 93.133 | 93 | −0.133 | −0.0157 | −0.01 |
| 12 | 101.600 | 101 | −0.600 | −0.0709 | −0.05 |
| 13 | 110.067 | 110 | −0.067 | −0.0079 | −0.01 |
| 14 | 118.533 | 118 | −0.533 | −0.0630 | −0.04 |
| 15 | 127.000 | 127 | 0.000 | 0.0000 | 0.00 |

* **Extremes are exact**: level 15 → **127**, level 0 → **0**. No off-by-one.
* Max |error| **0.933 u = 0.1102 steps = −0.49 dB**, at level 2. Every error is negative (a floor).
* With rounding instead of truncation the max would be **0.467 u = 0.0551 steps**. That is the whole
  size of the "rounding" question: **an eleventh of a NES step**.

### 3.2 FF2 pulse: `floor(cv*v/15)` then `*127/15` (`--scale`, A2)

256 (cv, v) pairs, cv 0..15 × v 0..15.

* **Pairs landing 1.0 or more units off the hardware level's exact expression: 0 of 256.**
* Worst: **0.933 u (0.1102 steps)** — the same floor residual as FF1, at (cv 2, v 15) and 15 other
  pairs whose hardware level is 2. The eight largest residuals are all that 0.933.
* Against the *ideal real product* `cv*v*127/225` the worst is 8.836 u (1.0436 steps) at (cv 4, v 11)
  — and that residual is **the hardware's own integer floor** (`floor(4*11/15) = 2`, not 2.93), not
  the import's. The import reproduces the hardware's quantisation exactly, then floors once more.
* Extremes: (15,15) → 15 → **127**; anything with cv·v < 15 → **0**. No off-by-one.

### 3.3 FF3 pulse: the landing is right, the codec's range test is not (`--scale`, A3)

The landing scales once into 0..127. The codec then decides *which domain the operand is in* by its
**value**: `operand <= 15` is taken to mean "a raw NES level" and multiplied by 127/15 again. FF3's
already-scaled values therefore collide with that test whenever `level*channelVolume <= 26`.

**60 of the 224 (level, cv) pairs land in 1..15.** The table below is the subset whose landed value is
≥ 8 (all of them behave the same way):

| level | cv | landed | emitted | err (u) | err (steps) |
|---|---|---|---|---|---|
| 1 | 15 | 8 | 67 | +59.0 | +6.97 |
| 2 | 8 | 9 | 76 | +67.0 | +7.91 |
| 2 | 9 | 10 | 84 | +74.0 | +8.74 |
| 2 | 10 | 11 | 93 | +82.0 | +9.69 |
| 2 | 11 | 12 | 101 | +89.0 | +10.51 |
| 2 | 12 | 13 | 110 | +97.0 | +11.46 |
| 2 | 13 | 14 | 118 | +104.0 | +12.28 |
| 2 | 14 | 15 | 127 | +112.0 | +13.23 |
| 3 | 5 | 8 | 67 | +59.0 | +6.97 |
| 3 | 9 | 15 | 127 | +112.0 | +13.23 |
| 4 | 7 | 15 | 127 | +112.0 | +13.23 |
| 5 | 5 | 14 | 118 | +104.0 | +12.28 |
| 8 | 3 | 13 | 110 | +97.0 | +11.46 |
| 14 | 2 | 15 | 127 | +112.0 | +13.23 |

* Worst: **+112.0 u = +13.23 NES steps = +18.5 dB** at (level 2, cv 14), where the level reaches
  127 instead of 15.
* Measured against the hardware law `floor(L*cv/15)*127/15` the worst is **118.5 u = 14.00 steps**.
* Every one of these is **+18.4 to +18.5 dB**: an 8.4× amplitude error, always *too loud*, never too
  quiet. The error is a single factor, so it does not depend on the level.
* With the range test keyed on the event's provenance instead of its value, the error is **0**.

**Why the range test is ambiguous in the first place, and what disambiguates it:** the model already
carries the distinction. FF1 and FF2 land envelope levels with `opcode = 0xA3`; FF3 lands its
already-scaled values with `opcode = 0` (`landedEvent(..., 0, scaled, ...)`). The `Volume` event's own
opcode says which domain the operand is in, and §4 shows the disambiguation is needed on 13,839
real ticks.

### 3.4 The noise halving's own quantisation (`--scale`, A4)

`(v+1)/2` over v 1..127: worst |(v+1)/2 − v/2| = **0.50 u = 0.0591 steps**. The ratio lands at
0.5000–0.5200 for every pulse level. **The halving itself is not a quantisation problem** — a flat
0.5 at every level is arithmetically fine. Whether 0.5 is the right *constant* is a different
question and is measured in §6.

### 3.5 Two ROM tables the laws rest on (`--scale`, A5, A6)

**A5 — FF3's 16×16 mixing table at `36:8825`** (docs/38 §4.2) is `floor(cv*level/15)` in **all 256
entries**; max value 15; row 15 = `0 1 2 … 15`; row 7 = `0 0 0 1 1 2 2 3 3 4 4 5 5 6 6 7`. The
landing's linear `(level*cv*127)/225` is therefore the same law as the hardware table, within the
one floor. **The FF3 landing formula is right.**

**A6 — FF1's sixteen envelope patterns** (`lut_EnvPatterns` at `$B3C9`): **10 of 16 have a non-zero
tail** (`$E4`–`$EB`, `$EE` 15/11/8/3/2/1/8/4, `$EF` 1); **6 end at 0** (`$E0`–`$E3`, `$EC`, `$ED`).
This is the exact census docs/36 §2.4 quotes, and it is why the rest defect in §4.3 is "most songs"
and not "all of them": a square on a decaying pattern has already silenced itself by the end of a
note, and a rest over it costs nothing.

---

## 4. B — the corpus in the landing's domain (`--corpus`)

120 songs (24 + 31 + 65) and 490 track slots, of which **352 carry events** (FF2's headers leave
10 channels absent, FF3's 128 of its 325 streams; an absent channel lands as an empty track, which is
why the per-role columns below count fewer tracks than songs × channels). `--corpus` decodes each song
**twice**: once through
`decodeNesRomSong` (the shipped path), and once through the game's decoder + `ff1/2/3ToHub` so the
`Volume` events can be read **before** the codec scales them. The `Volume` events are classified by
`opcode`: `0xA3` (an envelope level, FF1/FF2), `0` (an already-scaled level, FF3), `$E1`–`$EF`
(a channel-volume write).

### 4.1 The mapping error, per channel (`B1`)

| game/channel | level events | worst (u) | worst (steps) | rms (u) | doubled # | doubled ticks | cv writes |
|---|---|---|---|---|---|---|---|
| FF1/pulse1 | 22,613 | 0.93 | 0.110 | 0.61 | 0 | 0 | 0 |
| FF1/pulse2 | 15,808 | 0.93 | 0.110 | 0.73 | 0 | 0 | 0 |
| FF1/triangle | 0 | — | — | — | 0 | 0 | 0 |
| FF2/pulse1 | 23,706 | 0.93 | 0.110 | 0.66 | 0 | 0 | 160 |
| FF2/pulse2 | 20,388 | 0.93 | 0.110 | 0.70 | 0 | 0 | 85 |
| FF2/triangle | 0 | — | — | — | 0 | 0 | 0 |
| FF3/kick | 0 | — | — | — | 0 | 0 | 0 |
| **FF3/noise** | 946 (all cv) | — | — | — | 0 | 0 | 946 |
| **FF3/pulse1** | 173,690 | **112.00** | **13.228** | **53.95** | 3,983 | 4,067 | 306 |
| **FF3/pulse2** | 169,590 | **112.00** | **13.228** | **85.73** | 8,866 | 9,922 | 494 |
| FF3/triangle | 0 | — | — | — | 0 | 0 | 0 |

* **FF1 and FF2 are clean**: the only error is the floor residual of §3.1/§3.2, 0.11 steps.
* **FF3's pulses are not.** The mapping rms over the whole channel is 1.92 NES steps, and on some
  tracks (below) it is 6–10 steps.

### 4.2 How much of the FF3 corpus the band touches (`B1a`)

The band's operand histogram (envelope levels only, all 65 FF3 songs):

```
operand:    1    2    3    4    5    6    7    8    9   10   11   12   13   14   15
events:    48   84  168  491  402 1886  442  232 1233  552  984  287 3123  875 2042
```

* **13,839 of 369,330 ticks (3.75%)** of FF3 melodic pulse time sit on a doubled operand.
* Over those ticks the mean error is **79.0 u = 9.33 steps**; the worst is 112 u = 13.23 steps.
* Over **all** FF3 melodic pulse ticks the rms error is **16.23 u = 1.92 steps**.
* **35 of 65 songs** have at least one doubled tick; **6 songs** have ≥10% of their melodic pulse
  ticks doubled; **30 are clean**.
* Histogram shape: the band is not a rare corner. Levels 6, 9, 11, 13 and 15 are the busiest — those
  are ordinary decay levels, and the doubled value is always ~8.4× the intended one.

### 4.3 The rest census, per channel (`B2`) — the FF1-only defect

`docs/36 §2.4`: `Music_ApplyLength_Rest` does not reset `ch_envpos`, and the pattern keeps stepping,
so on FF1 **a rest cannot silence a square — it extends it**. FF2 and FF3 flag the channel for silence
(docs/37 §2.2, docs/38 §2.3 "a rest immediately silences the previous note"), so their rests are
correct and are counted here only to show they were checked.

The measurement walks the pattern through the rest from the position the note reached
(`ff1EnvelopeVolumeAt(pattern, speed, framesSinceNoteOn + f)`), so a rest over a pattern that dies
during the rest contributes nothing.

| game/channel | rests | rest time | sounding time | sounding frames | full-scale frames | mean level |
|---|---|---|---|---|---|---|
| **FF1/pulse1** | 147 | 39.152 s | **19.618 s** | 1,179 | 715 | 9.1 / 15 |
| **FF1/pulse2** | 360 | 65.925 s | **29.901 s** | 1,797 | 767 | 6.4 / 15 |
| FF1/triangle | 605 | 101.599 s | 0 | 0 | 0 | — |
| FF2/pulse1 | 191 | 36.124 s | 0 | 0 | 0 | — |
| FF2/pulse2 | 291 | 52.896 s | 0 | 0 | 0 | — |
| FF2/triangle | 1,021 | 128.488 s | 0 | 0 | 0 | — |
| FF3/pulse1 | 586 | 166.825 s | 0 | 0 | 0 | — |
| FF3/pulse2 | 1,246 | 206.809 s | 0 | 0 | 0 | — |
| FF3/triangle | 3,021 | 433.403 s | 0 | 0 | 0 | — |
| FF3/noise | 44 | 39.635 s | 0 | 0 | 0 | — |
| FF3/kick | 8 | 8.286 s | 0 | 0 | 0 | — |

* **507 square rests in FF1, 49.5 s of rest during which the hardware would still be sounding**, at a
  mean level of 9.1/15 (pulse1) and 6.4/15 (pulse2).
* In full-scale equivalents: **715 + 767 = 1,482 frames = 24.7 s of full-level audio missing** from
  the 24 FF1 songs.
* FF2 and FF3's 6,408 rests are correct: the hardware silences them, so the import's `Rest`
  matches and there is nothing to recover.

### 4.4 The FF1 songs, individually (`B2a`)

Sustained-rest audio, summed over the song's two squares, sorted:

| FF1 song | sounding s | full-scale frames | square rests |
|---|---|---|---|
| 9 | 10.383 | 238 | 91 |
| 15 | 7.754 | 158 | 110 |
| 2 | 4.659 | 197 | 6 |
| 17 | 3.993 | 139 | 3 |
| **4 (Ship)** | **3.627** | **97** | **88** |
| 12 | 2.879 | 95 | 19 |
| 13 | 2.196 | 97 | 15 |
| 11 | 2.097 | 90 | 19 |
| 8 | 1.730 | 33 | 61 |
| 10 | 1.697 | 57 | 15 |
| 18 | 1.697 | 64 | 20 |
| 14 | 1.498 | 48 | 16 |
| 3 | 1.348 | 30 | 18 |
| 6 | 1.331 | 59 | 1 |
| 5 | 0.832 | 13 | 11 |
| 16 | 0.666 | 29 | 4 |
| 1 | 0.399 | 17 | 2 |
| 19 | 0.200 | 9 | 3 |
| 22 | 0.200 | 6 | 1 |
| 0 (Prelude) | 0.166 | 3 | 2 |
| 20 | 0.166 | 3 | 2 |
| 7, 21, 23 | 0.000 | 0 | 0 |

Ship (song 4, 4,704 ticks = 78 s) loses **3.63 s** of sustain across 88 rests; the Prelude (song 0)
is essentially unaffected because its squares have almost no rests in their body.

### 4.5 The named songs, one line each (`B2b`)

| song | track | mapping worst | rms | doubled ticks / ticks | sustained-rest s |
|---|---|---|---|---|---|
| FF1 Song 0 Prelude | pulse1 | 0.8 u | 0.49 | 0 / 3,456 | 0.000 |
| | pulse2 | 0.9 u | 0.65 | 0 / 3,456 | 0.166 |
| FF1 Song 4 Ship | pulse1 | 0.9 u | 0.49 | 0 / 4,704 | **1.797** |
| | pulse2 | 0.9 u | 0.45 | 0 / 2,664 | **1.830** |
| FF2 Song 4 Main Theme | pulse1 | 0.9 u | 0.41 | 0 / 3,120 | 0 |
| | pulse2 | 0.9 u | 0.47 | 0 / 3,120 | 0 |
| **FF3 Song 4 Lute of Noah** | pulse1 | **112.0 u (13.23 st)** | **32.54** | **195 / 1,620** | 0 |
| | **pulse2** | **112.0 u (13.23 st)** | **51.14** | **1,201 / 1,680 (71%)** | 0 |
| FF3 Song 41 Battle 1 | pulse1 | **97.0 u (11.46 st)** | **15.97** | **257 / 6,144** | 0 |
| | pulse2 | 0.0 u | 0.00 | 0 / 6,144 | 0 |

Two of the three songs the user named by ear are exactly the two that measure worst:
**FF3 Lute of Noah** ("especially bad") is the corpus's second-worst track, and **FF3 Battle 1**'s
pulse1 is affected on 4.2% of its ticks. **FF2 Main Theme** is clean. **FF1 Ship** is clean on levels
and loses 3.6 s of sustain to the rest defect.

### 4.6 The ten worst tracks (`B3`)

| game/song | channel | worst | rms | doubled ticks / ticks |
|---|---|---|---|---|
| FF3 29 | pulse2 | 112.0 u (13.23 st) | 28.47 | 560 / 2,352 |
| FF3 15 | pulse2 | 112.0 u | 21.18 | 144 / 2,688 |
| FF3 18 | pulse2 | 112.0 u | **85.73** | **2,534 / 2,688 (94%)** |
| FF3 22 | pulse2 | 112.0 u | 50.41 | 1,112 / 3,072 |
| FF3 43 | pulse2 | 112.0 u | 22.47 | 30 / 384 |
| FF3 4 | pulse1 | 112.0 u | 32.54 | 195 / 1,620 |
| FF3 37 | pulse2 | 112.0 u | 15.61 | 102 / 4,032 |
| FF3 42 | pulse2 | 112.0 u | 9.94 | 48 / 6,098 |
| FF3 11 | pulse2 | 112.0 u | 13.24 | 35 / 2,304 |
| FF3 21 | pulse2 | 112.0 u | 60.65 | 1,920 / 4,608 |

FF3 song 18's pulse2 spends **94% of its time** on a doubled operand: that channel is playing the
wrong level almost throughout (rms 10.1 steps).

### 4.7 Channel-volume writes emitted as absolute levels (`B1b`)

A `$E1-$EE` write sets a channel's BASE volume; the codec emits it as an absolute `0xA8` of
`cv*127/15`, which is right only while the envelope is at full scale. Measured:

| game/channel | writes | sounding ticks held | worst (u) | writes inside a sounding note |
|---|---|---|---|---|
| FF2/pulse1 | 160 | 0 | 127 | 0 |
| FF2/pulse2 | 85 | 0 | 101 | 0 |
| FF3/pulse1 | 306 | 0 | 119 | 0 |
| FF3/pulse2 | 494 | 0 | 119 | 0 |
| FF3/noise | 946 | 34,426 | (a genuine multiplier, excluded) | 0 |

**In this corpus the melodic version is inert**: every write lands on a note boundary or in a rest, and
the envelope's own per-tick events overwrite the expression before a single sounding tick passes. It is
a latent hazard, not an audible defect — see §9.

### 4.8 Level census (`B4`)

Share of ticks at the extremes of the level range (intent), per channel: FF1 pulse1 4.2% at 0 / 2.7%
at full, pulse2 7.9/1.2; FF2 pulse1 4.7/19.6, pulse2 2.7/0.2; FF3 pulse1 4.1/0.1, pulse2 3.0/0.0.
The import spends most of its time in the middle of the range, which is exactly where the FF3 band
(levels 1..15 of the *scaled* domain, i.e. the bottom 12%) lives.

---

## 5. C — the round trip, per channel, and the near-start profile (`--roundtrip`)

120 songs and the **352 tracks that carry events** out of the corpus's 490 slots (§4); the absent
channels are not measured because there is nothing in them to measure.

### 5.1 Per channel and per game

| game/channel | n | mean peak | worst peak | mean rms | worst rms | worst song/track |
|---|---|---|---|---|---|---|
| FF1/pulse1 | 24 | 1.54 | 4.00 | 0.125 | 0.486 | song 21 track 1 |
| FF1/pulse2 | 24 | 1.21 | 4.00 | 0.115 | 0.916 | song 21 track 2 |
| FF1/triangle | 24 | 0.00 | 0.00 | 0.000 | 0.000 | — |
| FF2/pulse1 | 30 | 0.00 | 0.00 | 0.000 | 0.000 | — |
| FF2/pulse2 | 29 | 0.00 | 0.00 | 0.000 | 0.000 | — |
| FF2/triangle | 24 | 0.00 | 0.00 | 0.000 | 0.000 | — |
| FF3/kick | 4 | 0.00 | 0.00 | 0.000 | 0.000 | — |
| FF3/noise | 10 | 0.00 | 0.00 | 0.000 | 0.000 | — |
| FF3/pulse1 | 64 | 2.78 | **17.00** | 0.163 | 1.873 | song 29 track 1 |
| FF3/pulse2 | 64 | 1.22 | 10.00 | 0.096 | 1.229 | song 38 track 2 |
| FF3/triangle | 55 | 0.00 | 0.00 | 0.000 | 0.000 | — |

**Pulse and noise are now reported apart, as required**: the noise track's round trip is **exact**
(peak 0, rms 0 on all 10 songs with one) because its expression curve is flat; its error is entirely
in §6 (the level it should have, not the level it carries). The triangle is exact everywhere (it has no
volume events at all). FF2's pulses are exact. All of the residual is FF1's and FF3's pulse channels,
0.1–1.9 steps.

### 5.2 The error as a function of (tick − nearest note start) (`C2`)

| ticks after a note start | ticks | worst | rms | share of the corpus's squared error |
|---|---|---|---|---|
| 0 | 33,000 | 0.00 | 0.000 | 0.0% |
| 1 | 33,000 | 7.00 | 0.089 | 0.9% |
| 2 | 33,000 | 10.00 | 0.120 | 1.6% |
| **3** | 33,000 | **17.00** | **0.612** | **40.5%** |
| 4–7 | 126,351 | 2.00 | 0.010 | 0.0% |
| 8–15 | 209,746 | 0.00 | 0.000 | 0.0% |
| 16–63 | 380,770 | 8.00 | 0.167 | 34.9% |
| 64+ | 183,693 | 10.00 | 0.192 | 22.1% |

The 33,000 count in each of the first four rows is one tick per note start: the corpus has 33,000 note
onsets, and a note shorter than 3 ticks is rare enough not to move it.

**Answer to the audit's item 4.** The fade-on-the-note's-tick fix **works where it applies**: tick 0
is now exact (0.00 worst, 0% of the error energy), and ticks 1–2 are 2.5% of it combined. But
**distance 3 is not covered by the branch** (`at - noteStart < 3`), and it alone holds **40.5%** of the
remaining squared error with the largest single-tick peak in the corpus (17 u = 2 NES steps).

`--dump 2 59 0 22659` shows what distance 3 does: the model writes a level change at 22659; the export
writes a **1-tick fade at 22659**, which reaches the new level at 22660 — a one-tick lag worth 15 u on
that tick. So the residual at distance 3 is the same *fade-lag* mechanism as the mid-note part, not a
different one: the ramp is written at the intended tick but the driver only reaches its target at
`tick + length`.

The other 57% (buckets 16–63 and 64+) is the same lag spread across every ordinary change: a level
change is expressed as a ramp that *ends* one interval late, so the plateau starts late. Its per-tick
size is 0.02–0.03 steps (rms 0.167/0.192 u), which is **inaudible**; it matters only because it is
the mechanism.

### 5.3 The twelve worst tracks (`C3`)

FF3 song 29 t1 (17.0 @ 1587), song 59 t1 (15.0 @ 22659), song 0 t1 (15.0 @ 51), song 19 t1 (14.0 @ 3),
song 38 t2 (10.0 @ 1874), song 35 t1 (10.0 @ 1923), song 23 t1 (10.0 @ 308), song 0 t2 (10.0 @ 63),
song 5 t1 (8.0 @ 98), song 23 t2 (7.0 @ 308), song 21 t1 (7.0 @ 99), song 20 t1 (7.0 @ 1154).
`FF2` and `FF1`'s triangles appear in none of them.

---

## 6. D — the noise channel, rendered (`--noise`)

The bank is the shipped 39-voice one (`nesImportVoiceSpecs`), rendered through the real `Player` and
the real SPU model at 44.1 kHz, measured over 10–90 ms of a held note. The ADPCM-decoded sample peaks
are: pulse12 11,292, pulse25 10,016, pulse50 **6,144**, noise0/noiseP0 12,288, kick 32,767.

### 6.1 The pulse at every level (`D1`)

`pulse50`, volume 127, expression `level*127/15`:

| level | 1 | 2 | 3 | 4 | 5 | 6 | 7 | 8 | 9 | 10 | 11 | 12 | 13 | 14 | 15 |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| rms | 94.0 | 188.2 | 294.3 | 388.4 | 494.7 | 588.8 | 694.7 | 789.1 | 895.0 | 989.3 | 1095.3 | 1189.6 | 1295.5 | 1389.8 | 1495.8 |

Level 15 / level 8 = 1.896 (one step = 0.578 dB). The mapping is linear, so the level law is carried
purely by the expression value — nothing else in the chain is nonlinear.

### 6.2 The noise against the pulse (`D2`, `D3`, `D3a`)

A noise hit (program 80, key 24, the code's own SPU clock) and the four pulse duties at level 15:

| what | rms | peak | vs pulse50 rms |
|---|---|---|---|
| pulse12 lvl 15 | 959.8 | 2,705 | −3.85 dB |
| pulse25 lvl 15 | 1,285.9 | 2,469 | −1.31 dB |
| pulse50 lvl 15 | 1,495.8 | 1,588 | 0.00 dB |
| pulse75 lvl 15 | 1,284.6 | 2,482 | −1.32 dB |
| **noise, A3 64, A8 127** | **1,376.1** | 3,688 | **−0.72 dB** |
| noise, A3 127, A8 127 | 2,731.0 | 7,319 | +5.23 dB |
| **noise, A3 64, A8 64 (what the FF7 export emits)** | **693.3** | 1,857 | **−6.68 dB** |

* The multiplication is exactly linear: master 64/127 = 0.5039 gives a measured rms ratio of 0.5039.
* **The master volume that makes a full-level noise as loud (rms) as a full-level pulse is 69.6.** The
  shipped 64 is **0.72 dB** below that. A flat 0.5 is therefore **right at every level and within
  0.72 dB of the right constant** — the levels' ratios are all 0.500–0.520 (§3.4). The 0.5's
  *justification* in the source comment ("the halved sample amplitudes") is not the mechanism: the
  noise voices' PCM is **12,288**, i.e. *larger* than the pulse50 sample's 6,144, and the render's
  noise path is the SPU generator, not the PCM.
* The swept master table (`D3`) shows the whole curve: 32 → −6.75 dB, 46 → −3.59, 50 → −2.87,
  **64 → −0.72**, **69 → −0.07**, 80 → +1.21, 96 → +2.80, 127 → +5.23.
* Why rms and not peak: hardware noise at level L is a 0/15 square, so it has the **same peak and the
  same rms** as a 50% pulse at level L. The SPU generator is a 15-bit random value whose rms/peak
  ratio is not 1 (measured crest 2.68 against the pulse's 1.06), so peak parity would need master
  **27.6** and would then be ~7 dB quiet by ear. Loudness parity (69.6) is the defensible target for
  "sounds near-identical", and 64 is within 0.72 dB of it.

### 6.3 The second halving (`E2`, `--witness`) — measured on the emitted FF7 sequence

`nes_to_akao.cpp` halves the noise track's **master volume** (`initialVol = isNoiseTrack ? 64 : 127`)
**and** halves every **expression** value it writes for that track (`volume = (volume + 1) / 2`). The
two multiply. On the FF7 path (`nesImportDefaultsFor("ff7")` → reverb on every track, which is the
branch that emits the master volume), every FF3 noise track is emitted like this:

| FF3 song | A3 master | A8 values written | knob product | knob product (dB) |
|---|---|---|---|---|
| 7 | 64 | none (stays 127) | 0.504 | −6.0 |
| 32 | 64 | 51 ×1 | 0.254 | −11.9 |
| 40 | 64 | 42×2 47×2 51×2 55×2 59×3 | 0.254 | −11.9 |
| 42 | 64 | 51 ×1 | 0.254 | −11.9 |
| 48, 49, 50, 51 | 64 | none (stays 127) | 0.504 | −6.0 |
| 53 | 64 | 47 ×1 | 0.254 | −11.9 |
| 59 | 64 | 8…64, 277 of them at 64 | 0.254 | −11.9 |

The last column is the **product of the two knobs**, not a level: to turn it into a level against a
pulse one more factor is needed, the generator's own loudness at its knob setting (+5.2 dB, §6.2).
That is why §6.2's render of the same configuration reads **−6.68 dB** and not −11.9.

A `$E1-$EE` write of 15 (full channel volume) maps to 127 and is then halved to **64**, so the loudest
expression a noise track ever reaches is 64 while its master is also 64. **The compensation the 0.5 is
for is applied twice.** The two knobs multiply to 0.254 (−11.9 dB), and the SPU generator is +5.2 dB
loud for its knob setting (§6.2), so the rendered hit lands at **−6.68 dB** relative to a full-level
pulse. The measured parity point is **−0.72 dB**. **The double halving therefore costs 5.96 dB.**

The audition path is **consistent with the single halving, not with the song**: `ui/playback.cpp`
`playAuditionFromBank` writes `0xA3` operand **64** for a noise row and no `0xA8` at all, so a
previewed noise instrument is **5.96 dB louder than the same hit inside the imported song**.

### 6.4 The noise channel's SHAPE: the fitted ADSR vs the driver (`D4`)

The noise channel's level curve is not in the sequence: it is the articulation's ADSR, fitted once per
song to the FF3 envelope the channel spends most time in (`adsrForFf3Envelope`). Measured against the
driver's own per-frame level (`ff3EnvelopeLevels`), from frame 3 (excluding the SPU's attack ramp):

| FF3 song | envelope | source length | fitted ADSR miss | fall-to-silence | noise notes (median) | 3/4 of note (hardware silent) | ADSR level there | shape rms / worst |
|---|---|---|---|---|---|---|---|---|
| 32 | 1 | 9 frames (150 ms) | 69.7 ms | 217.6 ms | 135 (380 ms) | 285 ms | 0.00 | 0.089 / 0.128 (1.91 st) |
| 40 | 1 | 150 ms | 69.7 ms | 217.6 ms | 135 (184 ms) | 138 ms | **0.11** | 0.089 / 0.128 |
| 42 | 1 | 150 ms | 69.7 ms | 217.6 ms | 271 (91 ms) | 68 ms | **0.37** | 0.089 / 0.128 |
| 48 | 11 | 142 frames (2,363 ms) | 24.4 ms | 1,100.8 ms | 1 (188 ms) | 141 ms | **0.70** | 0.122 / 0.227 (3.40 st) |

* The **shape** is close: 0.9 NES steps rms, 1.9–3.4 steps worst, after the attack.
* The **timing law** is not: the hardware forces release at **3/4 of each note's own length**, while a
  fitted ADSR decays on one fixed clock. On song 42's 91 ms hits the ADSR is still at **37%** of full
  scale where the hardware is silent (5.5 steps), and on song 48's envelope it is at **70%** (10.5
  steps). The tail is consequently 70–150 ms too long on short notes.
* One articulation carries one envelope, so a channel that selects several (reported by the hub as
  `envelopesSeen`/`envelopeLossTicks`) gets the winner's shape throughout.

---

## 7. E — the witness

`--witness` prints, for FF3 song 41 (Battle 1) track 1, each `Volume` event's operand and the
expression it becomes:

```
tick 0    operand 12  -> expression 101  (+10.51 steps)  channel-volume ($E1-$EE)
tick 0    operand 47  -> expression  47  (  0.00)        envelope level
tick 1    operand 47  -> expression  47  (  0.00)        envelope level
...
```

and for the whole song: **12,014 Volume events, 259 of them with an operand in 1..15** — the band the
range test misreads. The first line is the channel-volume write of §4.7: a `$EC` (cv 12) becoming
`0xA8 101` at the track's head, overwritten by the note's own first envelope level on the same tick.

---

## 8. THE RANKED LIST of remaining volume-fidelity defects

Ordered by measured audible size. "Steps" are NES 4-bit steps (8.4667 expression units, 0.578 dB);
"ms" are NES frames (16.639 ms).

### #1 — FF3 pulse: the codec's range test scales the landing's already-scaled operand a second time

* **Defect:** `nes_to_akao.cpp`, the `Volume` branch: `operand <= 15 ? operand*127/15 : operand`.
  FF3's landing has already put the level in 0..127, so every envelope value whose scaled form is
  1..15 is multiplied by 8.47 again (§3.3, table A3).
* **Evidence:** 60 of 224 (level, cv) pairs in the band (§3.3, worst +112 u = **+13.23 steps =
  +18.5 dB**); 13,839 of 369,330 FF3 pulse ticks (**3.75%**) at a mean error of **9.33 steps**
  (§4.2); 35 of 65 FF3 songs touched, 6 with ≥10% of their pulse ticks (§4.2); FF3 song 18 pulse2 at
  **94% of its ticks** (rms 10.1 steps, §4.6); **Lute of Noah (song 4) pulse2 at 71%** and Battle 1's
  pulse1 at 4.2% (§4.5).
* **Audible size:** every affected event is **8.4× too loud — +18.5 dB — for 1 to 4 ticks
  (17–66 ms)**. At a note's decay tail that is a bump just before silence (a "chirp" on every note of
  an affected envelope); where quiet levels dominate (Lute of Noah, song 18) whole passages play at
  the wrong level. Total affected audio: 13,839 ticks = **230 s** of FF3 pulse time.
* **Direction:** always too loud, never too quiet, and level-independent.
* **Why the round-trip test could not see it:** the wrong scale is applied before the model is handed
  to the encoder, so the model and the export agree perfectly.
* **Minimal fix (not implemented):** key the domain on the event's **opcode** — `0xA3` is a raw NES
  level (FF1/FF2), `0` is already scaled (FF3) — instead of on the operand's value.

### #2 — FF3 noise: the 0.5 compensation is applied twice, so the noise channel is 6 dB too quiet

* **Defect:** the noise track gets `0xA3 64` (master volume) **and** every expression value it writes
  is halved again, so the two multiply: 0.504 × 0.504 = 0.254.
* **Evidence:** every FF3 noise track's emitted A3/A8 (§6.3, `E2`): the 5 tracks with cv writes get a
  knob product of 0.254, the 5 without get 0.504. Rendered: A3 64/A8 64 → **−6.68 dB** vs a full
  pulse, where the measured loudness parity is **−0.72 dB** and the parity master volume is **69.6**
  (§6.2).
* **Audible size:** **5.96 dB — a factor of 1.95 in amplitude — quieter than parity**, constant over
  the 34,426 ticks (573 s) of FF3 noise time, on every noise hit in the game. The audition path uses
  the single halving, so a previewed noise row is 5.96 dB louder than the same hit in the song.
* **Also measured, and *not* a defect:** the flat 0.5 itself is within **0.72 dB** of the right
  constant at every level (§6.2), and its quantisation is 0.059 steps (§3.4).

### #3 — FF1 squares: a rest silences a channel the hardware sustains

* **Defect:** `landTrack` (and every landing) emits an AKAO `Rest` for `$C0-$CF` on every channel. On
  FF1 a rest cannot reach the squares: `Music_ApplyLength_Rest` does not reset the envelope position
  and the square keeps sounding at its last pitch (docs/36 §2.4). FF2 and FF3 rests really do silence,
  so this is FF1-only.
* **Evidence:** **507 square rests**, **49.5 s of rest during which the hardware sounds** (mean level
  9.1/15 and 6.4/15), **1,482 frames = 24.7 s of full-level audio missing** across the 24 songs
  (§4.3); per song, song 9 loses 10.4 s, song 15 7.8 s, and **Ship (song 4) 3.63 s** (§4.4).
  10 of the 16 patterns have a non-zero tail, so most patterns sustain through a rest (§3.5).
* **Audible size:** a hole of 83–133 ms on average where the hardware holds the note, i.e. −∞ dB
  relative to the hardware for that span; the sustain it removes sits at 43–61% of full level
  (6.4/15 and 9.1/15), not near silence.
* **Minimal fix (not implemented):** on a square channel, emit the rest's span as a **tie on the
  sounding note** (extending it) while continuing the envelope curve across the rest — one decision
  with fixture consequences, which is why docs/36 §2.4 records it rather than changing it in passing.

### #4 — FF3 noise: the fitted ADSR cannot express the driver's per-note auto-release

* **Defect:** the hardware forces release at 3/4 of **each note's own length**; a single fitted ADSR
  decays on a fixed clock, and one articulation carries one envelope per song.
* **Evidence:** §6.4 — the ADSR is still at 0.11 / 0.37 / 0.70 of full scale where the hardware is
  silent, on songs whose median noise notes are 184 / 91 / 188 ms; the shape residual is 0.9 steps rms
  and 1.9–3.4 steps worst after the attack.
* **Audible size:** up to **10.5 steps (0.70 of full scale)** too loud at the release point, with a
  tail 70–150 ms too long on short hits, on every noise note of those songs.
* **Interaction:** this is size on top of #2's constant offset; fixing #2 alone leaves it.

### #5 — the floor in the scale: 0.11 steps, −0.49 dB

* **Defect:** `level*127/15` truncates instead of rounding.
* **Evidence:** §3.1/§3.2 — max 0.933 u = **0.1102 steps**, always negative, worst at levels 1–2
  (−0.49 dB); rounding would halve it to 0.0551 steps.
* **Audible size:** an eleventh of a NES step. **Inaudible**, but it is the only error left in FF1's
  and FF2's pulse volume, so it is listed for completeness and it is free to fix.

### #6 — the encoder's fade lag: ~0.02 steps typical, 2 steps for one tick at distance 3

* **Defect:** a level change is written as a `0xA9` fade **at the intended tick** whose length is the
  gap since the previous write, so the driver reaches the new level `length` ticks late. The
  fade-on-note-tick branch handles distances 1–2 only.
* **Evidence:** §5.2 — tick 0 exact; distance 3 holds **40.5%** of the round-trip squared error with a
  17 u (2 steps) peak; distances ≥16 hold 57% at 0.167–0.192 u rms (**0.02 steps**).
* **Audible size:** a 2-step error for one frame (16.6 ms) at distance 3, and a 0.02-step plateau lag
  everywhere else. **Inaudible**; listed because it is the mechanism behind the worst round-trip
  track and because the fix is nearly free (an instant `0xA8` costs the same one event a fade does).

### #7 — the noise master volume is 64 where loudness parity is 69.6

* **Defect:** a 0.72 dB shortfall against the measured rms-parity point.
* **Evidence:** §6.2 — the sweep puts −0.07 dB at 69 and −0.72 dB at 64.
* **Audible size:** **0.72 dB**, at the edge of audibility and smaller than the sample-level
  differences between duties (pulse12 is 3.85 dB below pulse50, which is hardware truth). Only worth
  touching while fixing #2.

### #8 — channel-volume writes emitted as absolute levels (latent, not audible in this corpus)

* **Defect:** `$E1-$EE` becomes an absolute `0xA8` of `cv*127/15` rather than a rescale of the level
  in force.
* **Evidence:** §4.7 — 160/85 writes on FF2 and 306/494 on FF3, **0 sounding ticks held** and **0
  writes inside a sounding note** in all 120 songs.
* **Audible size:** **zero, measured.** Recorded so the next round does not spend a round on it, and
  flagged as a latent hazard if a landing ever emits a mid-note `$E1-$EE` (the melodic landings
  precompute a note's whole curve at the note's start, so such a write would not reach the rest of
  the note).

---

## 9. WHAT IS CORRECT AND MEASURED — do not re-litigate

1. **FF3's 16×16 mixing table at `36:8825` is exactly `floor(cv*level/15)` in all 256 entries**
   (§3.5). The landing's `(level*cv*127)/225` is that law in the target's domain, within one floor.
   **The FF3 landing formula is not a defect.**
2. **The scale reaches 127 at the top of the range and 0 at the bottom** — FF1 level 15 → 127,
   FF2 (cv 15, v 15) → 127, FF3 (level 15, cv 15) → 127 exactly; every game's level 0 → 0 (§3.1–§3.3).
   No off-by-one at either extreme.
3. **FF2's two-stage law is exact against the hardware's own integer law**: 0 of 256 (cv, v) pairs land
   ≥1 unit off; the 8.8-unit residual against the *ideal real* product is the hardware's floor, which
   the import reproduces (§3.2).
4. **FF1 and FF2 pulse volume is otherwise correct to 0.11 steps** over 82,515 level events (§4.1).
5. **The restart law is right.** The FF1 landing expands the pattern from frame 0 at every note and
   does not emit a curve for a rest; FF2 schedules its per-note envelope from the note's start; FF3
   samples per tick from the note's start. The round trip's bucket at distance 0 is **exactly 0.00 on
   all 33,000 note onsets** (§5.2), which is what a misplaced or missing restart would break.
6. **FF2 and FF3 rests are correct**: those engines silence on a rest, and the import emits a Rest
   (§4.3: 6,408 FF2/FF3 rests measured, none of them a loss).
7. **The triangle is right to have no volume events** on all three games (gated channel, no volume
   register) — measured as 0 level events on 103 triangle tracks.
8. **The noise channel's expression-as-channel-volume is not a defect**: for a channel whose level
   lives in the ADSR, `cv*127/15` halved is a legitimate multiplier, and it is applied where it can be
   heard (34,426 ticks).
9. **The flat 0.5 is right at every level** (ratios 0.500–0.520, quantisation 0.059 steps, §3.4/§6.2);
   the problem is that it is applied twice, not that it is 0.5.
10. **The round trip is otherwise exact**: FF2 pulses 0.00, the triangle 0.00 on every game, the noise
    track 0.00 (its curve is flat), the kick 0.00; FF1's pulses ≤4 u peak; FF3's pulses ≤17 u peak with
    the mechanism identified (§5.1–5.2).
11. **The render chain is linear in volume and expression** (measured ratio 0.5039 for 64/127), so
    nothing below the sequence is introducing its own curve.
12. **The noise clock selected by the import is audible and correct** (a noise note at clock 4 measures
    silence; at `spuNoiseClockFor(code)` it sounds — this is what made the first version of §6's probe
    read 0.0 and is worth knowing before anyone measures noise again).

---

## 10. The minimal fixes, in the order they should be made (NOT implemented this round)

1. **FF3's range test** — one condition in `nes_to_akao.cpp`'s `Volume` branch, keyed on
   `event.opcode == 0` (FF3's scaled domain) rather than `operand <= 15`. Zero risk to FF1/FF2, and it
   removes the +18.5 dB class outright (§3.3's last line: error 0).
2. **The noise double halving** — remove one of the two `0.5`s (keep the expression halving, drop the
   `initialVol = 64`, or vice versa; then re-derive the constant from §6.2's parity measurement,
   69.6). Check the audition path together, so preview and song agree.
3. **FF1's square rest → tie** — the one item with fixture and pinned-digest consequences
   (docs/36 §2.4 already says so), hence a deliberate change with its own tests, not a one-liner.
4. **The noise ADSR's release** — needs either a per-note release (which AKAO has: a note-off at 3/4
   of the span) or a shorter fitted decay; the measurement in §6.4 is the target.
5. **Floor → round** in the scale, and **an instant `0xA8` for representable changes** (distance ≥ 3)
   with the fade reserved for distances 1–2: both are free precision, neither is audible today.

---

## 11. Limits of this audit

* **It measures the model against the hardware law, not the audio against the NSF.** No emulator trace
  was used; the reference is the ROM's own tables (the FF3 16×16 table in §3.5, the FF1 patterns in
  §3.5) plus the documented laws of docs/36–38. A table that is wrong in the ROM and copied faithfully
  would measure as correct.
* **The noise channel's "hardware level" is inferred, not traced.** The ADSR measurement (§6.4)
  compares the fitted envelope with `ff3EnvelopeLevels`, which is itself a model of the driver; the
  auto-release rule (3/4 of the note) is docs/38 §4.2's, not a register capture.
* **The FF3 noise population is small: 10 of the 65 FF3 songs carry notes on the noise channel, and
  those 10 are the whole noise population of the corpus.** FF1 and FF2 have no noise stream in the
  music engine at all (docs/36 §1, docs/37 §1); §4 now reports 0 noise tracks for both, because the
  detector no longer mistakes a 0xC4 rest for a NoiseOn byte.
* **The `--corpus` "intent" for FF1/FF2 is `level*127/15`** — the linear-amplitude mapping. If the SPU
  expression register were not linear in amplitude the ideal would differ, but §6.1's render is linear
  in expression (`rms` tracks the expression value across all 16 levels), so the assumption is
  measured, not assumed.
* **The corpus is this tree's decoder.** A song the decoder refuses is absent from every count; the
  120-song totals above are the ones that decoded.
* **The tree moved during the round** (§1). Re-run the commands before quoting.

---

## 12. THE FIX ROUND — what landed after this audit, and re-measured

**Added 2026-10-17, after the audit.** The four defects below were fixed in `nes_to_akao.cpp` and
`nes_hub.cpp`; the numbers in this section are re-measured on the fixed tree with the same commands as
§1. The body above is left as written, including its "not implemented" notes, so the before-state is
still readable — **read this section as the current state.**

### 12.1 #1 — FF3's double scale: FIXED

`nes_to_akao.cpp`'s `Volume` branch now keys the domain on **the event's opcode**, exactly as §8 #1
proposed: `event.opcode == 0` is FF3's already-scaled value (0..127) and passes through untouched;
everything else (`0xA3` envelope levels, `$E1-$EE` channel-volume writes) is a raw 0..15 level and is
scaled. The scale also **rounds** now instead of flooring: `(operand * 127 + 7) / 15`.

| measurement (`--corpus`) | before | after |
|---|---|---|
| FF3 ticks on a banded operand | 13,839 / 369,330 (3.75%) | 13,989 / 379,102 — but at **0.00 units** error |
| FF3 mean error over the band | **9.33 NES steps** | **0.00** |
| FF3 melodic pulse rms | **1.92 steps** | **0.00** |
| FF3 song 4 (Lute of Noah) pulse2 | rms 51.1 u = 6.0 steps | **0.00** |
| FF3 song 41 (Battle 1) pulse1 | rms 16.0 u | **0.00** |
| FF1 / FF2 pulse residual | 0.11 steps (floor) | **0.05–0.06 steps** (rounding) |

### 12.2 #2 — the noise double halving: FIXED

There is now **one** 0.5, and it is the expression halving: the noise track's `0xA3` master volume is
**127** (it was 64) and its expression values stay halved (`(v+1)/2`). Measured on the emitted sequence
(`--witness` E2), every FF3 noise track goes from `A3 64` + halved `A8` (product 0.254, **−6.68 dB**
rendered) to `A3 127` + halved `A8` (product ~0.50, **−0.72 dB** rendered — the measured loudness
parity point, §6.2). The preview path writes `A3 64` and no expression write, i.e. the same single
0.5, so **a previewed noise row and the same row inside the song now agree** (they differed by 5.96 dB).

### 12.3 The FF1/FF3 instrument programs: FIXED

Not in this audit's list because it is not a level law, but it is the same class and the user heard it:
`landTrack` emitted `$E0-$EF` as `voice*16 + envelopeIndex` and `landFf3Track` emitted `$F5-$F7` as
`voice*16 + volumeEnvelopeIndex`. The bank maps all sixteen slots of a voice onto that voice's single
articulation, so REPLACE mode sounded right — but the MAPPER (`ui/shell.cpp`) and the FF123 default
TRANSPOSE table are addressed by `voice*16`, so a **mapped** import chose the wrong FF7 instrument on
every track and got no octave correction. Both now emit `voice*16`. Measured by the new
`tests/nes_notes.cpp`: **0 off-key programs** across 118 songs / 33,000 notes (before: every FF3 song,
and every FF1 pattern whose index was non-zero).

### 12.4 Still open, in the order this audit ranked them

| # | defect | measured size | status |
|---|---|---|---|
| 3 | FF1 squares: a rest silences what the hardware sustains | 507 rests, 49.5 s sounding, 24.7 s full-level audio missing | **FIXED §12.5** — the sustained-rest census is now 0.000 s on every FF1 song |
| 4 | FF3 noise: the fitted ADSR cannot do the per-note 3/4 auto-release | up to 10.5 steps at the release point; tails 70–150 ms long | **open** |
| 6 | encoder fade lag at distance 3 from a note start | 2 steps for one tick (17 u peak); 0.02 steps elsewhere | **open**, and the branch window is `at - noteStart < 3`, so distance 3 is exactly the uncovered tick |
| 5 | floor vs round in the scale | 0.11 steps | **fixed** (§12.1) |
| 7 | noise master 64 vs the 69.6 parity point | 0.72 dB | **obsolete** — the master is 127 and the parity is in the expression (§12.2) |
| 8 | channel-volume writes as absolute levels | measured inert (0 sounding ticks) | **open, latent** |

### 12.5 #3 — the FF1 square's sustained rest: FIXED (by extending the note)

`nes_hub.cpp`'s rest branch no longer emits a `Category::Rest` for a square channel. It finds the last
`Note` in that track and adds the rest's span to its `duration`/`deltaTime`, so the note byte covers
the rest — the driver keeps the tone and never re-attacks, which is what docs/36 §2.4 says the hardware
does. A rest before a song's first note has nothing to sustain and is dropped. The triangle keeps its
`Category::Rest`, because a rest really does silence the triangle.

**What this does and does not reproduce.** The note now sustains through the rest, so the channel no
longer goes silent — the 24.7 s (Ship 3.63 s, song 9 10.4 s) is back. The *envelope steps during* the
rest are NOT reproduced: the level holds instead of continuing to step. That is a limit of the model,
not a shortcut. The codec writes a note as ONE byte (plus ties) and its cursor then stands at the
note's end, so a control the hub places inside an extended note is "behind the cursor" and the codec
drags it to the note's end (`std::max(tick, event.tick)` in its Volume branch). Measured on FF1 Ship,
emitting the curve over the rest that way took the round-trip peak error from 4 to 65 units — worse
than the defect. Reproducing the steps needs the codec to SPLIT a note at the controls inside it, which
is the next change here; the note says nothing about whether the sustain itself is right.

**Re-measured after the fix:** `nes_volume` 53 checks 0 failures; `nes_notes` 118 songs / 33,000 notes
with 0 missing, 0 moved, 0 re-lengthened; `nes_volume_audit --corpus` sustained-rest sound time 0.000 s
on every FF1 song (was 49.5 s across the corpus); FF1/FF2 pulse level residual still 0.05–0.06 steps.

