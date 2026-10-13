# Final Fantasy III (NES) — the complete 2A03 sound engine, format and modulators

**Documentation only.** Nothing here is implemented, and no product code was touched.

## 0. Sources, and what each one is worth

| source | what it is | tag used |
|---|---|---|
| **Quantam, "Final Fantasy III (NES) Sound Format" v1.0** (Justin Olbrantz; romhacking.net document 880, June 2022), full text at https://github.com/TheRealQuantam/RetroDocs (`Final Fantasy III (NES) Sound Format.txt`), local copy `scratch/quantam/ff3-nes-sound-format.txt` | A reverse-engineering specification written from the driver, describing the sequence format, both envelope systems, the kick channel, and every table with addresses and file offsets | **[Q]** |
| **everything8215, FF3 (NES) disassembly** https://github.com/everything8215/ff3 (`ff3j.asm`, 1.7 MB), local copy `scratch/quantam/ff3j.asm` | The whole ROM as labeled 6502; used here to settle what the spec leaves implicit (the kick mechanism) and to quote the driver's own tables | **[D]** |
| NESdev wiki (APU pages) | hardware facts | **[V]** — see docs/35 |

Address conventions: all driver addresses are CPU addresses with a bank prefix (`36/8310` = bank
`$36`, CPU `$8310`). Per [Q]: code/global data/SFX live in bank `$36` mapped `$8000–$9FFF`; music
data and track tables are distributed across banks mapped `$A000–$BFFF`; file offset =
`addr + $64010` for `$8000–$9FFF`, and `bank·$2000 + addr − $9FF0` for `$A000–$BFFF`.

**The one headline finding, stated up front: FF3 contains no DPCM samples at all.** The driver
never writes `$4010` (the DMC rate/enable register — the only reset-code write is at `3F/FF52`
during boot [D]), and there is no sample bank in any bank [Q]. The famous FF3 "kick drum" is the
DMC used in **direct-load mode**: a single `STA $4011` slamming the 7-bit DAC to full scale. §4
has the bytes and the consequences for conversion — this is the "super loud and snappy" sound, and
it is why a *recording* (not a rip) is the right capture strategy.

---

## 1. Driver overview

* **Author: Hiroshi Nakamura — documented, not inferred.** VGMdb's product page for *Final Fantasy III*
  carries **`Music Program: Hiroshi Nakamura`** among the Famicom release's credits
  (<https://vgmdb.net/product/173>; its tabs separate the NES, DS and Pixel Remaster credit blocks, and
  the NES rows are *Music: Nobuo Uematsu* · *Sound Effect: Hiroyuki Itou, Takashi Tokita, Masanori
  Hoshino, Toshiyuki Inoue* · **Music Program: Hiroshi Nakamura**). [Q] says the same in words —
  *"The Final Fantasy III sound engine, like that of Final Fantasy II, was **developed by Hiroshi
  Nakamura**"* — and then draws the contrast that keeps the three engines straight: *"both engines, as
  well as that of the original Final Fantasy **developed by Toshiaki Imai**, all show a clear evolution
  of features and music format over time; Final Fantasy II builds on Final Fantasy, and III then builds
  on II"* [Q]. So **Nakamura wrote FF2's and FF3's engines; FF1's is Imai's** (docs/36 §1, docs/37 §1) —
  and the FF1 and FF2 product pages on VGMdb name **no** music programmer at all, so that split is
  carried by the FF3 credit plus FF2's own in-ROM credit and [Q], not by a blanket attribution.
  FF3's ROM itself credits no driver programmer — its text credits only "**MUSIC N.UEMATSU**" [D].
* Five channels, each with its **own event stream**: square 1, square 2, triangle, **noise**, and
  the **kick drum** (DMC pop) [Q]. Pure 2A03 — no expansion audio. The engine is one bank-resident
  unit with entry points `$8000` (init) / `$8003` (update), called once per video frame from the
  game's IRQ/NMI wrappers [D]; its per-channel RAM (7 slots: 5 music channels + 2 SFX) is mapped in
  `field-ram.txt` at `$7F40–$7FFF` [D].
* Sound effects use a nearly identical format on square 2 + noise only, at a fixed 150 BPM, and
  live entirely in bank `$36` [Q].
* 65 music tracks (`$00`–`$40`) and 97 SFX table entries [Q §track tables].

### 1.1 Bank layout and the track tables

Track-header address tables are themselves bank-distributed [Q]:

| table at | tracks | entries | first header row | content |
|---|---|---|---|---|
| `37:A000` | `$00`–`$18` | 25 | `$A032` | header addresses (words) |
| `38:A000` | `$19`–`$2A` | 18 | `$A024` | |
| **`36:8C77`** | `$2B`–`$36` | 12 | `$8C8F` | |
| `39:B3AE` | `$37`–`$3A` | 4 | `$B3B6` | |
| `09:B400` | `$3B`–`$40` | 6 | `$B40C` | |

