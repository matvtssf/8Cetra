# FF6 (AKAO SNES V4) — effects specification

**Status: research round 1. Documentation only; nothing in this document has been implemented.**

This is the companion to [49-ff6-snes-akao-reference.md](49-ff6-snes-akao-reference.md), which establishes
the driver's layout, command set and tables. This document is the one that answers the user's question:
**every effect the FF6 driver supports, with its handler, its operands, the arithmetic that turns those
operands into a change in pitch, volume or routing, and the physical unit the result is in.**

| document | why it is referenced here |
|---|---|
| [49-ff6-snes-akao-reference.md](49-ff6-snes-akao-reference.md) | FF6's layout, mapping, command set, tables. Prerequisite. |
| [44-ff5-snes-akao-reference.md](44-ff5-snes-akao-reference.md) | FF5 (V3) — what the driver could do *before* FF6. |
| [24-ff4-snes-akao-reference.md](24-ff4-snes-akao-reference.md) | FF4 (V1). |
| [32-master-modulation-table.md](32-master-modulation-table.md) | The 17-field cross-system modulator schema every effect below is expressed in. |
| [43-nes-vibrato-specification.md](43-nes-vibrato-specification.md) | The NES vibrato rows, for the FF1/2/3 end of the mapping. |
| [10-akao-driver.md](10-akao-driver.md) | The PSX (FF7) driver, the other end of the mapping. |
| [45-snes-ff4-gain-envelopes.md](45-snes-ff4-gain-envelopes.md) | Why FF4 has a GAIN envelope and FF6 does not. |

**Evidence tags.** `[V]` verified against the ROM, the snapshot, or a live measurement; `[C]` community
claim or reference-implementation claim; `[?]` open; `[M]` measured live through Mesen 2; `[D]` read from
the driver's own code.

**Every handler address in this document is an ARAM address in the driver's image**, which is byte-identical
to ROM `address + 0x050510` over `$0200`–`$19B6` (docs/49 §2.1). The disassembly below is taken from a live
snapshot's ARAM, because that image is addressed from 0 and therefore cannot suffer the branch-target
address-space error a ROM-offset disassembly is prone to.

---

## 1. The effect model in one page

**FF6 keeps one state block per effect, per voice, and updates them on two different clocks.** Getting this
split right is the difference between a working modulator and a modulator that runs at the wrong speed.

| | note-on clock (once per note) | tick clock (`$0403`, once per tick while `$F600+x` != 0) |
|---|---|---|
| what runs | the handler for each `$C4`–`$FF` command, then the key-on gate | `call !$1302` (vibrato / pan LFO), `call !$13B6` (tremolo), the pitch slide at `$04E3` |

**[D] The per-tick dispatcher is at ARAM `$042E`–`$0440`:**

```
042E  f5 51 01    mov a !$0151+x      ; vibrato/pan-LFO slot: nonzero = effect active
0431  f0 05       beq $0438
0433  c4 a2       mov dp,a $a2
0435  3f 02 13    call !$1302         ; <-- vibrato / pan LFO step
0438  f5 70 01    mov a !$0170+x      ; tremolo slot
043B  f0 07       beq $0444
043D  c4 a2       mov dp,a $a2
043F  3f b6 13    call !$13b6         ; <-- tremolo step
```

**[D] Each effect owns a contiguous block of the `$F6xx`–`$F9xx` state page, at a fixed stride of `$20`
per effect per voice.** Read from the handlers:

| effect | state base | delay | rate/speed | depth | control bits | phase/accumulator | output |
|---|---|---|---|---|---|---|---|
| Vibrato `$C9` | `$F6C0+x` | `$0110+x` | `$F6C0+x` | `$F6C1+x` | `$0151+x`, bits `$70` | `$F7C0+x`/`$F7C1+x` | `$F8C0+x`/`$F8C1+x` |
| Tremolo `$CB` | `$F6E0+x` | `$0130+x` | `$F6E0+x` | `$F6E1+x` | `$0170+x`, bits `$70` | `$F800+x`/`$F801+x` | `$F860+x`/`$F861+x` |
| Pan LFO `$CD` | `$F700+x` | `$0190+x` | `$F700+x` | `$F701+x` | `$0171+x` | `$F880+x`/`$F881+x` | — |
| Pitch slide `$C8` | `$F720+x` | — | — | `$F720+x` | `$F760+x` addend | `$F761+x` accumulator | — |

> **The stride is real and it is a trap.** `$F6C0`, `$F6E0`, `$F700` are `$20` apart, and `$F7C0`,
> `$F800`, `$F880` likewise. A reader who "finds the vibrato state" at one address and assumes the others
> follow a different stride will read another effect's field.

---

## 2. Vibrato (`$C9` / `$CA`)

**Operands: `delay`, `rate`, `depth` — in that order.** `[V]` from the length table (3) and `[D]` from the
handler.

**[D] Handler, ARAM `$12E3`:**

```
12E3  d5 10 01    mov abs+x,a $10 $01   ; operand 1 = DELAY  -> $0110+x
12E6  3f c9 05    call !$05c9           ; fetch operand 2
12E9  d5 c0 f6    mov abs+x,a $c0 $f6   ; RATE -> $F6C0+x
12EC  c4 98       mov dp,a $98
12EE  3f c9 05    call !$05c9           ; fetch operand 3
12F1  d5 51 01    mov abs+x,a $51 $01   ; DEPTH-ish -> $0151+x (the control byte)
12F4  3f 3c 13    call !$133c           ; <-- THE RATE LAW (see §2.1)
12F7  f8 a3       mov x $a3
12F9  ba 98       movw ya $98
12FB  d5 c0 f7    mov abs+x,a $c0 $f7   ; increment low  -> $F7C0+x
12FE  dd          mov a,y
12FF  d5 c1 f7    mov abs+x,a $c1 $f7   ; increment high -> $F7C1+x
1302  e8 00       mov a,#$00           ; (the per-tick step begins here too)
1304  d5 c0 f8    mov abs+x,a $c0 $f8   ; clear the vibrato output
...
1325  f5 10 01    mov a !$0110+x        ; the delay value
1328  d5 11 01    mov abs+x,a $11 $01   ; -> the delay countdown
132B  3f 66 13    call !$1366           ; <-- THE DEPTH LAW (see §2.2)
132E  d5 90 01    mov abs+x,a $90 $01   ; control bits -> $0190+x
1331  e4 98       mov a $98
1333  d5 e0 f7    mov abs+x,a $e0 $f7   ; pitch delta low  -> $F7E0+x
1336  e4 99       mov a $99
1338  d5 e1 f7    mov abs+x,a $e1 $f7   ; pitch delta high -> $F7E1+x
```

VibratoOff (`$CA`, ARAM `$138C`) kills the effect by zeroing the control byte and the two output words:

```
138C  d5 51 01    mov abs+x,a $51 $01   ; $0151+x := 0  -> the per-tick dispatcher stops calling
138F  d5 c0 f8    mov abs+x,a $c0 $f8
1392  d5 c1 f8    mov abs+x,a $c1 $f8
1395  6f          ret
```

### 2.1 The rate law, derived from the driver

**[D] ARAM `$133C`** turns the `rate` operand into a 16-bit phase increment:

