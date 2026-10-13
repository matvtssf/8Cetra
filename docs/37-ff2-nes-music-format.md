# Final Fantasy II (NES) — the complete 2A03 music engine, format and modulators

**Documentation only.** Nothing here is implemented, and no product code was touched.

## 0. Sources

| source | what it is | tag |
|---|---|---|
| **Quantam, "Final Fantasy II (NES) Music Format" v1.0** (Justin Olbrantz), https://github.com/TheRealQuantam/RetroDocs (`Final Fantasy II (NES) Music Format.txt`), local copy `scratch/quantam/ff2-nes-music-format.txt` | A reverse-engineering specification of the engine: full command set, both envelope systems, the track table with names and addresses, and the file-offset conversion | **[Q]** |
| NESdev wiki APU pages | hardware facts only | **[V]** — docs/35 |
| **VGMdb product pages**, for the authorship question only: *Final Fantasy II* (NES, 1988) https://vgmdb.net/product/168 — *Music Compose: Nobuo Uematsu*, *Sound Design: Masanori Hoshino*, **no music programmer**; *Final Fantasy III* https://vgmdb.net/product/173 — **`Music Program: Hiroshi Nakamura`** | who the credits name as the music programmer, per game | **[external]** — docs/36 §1, docs/38 §1 |

The FF2 engine had **no published disassembly** when this document was written. Its music engine now has
one here: `tools/dis6502.py` (a 6502 disassembler, validated by reproducing the FF3 annotated listing
byte for byte) reads bank `$0D`, `$9800–$9E0C` straight out of the ROM, and §2.3.1 records what it shows.
The walker, the note handler and all nine `$E0`–`$FF` handlers are therefore **[D]** now; what lies
outside that region stays [Q]. FF1's engine is Toshiaki Imai's; FF2 and FF3 are Hiroshi Nakamura's, three distinct
codebases with "unmistakable" continuity of features and encoding [Q] (docs/38 §7 has the
three-way table).

Address conventions: all music data and the track table live in **bank `$0D`, CPU `$8000–$BFFF`**;
file offset = `addr + $2C010` [Q]. (FF3 distributes instead — docs/38 §1.1.)

---

## 1. Driver overview

* Three music channels — **square 1, square 2, triangle** — each with its own event stream [Q].
  The engine occupies **bank `$0D`, CPU `$9800–$9E0C`** (dispatcher, per-channel interpreter,
  volume/pitch-envelope steppers, APU writer, and the three LUTs), with the song data at
  `$9E4B–$BD03` and the envelope data at `$BD04–$BEFF` [D, `rom-map.txt`]. **The noise channel is
  not part of the music engine at all**: FF2's percussion is ad-hoc SFX (plus a small raw-register
  SFX mini-driver at bank `$05`, `$BA00–$BB5E`, running square 2 + noise from 33 scripts), and
  five sound effects ride in the music track table as non-looping tracks [Q + D].
* **Author: Hiroshi Nakamura.** The ROM's own credits name him — "**PROGRAM ASSIST HIROSHI
  NAKAMURA**", beside "MUSIC COMPOSE NOBUO UEMATSU" and "SOUND DESIGN MASANORI HOSHINO" [D] — and
  Quantam's spec attributes the engine to him outright, contrasting it with *"Toshiaki Imai's Final
  Fantasy engine"* [Q]. VGMPF's NES sound-driver list also files his driver for FF2 [external].
  **Note that VGMdb's FF2 product page does not**: <https://vgmdb.net/product/168> lists *Music Compose:
  Nobuo Uematsu* and *Sound Design: Masanori Hoshino* and **no music programmer**, where its FF3 page
  (docs/38 §8) carries *Music Program: Hiroshi Nakamura* outright. So FF2's attribution rests on the
  cart's own credit plus [Q], and the only step still on [Q] is from "credited as *program assist*" to
  "wrote the engine" — the ROM does not label him the music programmer [C/V].

  Taken together: **FF2 and FF3 are Nakamura's engines and FF1's is Imai's** (docs/36 §1, docs/38 §1).
* 31 track numbers (`$00`–`$1E`); track 0 is Silence (an empty header, no end-of-track command) and
  **the Main Theme occupies three track numbers** (`4`, `5`, `6`, same data) [Q].