Each table is a run of word pointers immediately followed by the header rows it points at, which is
why the five "first header row" addresses above are the table base plus `2 x entries`; the entry
counts sum to exactly 65 tracks. **Correction to [Q]** (verified against [D] and the NSF image,
2026-10-10): the third table is in bank **`$36`**, not `$39` — Quantam's document prints `39:8c77`,
but the driver's own loader is `36/8A26: BD 77 8C  LDA $8C77,X` reading the table at `36/8C77`
(`ff3.asm:30894`, `:31197`). Bank `$36` is the code bank, mapped `$8000–$9FFF`, so those twelve
tracks' streams live alongside the driver (their pointers are `$8C99`, `$8CB5`, `$8CC9`, …).

**NSF image mapping** (used by `scratch/nes/validate_ff3_nsf.py`): the rip is 14 x 4 KB banks = seven
8 KB ROM banks stored in the mapper's own order `$36 $37 $3E $3F $38 $39 $09` — matched byte-for-byte
against the ROM's PRG banks — so a logical `bank:addr` sits at file offset `$80 + slot·$2000 +
(addr & $1FFF)`; the `& $1FFF` is the whole story of the two windows (`addr−$8000` for `$8xxx`,
`addr−$A000` for `$Axxx`), which is why `39:8C77`-style addresses in [Q] and `39:B3AE` come out of
one 8 KB page. Its own INIT code re-maps the banks; the header's `$00–$07` are not the musical banks.

The bank for a track is selected from the array at `36:89BF` = `37 38 39 09` by the dispatcher at
`36:899F` [Q, code quoted there; verified in the disassembly at the same addresses [D]]. Notable
data-sharing, which matters for extraction (do not treat shared channels as separate songs):
"This is the Last Battle" is three track numbers sharing channel data (`3E`/`3F` both pointing at
`bf69/bf71` — confirmed at byte level: `$3E` → `BF1E BF69 BF71`, `$3F` → `BFAF BF69 BF71`), and
"The Everlasting World" is three numbers over three banks, in the same spirit as FF2's three Main
Theme entries [Q]. Battle is the track whose header (`38:A92B`) carries all five channels
(`A935 A9BF AAE1 ABA6 AC38`), kick included.

---

## 2. Sequence format

### 2.1 Header

```
+0  word[5]: channel data addresses, in order: square 1, square 2, triangle, noise, kick
             ($FFFF if the channel is unused)
```

[Q]. Battle/Last Battle/Boss Battle/Fanfare are the tracks with a fifth (kick) stream [Q].

### 2.2 Notes, ties, rests, lengths

* Note/rest/tie are **single bytes `kL`**: `k` = `$0`–`$B` is the pitch class C–B within the
  current octave, `L` = length code. **Rests are `cL`** (i.e. the byte `$cL`), **tied lengths are
  `dL`** and in FF3, unlike FF2, a tie **must immediately follow its note** [Q].
* Length table, in ticks [Q, and the driver's own table at `36:8805` [D]]:

| code | 0 | 1 | 2 | 3 | 4 | 5 | 6 | 7 | 8 | 9 | $A | $B | $C | $D | $E | $F |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| note | ♩×4 | dotted ♩×2 | ♩×2 | dotted ♩ | ♩triplet | ♩ | dotted ♪ | ♪triplet | ♪ | dotted 𝅘𝅥𝅯 | 𝅘𝅥𝅯triplet | 𝅘𝅥𝅯 | 𝅘𝅥𝅯triplet | 32nd | 64thtriplet | 128thtriplet |
| ticks | 96 | 72 | 48 | 36 | 32 | 24 | 18 | 16 | 12 | 9 | 8 | 6 | 4 | 3 | 2 | 1 |

### 2.3 Command set ([Q]; every width confirmed against the disassembly's command walker [D])

| byte | operands | effect |
|---|---|---|
| `kL` (`$0k`–`$Bk`) | 0 | note (or noise key / kick trigger) |
| `$cL` | 0 | rest — immediately silences the previous note |
| `$dL` | 0 | tied length (immediately after a note) |
| `$E0 tt` | 1 | **tempo = t BPM** (1–255, default 150) |
| `$E1`–`$EE` | 0 | channel volume 2–15 (default 15). **Only applied if a volume envelope is also selected** |
| `$EF`–`$F4` | 0 | octave 0–5 (C2–B7 for squares; triangle one octave lower) |
| `$F5 vv pp` / `$F6 vv pp` / `$F7 vv pp` | 2 | timbre + envelopes, by INDEX: duty 12.5% (`F5`), 25% (`F6`), 50% (`F7`); `v` = volume envelope number (`$FF` none), `p` = pitch envelope number (`$FF` none). Triangle: `p` only. Noise: `v` + `p`. Kick: no effect |
| `$F8 eppp nsss` | 1 | **hardware pitch slide** — writes `$4001`/`$4005` (sweep): `e` enable, `p` = update every `p+1` half-frames, `n` = direction, `s` = shift (see §2.5) |
| `$F9` | 0 | noise preset: **closed hi-hat** (octave 4, volume envelope 0, channel volume 8) |
| `$FA` | 0 | noise preset: **snare drum** (octave 5, volume envelope 1, channel volume 15) |
| `$FB nn` | 1 | begin loop, play `n > 0` times — **two levels of nesting** |
| `$FC xx yy` | 2 | end loop: decrement the inner counter, jump to `y:x` while ≠ 0 |
| `$FD xx yy` | 2 | **odd loop break**: if the inner counter is odd, end the loop and jump to `y:x` |
| `$FE xx yy` | 2 | goto `y:x` |
| `$FF` | 0 | end of **this channel**; other channels continue; playback stops when all have ended |

Two changes vs FF2 worth calling out: envelope selection is now **by index** into shared tables
(FF2: by address), and end-of-track is now **per channel** (FF2: the first channel to end stops
everything and resumes the interrupted track) [Q].

### 2.3.1 The note path — and the answer on legato

**Asked directly (2026-10-11): does FF3 have a legato mode? No — a per-note tie is the only join, and
there is no mode.** The walker at `$820B` splits at `$E0` (`CMP #$E0` / `BCC $826F`), and `$E0`–`$FF` is
a 32-entry jump table at `$822F` whose targets are exactly the handlers §2.3 lists — 32 table entries,
32 documented commands, so nothing is left over to be a mode. The note path is quoted:

```
36/8290: A5 D5     LDA $D5
36/8292: C9 D0     CMP #$D0
36/8294: B0 53     BCS $82E9       ; a TIE branches here, before any of what follows
36/8296: C9 C0     CMP #$C0
36/8298: B0 6D     BCS $8307       ; a REST branches here
36/829A: BD 4A 7F  LDA $7F4A,X
36/829D: 09 01     ORA #$01        ; key on
36/829F: 29 FD     AND #$FD
36/82A1: 9D 4A 7F  STA $7F4A,X
36/82A4: A9 00     LDA #$00
36/82A6: 9D BA 7F  STA $7FBA,X     ; and clear five envelope / decay positions
36/82A9: 9D C8 7F  STA $7FC8,X
36/82AC: 9D DD 7F  STA $7FDD,X
36/82AF: 9D F9 7F  STA $7FF9,X
36/82B2: 9D F2 7F  STA $7FF2,X
```

A note keys on and re-arms; a tie is branched **past** all of it. There is no sticky flag anywhere in
the per-channel state and no command that could set one. [D]

Two details in that listing deserve naming. **The tie's branch target is `$82E9: 60 RTS`** — a tie is
literally "store the duration and return", with no other side effect anywhere in the engine. And **the
rest's target sets bit 1 of the channel's flag byte**:

```
36/8307: BD 4A 7F  LDA $7F4A,X
36/830A: 09 02     ORA #$02       ; bit 1 = cut this channel
36/830C: 9D 4A 7F  STA $7F4A,X
```

where a note sets bit 0 (`ORA #$01`) and clears bit 1 (`AND #$FD`). So bit 0 is "key on" and bit 1 is
"silence", and **a written rest is the only in-sequence way to cut a sounding note early**: there is no
length parameter anywhere that could shorten one. [D]

### 2.4 Tempo and the tick

One tick is one length-table unit. The tick clock is a **16-bit accumulator**: every frame the
driver adds the tempo byte (`$7F45`) to it (`36/8B31–8B3D`) and fires a tick whenever the sum
reaches **150** (`36/8B44: SBC #$96`; the high-byte subtract is `SBC #$00`, so the threshold is
`$0096` = 150, not a 16-bit `$0196`) [D]. Ticks per second are therefore `60.0988·t/150`, i.e. at
the SFX-fixed default tempo 150, **1 tick = 1 frame** [Q], and at tempo `t` BPM a tick lasts
`2.5/t` seconds — so the tempo operand is exactly BPM, as [Q] states. The whole note's 96 ticks
then last `4·60/t` s, which is four beats at `t` BPM. The engine itself is called once per video
frame from the IRQ/NMI wrappers [D], and the 2A03's NMI rate is 60.0988 Hz (docs/35 §2), so all
timing derives from that one clock. (A reading of `SBC #$96` as a 16-bit `$0196` threshold — which
would give ~22 ticks/s and contradict both [Q] and the duration table — was checked against the
bytes above and refuted; the two time bases that *do* coexist are ticks for note lengths and
60 Hz frames for envelope steps, §4.)

### 2.5 The hardware pitch slide (`$F8`)