```
133C  28 3f       and a,#$3f        ; 6-bit rate, 0..63
133E  bc          inc a             ; a := rate + 1        (never 0)
133F  8d 00       mov y,#$00
1341  cb 99       mov dp,y $99
1343  f8 98       mov x $98         ; X := depth operand
1345  f0 06       beq $134d
1347  9e          div ya,x          ; YA := 256 / depth
1348  c4 99       mov dp,a $99
134A  e8 00       mov a,#$00
134C  9e          div ya,x          ; (remainder folded in)
134D  c4 98       mov dp,a $98
134F  4b 99       lsr $99           ; >> 2, i.e. the whole word is divided by 4
1351  6b 98       ror $98
1353  4b 99       lsr $99
1355  6b 98       ror $98
```

So the increment is `((rate + 1) << 16) / (depth + 1) / 4` = `((rate + 1) << 14) / (depth + 1)`, with
**`depth = 0` treated as `depth = 1`** (the `beq` skips the division).

**[D] The phase accumulator at ARAM `$1366`** adds the increment every tick and wraps at 16 bits:

```
1371  78 80 a2    cmp $80,#$a2      ; the voice index bounds check
1374  90 0d       bcc $1383
1376  78 c0 a2    cmp $c0,#$a2
1379  b0 08       bcs $1383
137B  58 ff 98    eor $ff,#$98      ; : the 16-bit accumulator
137E  58 ff 99    eor $ff,#$99      ; :
1381  3a 98       incw $98
```

Combining the two, **with the increment written as a 16-bit word and the phase wrapping at `2^16`:**

```
period_ticks = 65536 / (((rate + 1) << 14) / (depth + 1))
```

**[D] And in the common case `depth = 255`** — which is what the handlers pass, because the depth operand
reaches `$133C` as the divisor — the expression collapses to the clean, usable law:

```
period_ticks = 4 x (rate + 1)                       (depth = 255)
f_LFO        = 8000 / (256 - $27) / (4 x (rate + 1))
             = 36.8664 / (4 x (rate + 1))  Hz
             = 9.2166 / (rate + 1)         Hz
```

| `rate` | LFO period | LFO frequency |
|---|---|---|
| 0 | 4 ticks (108.5 ms) | **9.22 Hz** |
| 1 | 8 ticks (217 ms) | 4.61 Hz |
| 3 | 16 ticks (434 ms) | 2.30 Hz |
| 7 | 32 ticks (868 ms) | 1.15 Hz |
| 15 | 64 ticks (1.74 s) | 0.58 Hz |
| 31 | 128 ticks (3.47 s) | 0.29 Hz |
| 63 | 256 ticks (6.94 s) | 0.14 Hz |

**[?] The `9.2166 / (rate + 1)` form is derived from the code and is NOT yet confirmed against a live
measurement.** It assumes the phase step runs once per tick and that the tick rate is
`8000 / (256 - $27) = 36.8664 Hz` (docs/49 §6). Both assumptions are individually supported, but the
combined law has not been checked against a captured pitch trace. **This is the single most valuable
measurement the Mesen rig could make next**, and it is listed in §11.

> **A refuted first draft, recorded because the reasoning was convincing.** The first reading of `$133C`
> took `256 / (rate + 1)` as the whole law, giving `f = 36.87 x (rate + 1) / 256` — i.e. rate 0 = 0.14 Hz
> and rate 15 = 2.3 Hz, a *slower* LFO for a *larger* rate. That is backwards, and it is backwards because
> the division is by `depth`, not by `rate`: the `mov x,$98` at `$1343` is the operand register, and `$98`
> holds the depth. **Reading which register is the divisor is the whole game here.**

### 2.2 The depth law

**[D] ARAM `$1366`** computes the pitch delta from the depth. The two shifts at `$1369`–`$136F` halve the
increment word twice (so the delta and the rate are coupled), and the result is OR'd with `#$07`:

```
1366  0d          push psw
1367  f0 08       beq $1371
1369  4b 99       lsr $99
136B  6b 98       ror $98
136D  4b 99       lsr $99
136F  6b 98       ror $98
...
1383  8e          pop psw
1384  f0 04       beq $138a
1386  dd          mov a,y
1387  08 07       or a,#$07
1389  8d dd       mov y,#$dd
138B  6f          ret
```

**[?] The exact cents-per-depth-unit conversion is not established.** The driver computes a 16-bit
"pitch delta" and stores it at `$F7E0+x`/`$F7E1+x`; how the pitch update consumes that word has not been
read to the end this round. **What is `[D]` is the coupling** — the depth operand reaches the rate law as
the divisor, so **depth and rate are not independent**: at a fixed `rate`, increasing `depth` *slows* the
LFO as well as reducing its excursion by an amount that has not been separated.

**[M] And the live trace shows the effect is real.** In *216 uh* every sounding voice's `PITCH` register
oscillates: voice 0 with 180 distinct values over 1,020 samples and **203 direction reversals**, voice 1
with 80 distinct values and 145 reversals, while voices 6 and 7 are `FLAT` at `4096` (unity). Per-voice
`PITCH` min/max and reversal counts are in `scratch/ff6/D/trace_216.jsonl.analysis.json`.

---

## 3. Tremolo (`$CB` / `$CC`)

**Operands: `delay`, `rate`, `depth`.** Identical structure to vibrato, on its own state block.

**[D] Handler, ARAM `$1396`:**

```
1396  d5 30 01    mov abs+x,a $30 $01   ; DELAY  -> $0130+x
1399  3f c9 05    call !$05c9
139C  d5 e0 f6    mov abs+x,a $e0 $f6   ; RATE   -> $F6E0+x
13A1  3f c9 05    call !$05c9
13A4  d5 70 01    mov abs+x,a $70 $01   ; control -> $0170+x
13A7  3f 3c 13    call !$133c           ; the SAME rate law as vibrato
13AA  f8 a3       mov x $a3
13AC  e4 98       mov a $98
13AE  d5 00 f8    mov abs+x,a $00 $f8   ; increment low  -> $F800+x
13B1  e4 99       mov a $99
13B3  d5 01 f8    mov abs+x,a $01 $f8   ; increment high -> $F801+x
13B6  ...
13D3  f5 30 01    mov a !$0130+x
13D6  d5 31 01    mov abs+x,a $31 $01   ; delay countdown
13D9  3f 66 13    call !$1366           ; the same depth/phase step as vibrato
...
13DF  e4 98       mov a $98
13E1  d5 20 f8    mov abs+x,a $20 $f8   ; tremolo output low  -> $F820+x
13E4  e4 99       mov a $99
13E6  d5 21 f8    mov abs+x,a $21 $f8   ; tremolo output high -> $F821+x
```

**So tremolo and vibrato share both arithmetic routines and differ only in which state block they read and
write.** The rate law of §2.1 applies unchanged. **The user's "tremolo (not sure)" is answered: yes, it
exists, with the same rate grid as vibrato.**

**[?] The unit of the tremolo depth is not established** — whether the 16-bit output at `$F820+x` is a
volume offset in the driver's own amplitude scale or something else. Same open item as §2.2.

---

## 4. The pan slide (`$CD` / `$CE`)