* A feature neither neighbour has: when a **non-looping track** (a fanfare) interrupts a looping
  one, the looping track's position is **preserved and resumed** when the non-looping track ends
  [Q]. An importer that treats a fanfare as a standalone song will mis-time everything that
  follows it in the original game; for standalone conversion it simply means "fanfares have no
  loop".

### 1.1 Track table

Track header table at `$9E0D` (file `$35E1D`); the accessing code is quoted in [Q]
(`986E: LDA $9E0D,X / STA $C8 / LDA $9E0E,X / STA $C9`). Full list from [Q], with the three
channel addresses per track (Sq1/Sq2/Tri; file offsets in [Q]):

| # | name | Sq1A | Sq2A | TriA |
|---|---|---|---|---|
| 0 | Silence | — | — | — |
| 1 | Prelude | `9e57` | `9f57` | — |
| 2 | Sound Effect 1 | `9f68` | `9f7c` | — |
| 3 | Chocobo Theme | `9f8d` | `9fcc` | `9fe1` |
| 4–6 | Main Theme (×3) | `9ff8` | `a04b` | `a056` |
| 7 | Fanfare | `a16d` | `a197` | `a1b5` |
| 8 | Sound Effect 2 | `a1ca` | `a1eb` | — |
| 9 | Sound Effect 3 | `a213` | `a234` | — |
| $A | Join the Party! | `a25b` | `a279` | `a299` |
| $B | Castle Pandemonium | `a2a6` | `a303` | `a3e8` |
| $C | Ancient Castle | `a46b` | `a4c9` | `a564` |
| $D | Tower of the Magi | `a5f1` | `a6a0` | `a734` |
| $E | Imperial Army Theme | `a7c0` | `a85d` | `a8da` |
| $F | Dungeon | `a9a1` | `aa9a` | `aada` |
| $10 | Town | `ab11` | `ab9b` | `ac25` |
| $11 | The Rebel Army | `ac60` | `acc7` | `ad0b` |
| $12 | Battle Theme | `ad60` | `ae5e` | `af53` |
| $13 | Battle Theme 2 | `b036` | `b1c6` | `b3a7` |
| $14 | Sound Effect 4 | `b516` | `b521` | — |
| $15 | Victory | `b530` | `b596` | `b5f5` |
| $16 | Game Over | `b650` | `b678` | `b6c4` |
| $17 | The Princess's Seduction | `b6db` | `b703` | `b70f` |
| $18 | Revival | `b753` | `b772` | `b77e` |
| $19 | Reunion | `b78b` | `b7b1` | `b816` |
| $1A | Escape! | `b82c` | `b860` | `b874` |
| $1B | Waltz | `b8a6` | `b8e0` | `b93f` |
| $1C | The Emperor's Rebirth | `b986` | `b9b0` | `b9cc` |
| $1D | Finale | `b9e7` | `bb3d` | `bc78` |
| $1E | Sound Effect 5 | `bce8` | — | — |

---

## 2. Sequence format

### 2.1 Header

```
+0  word[3]: channel data addresses, in order: square 1, square 2, triangle ($FFFF if none)
```

[Q].

### 2.2 Notes, ties, rests, lengths

* Note byte `kL`: `k` = `$0`–`$B` (C–B in the current octave), `L` = length code. **Rests `cL`**
  ("unlike in FF1, rests in FF2 behave as expected and properly silence the preceding note" [Q]).
* **Tied lengths `dL` may appear anywhere while a note sounds** — not only immediately after it,
  which is FF3's rule — so an FF2 sequence can modify a sounding note's envelope mid-note [Q].
  This is an FF2-only freedom the converter must not assume away (docs/39 §5).
* Length table = FF3's exactly (whole 96 → triplet-64th 1 tick; docs/38 §2.2) [Q].

### 2.3 Command set ([Q])