FF3 is the only one of the three engines that reaches the APU sweep unit [Q]. The shift/semitone
law [Q, verified against the sweep unit's definition in docs/35 §1.3]:

| s | per half-frame change (negate=0, pitch falls) | per half-frame change (negate=1, pitch rises) |
|---|---|---|
| 0 | 100%: silences the channel after one update | one octave per update |
| 1 | −7.02 semitones | +7.02 (the table says +1 octave for s=1 at 50%… see note) |
| 2 | −3.86 st | +4.98 st |
| 3 | −2.04 st | +2.31 st |
| 4 | −1.05 st | +1.12 st |
| 5 | −53.27 cents | +54.96 cents |
| 6 | −26.84 cents | +27.26 cents |
| 7 | −13.47 cents | +13.58 cents |

(The s=1 rise entry reads "+1 octave/period" in [Q]; 50% of the period is 7.02 semitones — the
table's own s=0 row shows a 100% change is one octave, so the s=1 figure as printed is [Q-exact
but internally inconsistent]; treat +7.02 st as the value consistent with the sweep definition.
Updates happen every `p+1` half-frames ≈ `p+1` × 120 Hz.) The channel is silenced outside
54.6 Hz–12.4 kHz, and **the sweep unit computes its target continuously even when disabled** — the
spec warns `n` must still be set when `e` is clear to avoid the mute, which is the docs/35 §1.3
target-period mute biting in practice [Q]/[V APU Sweep].

### 2.6 The noise channel, and the two drum presets

Noise keys map to `$400E` period bytes through a 48-entry table (4 octaves × 12), dumped in the
disassembly at `36:87BD` [D] and identical to the spec's [Q]:

| octave | keys → noise value |
|---|---|
| 0 | `00 01 02 03 04 05 06 07 08 09 0A 0B` |
| 1 | `0C 0E 0F 0F … 0F` (wraps immediately) |
| 2 | `80 81 82 83 84 85 86 87 88 89 8A 8B` |
| 3 | `8C 8E 8F 8F … 8F` |
| 4 | `04 ×12` — **closed hi-hat** (with `$F9`: envelope 0, volume 8) |
| 5 | `0B ×12` — **snare drum** (with `$FA`: envelope 1, volume 15) |

Octaves 2–3 set the **periodic-noise mode bit** (`$40`–`$8F` values ≥ `$80` = mode 1): the 93-step
LFSR loop, "consistently about 50 cents sharp" per [Q] — the same ≈50-cent figure the NESdev wiki
measures for the 93-step sequence [V] docs/35 §1.4. Octaves 4–5 exist only to feed the two drum
presets; the hi-hat's short envelope 0 (§5.2) is what makes it a hi-hat rather than a tone.

---

## 3. The kick channel: the "DPCM bug" that is actually a DAC slam

The kick channel is the DMC — not as a sample player, but as a **one-register percussion
instrument**. On a kick note the driver executes [D, `ff3j.asm` 36/8307–36/831C, quoted]:

```
; dmc
36/8310: AD 44 7F  LDA $7F44
36/8313: C9 05     CMP #$05
36/8315: 90 05     BCC $831C
36/8317: A9 FF     LDA #$FF           ; set dmc direct load (causes a pop sound)
36/8319: 8D 11 40  STA $4011
36/831C: 60        RTS
```

* `$4011 = $FF` is the **direct counter load**: the 7-bit output DAC is set to maximum **in one
  write**, from whatever it held (0). And the reset comes **in the same video frame**: the per-frame
  APU-update block sees the DMC channel's key-on flag and executes `LDA #$00 / STA $4011`
  (`36/81AC–81C2`, the disassembly comments it "disable dmc") [D]. So one kick = a **full-scale
  `$FF`→`$00` pulse pair**, a few hundred CPU cycles wide (≈0.3–1 ms) — the note's length/pitch
  bytes only space the pulses, they never shape the timbre [D].