**Operands: `speed`, `targetPan`.** *(VGMTrans' FF6 map labels `$CD` "Pan LFO On" and `$CE` "Pan LFO
Off"; task-3's independent reading calls the same pair portamento. **The bytes say it is neither a
free-running LFO nor a pitch effect**: the handler mirrors a pan target about centre and divides the
distance by the speed, producing a pan step. It is a pan **slide**.)*

**[D] Handler, ARAM `$13F4`:**

```
13F4  60          clrc
13F5  bc          inc a               ; a := speed + 1
13F6  f0 08       beq $1400           ; speed == $FF -> a special case
13F8  28 fe       and a,#$fe          ; clear bit 0
13FA  d0 05       bne $1401           ; any other nonzero -> use it
13FC  e8 02       mov a,#$02          ; speed == 0 -> treat as 2
13FE  2f 01       bra $1401
1400  80          setc
1401  d5 00 f7    mov abs+x,a $00 $f7 ; -> $F700+x (the countdown, shared with the pitch slide slot)
1404  7c          ror a
1405  d5 01 f7    mov abs+x,a $01 $f7 ; -> $F701+x
1408  fd          mov y,a
1409  3f c9 05    call !$05c9          ; fetch the TARGET PAN operand
140C  1c          asl a
140D  e4 a2       mov a $a2
140F  28 7f       and a,#$7f           ; the current pan value
1411  90 02       bcc $1415
1413  48 7f       eor a,#$7f           ; MIRROR the pan about centre
1415  c4 98       mov dp,a $98
1417  dd          mov a,y
1418  10 05       bpl $141F
141A  8f 00 99    mov $00,#$99
141D  2f 13       bra $1442
141F  5d          mov x,a
1420  8d 00       mov y,#$00
1422  e4 98       mov a $98
1424  9e          div ya,x
1425  c4 99       mov dp,a $99
1427  e8 00       mov a,#$00
1429  9e          div ya,x
142A  c4 98       mov dp,a $98
```

**Two details that matter for conversion.** `speed = 0` is not "off" — it is rewritten to `2`, and the
"off" command is `$CE PanSlideOff` (ARAM `$144A`), which zeroes `$0171+x` and the two output words. And
the pan arithmetic contains an explicit **mirror** (`eor a,#$7f` at `$1413`) so that the slide swings
symmetrically about the current pan rather than only toward one side.

**[?] Whether the pan slide runs to completion or reverses is not established.** Task-3 reports that the
per-tick slide ALU at `$F880`/`$F881`, stepped by `$F7A0`/`$F7A1` with the length counter at
`$F700`/`$F701`, **reverses the step on expiry** — a triangle sweep rather than a target-seeking ramp.
That is a `[C]` reading from its report and is not verified here; if true it changes the effect's
character entirely, and it is worth one live capture to settle.

---

## 5. Portamento / pitch slide (`$C8`)

**Operands: `length`, `semitones` (signed).** There is **no** `$C8`-style "off" command in V4 — the FF4/FF5
`PitchSlideOn`/`PitchSlideOff` pair was replaced by a single per-note command. `[V]`

**[D] Handler, ARAM `$1266`** — six bytes, and it stores both operands and returns:

```
1266  bc          inc a               ; length + 1
1267  d5 20 f7    mov abs+x,a $20 $f7 ; -> $F720+x  (the countdown length)
126A  3f c9 05    call !$05c9          ; fetch the SIGNED semitones
126D  d5 50 01    mov abs+x,a $50 $01 ; -> $0150+x  (the per-note slide amount)
1270  6f          ret
```

**[D] The consumer is on the note path at ARAM `$04E3`:**

```
04E3  f5 50 01    mov a !$0150+x      ; is a slide pending?
04E6  f0 6b       beq $0553
04E8  60          clrc
04E9  95 61 f7    adc a !$f761+x      ; += the running slide accumulator
04EC  d5 61 f7    mov abs+x,a $61 $f7 ; -> $F761+x   (the accumulator the pitch law adds)
04EF  3f 54 05    call !$0554          ; recompute the pitch (docs/49 §7)
```

and **the pitch law itself adds `$F761+x`** as the per-note tuning addend (docs/49 §7: `adc a !$f760+x`
plus the `$F761` high-byte path). So:

```
pitch_slid = pitchTable[semitone] x (1 + (tuningProgram + tuningNote + slideAccumulator) / 65536)
                                                                  ^^^^^^^^^^^^^^
```

**The portamento accumulates.** Each note on the track adds `$0150+x` into `$F761+x` and the pitch is then
computed from the accumulated value — so the slide is a **ramp across notes**, one semitone-valued step per
note, not a continuous glide within a note. `[D]` for the accumulation; `[?]` for whether `$F720+x` (the
length) gates anything on this path, since the read at `$04E3` tests `$0150+x` and not `$F720+x`.

> **This is the user's "Portamento — used a couple times in the song for bass slides in the 'what' song".**
> The mechanism matches the description exactly: a bass line where each successive note is a step in one
> direction, so the accumulated addend walks the pitch. **Whether `216 uh` actually contains `$C8` is
> checked from the ROM decode in §10.**

---

## 6. Slur (`$E4` / `$E5`) and legato (`$E6` / `$E7`)

**Both are 0-operand state commands. `[V]` The user's expectation is correct: FF6 has slur support, and it
has legato as well.**

**[D] The flags are per-voice bits in two banks**, selected by `X < $10` (i.e. the first eight voices) and
`X >= $10`:

| flag | bank 1 (`X < $10`) | bank 2 (`X >= $10`) |
|---|---|---|
| held note (tie) | `$0059` | `$005A` |
| **slur** | `$005B` | `$005C` |
| **slur one-shot gate** | `$005D` | `$005E` |
| **legato** | `$005F` | `$0060` |

**[D] `$E4 SlurOn`, ARAM `$15B4`** sets this half's slur flag, clears its one-shot gate, and clears legato
(the two flags are mutually exclusive):

```
15B4  e4 8f       mov a $8f
15B6  c8 10       cmp x,#$10
15B8  b0 0b       bcs $15c5
15BA  0e 5b 00    tset1 !$005b    ; SLUR := 1
15BD  4e 5d 00    tclr1 !$005d    ; gate := 0
15C0  4e 5f 00    tclr1 !$005f    ; LEGATO := 0
15C3  2f 09       bra $15ce
15C5  0e 5c 00    tset1 !$005c    ; bank 2 equivalents
15C8  4e 5e 00    tclr1 !$005e
15CB  4e 60 00    tclr1 !$0060
15CE  6f          ret
```

**[D] `$E6 LegatoOn`, ARAM `$15DE`** is the mirror image:

```
15DE  e4 8f       mov a $8f
15E0  c8 10       cmp x,#$10
15E2  b0 08       bcs $15ec
15E4  0e 5f 00    tset1 !$005f    ; LEGATO := 1
15E7  4e 5b 00    tclr1 !$005b    ; SLUR := 0
15EA  2f 06       bra $15f2
15EC  0e 60 00    tset1 !$0060
15EF  4e 5c 00    tclr1 !$005c
15F2  6f          ret
```

**[V] `$E5 SlurOff` and `$E7 LegatoOff` both point at ARAM `$0FD3`, which is a four-byte stub:**