| byte | operands | effect |
|---|---|---|
| `kL` | 0 | note |
| `$cL` | 0 | rest |
| `$dL` | 0 | tied length |
| `$E0 tt` | 1 | **tempo = t × 2 BPM** (default operand 75 = 150 BPM; operand must not exceed 180 = 360 BPM) |
| `$E1`–`$EF` | 0 | square channel volume 1–15 (default 15). **Ignored when a volume envelope is selected**; **must not be used on triangle** |
| `$F0`–`$F5` | 0 | octave 0–5 (C2–B7 for squares; triangle one octave lower). **Must be set before any note** (no default) |
| `$F6 CC vv ww pp qq` | 5 | timbre + envelopes, **by address**: `$4000`-style ctrl-1 byte `CC = dd1v xxxx` — `dd` duty (12.5/25/50/75%), `v` = 1 → constant volume `xxxx` (ignored when an envelope is set), `v` = 0 → **hardware fade** from 15 to 0, one volume step every `xxxx+1` quarter-frames (the APU envelope unit, docs/35 §1.2); `vv ww` = volume envelope address (little-endian, `$FFFF` none); `pp qq` = pitch envelope address (`$FFFF` none). Triangle: `CC` irrelevant (`$80`) |
| `$F7 nn` | 1 | begin loop, counter `n > 0` — **one level, unnested** |
| `$F8`–`$FB` | 0 | begin loop with counter 2–5 |
| `$FC xx yy` | 2 | end loop: decrement counter; if ≠ 0 jump `y:x`, else continue |
| `$FD xx yy` | 2 | **odd loop break**: if the counter is odd, end the loop and jump `y:x` |
| `$FE xx yy` | 2 | goto `y:x` |
| `$FF` | 0 | **end of the whole track**: the first channel to reach it stops everything and resumes the interrupted track (see §1) |

Differences vs FF3 that matter mechanically: FF2 addresses envelopes directly (FF3: by index),
FF2 has the 75% duty and the hardware-fade bit (FF3 dropped both), FF2 has no noise/kick channels
and no auto-release, and FF2's end-of-track is global with resume.

### 2.3.1 The note path, read from the ROM — and the answer on legato

**Asked directly (2026-10-11): does FF2 have a legato mode? No — a per-note tie is the only join, and
there is no mode.** FF2's engine is disassembled in this repository now
(`python tools/dis6502.py "FF123NES/Final Fantasy II (USA) (Proto).nes" 9971 9B10 34000`), and the
structures line up with FF3's one for one:

| bank `$0D` | what it is |
|---|---|
| `$9971` | the command walker: `LDA ($C3),Y`, split at `$E0` |
| `$99C8` | the note / rest / tie handler, called for every command below `$E0` |
| `$99FE`–`$9A4B` | the **note** path |
| `$9A4C` … `$9ADF` | the nine `$E0`–`$FF` handlers |
| `$9CFD` | the 16-entry length table `96 72 48 36 32 24 18 16 12 9 8 6 4 3 2 1`, found by its bytes |

The class split, quoted (`$99C8`):

```
$99C8: 85 C8     STA $C8        ; the command byte
$99CA: 29 0F     AND #$0F       ; its length code
$99CD: BD FD 9C  LDA $9CFD,X    ; duration from the length table
$99D2: 9D 07 6F  STA $6F07,X    ; the channel's duration counter
$99D5: A5 C8     LDA $C8
$99D7: C9 D0     CMP #$D0
$99D9: 90 01     BCC $99DC      ; below $D0 -> note or rest
$99DB: 60        RTS            ; $D0-$DF, the TIED LENGTH, returns HERE
```

and the note path re-arms before it sounds:

```
$99FE: E0 02     CPX #$02       ; triangle?
$9A00: D0 05     BNE $9A07
$9A02: A9 FF     LDA #$FF
$9A04: 8D 21 6F  STA $6F21      ;   then $FF to the triangle's frequency high byte = silence
$9A07: A9 00     LDA #$00
$9A09: 9D 13 6F  STA $6F13,X    ; volume envelope position
$9A0C: 9D 0A 6F  STA $6F0A,X    ; pitch envelope position
$9A0F: 9D 16 6F  STA $6F16,X    ; (the second envelope system's two positions)
$9A12: 9D 0D 6F  STA $6F0D,X
$9A15: A9 0F     LDA #$0F
$9A17: 95 C0     STA $C0,X      ; volume 15 - the note starts at full
```