* That pair is **the single largest amplitude event the 2A03 can produce**: in the mixer's TND law
  the DMC output spans 0–127 units while triangle and noise each contribute at most 15
  [V https://www.nesdev.org/wiki/APU_Mixer]. A full-scale step up *and* down inside one frame, plus
  the mixer's non-linear ducking of triangle+noise while the DAC sits high [V docs/35 §1.5], is the
  "super loud and snappy" kick. The disassembly's own RAM map names channel 4 "**dmc (kick drum)**"
  [D, `field-ram.txt`], and the code comment agrees ("causes a pop sound").
* The gate is **song volume**: `$7F44` is the song volume variable (the disassembly comments it so
  at `36/8623`/`36/86C3`, and it is the `INC`/`DEC` target of the volume controls at
  `36/8AF5`/`36/8B16` [D]). The pop plays only at song volume ≥ 5 — because the pop is a hardware
  DAC slam, it **cannot be attenuated** by the driver's volume scaling, so below 5 the driver
  simply skips it [D + inference on the reason].
* **There are no DPCM samples**: the engine never writes `$4010` (no rate, no enable, no length —
  sample playback never starts; the only other `$401x` access in the ROM is the boot-time reset
  write), `$4015` is written `%00001111` every frame (DMC bit never set), and the ROM map accounts
  for every byte of the 512 KB with no sample region [D]. [Q] documents no sample data either.
* So the community shorthand "FF3 uses a DPCM bug" is right about the *channel* and wrong about
  the *mechanism*: it is the DMC's `$4011` direct-load — the same register the wiki lists for "raw
  PCM" tricks [V] docs/35 §1.5 — driven twice per kick (set, then cleared), at full scale.

**Consequences for conversion** (developed in docs/39 §4): the pop has no sample to rip — a
"direct sample rip" is impossible by construction, and a naive synthesized replacement (a short
low sine) misses both the instantaneous full-scale step and the mixer's TND non-linearity, which
**ducks the triangle and noise channels for the duration of the high DAC level** [V] docs/35 §1.5.
That ducking-plus-step is precisely the "super loud and snappy" character. The faithful capture is
a **recording of an emulated kick** (one note, dry, from the NSF/ROM), used as a one-shot sample —
which also captures the ducking baked into the recording if the triangle/noise are sounding during
the capture, so the cleanest recipe is a solo-kick capture for the sample body plus, optionally, a
full-mix capture to measure the ducking depth if the converter wants to model it as a sidechain.

---

## 4. Instrument "macros": the two envelope systems

FF3 has no instrument records — an "instrument" is `(duty, volume envelope number, pitch envelope
number)` chosen by `$F5`–`$F7`, with envelopes stored as **indexed shared tables in bank `$36`**:
41 volume envelopes (`36:9A7C`, `struct[0x29]` of three word addresses: attack/sustain/release)
and 16 pitch envelopes (`36:9EAB`, `word[0x10]`) [Q, and the loader code quoted there is in the
disassembly at `36:85BB`/`36:86DE` [D]].

### 4.1 Pitch envelopes (vibrato, slides)

Format [Q]:

```
00        : end of envelope
0LLLLLLL pp: add signed offset pp to the CURRENT period, wait L frames
1ooooooo  : loop — move the envelope position back o bytes (o < 0)
```

All 16 entries, verbatim from [Q] (offset:frames pairs; `->` = loop target):

| # | bytes (offset:frames) | role |
|---|---|---|
| 0 | −1:4 +1:4 →0 | vibrato, 7.5 Hz, depth ±1 unit |
| 1 | +0:50 −1:6 +1:6 →2 | delayed vibrato (50-frame delay), 5 Hz, ±1 |
| 2 | −1:50 +1:6 −1:6 →2 | delayed vibrato, inverted start |
| 3 | −1:6 +1:6 →0 | vibrato 5 Hz ±1 |
| 4 | −1:1 | fast slide down, 1 unit/frame |
| 5 | +0:16 −1:6 +1:6 →2 | delayed vibrato (16-frame delay) |
| 6 | +0:6 −1:6 +1:6 →2 | delayed vibrato (6-frame delay) |
| 7 | +0:24 −1:6 +1:6 →2 | delayed vibrato (24-frame delay) |
| 8 | −1:4 →0 | slide, −1 unit per 4 frames |
| 9 | −1:24 −1:6 +1:6 →2 | delayed vibrato, 24-frame delay |
| 10 (A) | −1:1 −2:1 −2:1 −2:1 +2:1 ×7 −2:1 ×4 →2 (−28) | stepped manual sweep (fast, 1-frame steps) |
| 11 (B) | +0:1 −1:1 +1:1 +1:1 −1:1 →2 (−8) | 12-frame square, depth ±1 |
| 12 (C) | +7:1 then alternating −2/−1/+1/+2 ×many | fast stepped figure (1-frame steps) |
| 13 (D) | +1:1 +2:1 ×3 +2:2 −2:1 ×3 −1:1 →0 (−18) | stepped figure |
| 14 (E) | +7:1 −3:1 ×4 −2:2 +1:2 ×2 −1:2 ×2 →12 (−8) | stepped figure |
| 15 (F) | −7:1 +7:1 +7:2 then alternating −2/−3/+2 groups | stepped figure |

The semantics that matter for conversion:

* Offsets are **relative and cumulative on the period register**, and the engine **never lets the
  period cross a `$100` boundary** (no high-byte writes → no phase-reset artifact; docs/35 §1.1).
  Side effects [Q, both quoted there]: a vibrato's centre can **drift** when a swing is clamped at
  a boundary, and a slide envelope **abruptly stops** at the nearest boundary.
* The waveform of every vibrato entry is a **square wave in period-offset space** (hold −d, hold
  +d), typically depth ±1 period unit with half-periods of 4 frames (7.5 Hz) or 6 frames (5 Hz).
  In cents, depth depends on pitch: one period unit at A440 is ≈6.8 cents each side (1200·log2(255/254), derived [V-law APU + D-table]) — **[Q] itself says "± about 3.3 cents" for the
  same envelope, a 2× discrepancy against this derivation; flagged [U], settle by rendering one
  note through the driver and measuring the p-p**. Either way the depth is *period-linear*, not
  cents-linear: unlike FF7's vibrato (relative cents, docs/32 §2.2), FF3's vibrato is wider in
  cents as the note rises.

### 4.2 Volume envelopes (ASR + tremolo)

Structure [Q]: three phases, each with its own table.

* **Attack** — a plain byte list, one volume per frame (values `$0–$F`), at least 1 entry (it
  sets the initial envelope volume); the phase ends when the table ends. Many FF3 "attack"
  tables are used as decays.
* **Sustain / Release** — a header byte = fade-out rate `r` (0–100, in hundredths of a volume
  unit per frame — 100 = one unit/frame) plus a modification table:
  `0LLLLLLL vv` = apply **signed offset** `vv` to the level for `L` frames; `1ooooooo` = loop back
  o bytes; `00` = end of table, after which the fade continues unchanged.
* Final hardware volume = `channel volume × (envelope volume + modification)`, materialised in a
  16×16 table at `36:8825` (row 0 = muted) [Q formula; D table]. The **note ends when the
  envelope volume reaches 0**; the table's offsets do not accumulate and cannot end the note.
  The adjustment semantics are confirmed at byte level: each frame the fade decrements the
  *persistent* value `$7FE4` (`36/863C–8660`, accumulator adds the rate and subtracts 100), then
  `$D5` is **reloaded fresh from `$7FE4`** (`36/8670–8673`) and the pair's delta is added to that
  per-frame copy only, clamped 0–15 — **`$7FE4` is never written back from the pair** [D,
  `36/8670–86B2`]. That is exactly why envelope 37's `-15:1 +0:1` loop (rate 0) is a *sustained*
  30 Hz tremolo rather than a one-way collapse to silence.
* **Auto-release**: at note start the driver sums the note's length plus ties and sets the sustain
  time to **3/4 of that total**; when it expires the note is forced from sustain to release [Q].
  For notes with **no volume envelope**, the driver applies a default decay from the table at
  `36:8815` = `48 36 24 1B 18 12 0D 0C 09 07 06 04 03 02 01 00` [D] — exactly 3/4 of each length
  code's ticks (96→72, 48→36, 24→18, …), so the default decay reproduces the auto-release ratio.
* The 41 volume envelopes are fully dumped in [Q] and in `scratch/quantam/ff3-nes-sound-format.txt`
  (with addresses); the ones that matter as **modulators**:

| # | attack | sustain/release | role |
|---|---|---|---|
| 0 | `15 9 3 0` | — | rapid decay (closed hi-hat) — faster than any fade rate allows |
| 4 | ramp to 15 | fade 5, loop `+0:2 −1:2` | gentle tremolo ripple (≈7.5 Hz, depth 1) |
| 8 | ramp to 15 | fade 5, loop `+0:1 −1:2 +0:1` | slow tremolo variant |
| 16 (10) | `15` | fade 100 | plain fade-out instrument |
| 18 (12) | `15 15 14 14 13 13 12` | fade 0, loop `+0:1 −1:2 −2:2 −1:2 +0:1` | shaped decay+tremolo, no fade |
| 23 (17) | ramp 1→15 | — | pure attack, hold to next note |
| 31 (1F) | `1 0 1 0 2 0 … 15 0` | — | pulse-rhythm envelope (tremolo-shaped attack) |
| 32 (20) | `0 2 0 4 … 15` | fade 0, loop `−15:1 +0:1` | **extreme tremolo: 30 Hz, full depth** ([Q]: "perhaps even frequency modulation") |
| 37 (25) | `15` | fade 0, loop `−15:1 +0:1` | same 30 Hz full-depth tremolo, no attack |

So **tremolo in FF3 is a looping sustain/release modification table**, depth up to the full
envelope volume, rate quantised to frame multiples (2 frames = 30 Hz is the fastest in the set),
and the offset is **unipolar-down** in level space (it can only subtract from a decaying level,
never add above it) — the polarity rule docs/32 §1.1 case 2 applies when mapping it to a bipolar
tremolo target.

---

## 5. Looping

* `$FB nn` opens a counted loop (`n > 0`); **two levels of nesting** [Q].
* `$FC xx yy` closes it: decrement, jump to `y:x` while ≠ 0.
* `$FD xx yy` — the **odd loop break**: on odd passes of the loop counter (1st, 3rd, …) jump out
  to `y:x`. Its canonical use is the "play twice with a different second pass" pattern (e.g. a
  second pass that skips an intro) — the spec's own Battle example uses `FB 02` + `FD` + `FC` to
  make the loop's second playthrough shorter [Q].
* `$FE xx yy` goto, `$FF` per-channel end.
* Because `FC`/`FD` carry explicit destinations, an "end loop" need not return to its own `FB` —
  the spec notes the construct works as if/else and even as subroutines [Q]. An importer must
  therefore treat loop data as **edges**, not as a well-nested region: record `(loopBegin,
  loopEnd, count, break targets)` per level (two levels max), exactly the model docs/39 §6
  proposes, which is also how this repository already stores FF7's `0xC8/0xC9` (docs/10 §10.8:
  `Track::loops`, `loopPoint`, `loopEnd`).