```
0FD3  6f          ret
0FD4  c4 c0       mov dp,a $c0
0FD6  dd          mov a,y
```

**Both "off" commands are therefore no-ops in the command stream** — they do not clear the flags. What
clears them is the **note byte**, at ARAM `$04B0`–`$04BF`:

```
04B0  4e 5b 00    tclr1 !$005b      ; a NOTE byte clears SLUR
04B3  4e 5f 00    tclr1 !$005f      ; and clears LEGATO
04B6  4e 59 00    tclr1 !$0059      ; and clears the held-note bit
04B9  e4 5b       mov a $5b
04BB  04 5f       or a $5f
04BD  24 8f       and a $8f
04BF  0e 59 00    tset1 !$0059      ; but re-sets the held-note bit if slur or legato is on
```

**So a slur or legato lasts for exactly one note**, and the two "off" commands exist in the format but do
nothing on the paths this round read. That is a `[V]` observation about the handler table and the stub, and
it is a `[?]` about intent.

**[D] What slur and legato actually change — the key-on gate at ARAM `$0463`–`$048A`:**

```
0463  d0 34       bne $0499      ; the voice is already keyed -> take the slur/legato path
0465  e4 8f       mov a $8f
0467  24 5f       and a $5f      ; LEGATO?
0469  d0 22       bne $048d      ; yes -> $048D: set $22 (no key-on), but DO set $DB/$DC
046B  e4 8f       mov a $8f
046D  24 5b       and a $5b      ; SLUR?
046F  f0 1c       beq $048d      ; no slur -> $048D: set $22 (no key-on)
0471  24 5d       and a $5d      ; the slur one-shot gate
0473  d0 1b       bne $0490      ; already consumed -> $0490: full key-on
0475  09 8f 5d    or $8f,$5d     ; first slurred note: consume the gate
0478  2f 13       bra $048d
...
048D  09 8f 22    or $8f,$22     ; KEY-ON SUPPRESSED for this voice
0490  09 8f db    or $8f,$db     ; pitch update requested
0493  09 8f dc    or $8f,$dc     ; DSP/voice update requested
0496  3f 29 15    call !$1529     ; write the voice's SRCN + ADSR to the chip
```

| state at the note | key-on | what the note does |
|---|---|---|
| no slur, no legato | **yes** (via `$0499`, which sets `$0059`) | ordinary note |
| **legato on** | **no** (`$048D`) | takes the pitch; the envelope is not restarted |
| **slur on, first note** | **no** (`$048D`), gate `$5D` consumed | first slurred note |
| **slur on, gate already set** | **yes** (`$0490`) | a later note in the same slur re-keys |

**[D] And `!$1529` is the voice-write routine:**

```
1529  f5 01 f6    mov a !$f601+x     ; the current program
152C  fd          mov y,a
152D  7d          mov a,x
152E  9f          xcn a
152F  5c          lsr a
1530  08 04       or a,#$04          ; -> the DSP register address $x4 = SRCN
1532  c4 f2       mov dp,a $f2       ; port address
1534  cb f3       mov dp,y $f3       ; port value  = the program number
1536  2f 10       bra $1a58
```

**So "the program number IS the SRCN"** — `$DC ProgChange n` writes SRCN `n` directly. That matches
VGMTrans' model, where program `n` maps to sample `n`.

**[D] And the two gates are on two different events, which is the whole answer.** The note-off path has its
own gate at ARAM `$034C`:

```
0336  9b 25       dec $25+x        ; the note's tick counter
0338  d0 05       bne $033f
033a  3f d9 03    call !$03d9       ; the duration expired
...
034c  f6 59 00    mov a !$0059+y   ; the held-note latch
034f  24 8f       and a $8f
0351  d0 13       bne $0366        ; flagged -> SKIP the key-off
...
0363  09 8f 24    or $8f,$24       ; the key-off request
```

So:

| event | gate | reads | effect |
|---|---|---|---|
| **key-on** | `$0465`–`$048A` | slur `$5B`/`$5C`, legato `$5F`/`$60` | suppresses the key-on |
| **key-off** | `$034C`–`$0351` | held-note latch `$0059`/`$005A` | suppresses the key-off |

**`$0059`/`$005A` is set only by the tie class** (`$04AB`) and re-set by a note byte when slur or legato
is active. Therefore:

* **A tie (`$A8`–`$B5`) sounds for two durations** — its own and the next — because the key-off is skipped.
* **A slur suppresses the following note's key-on**, and **does not** hold the current note past its own
  duration. Nothing on the slur path reaches `$034C`.

**The converter rule this establishes:** *tie = suppress key-off; slur = suppress key-on.* They are not
interchangeable, and mapping one to the other changes the articulation in both directions. This also
reconciles the FF5 and FF6 models: FF5's tie is FF6's tie, and FF6 adds a key-on gate that FF5 did not
have.

> **The honest answer to the user's slur question.** FF6 slur is a **key-on suppression on the note path**,
> not a note-length change and not a pitch bend. It is *not* FF5's mechanism (FF5 gates the key-**off** via
> the index-12 tie bitmap and has no slur opcode at all). It is closest to VGMTrans' model, which treats
> both commands as a boolean that suppresses the `len - 2` note-off shortening — and **that model and this
> driver disagree**: VGMTrans changes the *duration*, FF6 changes the *key-on*. **They need to be
> reconciled before either is trusted for a converter.**

---

## 7. Ties, rests and the duration shortening

**[D] The note-length path, ARAM `$03E9`** (docs/49 §2.2): the ladder value `len` is the note's **total**
tick span. The class split is at `$A8`/`$B6`.

**[D] And the class split's two labels are settled by the gate, not by the split.** `noteIndex = op / 14`
puts `$A8`–`$B5` at index 12 and `$B6`+ at index 13, and the driver's own gate at `$04A3`–`$04AB` treats
index 12 differently from index 13 — but **which one is the held note is decided by what index 12's path
does**: it sets the per-voice held-note latch `$0059` (§6 of docs/49). Index 13 falls through to the
clear/re-set block. **So index 12 = TIE and index 13 = REST**, the same assignment as FF5 and the opposite
of FF4.

> **A label swap worth recording, because it is easy to get wrong twice.** The operand masks of `$DE`/`$DF`
> and the names `AdsrDR`/`AdsrSL` do not line up: the handler the command table calls `$DF AdsrSL` writes
> `$F901` **bits 4–0**, which is the S-DSP's **SR** field, and `$E0 AdsrSR` writes bits 7–5, which is
> **SL**. The commands are numbered `$DD AR / $DE DR / $DF SR / $E0 SL`, and a reader who trusts the label
> will swap the last two. **The register bit positions are the authority, not the names.**

**[D] The one-shot duration `$E8`, ARAM `$174B`,** overrides the next note's length by writing the counter
the ladder read also targets:

```
174B  d4 25       mov dp,a $25      ; overwrite the duration counter directly
174D  6f          ret
```

`$25+x` is the register the ladder write at `$03F3` also targets, and the reader at `$03E5`
(`mov y $25+x / bne`) skips the table lookup when it is nonzero — so `$E8` replaces the ladder for exactly
one note.

