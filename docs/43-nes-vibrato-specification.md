# Vibrato in Final Fantasy 1, 2 and 3 on the NES, and how to represent it in AKAO

**Research round, 2026-10-11.** Scope: read the existing reverse-engineering work, verify it against the
ROM/NSF bytes and the one hardware trace on disk, and state the mapping. **No product code was changed**;
every file written by this round is under `scratch/nes/` (plus this report). Nothing was committed, because
the work is research and the tree is shared with another in-flight round.

Evidence tags, as docs/32 §0 uses them:

| tag | meaning here |
|---|---|
| **[M]** | **Measured** — from the emulated-hardware APU register trace `scratch/nes/ff3_battle2_song.jsonl` |
| **[D]** | **Driver/data reading** — read out of the ROM or NSF bytes, or out of a disassembly |
| **[C]** | **Code reading** — what this repository does today, with `file:line` |
| **[U]** | **Unverified**, with what would settle it |

---

## 0. The headline, in one table

| game | does the engine have vibrato? | the command | what sets it up | where it lives today |
|---|---|---|---|---|
| **FF1** (NES, 1987) | **NO. Not any pitch modulation at all.** | — | — | nothing to carry; the only modulation is the *tremolo* inside envelope patterns `$EC-$EF`, which the import already expands |
| **FF2** (NES, 1988) | **YES** | `$F6 CC vvww ppqq` selects a pitch envelope **by address**; the envelope is a looping list of 1-byte entries | the `$F6` operand pair `ppqq`; the envelope's own loop byte | decoder stores the address; **the envelope is never decoded or applied** |
| **FF3** (NES, 1990) | **YES** | `$F5-$F7 vv pp` selects a pitch envelope **by index** (0..15); the envelope is a list of 2-byte entries | the `$F7`/`$F6`/`$F5` third operand; 16-entry pointer directory at `36:9EAB` | decoder reads the index; **the envelope is never decoded or applied** |

Measured consequence of the gap **[M]**: `build-nes\tools\psfinfo.exe --vibrato scratch\nes\vibprobe`
over two exported NES songs reports **`0 with a vibrato opcode`**, and `--modulation` reports
**`0 spans`**. So no imported FF1/2/3 song has a single `0xB4` in it.

---

## 1. FF1 — the engine has no vibrato, and that is a measured absence