Comparison with the AKAO drivers' loops (docs/24 §2.1: FF4 `E0 count`/`F0`/`F5 LoopBreak`,
4 levels; docs/10 §10.8: FF7 `0xC8`/`0xC9 count` with 0 = 256, `0xCA`): FF3's counted loop + break
point is semantically the closest NES analogue of FF4's `E0/F0/F5` trio; FF3's `FD` odd-break has
no AKAO counterpart and converts as a sequence-level special case (docs/39 §6).

---

## 6. Extraction procedure (per song, from an iNES ROM)

1. Map bank `$36` (file offset `bank·$4000 + $8000... per the header layout; the spec's formula:
   file offset = `addr + $64010`) and read the track-table segment for the track number (§1.1).
2. Read the 5-word header; `$FFFF` = channel absent.
3. For each present channel, walk bytes from its address (converting per the `A000` formula) with
   the §2.3 widths until `$FF`. Watch the two data-sharing traps: tracks that share channel data
   (§1.1) and the multi-bank tables (a channel's data may sit in the `$8000` common bank).
4. Envelope tables live in bank `$36` at the fixed addresses in §4; resolve by index.
5. There is no sample bank to extract — the kick is synthesised at the DAC (§3).

---

## 7. Evolution: FF1 → FF2 → FF3, as the sources state it

[Q] states the lineage and the deltas for both steps (FF1's own document is docs/36):

| feature | FF1 (Imai) | FF2 (Nakamura) | FF3 (Nakamura) |
|---|---|---|---|
| octaves | 4 | 6 | 6 |
| tempo | none ("no proper tempo system") | `2·operand` BPM, 2–360 | direct BPM, 1–255 |
| rests/ties | "not properly implemented" [Q] | proper | proper |
| channels in music | squares + triangle | squares + triangle (noise only ad hoc SFX) | squares + triangle + **noise** + **kick** |
| envelopes | required, volume only, single selection | optional, address-addressed, volume + **pitch** | index-addressed, **ASR** volume + pitch, **auto-release** |
| timbre control | — | direct ctrl-1 write (all 4 duties, fade bit) | 3 duties via `$F5–$F7`; **hardware sweep** via `$F8` |
| loops | `$D0`/`$D1–$D7` jump-counted, destination inside the command, no break, no nesting (docs/36 §6) | 1 level + odd break | **2 levels** + odd break + per-channel end |
| percussion | — | ad hoc | noise presets + DAC-slam kick |

The continuity of the `kL` note encoding and the 16-entry length table across all three engines is
total [Q] — music "composed in earlier engines can be converted to work on later engines" [Q] —
which is the same claim this repository's converter will rely on in reverse (docs/39).

### 7.1 Legato: all three answer the same way — there is no such mode

Asked directly on 2026-10-11, and answered from each engine's own code rather than from the specs:

| engine | legato mode | tie | evidence |
|---|---|---|---|
| FF1 | **no** | **no tie at all**; a rest sustains the squares at their current envelope position | docs/36 §2.4 — `Music_DoScore`'s dispatch, and a per-channel state with no flag byte |
| FF2 | **no** | `$dL`, may appear anywhere while the note sounds | docs/37 §2.3.1 — `$99D7` `CMP #$D0` branches a tie past the note path's four envelope clears |
| FF3 | **no** | `$dL`, must immediately follow its note | docs/38 §2.3.1 — `36/8294` branches a tie past the key-on and five envelope clears |

None of the three has a sticky switch, and **none needs one**: in these engines a note's written length
*is* its sounding length, so there is no per-note cut for a legato mode to suppress. The AKAO target's
`0xD0 LegatoOn` is something the **converter** asks for, to protect a NES note's full written span from
AKAO's `delta - 2` (docs/10 §10.5, docs/39 §3.4) — it is not a feature the source driver can express.
The per-note **tie** is the closest thing any of them has, and a tie cannot change pitch.

### 7.2 So where does a gap between notes come from? Only from the data

These drivers never shorten a note. Its written length is the time until the next event, and the next
event starts exactly at that expiry, so there is no driver-side "cut before the next note" to ask for or
to switch off. An audible gap therefore comes from one of two places:

1. a written **rest** — FF2 and FF3 flag the channel for silence immediately (FF3: bit 1 of `$7F4A,X`,
   §2.3.1), and that is the only early cut either driver has; or
2. the instrument's **volume envelope** decaying to zero before the length runs out — the usual NES
   articulation, and it belongs to the instrument rather than to the note.

FF1 is stricter still: a rest silences only the **triangle**, so on its square channels a rest *sustains*
the note and a gap can only come from the envelope (docs/36 §2.4).

The contrast with AKAO is exact and worth holding onto: there the **driver** inserts the cut (2 ticks,
docs/10 §10.5) and the sequence can only turn it off, which is why the target needs `0xD0 LegatoOn` — a
NES note is already "full written span, re-attacked", which is precisely what AKAO's legato restores.

### 7.3 Vibrato: FF1 has none, FF2 and FF3 have pitch envelopes

Asked directly on 2026-10-11 ("I know FF3 does; FF1 and 2 are a mystery to me"), and answered from each
engine's own code:

| engine | vibrato? | the mechanism | what the songs actually select |
|---|---|---|---|
| **FF1** | **none at all** | there is no pitch modulation in the engine: the period is written once per note (a RAM latch in `ch_freq+1` suppresses rewrites, because rewriting `$4003` resets the duty) and the sweep unit is force-disabled every frame with `$7F` | nothing to select. The only modulation is the VOLUME tremolo in envelope patterns `$EC`–`$EF`, which the import already expands as `0xA3` events (docs/36 §5) |
| **FF2** | **yes** | a pitch envelope chosen per instrument by `$F6`'s `pp qq` operand, **by address**; one byte per entry, applied to the period's low byte | `$BEC7` — **35 of 40 selections, 21 of 31 tracks**: ±1 period unit, 4-frame half-periods (7.51 Hz), 15-frame delay (docs/37 §3.2) |
| **FF3** | **yes** | a pitch envelope chosen by index in `$F5`–`$F7`'s third operand; two-byte entries | env **7** — **56 of 84 selections, 34 of 65 tracks**: ±1 unit, 6-frame half-periods (5.01 Hz), 24-frame delay (§4.1) |

Both engines' vibrato is therefore **one envelope in practice**, and it is a square wave in period-offset
space, not a sine — which is why the nearest AKAO shape is the bipolar square rather than a sine.

**And the state in this repo, measured rather than assumed.** FF2's and FF3's envelopes are decoded into
the model and the hub turns them into a `VibratoShape` (`nes_hub.cpp`'s `vibratoFromFf2` /
`vibratoFromSteps`), **but `nes_to_akao.cpp` emits no `0xB4`/`0xB5` from it** — so an imported FF1/2/3
song currently plays with **no vibrato at all**. Measured end to end on 2026-10-11:

```
build-ui\ui\akseq-qt.exe --nes-rom "FF123NES\Final Fantasy II (USA) (Proto).nes" --nes-song 18 \
    --export-psf scratch\verify\ff2-song18.psf
build-ui\tools\psfinfo.exe --disasm scratch\verify\ff2-song18.psf   ->  zero Vibrato events
```

The mapping exists as a design in a scratch round (`scratch/nes/VIBRATO-RESEARCH.md` §5: one `0xB4` per
envelope selection, with the depth computed per note from that note's period) and is **not implemented**.
FF1 needs nothing: there is no vibrato to carry, and adding one would be inventing music the hardware did
not play. The FF2 half of that pipeline had a second defect fixed on the same day: the decoder read two
bytes per entry where the driver reads one (docs/37 §3.2) — which would have emitted a maximum-depth
vibrato once the emission landed.

---

## 8. Source list

* Quantam, *Final Fantasy III (NES) Sound Format* v1.0 — https://github.com/TheRealQuantam/RetroDocs
  (romhacking.net document 880). Local copy: `scratch/quantam/ff3-nes-sound-format.txt`.
* everything8215, *FF3 (NES) disassembly* — https://github.com/everything8215/ff3 (`ff3j.asm`).
  Local copy: `scratch/quantam/ff3j.asm`. Sites quoted: `36/8307–831C` (kick), `36/81AC–81C2`
  (DMC disable/`$4011=0`), `36/872D` (frequency table), `36/87BD` (noise table), `36/8805`
  (lengths), `36/8815` (decay durations), `36/8825` (volume product table), `36/85BB`/`36/86DE`
  (envelope loaders), `36/89BF`/`36/899F`/`36/8A00` (bank switching).
* NESdev wiki APU pages (docs/35 §4) for the hardware laws the driver relies on.
* **VGMdb product pages**, for the authorship question only: *Final Fantasy III* (NES, 1990)
  <https://vgmdb.net/product/173> — **`Music Program: Hiroshi Nakamura`**, the documented credit this
  document's §1 rests on; *Final Fantasy* (NES, 1987) <https://vgmdb.net/product/163> and *Final
  Fantasy II* <https://vgmdb.net/product/168> — **neither names a music programmer**, which is why the
  FF2 attribution leans on the ROM's own "PROGRAM ASSIST HIROSHI NAKAMURA" (docs/37 §1) and FF1's on
  Quantam's spec plus the Final Fantasy Wiki / IMDb (docs/36 §1).
* Sibling documents: docs/35 (APU baseline), docs/36 (FF1), docs/37 (FF2), docs/39 (conversion).