So **a note re-arms the envelopes unconditionally, and a tie returns before that** — "continue the
previous note" in one instruction. Note also that **only note, rest and tie touch the duration counter**
(`$99D2` is the only store to `$6F07,X`), and the walker loops over every command without returning
(`$9981 JMP $9971`), so a tie is always read at the moment the previous event's duration expires. That
is why [Q]'s "extend its length by L" is exact rather than an approximation: a tie can never arrive
early and re-time a note that is still counting. [D]

The `$E0`–`$FF` dispatcher has exactly nine entries and every one is accounted for by §2.3's command
set: `$E0` tempo (`$9A4C`, one operand), `$E1`–`$EF` volume
(`$9A53`), `$F0`–`$F5` octave (`$9A5B`), `$F6` timbre + envelopes (`$9A63`, five operand bytes),
`$F7`–`$FB` loop (`$9A82`), `$FC` end loop (`$9A95`), `$FD` odd break (`$9AB1`), `$FE` goto
(`$9ACE`), `$FF` end of track (`$9ADF`). **Nothing is left over to be a mode**, which also settles
[Q]'s caution that *"the current envelope positions will only be reset by the start of a new note"* —
that is the code, not an inference. [D]

### 2.4 Tempo and the tick

The length table is the same 96-tick whole note as FF3's, so at the default 150 BPM one tick is
one NMI frame (60.0988 Hz, docs/35 §2). The mechanism, from the disassembly [D,
`ff2j.asm` `0D/990E–992D`]: every frame the tempo accumulator `$6F06` += the tempo byte `$6F00`,
and a tick fires whenever it reaches **75** (`$6F06 -= 75`, looping for multiple ticks per frame).
Ticks per second are therefore `60.0988·tt/75` — at the default `tt = 75`, 1 tick = 1 frame; and
with [Q]'s `BPM = 2·tt`, a quarter note (24 ticks) at tt=75 is 0.4 s = exactly 150 BPM. [Q] states
the law and the bounds (`MUST NOT exceed 180 → 360 BPM`); the accumulator makes it frame-exact.
Note the **two timescales**: note lengths are counted in ticks (tempo-scaled) while envelope steps
are counted in frames (tempo-independent) — the vibrato and tremolo rates of §3 do not shift with
tempo [D].

### 2.5 The direct ctrl-1 access, and the fade