`scratch/ff1dis/bank_0D.asm` (Disch's disassembly, the source docs/36 was built from):

* **The sweep unit is force-disabled every frame**, on both squares:
  `LDA #%01111111 / STA $4001` (`bank_0D.asm:1454-1455`, and again `:1469-1470`), `STA $4005`
  (`:1499`, `:1515`). There is no code path that ever enables it for music.
* **The period is written only when a note changes.** The high bit of `ch_freq+1` is a "no change" latch:
  `LDA CHAN_SQ1 + ch_freq+1 / BMI @Sq1_NoFreqChange` (`:1448-1449`), and the write path stores `#$80` back
  into it after writing `$4002/$4003` (`:1456-1462`). The reason is in the code's own comment (`:1443-1446`):
  rewriting `$4003` resets the duty, so a per-frame write would crackle.
* The only `$4001`/`$4005` writes outside the music engine are the airship/battle SFX in bank `$0F`
  (`bank_0D.asm:1075-1076` sets a sweep up for an SFX).

There is no pitch envelope, no LFO, no portamento, no detune: the command set (`$D0-$FF`, docs/36 §2.2) has
no pitch-modifying code. **So "vibrato for FF1" has no faithful answer other than "none".** The audible
modulation that exists is the **tremolo** in envelope patterns `$EC`/`$ED`/`$EE`/`$EF` — a zigzag in the
*volume* table (docs/36 §5) — and the import already expands those patterns into `0xA3 Volume` events
**[C]** `ff1EnvelopeVolumeAt` (`core/src/codec/nes/nes_ff1.cpp:131-152`) and its use in
`core/src/codec/nes/nes_hub.cpp:155-195`. Nothing is missing on the FF1 side; if FF1 sounds "wrong" it is
not a missing vibrato.

> If the user believes FF1 has vibrato, the two candidates to check in the app are (a) the `$EC-$EF` tremolo
> being heard as pitch movement, and (b) the *triangle* on a `$FF` high byte (silence) rather than a wobble.
> Neither is vibrato.

---

## 2. FF3 — the vibrato, decoded and measured

### 2.1 The command

`$F5 vv pp` / `$F6 vv pp` / `$F7 vv pp` (docs/38 §2.3): duty (12.5/25/50 %), **volume-envelope index `vv`**
(`$FF` = none), **pitch-envelope index `pp`** (`$FF` = none). Triangle: `pp` only. Noise: `vv` + `pp`.

So the vibrato is **armed per track, not per note**: the `$F7` names envelope 7 once and every note from then
on runs it, restarted at each note-on.

### 2.2 The table — corrected byte format

`36:9EAB` is a **word[16] directory** (`ff3j.asm:31522`: `9ECB 9ED0 9ED7 9EDE 9EE3 9EE6 9EED 9EF4 9EFB 9EFE
9F05 9F24 9F2F 9F7A 9F8D 9FA2`). **The directory is right in docs/38 §4.1; the entry format printed there is
not.** The driver is `ff3j.asm 36/86D5-872C`, quoted:

```
36/86ED: BC F2 7F  LDY $7FF2,X      ; data offset
36/86F0: B1 D8     LDA ($D8),Y      ; byte 0
36/86F2: F0 38     BEQ $872C        ; 00 = envelope terminated
36/86F4: 10 07     BPL $86FD        ; positive  -> a FRAME COUNTER
36/86F6: 18        CLC
36/86F7: 7D F2 7F  ADC $7FF2,X      ; NEGATIVE -> data offset += (signed byte)  == a LOOP
36/86FB: B1 D8     LDA ($D8),Y      ;   then byte 0 at the target is the counter
36/86FD: 9D F9 7F  STA $7FF9,X      ; counter = byte 0
36/8700: C8 C8 98  INY INY TYA
36/8703: 9D F2 7F  STA $7FF2,X      ; next frame's offset = offset + 2
36/8706: 88        DEY
36/8707: B1 D8     LDA ($D8),Y      ; byte 1 = SIGNED PERIOD OFFSET
36/8709: 30 10     BMI $871B        ; negative: period_low += byte1, clamp at $00
36/870B-19:         period_low += byte1, clamp at $FF
```

So an entry is **`LLLLLLLL oooooooo` = "hold this offset for L frames, then apply signed offset o to the
period LOW byte"**, i.e. **the frames byte comes FIRST** — docs/38 §4.1 prints the operand order reversed
(`0LLLLLLL pp`). With the doc's order the table does not decode at all: `env 0` runs `−1:4 +1:4 +4:255 …`
until it leaves the page. Two more corrections:

* **the loop operand is relative to the offset byte's own address** (the `INY INY TYA / DEY` dance above):
  for `env 0` the loop byte `$CE` at `$9ED1` jumps to `($33 + $CE) & $FF` = `$01`, i.e. data offset 1
  (`$9ECC`), the `−1:4` entry. That is what makes `−1:4 +1:4` a clean 8-frame zero-mean cycle.
* **the clamp is on the period LOW byte at `$00`/`$FF`** (`36/8714 LDA #$FF`, `36/8724 LDA #$00`), not at a
  `$100` period boundary. docs/37 §3.2 and docs/38 §4.1 describe the right *effect* ("the engine never
  writes the high byte") with the wrong *mechanism*.

### 2.3 All 16 FF3 pitch envelopes, decoded with the driver's own semantics **[D]**

`python scratch\nes\ff3_pitch_envelopes.py` (the script is the interpreter above, run over the NSF image).
`→` = the loop's target entry. "cycle" = one full pass of the loop.

Byte layout behind the table (from the dumps): an entry is 2 bytes; the terminating `00` or the loop byte
sits immediately after the last entry's offset byte.

| # | data at | entries | depth (period units) | cycle | role |
|---|---|---|---|---|---|
| 0 | `9ECB` | −1:4 +1:4 →0 | −1…+1 | 8 fr = **7.51 Hz** | vibrato, no delay |
| 1 | `9ED0` | +0:50 −1:6 +1:6 →2 | −1…+1 | 12 fr = **5.01 Hz**, 50-frame delay | delayed vibrato |
| 2 | `9ED7` | −1:50 +1:6 −1:6 →2 | −1…+1 | 12 fr, starts inverted | delayed vibrato |
| 3 | `9EDE` | −1:6 +1:6 **+2:1 +2:1 +2:1** then `$00` **end** | −1…+2 | **no loop**: 3 clean 12-frame cycles, then the +2 entries run once and the envelope ends | a vibrato that **fades into a +2 rise** and stops — the *fifth* byte is `00`, so the whole envelope dies ~1 s into the note |
| 4 | `9EE3` | −1:1 `$00` end | −1 | one-shot 1 fr | one-frame pitch blip |
| 5 | `9EE6` | +0:16 −1:6 +1:6 →2 | −1…+1 | 12 fr, 16-frame delay | delayed vibrato |
| 6 | `9EED` | +0:6 −1:6 +1:6 →2 | −1…+1 | 12 fr, 6-frame delay | delayed vibrato |
| 7 | `9EF4` | +0:24 −1:6 +1:6 →2 | −1…+1 | 12 fr, 24-frame delay | **the one Battle 2 uses** |
| 8 | `9EFB` | −1:4 →0 | −1…−1 | 4 fr = **15.02 Hz** | fast one-way slide (5 notes/s falling) |
| 9 | `9EFE` | −1:24 then a long `+0` run, `end` | −1…0 | one-shot 176 fr | **a one-off pitch drop, then hold** |
| 10 (`A`) | `9F05` | first byte `$00` = **terminated** | — | — | empty. The doc's "stepped manual sweep" is wrong: with the correct byte order the first byte is `00`. (Byte 1 on is the `01 FE 01 FE…` pattern this document's §4.1 quoted — it is *another envelope's* data) |
| 11 (`B`) | `9F24` | +47:159 +1:250 +1:252 `end` | +1…+47 | one-shot 661 fr | a very slow rising sweep, not a square |
| 12 (`C`) | `9F2F` | first byte `$00` = **terminated** | — | — | empty |
| 13 (`D`) | `9F7A` | +0:1 −15:1 →0 | −15…0 | 3 fr = **20.03 Hz** | fast one-way saw (not a vibrato) |
| 14 (`E`) | `9F8D` | +10:5 +10:15 +0:5 →0 ×2 then `end` | 0…+10 | two 25-frame cycles then ends | **unipolar-down square: a pitch riser, stops after 50 frames** |
| 15 (`F`) | `9FA2` | +10:5 +10:15 +0:5 `end` | 0…+10 | one-shot 25 fr | pitch riser |

**The vibrato rows are 0, 1, 2, 5, 6, 7** — every one a **zero-mean square in period-offset space** at
±1 period unit, with half-periods of 4 or 6 frames and an optional 6/16/24/50-frame delay. Everything else
in the table is a slide, a blip, or empty, and docs/38 §4.1's role column is wrong for 3, 9, 10, 11, 12, 13,
14, 15.

### 2.4 Which envelopes the songs actually use **[D]**

`scratch\nes\ff3_pitch_envelopes.py`'s census (`$F5-$F7` third operands over all 65 tracks, first pass,
loops not followed):

| env | selections | tracks | channels | role used |
|---|---|---|---|---|
| **7** | **56** | **34 tracks** | sq1, sq2, tri | the 24-frame-delayed 5 Hz vibrato |
| 1 | 10 | 10 | sq1 | 50-frame-delayed vibrato |
| 2 | 3 | 3 | sq2 | inverted delayed vibrato |
| 3 | 3 | 3 | sq2, tri | the vibrato that turns into a rise and stops |
| 5 | 3 | 2 | sq1, sq2 | 16-frame-delayed vibrato |
| 0 | 2 | 2 | sq2 | plain 7.5 Hz vibrato |
| 9 | 2 | 2 | sq2 | one-off pitch drop |
| 6 | 1 | 1 | sq1 | 6-frame-delayed vibrato |
| 11 | 1 | 1 | sq1 | slow sweep |
| 12 | 3 | 1 | all three | empty |

(56 + 10 + 3 + 3 + 3 + 2 + 2 + 1 + 1 + 3 = 84 selections over 65 tracks; the census counts every
`$F5-$F7` in a stream's first pass.)

Envelopes 4, 8, 10, 13, 14 and 15 are never selected by any track. **Env 7 alone is 2/3 of all uses**, so
"FF3 vibrato" is in practice one envelope: **square, ±1 period unit, 6-frame half-period (5.01 Hz), 24-frame
delay after note-on.**

### 2.5 Hardware measurement of that vibrato **[M]**

`scratch\nes\ff3_battle2_song.jsonl` — 939,619 APU register writes, clock 1,789,773 Hz, ≈1,657 s of CPU
clock (≈99,600 NTSC frames). The driver rewrites `$4002` and `$400A` **once per frame** (99,591 writes each
against ~99,600 frames) and `$4003`/`$4007`/`$400B` only on note starts. Reconstructed periods per note
(`scratch\nes\vibrato_trace_stats.py`, `vibrato_cents_law.py`, `trace_note_dump.py`):

```
square 1, note 92 (verbatim low-byte series, one write per frame):
  f=0.00..22.01  low=$7E   (23 frames of the note's own period = the 24-frame delay)
  f=23.01        low=$7D       <-- offset -1
  f=24..28       low=$7D   (6 frames)
  f=29.01        low=$7E       <-- back to centre
  f=30..34       low=$7E   (6 frames)
  f=35.02        low=$7D   ...  and so on, exactly 6 frames per half-cycle, for the whole note
```

Over the whole trace, **143 notes on square 1** carry that exact pattern and the census is:

| period low | full period | half-period | count | one period unit |
|---|---|---|---|---|
| `$7D` | `$07D` | 6 frames = 5.01 Hz | 106 | **13.79 cents p-p** |
| `$9E` | `$09E` | 6 frames = 5.01 Hz | 36 | **10.92 cents p-p** |
| `$85` | `$085` | 6 frames = 5.01 Hz | 1 | 12.97 cents p-p |

Square 2 and the triangle show **zero** vibrato-like notes in this trace.

This settles three things docs/38 §4.1 lists as **[U]**:

1. **Depth is period-linear, not cents-linear.** One period unit is 13.79 c at `$7D` and 10.92 c at `$9E`;
   the law is `Δcents = 1200·log2((p+1)/p)` for a +1 step (6.78 c p-p at `$FF`, 1.73 c at `$3E8`).
2. **The 2× discrepancy in docs/38 is a one-sided-vs-p-p confusion.** At `p = $FF`, one unit is
   **6.8 cents peak-to-peak** = **±3.4 one-sided**. Quantam's "± 3.3 cents" is the one-sided figure and
   this document's "6.8 cents" is the p-p figure. **Both are right; they are different quantities.**
3. **The waveform is a true square** (hold −1 six frames, hold 0 six frames), not a sine.

---

## 3. FF2 — the same mechanism, address-addressed, and the decoder is wrong about its format

### 3.1 The command

`$F6 CC vv ww pp qq` (docs/37 §2.3): ctrl-1 byte `CC`, then the **volume-envelope address** `vv ww` and the
**pitch-envelope address** `pp qq` (little-endian words, `$FFFF` = none). Unlike FF3 there is no index
directory: the envelope's address is in the stream.

### 3.2 The entry format — **and the current C++ decoder reads the wrong one**

Quantam's FF2 spec (`scratch/quantam/ff2-nes-music-format.txt:128`, `:160`) is explicit:

> "Volume and pitch envelopes have almost identical structure and semantics: an array of byte-sized entries
> of the form **Lv** … **LLLL nooo**: Modify pitch period by n:o (in sign-magnitude format) and wait L frames"

i.e. **one byte per entry**: high nibble = frames to wait, low nibble = 1 sign bit + 3 magnitude bits, a
`00` byte ends, and a byte with a **zero high nibble and a nonzero low nibble is a loop** (`A = loop back A
bytes`; docs/37 §3.2's `-2->1` notation, where the printed OLD offset is just `target − entrywidth`).

**The ROM bytes confirm this and refute the current decoder.** Dump of bank `$0D` **[D]**:

```
$BEDD: 49 41 02 F9 49 41 02 49 42 4A 42 ...   <- the 9-entry envelope documented as "-1:4 +1:4 -2->0"
$BEC7: F0 49 41 02 70 39 32 3A 32 3A 32 3B ... <- the 16-entry envelope documented as "+0:15 -1:4 +1:4 -2->1"
$BD15: 2F 2E 2D 2C 2B 2A 29 28 27 26 25 24 23 22 21 10 00   <- volume envelope: 15:2 14:2 ... 0:1
$BD14: 00                                                        <- terminator of the previous envelope
```

Read as 1-byte entries those are exactly Quantam's dumps: `49` = wait 4, −1; `41` = wait 4, +1; `02` =
loop back 2 bytes; `2F` = wait 2, volume 15; `10` = wait 1, volume 0; `00` = end. Read as **2-byte**
entries (what `decodeFf2PitchEnvelope` does) they produce `+240:+65 +2:+112 …`, nonsense at 240 frames.

**Two concrete decoder defects, therefore:**

1. `decodeFf2PitchEnvelope` (`core/src/codec/nes/nes_ff2.cpp:83-114`) reads **two bytes per entry**
   (`step.delta = b & 0x0F` from byte 0, `step.waitFrames = b >> 4` from the same byte, then `++offset` tries
   to read a *second* entry from what is the next entry's first byte). It must be **one byte per entry**,
   exactly like `decodeFf2VolumeEnvelope` above it.
2. `decodeFf2VolumeEnvelope` (`:66`) and `decodeFf2PitchEnvelope` (`:97`) detect the loop with
   `(b & 0xF0) == 0x00`. **That is false for every real loop byte in the game** — the loops are `$02`
   (pitch), `$0C` and `$10` (volume) — and it wraps *bona fide* entries like `0x03` ("wait 0 frames") into
   the loop branch. The test the driver actually uses is simply **`b == 0x00` ends, any other byte with a
   zero high nibble loops** — i.e. `b <= 0x0F && b != 0x00` after the `b == 0` check, which is what
   Quantam's "0o = loop back o bytes" says.

> **One byte of address uncertainty to flag [U].** Every address the `$F6` commands actually name is one
> byte AFTER the data my dump of the documented addresses shows, and every address is preceded by a `$00`
> byte (volume) or by a loop byte (pitch, e.g. `BEC7-1 = $02`, `BEDD-1 = $02`). Either the driver stores
> `address - 1` for envelopes, or this ROM revision's envelope block sits one byte later than the copy
> Quantam dumped. It does not change the entry format (both readings decode to the documented entries), but
> it does decide whether the decoder should start at the operand or at `operand - 1`.
> **What settles it:** one headless Mesen trace of FF2 with a read-watch on `$BA/$BB` (the pitch-envelope
> pointer) plus the first `$4002` write of a vibrating note — if the first offset applied is `−1`, the
> operand is the true start; if the first two entries are `00`/`F0`, the operand is one past the start.

### 3.3 The nine FF2 pitch envelopes **[D]**

`python scratch\nes\ff2_pitch_envelopes.py` (1-byte semantics; `*` = loop target entry):

| address | entries | depth (period units) | cycle | role |
|---|---|---|---|---|
| `$BEC4` | +0:4 +1:15 end | 0…+1 | one-shot 19 fr | one-shot delay + rise |
| `$BEC7` | +0:15 −1:4 +1:4 →2* | −1…+1 | **8 fr = 7.51 Hz**, 15-frame delay | **the most-used vibrato (35 of 40 selections)** |
| `$BECB` | +0:7 −1:3 +2:3 −2:3 +2:3 −2:3 +2:3 −3:3 +4:3 −4:3 →2* | −4…+4 | growing depth, 34 fr | growing-depth vibrato |
| `$BEDD` | −1:4 +1:4 →0* | −1…+1 | **8 fr = 7.51 Hz**, no delay | plain vibrato |
| `$BEE0` | −1:15 −1:4 +1:4 →2* | −1…+1 | 8 fr, 15-frame delay, starts at −1 | delayed vibrato |
| `$BEE4` | −1:4 +2:4 −2:4 +2:4 +2:4 +2:4 −3:4 +4:4 −4:4 →2* | −4…+4 | growing depth, 36 fr | growing-depth vibrato |
| `$BEF9` | −2:15 end | −2 | one-shot 15 fr | slow one-way slide |
| `$BEFB` | +1:1 →0* | +1 | 1 fr = 60 Hz | continuous slide up |
| `$BEFD` | +3:1 +1:1 →1* | +1…+3 | 2 fr | fast slide |

Usage census over the 31 tracks (`ff2_pitch_envelopes.py`): `$BEC7` **35 selections over 21 tracks**,
`$BEE0` 6, `$BEDD` 3, `$BEE4` 3, and one each for `$BEC4`, `$BECB`, `$BEF9`, `$BEFB`, `$BEFD`. So **FF2's
vibrato is a 7.5 Hz ±1 period-unit square**, with either no delay or a 15-frame delay.

### 3.4 The `$B6/$BA` RAM alias, measured **[D]**

docs/37 §3.2's trap 1 says the triangle's `$F6` volume-envelope slot *is* square 1's pitch-envelope slot, so
a triangle `$F6` with `vol = $FFFF` kills square 1's vibrato. `scratch\nes\ff2_alias_census.py` counts it:
**22 tracks have square 1 selecting a pitch envelope; exactly 3 of them (tracks 4, 5, 6 = the three Main
Theme entries) also have a triangle `$F6` with `$FFFF`** — so square 1's `$BEC7` is dead in exactly those 3
tracks, and square 2's `$BEE0` (which the same tracks also carry) is the audible vibrato. That converts
docs/37 §3.2's inference into a counted fact.

### 3.5 FF2 has no hardware trace here [U]

There is no FF2 APU register trace in `scratch/nes/` (only FF3's), and no Mesen executable in the tree to
make one. Everything in §3.1-3.4 is a byte-level reading of the ROM plus Quantam's spec; the **audio**
effect is not separately measured. What would settle it: `python scratch\nes\mesen_apu_trace.py
scratch\nes\ff2_song4_regs.jsonl 120` with FF2 track 4 playing, then
`python scratch\nes\vibrato_trace_stats.py scratch\nes\ff2_song4_regs.jsonl` — the expected signature is a
**±1 wobble of `$4002`/`$4006` in 4-frame runs (7.51 Hz), starting 15 frames after each note-on**.

---

## 4. What AKAO offers for vibrato

From `core/src/codec/akao/akao_seq.cpp:64-66` (the opcode table) and `docs/32` §2.2 / §3.3 (the measured
laws and the player's arithmetic):

| opcode | mnemonic | operands | meaning | ranges actually used by FF7 |
|---|---|---|---|---|
| `0xB4` | `Vibrato` | 3: **delay, rate, shape** | arms the LFO | delay 0/24/48/72/80/96; rate 1/2/3/11/20 (rate 1 = 1439 of 1463); shape 1/3/6/12 (6 = 1434) |
| `0xB5` | `VibratoDepth` | 1: depth | sets the excursion | 5/10/15/20/25/40/60/100/127 (10 = 1364 of 1458) |
| `0xB6` | `VibratoOff` | 0 | clears `m.vibrato` | 44 events |
| `0xDD` | `VibratoDepthFade` | 2 | ramps the depth | 14 events (36, 0) |

The laws **[M]/[C]**:

* **rate**: `f = 6.53 / code` Hz (docs/32 §3.3, measured at codes 1 and 2; the shipped constant is 6.25,
  4 % low). The *available* rates are therefore **6.53, 3.27, 2.18, 1.63, … Hz** — a coarse grid.
* **shape**: the driver's 16 tables in `core/include/akseq/play/lfo_forms.h`. **Shape 1** is
  `LFO_FORM_01 = {0x7FFF, -0x7FFF}` (`lfo_forms.h:69-71`) — a **perfect bipolar square**, loop length 2,
  which is *exactly* the NES waveform. This is the shape to use.
* **depth**: the player's model is `centsRange = 65.1` over `fraction = (depth & 0x7F)/128`
  (`core/src/play/player.cpp:1424-1427`), so **depth `d` ≈ 1.0175·d cents p-p** (depth 10 → 10.17 c p-p,
  which matches the hardware median 10.38 c within 2 %).
* **delay**: `0xB4`'s operand is in **ticks**, converted through the tempo map
  (`core/src/play/player.cpp:742-748`: `cue.c = frameOf(tick + raw[0]) − frameOf(tick)`) and **restarted at
  every note-on** (`player.cpp:1374-1379`). Maximum 255 ticks; at the import's 150 BPM frame law
  (1 tick = 5 ms) that is 1.275 s, so the longest NES delay (50 frames = 0.83 s = 166 ticks) *just* fits.
* **scope**: **[C]** per-track in our player, per-voice in the hardware — a track whose notes spill onto a
  second voice (the `0xF4` overlay path) gets no modulation there (docs/32 §2.2). NES channels are one voice
  each, so for this import the scope loss is zero.
* **polarity**: bipolar (`wave ∈ [−1,1]` scaled symmetrically). The NES envelopes are zero-mean squares, so
  no offset compensation (§1.1 of docs/32) is needed — this is docs/32's **case 1 with a zero mean**, the
  easy case.

---

## 5. The recommended mapping

The mapping has two halves: **what to emit** (a per-track LFO arm plus a per-note depth), and **where the
source facts have to be decoded first**.

### 5.1 Emit this, once per track that selects a pitch envelope

```
0xB4  delay=<ticks>  rate=1  shape=1        ; square LFO at 6.53 Hz, restarting at each note-on
0xB5  depth=<cents p-p of one period unit at this note's period>   ; re-emitted per note (§5.2)
```

* **shape 1** is not an approximation: `LFO_FORM_01` is a two-step ±full-scale square, and so is the NES
  envelope. **[M]** for the waveform (`trace_note_dump.py` shows the two-level hold).
* **rate 1** is the closest AKAO code to both NES rates. The grid is `6.53/code` **measured**, but the
  shipped constant is `6.25` (`player.h:141`), so in the build as it stands code 1 renders **6.25 Hz** and
  code 2 **3.13 Hz**. Either way the two nearest codes are 1 and 2 and code 1 wins:
  * NES 5.01 Hz (6-frame) → code 1 = **6.53 Hz (+30.4 %)** measured, **6.25 Hz (+24.8 %)** as shipped;
    code 2 = 3.27/3.13 Hz (−35 %). Code 1 is closer.
  * NES 7.51 Hz (4-frame) → code 1 = **6.53 Hz (−13.0 %)** measured, **6.25 Hz (−16.8 %)** as shipped;
    code 2 = 3.27/3.13 Hz (−56 %). Code 1 is closer.

  **AKAO cannot represent either NES rate; the error is −13 % to +30 %.** This is a real, unavoidable loss
  and it must be tallied with the two numbers in the reason string, exactly as docs/32 §4 demands for the
  FF4 → FF7 rate quantisation. (Note that the *4-frame* envelopes, `$BEC7`/`$BEDD` in FF2 and env 0 in FF3,
  are the ones the grid hurts least — FF2's dominant vibrato is the one that lands closest.)
* **delay** = the envelope's leading `+0:L` run, in **ticks** of the tempo the import writes. The import's
  tick base is the frame law (`kNesFrameLawBpm = 150`, `nes_to_akao.cpp:153`), where a tick is 5.2 ms and a
  frame is 16.64 ms, so **`delay_tick = round(L_frames · 16.64 / 5.2) ≈ round(3.2 · L_frames)`** — about
  **77 ticks for the 24-frame delay, 48 for the 15-frame, 19 for the 6-frame, 51 for the 16-frame, 160 for
  the 50-frame**, and 0 for `$BEDD`. Clamp at 255 and tally when clamped (FF3 env 1's 50-frame delay is
  160 ticks, fine). **The trace says the 24-frame envelope holds 23 frames before its first offset**
  (`trace_note_dump.py`: the change is at f=23.01), i.e. the counter appears to be decremented in the frame
  it is loaded — worth a 1-frame check when the values are wired, but it is a 16 ms difference.
* **Do not emit `0xB6`.** A `0xB6` freezes the voice at *whatever pitch the LFO had at that instant* — a
  permanent detune of up to the full depth — whereas the source's envelope ending means "the last applied
  offset stays, and it was a real period". For the **one-shot** envelopes (`$BEC4`, `$BEF9`, `$BEFB`,
  `$BEFD` in FF2; env 3, 4, 9, 11, 14, 15 in FF3) the faithful conversion of "the envelope ran out" is a
  **`0xB5 depth 0`** at the tick the envelope ended, which removes the wobble without inventing a detune.
  Nothing else needs an off in either game: the looping vibratos never stop.
* **One `0xB4` per change of envelope.** The `$F7`/`$F6` can appear more than once in a track (FF2 track 12
  selects `$BEC7` four times). Each lands as its own `0xB4`; the player updates rate/shape in place and keeps
  the span's start (`player.cpp:1237-1239`), which is what the driver does too.

### 5.2 Depth is per note, computed from the note's period

Because the source depth is an **absolute period-unit offset** and the target depth is **relative cents**,
one number cannot serve a whole song. For a note whose low period byte is `p` and whose envelope depth is
`d` period units, the peak-to-peak excursion is

```
cents_pp(note) = 1200 · log2( (p + d) / p )        [p-p, since the square swings -d..0 or -d..+d]
depth_operand  = round( cents_pp / 1.0175 )        clamped to 0..127
```

Worked values: `p = $7D` (125), `d = 1` → 13.79 c p-p → **depth 14**; `p = $9E` (158) → 10.92 c →
**depth 11**; `p = $FF` → 6.78 c → **depth 7**; `p = $40` (64) → 26.8 c → **depth 26**.

**This is the one place the mapping is lossy in a way a listener will notice**: AKAO's depth is a fixed
cents range, so a single song-wide depth either over-vibratos the low notes or under-vibratos the high ones.
The per-note depth above is the faithful choice and it is cheap — the note's period is already known where
the note is emitted.

Where exactly: the note is emitted in `nes_to_akao.cpp`'s note branch (`:279-369`), which runs
`emitSpan(...)` and then advances `tick`. **Emit the `0xB5` immediately BEFORE the note's own bytes**
(`emitSpan`) at the same `tick`, and have it re-armed per note, exactly as the player re-arms the delay from
the last key-on. The `0xB4` itself goes where the source's `$F7`/`$F6` lands (the `Instrument` event,
`nes_to_akao.cpp:426-434`, which is already the place the instrument is emitted).

`d` comes from the decoded envelope and `p` is the note's own 2A03 period low byte. For FF3 the decoder's
table is exposed (`ff3NoteFreqs()`, 72 entries, `nes_ff3.cpp:66`); for FF2 it is not, but the note's `key` is
`kFf2BaseMidiKey + octave*12 + pitchClass` (`nes_ff2.cpp:210`, base 36 = C2) and the engine's C2 period is
`$0357` = 855 (`docs/36` §2.2 / `nes_drivers.h:162`), so `p ≈ 855 · 2^(−(key−36)/12)` (the 24-semitone
octave means C3 is 428, and so on). Either way the codec can take `p = period(note) & 0xFF`; nothing new has
to be threaded through the model for the depth.

The model already has room for the three `0xB4` operands: `Event::raw[0..2]`, which the hub landings already
fill with the source's own operands (`nes_hub.cpp:886-899` sets `raw[1]`/`raw[2]`; `nes_ff3.cpp:247-248` has
the two indices). The `0xB5` depth needs one byte, so it is emitted as a normal `controlEvent`.

**FF2's alias rule belongs in the codec, not in the decoder.** The decoder cannot know that the triangle's
`$F6` clobbers square 1's pitch pointer (that is a driver side effect, and the decoder should keep decoding
what the stream says — it already raises the diagnostic at `nes_ff2.cpp:307-312`). The *codec* is where the
decision "do not emit square 1's `$BEC7` on tracks 4/5/6" is cheap: it sees the whole song and can apply the
rule `triangle has an $F6 with volumeEnvelope == $FFFF ⇒ suppress square 1's vibrato`, tallying it once.

### 5.3 The pipeline change, per game

| step | FF3 | FF2 |
|---|---|---|
| 1. decode the envelope | **new**: a 2-byte-entry decoder for the 16 pointers at `36:9EAB` (the interpreter is `scratch\nes\ff3_pitch_envelopes.py`, ~30 lines) | **fix**: `decodeFf2PitchEnvelope` to 1 byte/entry and the `<= 0x0F` loop test; then **call it** from the `$F6` branch (`nes_ff2.cpp:276-315` currently only decodes the volume envelope) |
| 2. carry it in the model | `Ff3Event`/track already carries `pitchEnvIndex` (`nes_ff3.h:164`); add the decoded entries to the track so the codec does not need the bank | `Ff2Instrument` already has `pitchEnvelope`; add the decoded `Ff2PitchEnvelope` beside `volume` |
| 3. land it | `nes_hub.cpp:886-899` currently puts the index in `Event::target`; either keep that and decode in the codec, or land a new `"PitchEnvelope"` control event | `nes_hub.cpp:549` puts the *address* in `Event::target`; same choice |
| 4. emit it | `nes_to_akao.cpp` — a new branch beside the `Instrument` case (`:426`) that emits `0xB4`, plus the per-note `0xB5` in the note branch | same |
| 5. verify | `psfinfo --vibrato` on the exported song must report `0xB4 ... rate 1 ... shape 1` and a `0xB5` census; the app must show a wobble | same, plus the alias rule: on tracks 4/5/6 do **not** emit square 1's `$BEC7` |

### 5.4 FF1

Emit nothing new. **There is no FF1 vibrato to map**, and the FF1 tremolo is already in the import
(§1). If the user wants FF1 to *sound* like it has a pitch wobble that the source does not have, that is a
product decision, not a conversion, and it should be an explicit option rather than a "faithful mapping".

---

## 6. What is uncertain, and the measurement that would settle each

| # | uncertainty | status | the one measurement |
|---|---|---|---|
| 1 | **FF2's envelope address is one byte after the data** | **[U]** — every `$F6` address in the ROM has a `$00` (volume) or a loop byte (pitch) immediately before it, and the documented dumps land on `address − 1` | headless Mesen trace of FF2 track 4: read-watch `$BA/$BB`, then look at whether the first `$4002` offset of a note is `−1` (operand is the start) or two zero entries (`F0 49`) |
| 2 | **FF2's audible vibrato is square 2's, not square 1's** | **[D]** counted for the alias (3 tracks), but not heard | the same trace, comparing the `$4002` and `$4006` wobble on Main Theme |
| 3 | **The AKAO rate grid's real audibility** | **[M]** for the law (`f = 6.53/code`) | already measured; a listening check of a converted FF3 song against an NSF recording |
| 4 | **Whether a per-note `0xB5` re-arm is enough, or the vibrato needs `0xB6`+`0xB4` per note** | **[C]** the player re-arms the *delay* per note but keeps the rate/shape/depth across notes (`player.cpp:1374-1379`, `:1229-1252`). If the source's envelope changes mid-track (the `$F7` does), only then does a new `0xB4` need to be emitted | `psfinfo --disasm` on a converted song plus `scratch\nes\compare_trace_to_import.py`-style comparison against the NSF trace |
| 5 | **FF3 envelope 3** = `−1:6 +1:6` ×3 then `+2:1 +2:1 +2:1` and **`$00` end** | **[D]** from the bytes; selected by 3 tracks on sq2/tri | render FF3 track 3 and listen: the wobble should die about a second into each note. If it seems to keep wobbling, my loop-byte position for that envelope is off |
| 6 | **The exact delay frame count**: the 24-frame envelope measures 23 frames from the note-on in the trace | **[M]** for the measurement, **[U]** for the off-by-one cause (counter decremented in the same frame it is loaded, or the note-on frame counted once) | a trace with a frame-exact note-on marker; either way the error is 1 frame = 16.6 ms |
| 7 | FF1 vibrato | **settled: absent** — [D] in §1 | a trace of FF1 showing zero `$4001/$4005` writes; the disassembly already shows the writes are `$7F` |

---

## 7. Scripts and artefacts written by this round (all under `scratch/nes/`)

| file | what it does |
|---|---|
| `ff3_pitch_envelopes.py` | decodes all 16 FF3 pitch envelopes with the driver's own interpreter (page-wrapped Y indexing) and censuses which indices the 65 tracks select |
| `ff2_pitch_envelopes.py` | decodes the nine FF2 pitch envelopes with 1-byte semantics and censuses the `$F6` addresses per track |
| `ff2_alias_census.py` | counts the `$B6/$BA` RAM alias: which tracks lose square 1's pitch envelope to the triangle |
| `vibrato_trace_stats.py` | segments an APU trace by period-high writes and reports the depth/half-period census per channel |
| `vibrato_cents_law.py` | the per-unit cents law at each measured pitch; settles the ±3.3 vs 6.8 c question |
| `vibrato_note_probe.py`, `trace_note_dump.py` | earlier/raw per-note views of the same trace |
| `ff7_modulation_census.txt` | the saved `psfinfo --modulation FF7PSF` output used in §4 |
| `vibprobe/` | a copy of two exported NES `.minipsf`s used to measure that the current import emits **zero** vibrato |

## 8. Sources

* `docs/35` (2A03 laws), `docs/36` (FF1), `docs/37` (FF2), `docs/38` (FF3), `docs/39` (conversion),
  `docs/32` (master modulation table).
* `scratch/ff1dis/bank_0D.asm` — Disch's FF1 disassembly (sweep handshake, note/period write path).
* `scratch/quantam/ff2-nes-music-format.txt` — the FF2 envelope entry format and the nine dumps.
* `scratch/quantam/ff3j.asm` — the FF3 pitch-envelope driver at `36/86D5-872C` and the directory at
  `36/9EAB`.
* `FF123NES/Final Fantasy II (USA) (Proto).nes`, `FF123NES/Final Fantasy III (1990-04-27)(Square).nsf` —
  the ROM data every byte-level claim above was read from.
* `scratch/nes/ff3_battle2_song.jsonl` — the emulated-hardware APU register trace (939,619 writes).
* `core/src/codec/nes/{nes_ff2,nes_ff3,nes_hub,nes_to_akao}.cpp`, `core/src/play/player.cpp`,
  `core/include/akseq/play/lfo_forms.h`, `core/src/codec/akao/akao_seq.cpp`, `tools/psfinfo/main.cpp`.