**[C] VGMTrans' duration model** is `dur = len - 2` for a plain note, and `dur = len` when `slur || legato`.
**The `- 2` is a reference-implementation rule, not something this round read out of FF6's driver.** Given
§6's finding that FF6's slur path does *not* touch the length, the `- 2` and its slur interaction should be
re-derived from the driver before being relied on. *(task-2 independently reached the same place: VGMTrans
models slur only as a boolean that suppresses the `len - 2`.)*

---

## 8. Pitch modulation (`$D2` / `$D3`) — the S-DSP's PMON

**[D] `$D2 PitchModOn`, ARAM `$14D9`**, sets the PMON bit for this voice's group in a shadow, with an
explicit "noise and pitch modulation are mutually exclusive" merge:

```
14D9  c8 10       cmp x,#$10
14DB  b0 05       bcs $14e2
14DD  09 8f 57    or $8f,$57          ; bank 1: set the PMON request bit
14E0  2f 03       bra $14e5
14E2  09 8f 58    or $8f,$58          ; bank 2
14E5  e4 83       mov a $83
14E7  04 84       or a $84
14E9  48 ff       eor a,#$ff
14EB  24 57       and a $57           ; clear PMON for voices that are NOT in this group
14ED  04 58       or a $58
14EF  c4 89       mov dp,a $89        ; -> $89, the PMON shadow
14F1  6f          ret
```

**`$89` is a PMON bitmap in the zero page**, which is then copied to the chip's `$2D` register by the
frame's mirror write. `$D3 PitchModOff` (ARAM `$14F2`) clears the same bits.

**[D] `$D0 NoiseOn` does the mirror-image thing with `$88`**, and the `eor a,#$ff` / `and` / `or` idiom is
present in both — so **PMON and NON are kept disjoint by construction**: the last one written wins for a
voice, and the driver will not let a voice be both.

**The DSP's pitch modulation requires a modulator/modulatee pair**, and FF6's `$89` bitmap is per-voice for
a group of voices (the bank split), so on hardware the two voices of a bank modulate each other. **`[?]`
The exact source/destination pairing is not established** and neither is which voices are expected to be
paired. VGMTrans does not model the pairing either.

**[M] PMON was never observed set in the live trace**: `flg_bits.pmon_frames = 0` over 2,289 frames of
*216 uh*, and `NON`/`ECEN` likewise 0. So pitch modulation is **not** used in that song, and the user's "I
know it's there" is supported by the driver's support rather than by that song's use of it. The per-song
census (§10) is what says whether any song uses it.

---

## 9. Echo (reverb)

### 9.1 The commands

| command | operands | handler | what it reaches |
|---|---|---|---|
| `$D4 EchoOn` | 0 | `$1464` | sets this voice group's bit in the echo shadow bitmap `dp $87` |
| `$D5 EchoOff` | 0 | `$147D` | clears it |
| `$CF NoiseFreq` | 1 | `$14CB` | **shares the handler idiom with `$D4`/`$D5`**, writing `dp $62`/`dp $63` |
| `$F2 EchoVolume` | 1 | `$1205` | `dp $4D` / `dp $4C`, L/R selected by the operand's bit 7 through carry |
| `$F3 PanFade` | 2 | `$1212` | `dp $50`, `dp $8C`, warp at `dp $4E` — **a pan fade, not an echo fade** |
| `$F7 EchoFeedbackFade` | 2 | `$1279` | `dp $78` + fade |
| `$F8 EchoFirFade` | 2 | `$129B` | `dp $77` + fade |
| `$F4 MasterVolume` | 1 | `$11D0` | `dp $51` |

> **Two naming traps in this block, both settled by reading the handlers.**
>
> 1. **VGMTrans names `$F3` "EchoVolumeFade", but the handler writes the pan path** (§4): it is a **pan
>    fade**. `$C7` is also a pan fade. FF6 therefore has two pan-fade-ish commands and VGMTrans' `$F3`
>    label is wrong for a converter's purposes.
> 2. **There is no separate "pan LFO" command.** What VGMTrans labels `$CD`/`$CE` "Pan LFO On/Off" is the
>    pan slide of §4.
>
> So **FF6 has two LFOs — vibrato and tremolo — and everything else is a ramp or a bitmap.** That is a
> smaller effect set than VGMTrans' FF6 map implies, and it matters: a converter that emits a pan LFO for
> a `$CD` will produce a free-running oscillation where the driver produces a slide.

**[D] `$D4 EchoOn`, ARAM `$1464`** — the per-group bitmap idiom, shared by echo, noise and PMON:

```
1464  c8 10       cmp x,#$10
1466  b0 05       bcs $146d
1468  09 8f 53    or $8f,$53
146B  2f 03       bra $1470
146D  09 8f 54    or $8f,$54
1470  e4 83       mov a $83
1472  04 84       or a $84
1474  48 ff       eor a,#$ff
1476  24 53       and a $53
1478  04 54       or a $54
```

`$D0 NoiseOn` (`$148D`, onto `dp $88`) and `$D2 PitchModOn` (`$14D9`, onto `dp $89`) are the same shape
one shadow over — **which is how non-echo bitmaps are distinguished from the echo one**, and why the
labels have to come from the addresses rather than from the shape.

**[D] `$F2 EchoVolume`, ARAM `$1205`**, uses **carry** as the L/R selector:

```
1205  aa a2 e0    mov1 c !$00a2.7     ; bit 7 of the operand -> carry = which channel
1208  7c          ror a               ; rotate carry in
1209  c4 4d       mov dp,a $4d        ; -> $4D (one of EVOL L / EVOL R)
120B  e8 00       mov a,#$00
120D  c4 4c       mov dp,a $4c        ; -> $4C := 0
120F  c4 50       mov dp,a $50
1211  6f          ret
```

**[D] `$F4 MasterVolume`, ARAM `$11D0`**, is two instructions and stores into `dp $51`:

```
11D0  c4 51       mov dp,a $51
11D2  6f          ret
```

`[M]` MVOL reads **`$3F`** in the live trace and is constant across all 2,289 frames — note this is
**`$3F`, not FF5's `$7F`** (task-1 measured the same in the snapshots).

### 9.2 Echo scope: per-voice, and it changes during the song `[M]`

The user's question "is echo per-track or global" is answered by measurement, and the answer matches FF4
and FF5: **per voice**.

| snapshot | EON (`$4D`) |
|---|---|
| `ff6-101a` | `$FF` (all eight voices) |
| `ff6-101b` | `$7F` |
| `ff6-101c` | `$3E` |
| `ff6-102` | `$E7` |
| `ff6-103` | `$BD` |
| `ff6-104` | `$1F` |
| `ff6-105` | `$33` |
| `ff6-201`, `ff6-216` | `$00` (echo off entirely) |

**Every value is different, and three of them are not "all voices".** The live trace shows EON *changing
during playback*, which is what the `$D4`/`$D5` per-voice commands are for — exactly the defect
docs/31 records for FF4's converter, and **the same defect will recur for FF6 if the converter emits a
single global echo boolean.**

`[M]` In the *216 uh* trace, EON is `$00` throughout while the FIR coefficients change 82 times — so FIR
preset changes and echo enable are independent, and a song can set up echo machinery it never enables.