`$F6`'s first operand is close to a literal `$4000` byte [Q]. The `v=0` path is the **APU
hardware envelope** used as a fade: decay 15→0 at one step per `x+1` quarter-frames — i.e. a
per-note decay of `(x+1)/16` s (docs/35 §1.2's law). This is the only one of the three engines
that exposes the hardware fade directly; FF3 replaces it with indexed ASR envelopes, FF1 with
mandatory envelopes (docs/36).

---

## 3. Instrument "macros": the two envelope systems

An FF2 instrument is `(ctrl-1 byte, volume envelope address, pitch envelope address)` from `$F6`.
Envelopes are **address-addressed** arrays in bank `$0D`, so new envelopes can be added freely
[Q]. Both systems share one shape: entries of `Lv` (apply value, wait `L` frames), terminated by
`00` or by a loop entry `0o` (move back `o` bytes).

### 3.1 Volume envelopes

* Entries `Lv`: set envelope volume `v`, wait `L` frames. `00` = end. `0o` = loop back.
* Final hardware volume = **`floor(channel volume × envelope volume / 15)`** [Q] — and "in the
  event that a volume envelope does not reach 0 volume, the volume last written to the hardware
  will be left in place until the next envelope change or rest" [Q] (no auto-release in FF2).
* **No volume envelope in FF2's data uses the loop feature** [Q] — the engine could loop them, the
  composer never did. **Tremolo nevertheless exists in the data, written out longhand**: several
  envelopes alternate two volumes to make a pulsing sustain — `$BE87` alternates `15:3 / 12:3`
  (≈10 Hz), `$BD99` alternates `15:1 / 12:1` (≈30 Hz), `$BD43` rides `15:2 / 13:2` (≈15 Hz), all
  [Q's own dumps]. Because the final volume is `floor(base × scale / 15)`, these swings are
  **one-sided downward** from the `$E1–$EF` base — the level can dip below it but never rise above
  it [D + inference from the product table]. This is the FF2 tremolo row for docs/32 §9.1.
* All 11 volume envelopes in the game, verbatim from [Q] (volume:frames pairs):

```
$BD04: 15:2 14:2 13:2 12:2 11:2 10:2 9:2 8:2 7:2 6:2 5:2 4:2 3:2 2:2 1:2 0:1
$BD15: 15:2 … 8:2 7:3 6:4 5:4 4:4 3:4 2:4 1:4 0:1            (longer tail)
$BD26: 15:2 … 8:6 7:7 6:8 5:8 4:9 3:11 2:13 1:15 0:1         (slowest decay)
$BD37: 15:2 13:2 11:2 9:2 7:2 5:5 4:9 3:11 2:13 1:15 0:1     (used by the $F6 example)
$BD43: 5:1 … 15:2 13:2 (×10) 12:4 … 0:1                       (tremolo-adjacent shaping)
$BD6A: 7:1 9:1 11:1 13:1 15:2 14:2 (×3) 13:2 11:2 … 0:1      (attack + pulsing sustain)
$BD99: 6:1 15:1 8:1 15:1 … 11:3 9:3 7:3 5:3 3:3 1:3 0:1      (pulsing attack, stepped decay)
$BDD2: 15:1 6:1 … 15:2 14:2 (×8) 11:3 … 0:1                  (cut-then-pulse, stepped decay)
$BE66: 6:1 3:1 (6:1 8:1 10:1 12:1 (14:1 15:2 13:1 14:1 12:1 15:3 … 0:1  (ramp ladder)
$BE87: 3:2 5:2 … 15:3 12:3 (×3) 11:3 … 0:1                   (attack + pulsing sustain)
$BEAF: 11:1 12:1 13:1 14:1 15:1 14:1 … 6:2 … 0:1             (peak-and-fall)
```

### 3.2 Pitch envelopes (vibrato, slides) — the FF2 modulator

* Entries `LLLL nooo`: wait `L` frames, then apply period offset `n:o` in **sign-magnitude**
  (if `n`, subtract `o` → period down → pitch **up**; else add → pitch **down**). `00` = end,
  `0o` = loop back. [Q]
* Offsets are **relative and cumulative on the current period** — a repeating slide therefore
  *accelerates* in cents as the period falls and *decelerates* as it rises [Q]. (FF7's vibrato is
  the opposite choice — relative cents, docs/32 §2.2.)
* The engine **clamps period changes to the nearest `$100` boundary** (never writes the high
  period byte → no phase-reset artifact, docs/35 §1.1). Side effects [Q, quoted in full in the
  spec]: a vibrato whose swing would cross a boundary **drifts its centre** (the worked example:
  `+2,−2,−2,+2` starting at `$1FF` lands at `$1FD`, not `$1FF`), and a slide **abruptly stops** at
  the next boundary.
* All 9 pitch envelopes, verbatim from [Q] (offset:frames; `→n` = loop to absolute offset n):

```
$BEC4: +0:4  +1:15                    (one-shot delay then rise)
$BEC7: +0:15 −1:4  +1:4  −2→1        (delayed vibrato: 15-frame delay, 7.5 Hz, ±1)
$BECB: +0:7  −1:3  +2:3  −2:3 +2:3 −2:3 +2:3 −3:3 +4:3 −4:3 −2→8   (growing-depth vibrato)
$BEDD: −1:4  +1:4  −2→0               (vibrato 7.5 Hz ±1)
$BEE0: −1:15 −1:4  +1:4  −2→1        (delayed vibrato)
$BEE4: −1:4  +2:4  −2:4 +2:4 −2:4 +2:4 −3:4 +4:4 −4:4 −2→7   (growing-depth vibrato, 0.5 s ramp)
$BEF9: −2:15                          (slow slide)
$BEFB: +1:1  −1→0                     (continuous slide, +1 unit/frame)
$BEFD: +3:1  +1:1  −1→1               (fast initial slide then steady)
```

**Read out of the driver this round: the entry IS one byte, and here is the stepper [D].** FF2 has no
published disassembly, so this comes from the ROM itself through `tools/dis6502.py` (bank `$0D`, CPU
`$9800`–`$9E0C`). The pitch stepper is `$9BB6`:

```
$9BC4  LDY $6F16,X                            ; the envelope's byte offset
$9BC7  LDA ($C3),Y / AND #$F0 / BNE $9BE1     ; high nibble != 0 -> an entry
$9BCD  LDA ($C3),Y / AND #$0F / BEQ $9C1B     ; both nibbles 0 -> the envelope has ended
$9BD3  ... SBC -> offset -= low nibble, JMP $9BC4    ; `0o` = a loop, re-read at once
$9BE1  LSR x4 -> $6F0D,X                      ; the wait, in FRAMES, is the HIGH nibble
$9BE8  INC $6F16,X                            ; ONE byte per entry
$9BEB  LDA ($C3),Y / AND #$0F                 ; the low nibble is the period offset
$9BF3  AND #$08 / BNE $9C02                   ;   bit 3 is the sign
$9C02  AND #$07                               ;   bits 0-2 are the magnitude, in period units
```

`$9BFD` and `$9C0E` are the refusals that stop an update carrying the low period byte past `$FF` or
`$00` — the rule [Q] states as "the engine never writes the high period byte". The **volume** stepper one
routine away (`$9B56`, entry step at `$9B88`) uses the same convention, so this is the engine's shape,
not a quirk of one envelope.

**This mattered, because the C++ decoder had drifted to TWO bytes per entry.** That reading makes
`F0 49 41 02` into (+9, +32) where the driver makes (+0 for 15 frames, −1 for 4, +1 for 4, loop): a
32-unit amplitude against the driver's 1, i.e. **a maximum-depth vibrato** (clamped to AKAO depth 127) at
the wrong rate. Fixed 2026-10-11 in `decodeFf2PitchEnvelope`, and `tests/nes_ff2.cpp` now pins the game's
real bytes rather than a synthetic pair.

**Which envelopes the tracks actually select** (`scratch/nes/ff2_pitch_envelopes.py`: the `$F6` operand
pair over all 31 tracks): `$BEC7` **35 selections over 21 tracks**, `$BEE0` 6, `$BEDD` 3, `$BEE4` 3, and
one each for `$BEC4`, `$BECB`, `$BEF9`, `$BEFB`, `$BEFD`. So FF2's vibrato is in practice **one
envelope**: ±1 period unit, 4-frame half-periods (7.51 Hz), behind a 15-frame delay.

**The modulator character, for docs/32 §9:** every FF2 vibrato is a **square wave in
period-offset space** (hold −d, hold +d), depth typically ±1 period unit, half-periods of 3–4
frames (≈7.5–10 Hz), often behind a 7–15 frame delay, with two envelopes whose depth **grows over
the first ~0.5 s**. Polarity is bipolar around the note's period — but the depth is
**period-linear and strongly pitch-dependent in cents**: one period unit is ≈ ±6.8 cents each side
at A440, but only ≈ ±1 cent at C2 and ≈ ±42 cents at C7 [derived from the period table `$9C6D`;
docs/38 §4.1 has the law]. The nearest base-set form is the **bipolar square (shape 01)** for the
steady vibratos; the growing-depth ones are the same square with a depth ramp. Tremolo exists as
the **unrolled one-sided-down pulsing sustains** of §3.1 (≈10–30 Hz), nearest base shape **05**.
No pan modulator of any kind exists (mono output — docs/35 §3).

**Two code-level traps an importer must know** (both from the disassembly, neither in [Q]):

1. **The sq1-pitch/tri-volume RAM alias.** The `$F6` handler stores volume-envelope pointers at
   `$B6,X` and pitch-envelope pointers at `$BA,X` (X = channel×2), so **the triangle's
   volume-envelope slot is the same RAM as square 1's pitch-envelope slot** [D, `ram-map.txt`:
   "`$B6-$B9` volume envelope pointers (2*2)"; "`$BA-$BF` pitch envelope pointers (3*2)"]. Every
   triangle stream opens with `F6 CC FF FF pp qq` (triangle cannot use volume envelopes), so on
   the first tick the triangle's `$FFFF` volume pointer **overwrites square 1's pitch-envelope
   pointer with `$FFFF`** — sq1's vibrato (e.g. the Main Theme's `$BEC7`) is very likely **dead in
   any song that has a triangle track**, and the audible lead vibrato comes from square 2
   (`$BEE0`) [inference from the verified write order and alias; settle in a debugger by watching
   `$BA/$BB` after tick 1 and comparing `$4002` writes, sq1 vs sq2]. Treat sq1 pitch-envelope
   pointers as unreliable; prefer sq2's.