### 9.3 Echo setting templates

**[M] The echo configuration, measured per song.** These are the "echo setting templates" the user asked
for; each row is a complete, real configuration read out of the hardware registers.

| song | EON | EVOL L/R | EFB (feedback) | FIR taps (regs `$0F`–`$16`) | ESA | EDL |
|---|---|---|---|---|---|---|
| `101a Opening Theme 1` | `$FF` | `$19` `$19` | `$64` | `7F 14 05 EA 07 20 FF F0` | `$CD` | `$05` |
| `101b Opening Theme 2` | `$7F` | `$19` `$19` | `$64` | `7F 0D 0C A8 1F 20 FF F0` | — | — |
| `101c Opening Theme 3` | `$3E` | `$19` `$19` | `$64` | `7F 05 09 C3 09 21 F4 E0` | — | — |
| `102 Mines of Narshe` | `$E7` | `$19` `$19` | `$64` | `7F 16 17 50 07 20 F4 E6` | `$CD` | `$05` |
| `103 Awakening` | `$BD` | `$19` `$19` | `$46` | `7F 16 04 48 06 20 FF F0` | — | — |
| `104 Locke` | `$1F` | `$19` `$19` | `$46` | `7F 1A 17 25 06 20 FF E0` | — | — |
| `105 Battle Theme` | `$33` | — | — | `7F 30 09 4D 02 20 FF E0` | — | — |
| `201 Terra` | `$00` | — | — | `7F 0D 0D A8 1F 22 F4 E8` | — | — |
| `216 uh` | `$00` | `$19` `$19` | `$46` | `7F 25 14 90 0A 22 FF E0` (first of **82** distinct vectors) | `$CD` | `$05` |

**Reading the templates:**

* **Every FIR vector begins `7F` and ends `FF F0`/`FF E0`.** That is a low-pass-ish, short-delay shape; the
  eight taps are the standard S-DSP FIR table, and the distinct vectors are the *presets* the composer
  selected between.
* **The taps move during a song.** In *216 uh* there are **82 distinct FIR vectors** over 2,289 frames,
  with the most-used one held for 662 frames. So FF6 does not have four fixed echo presets the way FF4 has
  (docs/31: FF4 has four 8-byte presets at `$1891`); **it has a much larger set addressed by index and
  faded between with `$F8`.**
* **`EVOL` is `$19`/`$19` in every snapshot measured** — a fixed echo send level, not per song.
* **`EFB` takes at least two values across the set (`$64` and `$46`)**, so feedback is per song.
* **`ESA = $CD`, `EDL = $05`** in the songs where they were read; **both differ from FF5's** (`ESA $D2`),
  so the echo buffer's ARAM location is not shareable across the two games' fixtures.

**[?] The FIR preset table's address and the meaning of the `$F8` "filter index" operand are not
established.** `$F8 EchoFirFade` takes `(fadeLength, filterIndex)`, and `filterIndex` must select one of the
82 vectors — so there is a preset table somewhere the driver reads. This round did not find it. **Finding it
is the most valuable next step for the echo templates**, because a template is only importable if its
coefficients can be named.

---

## 10. The per-song effect census — what the soundtrack actually uses

**[V] Measured across all 77 ROM songs** (task-5; `scratch/ff6/rom_song_table.json` carries a per-site tick
offset and operand list for every `$C8`/`$C9`/`$CB`/`$CD`/`$D2`/`$E4`/`$E6` occurrence). Four songs could
not be decoded to a terminator, so their counts are **lower bounds** and are marked.

| effect | command(s) | occurrences | songs |
|---|---|---|---|
| **Slur** | `$E4` / `$E5` | **5,242 / 4,173** | **45 / 42** |
| Legato | `$E6` / `$E7` | 881 / 438 | 17 / 12 |
| **Vibrato** | `$C9` / `$CA` | **1,493 / 373** | **61 / 11** |
| **Tremolo** | `$CB` / `$CC` | 142 / 125 | 6 / 1 |
| **Pitch slide (portamento)** | `$C8` | **1,853** | **15** |
| Pan slide | `$CD` / `$CE` | 31 / 9 | 6 / 1 |
| **Pitch modulation** | `$D2` / `$D3` | **43 / 26** | **10 / 4** |
| Noise | `$CF` / `$D0` / `$D1` | 28 / 11 / 8 | 4 / 4 / 1 |
| Echo | `$D4` / `$D5` | 2,944 / 1,292 | 76 / 53 |
| Echo volume / feedback / FIR | `$F2` / `$F7` / `$F8` | 80 / 81 / 80 | 77 / 77 / 77 |
| Master volume | `$F4` | 38 | 38 |
| One-time duration | `$E8` | 83 | 12 |
| Volume / fade | `$C4` / `$C5` | 29,170 / 2,364 | 77 / 45 |
| Pan / fade | `$C6` / `$C7` | 10,070 / 785 | 77 / 9 |
| ADSR | `$DD` / `$DF` / `$E0` | 1,787 / 19 / 2,779 | 36 / 3 / 36 |
| Tempo / fade | `$F0` / `$F1` | 642 / 19 | 77 / 8 |

**Never used anywhere in the 77 songs: `$D9` TransposeAbs, `$DE` AdsrDR, `$E1` AdsrDefault, `$E9`/`$EA`
JumpToSfx, `$F3` PanFade, `$FA` ZeroCpuCounter.** Six commands the format defines and the music never
issues — which is a useful signal for the converter: they do not need a mapping to be *correct*, only to be
*supported*.

**The headlines, for the three effects the user asked about specifically:**

* **Slur is everywhere** — 9,415 occurrences across 45 of 77 songs. The heaviest users are
  `119 The Serpent Trench` (936 on / 936 off), `303 The Fierce Battle` (694 / 667), `211 Setzer` (497 / 94),
  `205 Slam Shuffle` (222 / 0) and `117 Wild West`. **32 songs use none.**
* **Portamento is rare and concentrated** — 1,853 occurrences in 15 songs, and `205 Slam Shuffle` alone
  holds 871 of them (track 2 from tick 792, one `$C8` every 48 ticks out to tick 45,144, operands
  `[8, 3]`). `307 Searching for Friends` (306) and `203 Techno de Chocobo` (177) are the next largest.
* **Pitch modulation is rare and real** — 69 total, in 10 songs, led by `205 Slam Shuffle` (10, track 7
  every 4,848 ticks) and `303 The Fierce Battle` (9, track 1 every 3,408 ticks). **So the user's "I know
  it's there" is right, and the earlier live finding that `216 uh` never sets PMON is not a contradiction:
  a different song does.**

### 10.1 `216 uh` does NOT use pitch slides — the user's recollection, checked and refuted

**[V] The user's brief said the "what" song (*216 uh*) uses portamento for bass slides. It does not.**
`216 uh` is ROM header `0x098E16` with 8 tracks, and all 8 decode cleanly to loop-backs. Its **complete**
command set is:

```
Volume, Pan, VolumeFade, EchoOff, Octave, OctaveUp, OctaveDown, ProgChange,
AdsrSR, LoopStart, LoopEnd, Tempo, EchoVolume, MasterVolume, LoopBreak, Goto,
EchoFeedbackFade, EchoFirFade
```