2. **Triangle's `$E1–$EF` prohibition is tempo corruption, not a no-op.** Triangle's "volume" slot
   `$6F06` *is* the tempo accumulator (§2.4), so a volume command on triangle would corrupt the
   song's tempo [D + inference]. Extraction should reject it loudly rather than silently ignore it.

Related extraction trap: **square 2's stream is often a stub that jumps into square 1's data** to
double the line at a different volume (Main Theme sq2 ends `FE xx yy` pointing into sq1's notes)
[D, `song_dump.txt`] — a per-channel walker must follow those jumps, and a "track count" must not
assume three independent melodies.

---

## 4. Looping

* One counted loop level (`$F7 nn`, `$F8–$FB`); `$FC` closes with an explicit destination; `$FD`
  is the odd-pass break ("play twice" loops); `$FE` goto; `$FF` global end [Q].
* The Main Theme's square-1 loop, quoted from the disassembly's annotated dump [D,
  `song_dump.txt`]: `F8` at `$A009` (count 2) … `FD 2E A0` at `$A01C` ("on 2nd repeat jump to
  `$A02E`" — the counter reads 1, odd, on pass 2) … `FC 0A A0` at `$A02B` (decrement; jump back to
  `$A00A` while ≠ 0) … `FE 09 A0` at `$A048` (the song's outer loop jumps back onto the `F8`
  itself, which resets the counter). The triangle mirrors the same four instructions.
* [Q]'s "Loop Shenanigans" section matters to an importer: because `$FC`/`$FD` carry explicit
  destinations, a "loop end" can jump anywhere — the spec documents loops whose repeat count
  differs between first and later playthroughs, and **subroutine emulation** (multiple `$FC`s
  returning to different callers by counter value). Loop data must therefore be recorded as
  **edges** `(loopBegin, loopEnd/break targets, count)` — the same model docs/39 §6 proposes for
  FF3, and the same one the repository uses for FF7 (`Track::loops/loopPoint/loopEnd`, docs/10
  §10.8).
* The `$FF` end-of-track + **resume-previous-track** behaviour (§1) is FF2-only; store it as a
  per-track "interruptible/interrupting" flag if round-tripping gameplay behaviour ever matters.

## 5. Extraction procedure (per song, from an iNES ROM)

1. Map bank `$0D`; the track table is at file `$35E1D` (§1.1, or read the three header words
   directly).
2. Read the 3-word header; `$FFFF` = channel absent.
3. Walk each channel with the §2.3 widths until `$FF`. Because `$FF` is global (§2.3), stop the
   other channels at the same tick.
4. Envelopes are at addresses carried by `$F6` operands; there is no envelope index table.
5. There is no noise or kick data to extract — FF2 percussion exists only as the five SFX tracks
   and ad-hoc register pokes outside the music engine [Q].

## 6. Evolution: FF1 → FF2 → FF3

From [Q]'s own "Major Differences with Final Fantasy" list, with FF3's deltas from docs/38 §7:

| feature | FF1 (Imai) | FF2 (Nakamura) | FF3 (Nakamura) |
|---|---|---|---|
| octaves | 4 | 6 | 6 |
| tempo | none | `2·t` BPM, 2–360 | direct BPM, 1–255 |
| rests/ties | broken | proper | proper, ties must follow notes |
| channels in music | squares + triangle | squares + triangle | + noise + kick |
| envelopes | mandatory, volume only | optional, addressed, + pitch | indexed, ASR, auto-release |
| timbre | — | direct ctrl-1 (4 duties, hardware fade) | 3 duties, hardware sweep `$F8` |
| loops | `$D0`/`$D1–$D7` jump-counted, destination inside the command, no break, no nesting (docs/36 §6) | 1 level + odd break + global end/resume | 2 levels + odd break + per-channel end |
| percussion | — | ad hoc SFX only | noise presets + DAC-slam kick |

## 7. Source list

* Quantam, *Final Fantasy II (NES) Music Format* v1.0 —
  https://github.com/TheRealQuantam/RetroDocs (romhacking.net document 879, mirrored at
  https://romhack.ing/database/content/entry/2dNw5JQBNs8FWu0CeJXV/final-fantasy-ii-nes-music-format ;
  RFC thread archived 2022-10-06). Local copy:
  `scratch/quantam/ff2-nes-music-format.txt` (includes the full track table with file offsets and
  the per-envelope byte dumps this document compresses).