**Zero `$C8` PitchSlide, zero `$D2` PitchMod, zero `$C9` Vibrato, zero `$E4` Slur**, on all eight tracks.

**What the user is probably hearing, stated as a hypothesis with two candidates:**

1. **`$C5 VolumeFade` on the bass tracks.** This is the only continuous modulation `216 uh` issues on those
   voices, and a volume ramp on a low sustained note can read as a slide.
2. **A DSP-side or CPU-side effect set outside the sequence.** The live trace confirms the possibility: the
   song's `PITCH` registers *do* oscillate (voice 0: 180 distinct values, 203 direction reversals), so
   something is moving pitch — but nothing in the sequence commands it, and PMON/NON/ECON all read `0` for
   the whole 2,289-frame capture. **`[?]` The oscillating `PITCH` with no commanding `$C9`/`$C8` is a real
   open question**, and it is the strongest argument for one more live measurement.

> **This is the honest form of the answer.** The bass lines in `216 uh` do not slide in the sequence data,
> and saying so is more useful than mapping a `$C8` that is not there. The song that does slide is
> `205 Slam Shuffle`. **If the user means a different song, the census now has the list** — 15 songs, with
> per-site tick offsets in the JSON — so the question can be re-aimed at a named song in one step.

## 11. Effects the user listed, and the honest status of each

| the user's list | status | where |
|---|---|---|
| **Expression** | **No `$C4`-style expression event exists in FF6's V4 tail.** VGMTrans maps `addExpression` (`EVENT_VOLUME_ALT`) for FM/CT/RS3/GH/BSGAME only, and **not** for `AKAOSNES_V4_FF6`, whose `$F4` is `MasterVolume`. `[V]` | §9; docs/49 §4 |
| **Expression fades** | **Follows from the above: if there is no expression event for FF6, there is no expression fade either.** The closest are `$C5 VolumeFade` (per-voice volume) and `$F3 PanFade`. `[C]` | §9 |
| **Vibrato** | **Yes.** `$C9` on / `$CA` off, `(delay, rate, depth)`, rate law derived: `f = 9.22 / (rate + 1)` Hz. Used in **61 of 77 songs**. `[D]` + `[?]` on the constant | §2, §10 |
| **Tremolo** | **Yes.** `$CB` on / `$CC` off, identical arithmetic to vibrato, its own state block. **6 songs.** `[D]` | §3, §10 |
| **Portamento** | **Yes.** `$C8 (length, semitones)`; a per-note ramp accumulated into the pitch addend. No "off" command in V4. **1,853 occurrences in 15 songs — and NOT in `216 uh`** (§10.1). `[D]`+`[V]` | §5, §10 |
| **Slurs** | **Yes, and more than FF5 had.** `$E4`/`$E5` slur plus `$E6`/`$E7` legato; slur suppresses the **key-on**, the tie suppresses the **key-off**. **9,415 occurrences in 45 of 77 songs.** `[D]`+`[V]` | §6, §10 |
| **Pitch modulation** | **Yes, the hardware PMON.** `$D2`/`$D3` set a per-group bitmap at `$89`, kept disjoint from noise by construction. **69 occurrences in 10 songs.** Not used in *216 uh* (`[M]`: 0 frames) — but a different song does. `[D]`+`[M]`+`[V]` | §8, §10 |
| **Echo / reverb** | **Yes, per-voice, with 82 measured FIR vectors in one song.** Six commands plus master volume. `[M]` | §9 |
| **Pan slide** | **Yes.** `$CD`/`$CE`, `(speed, targetPan)` — a mirrored ramp, **not** a free-running LFO. **6 songs.** `[D]` | §4, §10 |
| **Volume / pan fades** | **Yes.** `$C5 VolumeFade`, `$C7 PanFade`, `$F1 TempoFade`, `$F3 PanFade`, `$F7`/`$F8` echo fades. `[V]` | docs/49 §4 |
| **Noise** | **Yes.** `$CF NoiseFreq (a & $1F)`, `$D0` on, `$D1` off, with its own `$88` bitmap. **4 songs.** `[D]` | §8, §10 |
| **ADSR vs GAIN** | **ADSR only — GAIN is never used.** `[V]`+`[M]` | §12 |

---

## 12. ADSR versus GAIN — the user's question, answered

> *"I believe they used mostly ADSR for volume changes in the instruments in this but it would be
> interesting to see if they used GAIN envelope."*

**Answer: FF6 uses ADSR exclusively, and the S-DSP is in a mode where GAIN is ignored. Two independent
measurements agree, and the second one is the decisive one.**

**1. The driver names the GAIN register exactly once, in its boot block, and never again.** `[D]` task-3
(read by a third teammate, independently of the mapping work):

```
ARAM $023B   ROM 0x05074B
  $023B  8d 07      MOV Y,#$07      ; voice 0's GAIN register = (v<<4)|7
  $023D  cd a0      MOV X,#$A0
  ...               ; loop: Y += $10 while positive -> $07 $17 $27 $37 $47 $57 $67 $77
```

**It writes `$A0` to all eight voices' GAIN registers once, and no other site in the driver ever names
GAIN.** The driver's second register-selection idiom — the per-frame mirror walk — carries the literal
`0F` and the low nibbles it can address include `7`, so the mirror *could* reach GAIN; **it never does.**

**2. Every ADSR write forces the CPU-controlled mode.** `[D]` Every one of the `$DD`–`$E1` handlers ORs
`#$80` into ADSR1 (`08 80` before each `mov !$f900+x,a`), and the default loader `$E1` copies both bytes
from the runtime `$1A80` table, whose entries were measured as `FF E0`, `FF EC`, `F2 A6` — **all with bit 7
set**. On the S-DSP, when a voice's ADSR1 bit 7 is **1**, the envelope source is ADSR1/ADSR2 and **the GAIN
register has no effect on that voice at all**. Two further sites at ARAM `$0DCE` and `$0E16` clear and set
that bit for **all eight voices at once**, which is why GAIN can never take over.

**3. The GAIN value never changes, in any song.** `[M]`+`[V]`

| measurement | result |
|---|---|
| GAIN, all 8 voices, 10 snapshots | `$A0`, identical everywhere |
| GAIN, live trace of *216 uh* | `$A0` in **18,312 of 18,312 voice-frames**, 1 distinct value, **0 changes** |
| GAIN, task-1's scan of 165 snapshots | `$A0` on all 8 voices in every file |
| ADSR1, live trace | `$FF` on every voice throughout |
| outlier | `ff6FierceBattle_test.spc` has GAIN `$00` — and it is not an FF6 song (docs/49 §1) |

**`$A0` decodes as `0xA0 = 1010 0000`: the ADSR-enable bit set, direct mode, and GAIN value `0`.** So even
the constant that *is* there is "the ADSR mode selector with a zero gain", not a gain envelope. **And the
S-DSP's power-on GAIN is `$00`, so a non-zero GAIN is positive evidence that a write happened** — which is
what makes the snapshot census a real measurement rather than a coincidence.

**4. There is no software level-program table either.** FF6 has no analogue of FF4's `$DC` level-program
table (docs/27): `$DC` here loads SRCN, tuning and ADSR, and nothing else. So the FF4 §27 "GAIN versus
software envelope" split does not arise for FF6 — **there is one envelope mechanism, and it is the
hardware ADSR.**

**This is different from FF4**, where docs/27 established a real hardware GAIN byte written at note-on and
at release. **For FF6, a converter that emits a GAIN envelope has invented it.** The instrument envelope is
the runtime `$1A80` ADSR pair plus the per-voice volume registers, and the only "envelope shaping" commands
are the `$DD`–`$E1` ADSR parameter writes.

---

## 13. Conversion and mapping rules (for the mapping modal's convert button)

**Status: nothing here is implemented.** These are the rules the measurements imply, written so the
implementation round has a specification rather than a guess. Every rule states what it loses.

### 12.1 The cross-system modulator rows this document fills

Expressed in the 17-field schema of docs/32:

| field | FF6 (V4) value | source |
|---|---|---|
| kind | vibrato / tremolo / pan LFO / pitch slide | `[D]` |
| rate unit | **6-bit code, 0–63** | `[D]` |
| rate law | `f = 9.2166 / (rate + 1)` Hz (for `depth = 255`) | `[D]`, `[?]` unconfirmed |
| rate range | `9.22 Hz` (rate 0) down to `0.144 Hz` (rate 63) | derived |
| depth unit | 8-bit code, **not independent of rate** — the same operand is the divisor in the rate law | `[D]` |
| delay unit | 8-bit **tick** count | `[D]` (the countdown at `$0111+x`) |
| polarity | **unipolar/positive** on the first half-period, with a `eor` sign flip at the accumulator wrap | `[D]` |
| scope | per voice, per half (`X < $10` / `X >= $10`) | `[D]` |
| cadence | **the tick**, via the `$042E` dispatcher — not the note | `[D]` |
| enable/disable | control byte `$0151+x` (vibrato/pan LFO), `$0170+x` (tremolo) — nonzero = active | `[D]` |
| inverse law | **yes**: larger `rate` = slower | `[D]` |

**The rate grid is the headline number for conversion:** FF6's vibrato covers 9.22 Hz down to 0.14 Hz in
64 steps, i.e. roughly 2 % per step at the fast end. **FF4's lowest expressible rate is 4.28 Hz
(docs/32), so FF6's slow vibrato (below ~1 Hz) is outside FF4's range entirely** — exactly the
rate-grid loss the schema exists to surface, and it runs the *opposite* way from the FF4→FF7 case docs/32
records.

### 12.2 Rules, with their losses

**Rule V-1 — vibrato and tremolo convert by rate, not by code.**
Convert `rate` through the physical law `f = 9.2166 / (rate + 1)`, then re-quantise into the target's rate
grid. *Loss:* at the slow end the target may not reach `0.14 Hz`; report the nearest achievable and the
error in cents-per-second rather than silently clamping.

**Rule V-2 — depth must be converted together with rate, because FF6 couples them.**
FF6's `depth` operand is the divisor in the rate law. A converter that copies `depth` to the target's
"depth" field and `rate` to the target's "rate" field **will produce the right rate only if it also
compensates for the depth coupling**. *Loss:* the coupling is not fully characterised (§2.2), so a
round-trip test is required before this rule is trusted.

**Rule V-3 — the delay is in ticks, and ticks are 36.87 Hz in FF6, 36.36 Hz in FF4/FF5.**
`delay_seconds = delay / 36.8664`. Converting a delay as a raw code across the two games is a **1.4 %
error that compounds with the note length**. Convert through seconds.

**Rule S-1 — slur and legato map to a key-on suppression, not to a note length.**
VGMTrans' model (`dur = len` when slur) and FF6's driver (suppress key-on, length untouched) disagree.
**The driver is the witness**: map `$E4`/`$E6` to the master format's legato/key-on-suppression field, and
do **not** use them to change a duration.
*Loss:* a target that models slurs only as longer notes (as the current converter does for FF5) will
produce a re-articulated note instead of a slurred one.

**Rule S-2 — `$E5` and `$E7` do nothing.** Both point at a `ret`. A converter should treat them as
end-of-slur markers if that is what the composer meant, and **must not** rely on them to clear the flag —
in the driver, the next note byte does that.

**Rule E-1 — echo must be per voice, not a global boolean.**
FF6's EON is a per-voice bitmap that changes during a song (`$D4`/`$D5`). Emitting one global echo
enable/disable reproduces the FF4 defect of docs/31 exactly.
*Loss:* a target with one global reverb send cannot represent a song where only some voices are echoed; the
converter should say so per song rather than pick one.

**Rule E-2 — the FIR vector must be carried as an index into a per-song table, not as an FF4 preset number.**
FF6 has **82 distinct FIR vectors measured in one song**; FF4 has four presets. A converter that maps FF6's
filter index onto FF4's four presets is guessing.
*Blocked on:* §9.3 `[?]` — the FIR preset table has not been located, so the indices cannot yet be named.

**Rule A-1 — do not emit a GAIN envelope for FF6.**
§11. The instrument envelope is the ADSR pair from the runtime table. `$A0` is a mode selector, not a gain.

**Rule P-1 — portamento is a per-note ramp accumulated into the pitch addend.**
Model it as a pitch ramp whose total excursion is `n x semitones` over `n` notes, **not** as a within-note
glide. *Loss:* a target that glides within one note will produce a different gesture.

---

## 14. Open questions, ranked by what they block

| # | question | blocks | what would close it |
|---|---|---|---|
| 1 | **Is `f = 9.2166 / (rate + 1)` right?** | every vibrato/tremolo conversion | capture a voice's `PITCH` register for a known `rate` with the note stream known, and measure the oscillation period in frames |
| 2 | **Why does `216 uh`'s `PITCH` oscillate when the sequence issues no `$C8`/`$C9`/`$D2`?** (`[M]`: 180 distinct values and 203 reversals on voice 0, with PMON/NON/ECON all 0 for the whole capture) | the "impression of a slide" the user reported, and possibly an effect path not yet found | a longer capture watching ARAM alongside the DSP registers, to see which driver state moves |
| 3 | **The cents-per-depth-unit law** | depth conversion | the same capture as (1), at two depths |
| 4 | **The FIR preset table's address** and the meaning of `$F8`'s filter index | the echo templates | search the driver for the index → eight-tap lookup, or watch which bytes change when `$F8` fires |
| 5 | **VGMTrans says `dur = len - 2` and `dur = len` when slurred; the driver says slur is a key-on gate** | the whole duration model | re-derive the `- 2` from FF6's driver |
| 6 | **The PMON source/destination pairing** | `$D2` conversion | a song that uses it — `205 Slam Shuffle` or `303 The Fierce Battle` — traced live |
| 7 | **Does the pan slide run to completion or reverse?** (task-3 reports the slide ALU reverses the step on expiry) | `$CD` conversion | one live capture of a `$CD` site |
| 8 | **Which of `dp $4C`/`dp $4D` is echo left** | the echo templates | the mirror table, or one live `$F2` write |
| 9 | **Why `$E5`/`$E7` point at a `ret`** | slur intent | a song that uses them, traced — they are issued 4,173 and 438 times, so the driver *does* dispatch them |