* everything8215, *Final Fantasy II (NES) disassembly* — https://github.com/everything8215/ff2
  (`ff2j.asm`, `rom-map.txt`, `ram-map.txt`, and `song_dump.txt` — an annotated byte-exact dump of
  the Main Theme that doubles as a worked extraction example). Every [D] claim in this document
  cites it; where [D] and [Q] overlap they agree, with one erratum: **[Q]'s "B7 (7457 Hz)" is
  wrong** — the period table's last entry `$001B` gives ≈3996 Hz at NTSC [D table + V APU law].
* NESdev wiki APU pages via docs/35.
* Sibling documents: docs/35 (APU baseline), docs/36 (FF1), docs/38 (FF3), docs/39 (conversion).

---

## 8. The walk's cycle rule, settled by measurement (round 39)

The decoder (`core/src/codec/nes/nes_ff2.cpp`) terminates a channel's walk by **exact cycle detection on
the driver's own control state**. FF2 keeps exactly one loop counter per channel (§2.3), so the driver's
whole control state at an instruction boundary is the pair `(offset, loopCounter)`; a revisit of a pair
the walk has already been in is a state the driver never leaves, and that is the song's infinite loop.

This is the only rule that satisfies BOTH structures in the data, and each of the two earlier attempts
failed one of them:

| rule | a counted `$FC` loop | the song's outer `$FE` |
|---|---|---|
| loop-end offsets in the cycle set | correct | **wrong**: an ordinary `$FE` landing on a loop end was mistaken for the cycle, truncating song 18 to 217/189/172 notes |
| the `$FE`'s own offset recurring | **wrong**: the outer loop is unrolled a second time | correct |
| `(offset, loopCounter)` revisit | correct — the counter differs on every pass, so `$FD`'s odd-pass break is followed exactly as the driver plays it | correct — the goto lands on a state already visited and the walk stops at the FIRST such goto |

**Measured consequence, real ROM.** Every channel of a song ends on the SAME tick, which is what a
per-channel walker must produce for a song whose channels loop together:

| song | ticks per channel (one pass) | notes ch0/ch1/ch2 |
|---|---|---|
| 18 Battle Theme | 2544 / 2544 / 2544 (5088 master) | 217 / 189 / 172 |
| 19 Battle 2 | 4038 / 4038 / 4038 (8076 master) | 278 / 424 / 353 |

**The independent Python walker's larger counts are the unrolled outer loop, not ground truth.**
`scratch/nes/validate_ff2_nsf.py` adds to its cycle set only in its `$FE` branch and additionally records
the `$FC`/`$FD` offsets, so for an outer `$FE` that closes onto a visited state it plays the section once
more before the `$FE`'s own offset recurs. Run that walker on the C1 fixture's bytes
(`{F0 F8 05 05 FC 02 83 FE 01 83 FF}` at `$8300`) and it returns **8 notes / 192 ticks** — i.e. it
over-runs C1 by exactly the same factor it over-runs the real songs. So "C1 must be 4 notes / 96 ticks"
and "song 19 must be 506/776/646" were never compatible: both are the first `$FE` closing onto an
already-visited state. The documented counter behaviour (§2.3, §4) is 4 notes, and that is what the
decoder now produces, with the pinned digests re-derived accordingly.

**The landing unrolls, and that is deliberate.** `ff2ToHub` (`core/src/codec/nes/nes_hub.cpp`) now
reproduces the walk literally — no offset dedup, counted loops unrolled — because `$FD` makes the passes
contain different music and AKAO's vocabulary (a `0xC9` at the END of a body) cannot express a mid-body
exit. Only the song's outer cycle becomes a loop (`LoopStart` at the cycle's destination +
`LoopForever`, encoded as `0xC9` operand 0). The extra landing-side note events are the note pieces the
model→target codec splits out at each volume change (§3.1's envelopes), not duplicated music.

