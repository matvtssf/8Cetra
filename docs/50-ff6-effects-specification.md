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
0435  3f 02 13    call !$1302         ; <-- vibrato / pan-slide step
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
| Pan slide `$CD` | `$F701+x` | `$0190+x` | `$F700+x` | `$F701+x` | `$0171+x` | `$F880+x`/`$F881+x` | (pan accumulator) |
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

**[D] ARAM `$133C`** turns the `rate` operand into a 16-bit **phase increment**. With the operand order
corrected (this round's third decoder fix — see docs/49 §12), the code reads:

```
133C  28 3f       and a,#$3f        ; rate, 6 bits, 0..63
133E  bc          inc a             ; a := rate + 1
133F  8d 00       mov y,#$00
1341  cb 99       mov dp,y $99      ; high byte := 0
1343  f8 98       mov x $98         ; X := the DEPTH operand (the divisor)
1345  f0 06       beq $134d         ; depth == 0 -> skip the divide
1347  9e          div ya,x          ; YA / depth
1348  c4 99       mov dp,a $99      ; high := quotient
134A  e8 00       mov a,#$00
134C  9e          div ya,x          ; fold the remainder back in
134D  c4 98       mov dp,a $98
134F  4b 99       lsr $99           ; $98/$99 >>= 2
1351  6b 98       ror $98
1353  4b 99       lsr $99
1355  6b 98       ror $98
1357  ba 98       movw ya $98
1359  d0 02       bne $135d
135B  ab 98       inc $98            ; a zero result is raised to 1
135D  0b 98       asl $98           ; $98/$99 <<= 2
135F  2b 99       rol $99
1361  0b 98       asl $98
1363  2b 99       rol $99
```

so, evaluated exactly as the SPC700 evaluates it — including the `>>2` then `<<2`, which clears the low
two bits and floors the value before the driver's "never zero" guard:

```
increment = max(4, floor( ((rate + 1) x 256) / max(depth, 1) ))     (low 2 bits cleared)
period_ticks = 65536 / increment
```

**[D] And at `depth = 255` — the value the handlers pass — the whole thing collapses to something exactly
linear:** `increment = (rate + 1) x 256`, so

```
period_ticks = 256 / (rate + 1)
f_LFO        = 36.8664 / (256 / (rate + 1))
             = 0.144 x (rate + 1)   Hz
```

| `rate` | increment | LFO period | LFO frequency |
|---|---|---|---|
| 0 | 256 | 256 ticks (6.94 s) | **0.144 Hz** |
| 1 | 512 | 128 ticks (3.47 s) | 0.288 Hz |
| 3 | 1028 | 64 ticks (1.74 s) | 0.578 Hz |
| 7 | 2056 | 32 ticks (868 ms) | 1.157 Hz |
| 15 | 4112 | 16 ticks (434 ms) | 2.313 Hz |
| 31 | 8224 | 8 ticks (217 ms) | 4.626 Hz |
| 63 | 16448 | 4 ticks (108 ms) | **9.253 Hz** |

**The rate grid is a 64:1 range in 64 nearly-equal steps**, and **`rate` is directly proportional to
frequency** — a larger rate is a *faster* LFO. *(An earlier draft of this document had that backwards and
said `f = 9.22 / (rate + 1)`; the divisor in `$133C` is the **depth**, not the rate, and the inversion came
from reading the wrong register. The table above is the corrected derivation.)*

> ### ⚠ THE TABLE ABOVE WAS OVER-GENERALISED FROM ONE ANCHOR. THE MEASURED LAW IS IN §2.1a.
>
> The `0.144 x (rate + 1)` form and the `/512`-equivalent above rest on a SINGLE point — `depth 255,
> rate 0 -> 0.144 Hz` — and the `36.8664 Hz` in it is the SPC700 **timer**, assumed to be the LFO's step
> rate. A live capture at 1.000 rows per emulated frame contradicts the scale (§2.1a). **Keep the table as
> the record of what was derived and why the anchor was mistaken for a law; use §2.1a for the law.**
> The `increment` column and the DIRECTION are still correct — the coupled law in §2.1 is right, it is the
> conversion from `increment` to Hz that was wrong.

### 2.1a The measured LFO rate law (2026-10-13)

> **[M] 2026-10-19: THIS SECTION'S `increment -> Hz` READING IS SUPERSEDED, AND SO IS THE `.4847 Hz`
> POINT.** A frame-stamped measurement of the unmodified cartridge driver (docs/82-ff6-lfo-oracle.md
> §3.1, 43 traces, fixtures on `FF6SNES/316 The Prelude.spc`) shows the frequency is set by `$C9`
> operand 2 ALONE: **`f = 102.63 / op2` Hz**, independent of operand 3 and of tempo (5.7048/5.7041/5.6981
> Hz at tempo operands 46/70/140; 25.67/12.83/5.705/2.15 Hz at op2 = 4/8/18/48). The `$F7C0` increment
> this section reads is real — `max(4, ((raw[2]&$3F)+1)*256/raw[1] & ~3)` — but it is the AMPLITUDE
> scale, not a frequency. The `/512` form, the "3.366× conflict" and the claim that the step rate is
> 124.07 Hz are all retired; the wall-clock trace that produced them is the reason they looked coherent.
> The gate is `tests/ff6_lfo_measured_law`.

**The measurement.** A headless Mesen run of the ROM, sampling ARAM **once per emulated frame, 1.000 rows
per frame**, for 40 s of wall time — 128,934 rows — reading `$F7C0+x` (the increment the handler stores),
`$F8C0+x` (the output the pitch law consumes) and `$0151+x` (the control byte the dispatcher tests).
`scratch/ff6/lfo_cells.py`, raw output `scratch/ff6/lfo_cells.jsonl`.

```
voice  inc    out p-p  out changes  mean out  half period   f_LFO
0      512    93       564          0.8       62 frames     0.4847 Hz
```

**The law the measurement fixes:**

```
f_LFO = increment x kFf6LfoStepHz / (2 x 65536)      kFf6LfoStepHz = 124.0736 Hz (measured)
```

`2 x 65536` because the phase word is 16 bits and the driver's triangle negates the output at each half
period, so one full cycle is two wraps. At `increment 512` this gives **0.4847 Hz** — the measurement, to
0.01 %. The `/512` form of §2.1 gives **36.87 Hz** for that same voice: **76x too fast.**

**Consequences, measured:**

| | before | after |
|---|---|---|
| corpus sites clamping to FF7's grid | **299 of 300** | **0 of 300** |
| converter's own worst rate error | **7374.41 cents** | **1331.39 cents** |
| `increment 512` | 36.87 Hz (`/512` form) | 0.4847 Hz (measured) |

**THE ONE THING STILL UNEXPLAINED, and it is why this is a calibration rather than a derivation.** The
driver's own timer init (ARAM `$0F8D`) writes `#$27` to `$FA` with `$F1 = 06` then `07` — T0 enabled and
started — and `8000/(256-$27)` = **36.8664 Hz**. That timer is real. And IF the LFO step ran once per timer
interrupt, `f = increment x 36.8664 / 131072` would reproduce this document's own anchor exactly
(`increment 256 -> 0.1440 Hz`) and give 0.1440 Hz for increment 512. The cartridge gives 0.4847 Hz. **The
timer and the live measurement disagree by a factor of 3.366**, and every reading of the step routine so far
shows the phase advancing by the full increment once per event, so the EVENT RATE is what differs. The
constant above is calibrated on the measurement because that is what the user hears; **which of the two is
authoritative is R-1's open half** (docs/49 §14.6). **The unit of this law is therefore the measured step
rate, not the timer.**

**What is NOT affected:** the coupled `increment` formula, the operand roles (rate = operand 3 masked to
`$3F`, depth = operand 2 the divisor), and the direction (a larger rate is a FASTER LFO) are all confirmed
and unchanged. Only the `increment -> Hz` conversion moved.

**"5.46 Hz" IS REFUTED** — directly, at one row per frame. It came from autocorrelation of a near-constant
pitch series; the cartridge's vibrato here is **0.485 Hz**, ~11x slower. The "3.85 Hz" reversal-count before
it is likewise dead.

**[?] The law is derived from the instructions and has NOT been confirmed against a live pitch capture.**
It assumes the phase step runs once per tick and that the tick rate is `8000 / (256 - $27) = 36.8664 Hz`
(docs/49 §6). Both are individually supported; the combination is not measured. **This is the single most
valuable measurement the Mesen rig could make next.** Note also that at low `depth` the formula drives the
increment to the `max(4, …)` floor and then to zero for high `rate` — which means either the depth operand
is not used at small values in practice, or the `>>2`/`<<2` pair does something this reading misses.
**Both are stated rather than smoothed over.**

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

> **[M] 2026-10-19: THE AMPLITUDE LAW IS MEASURED NOW, AND THIS SECTION'S OPERAND READING IS
> CORRECTED.** docs/82 §3.1: the AMPLITUDE knob is `$C9` operand 3, masked to six bits (raw[2]=127 and 63
> measure the SAME p-p), and it sets a **pitch-relative** p-p excursion of `0.7276 × (raw[2] & $3F)` S-DSP
> PITCH register units at C4 — 0, 2, 6, 12, 17, 23, 34, 46 units for operands 0, 4, 8, 16, 23, 32, 47, 63,
> i.e. ≈0.783 cents/step, and 12.9/13.9/14.5 cents at keys 48/60/84. The waveform is a TRIANGLE, unipolar
> UP from the note's own pitch. Operand 2 is the FREQUENCY knob, so depth and rate are INDEPENDENT — the
> "coupled" reading above is the same mis-assignment §2.1a records. The converter's mapping is measured
> (`ff6LfoAmplitudeCentsPp` / `ff6LfoDepthForAmplitude`), not a conservative band.

**[M] And the live trace shows the effect is real.** In *216 uh* every sounding voice's `PITCH` register
oscillates: voice 0 shows **180 distinct values over 1,020 samples**, voice 1 shows 80 distinct values,
while voices 6 and 7 are `FLAT` at `4096` (unity). Per-voice `PITCH` min/max are in
`scratch/ff6/D/trace_216.jsonl.analysis.json`. **The direction-reversal counts in that file are not
reproducible** — re-deriving them with the analysis script's own rule gives **113 for voice 0 and 34 for
voice 1**, against the 203/145 the file reports; the distinct-value counts and the flat voices do
reproduce. Use the distinct counts, and treat the reversal counts as an artefact of that script.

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

### 6.2 What slur and legato actually change — and it is the KEY-OFF that is primary

**[D] The key-off gate at ARAM `$034C` reads the held-note latch, and the note path sets it from the
slur/legato flags.** This is the mechanism, and an earlier draft of this document had it back to front
because the decoder printed `dp,dp` operands in encoding order (see docs/49 §12):

```
0334  d8 a3       mov dp,x $a3            ; save the voice index
0336  9b 25       dec $25+x               ; the note's tick counter
0338  d0 05       bne $033f
033a  3f d9 03    call !$03d9             ; the duration expired
033d  2f 27       bra $0366
033f  8d 00       mov y,#$00
...
034c  f6 59 00    mov a !$0059+y          ; <== THE HELD-NOTE LATCH
034f  24 8f       and a $8f               ; is this voice flagged?
0351  d0 13       bne $0366               ; YES -> SKIP the key-off
...
0363  09 8f 24    or $24,$8f              ; <== SET the key-off request (dp $24 -> DSP $5C KOFF)
```

and the latch `$0059`/`$005A` is set **by a note byte, when slur or legato is active**:

```
04A3  ad b6       cmp y,#$b6
04A5  b0 09       bcs $04b0               ; Y >= $B6 -> REST -> clears both flags
04A7  ad a8       cmp y,#$a8
04A9  90 0b       bcc $04b6               ; Y <  $A8 -> NOTE -> jumps OVER the clears
04AB  0e 59 00    tset1 !$0059            ; tie class: SET the held latch
04AE  2f 33       bra $04e3
04B0  4e 5b 00    tclr1 !$005b            ; ONLY A REST reaches here: clear SLUR
04B3  4e 5f 00    tclr1 !$005f            ;                               clear LEGATO
04B6  4e 59 00    tclr1 !$0059            ; clear the held latch
04B9  e4 5b       mov a $5b
04BB  04 5f       or a $5f
04BD  24 8f       and a $8f
04BF  0e 59 00    tset1 !$0059            ; re-set it if slur or legato is on
```

**Note the branch at `$04A9`: it jumps to `$04B6`, over the two `TCLR1`s at `$04B0`/`$04B3`.** So **only a
REST clears the slur and legato flags** — not a note. A slur therefore persists across notes until a rest.

**[D] The key-on gate at ARAM `$0463` is the second gate, and its direction matters too.** With the operand
order corrected, `or $22,$8f` at `$048D` **sets** the key-on request (dp `$22` is the DSP `$4C` KON cell in
the mirror table of §9), so `$048D` is the *request* and the branch to `$0490` is the *suppression*:

```
0463  d0 34       bne $0499      ; voice already keyed -> the slur/legato path
0465  e4 8f       mov a $8f
0467  24 5f       and a $5f      ; LEGATO?
0469  d0 22       bne $048d      ; yes  -> $048D = KEY-ON REQUESTED
046B  e4 8f       mov a $8f
046D  24 5b       and a $5b      ; SLUR?
046F  f0 1c       beq $048d      ; no slur -> $048D = KEY-ON REQUESTED
0471  24 5d       and a $5d      ; the slur one-shot gate
0473  d0 1b       bne $0490      ; gate already used -> $0490 = KEY-ON SUPPRESSED
0475  09 8f 5d    or $5d,$8f     ; first slurred note: consume the gate
0478  2f 13       bra $048d      ; -> $048D = KEY-ON REQUESTED
...
048D  09 8f 22    or $22,$8f     ; dp $22 -> DSP KON: KEY-ON REQUESTED
0490  09 8f db    or $db,$8f     ; pitch update requested
0493  09 8f dc    or $dc,$8f     ; DSP/voice update requested
0496  3f 29 15    call !$1529     ; write the voice's SRCN + ADSR to the chip
```

| state at the note | key-on | what the note does |
|---|---|---|
| no slur, no legato | **requested** | ordinary note |
| **legato on** | **requested** | re-keys; `$0490`'s suppression is *not* taken |
| **slur on, gate not yet used** | **requested**, and the gate `$5D`/`$5E` is consumed | the first slurred note re-articulates |
| **slur on, gate already used** | **suppressed** (`$0490`) | a later slurred note takes the pitch without re-keying |

**So the complete slur mechanism is two gates working together:**

1. **Key-off suppression (primary).** While slur or legato is on, every note byte re-sets the held latch
   `$0059`/`$005A`, so the key-off at `$0351` is skipped and the voice keeps sounding into the next note.
   **That is what makes it a slur rather than a re-articulation.**
2. **Key-on suppression (secondary).** After the first slurred note has consumed the one-shot gate, later
   notes in the same slur do not re-key — so the envelope is not restarted.

**And the flags are cleared only by a rest** (`$04B0`), never by `$E5`/`$E7` (which are `ret`s) and never by
a note. **A slur therefore lasts from `$E4` until the next rest** — not "one note", which an earlier draft
of this document said.

**[D] `!$1529` is the voice-write routine, and it answers a separate question** — the program number *is*
the SRCN:

```
1529  f5 01 f6    mov a !$f601+x     ; the current program
152C  fd          mov y,a
152D  7d          mov a,x
152E  9f          xcn a
152F  5c          lsr a
1530  08 04       or a,#$04          ; -> DSP register $x4 = SRCN
1532  c4 f2       mov dp,a $f2       ; port address
1534  cb f3       mov dp,y $f3       ; port value = the program number
```

**[D] And a bonus finding: the key-off fires when the duration counter reaches 2.** At `$0349` the loop
does `cbne $25+x,…` and the note's counter is decremented at `$0336`; the key-off is reached on the pass
that takes it to 2. **That is the driver-side truth behind VGMTrans' `dur = len - 2`** — it is a
**release-timing rule**, not a length edit. An earlier draft of this document listed that as unverified; it
is now read out of the driver, and it means the `- 2` should be modelled as "key off two ticks early",
which is a different thing from shortening the note.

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

> **A label question that is now settled, and an earlier draft of this document got it wrong.** The command
> table names `$DF` **AdsrSR** and `$E0` **AdsrSL**, and the handlers agree: `$DF` (ARAM `$157B`) writes
> ADSR2 **bits 4–0**, which is the S-DSP's **SR** field, and `$E0` (ARAM `$158D`) writes **bits 7–5**,
> which is **SL**. An earlier draft of this document claimed the names and the writes were swapped; they
> are not, and docs/49 §4 has the correct table. **The register bit positions are the authority, and they
> confirm VGMTrans' naming here.**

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

**[M] PMON was never observed set in any live trace.** PMON (`$2D`) reads `$00` in **all 44,577 sampled
frames of all eight traces**, and `NON` (`$3D`) and `FLG` bit 6 are zero too. So pitch modulation is not
used in the three songs captured, and the user's "I know it's there" rests on the driver's *support* rather
than on those songs' use of it — **and the per-song census (§10) confirms other songs do use it: 69 sites
across 10 songs, led by `205 Slam Shuffle` and `303 The Fierce Battle`.**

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

`[M]` MVOL reads **`$3F`** in the live trace and is constant across all eight traces — note this is
**`$3F`, not FF5's `$7F`** (task-1 measured the same in the snapshots).

### 9.2 Echo scope: parameters global, routing per-song, and EON moves inside a song `[M]`

The user's question "is echo per-track or global" has a two-part answer, and both parts are measured.

**[V] The echo *parameters* are one set at a time.** `EFB`, `EVOL`, `EDL`, `ESA`, `DIR` and `MVOL` are
**constant for the whole of every one of the eight traces** — one value each, zero changes.

**[V] The echo *routing* (EON, `$4D`) is per-voice and changes inside a song.** In the dense `216 uh`
capture, EON takes `$03` for 2,524 frames then `$07` for 2,039, with **four changes** at frames 1802, 3064,
4505 and 5767. `$03` is voices 0–1 and `$07` adds voice 2 — so **voices are being added to the echo return
mid-song**, which is exactly what `$D4`/`$D5` are for and exactly the FF4 defect docs/31 records.

**[V] And the parameters differ *within one song* between capture windows** — `216 uh` alone shows `EFB`
`$46`, `$50` and `$64` across three windows, with `EVOL` `$19` and `$23`. Since each window is internally
constant, the re-configuration points fall between the windows; the parameters are **per-song and re-set as
the song plays**, not fixed for the cartridge.

| trace | EFB | EVOL L/R | EON | EON changes |
|---|---|---|---|---|
| `216_dense` (frames 1569–6131) | `$46` | `$19` | `$03` → `$07` | **4** |
| `216_dense2` (frames 7975–11581) | `$50` | `$23` | `$DF` | 0 |
| `216_fast` (frames 1021–6129) | `$64` / `$46` | `$19` | `$00` / `$03` / `$07` | segment-dependent |
| `120_dense` | `$46` | `$19` | `$7D` | 0 |
| `105_dense` | `$46` | `$19` | `$33` | 0 |

**So the converter rule stands, and is now measured rather than argued:** echo enable is a **per-voice
bitmap that moves during a song**. Emitting one global echo boolean reproduces the FF4 defect exactly.

> **Two rig properties that shape these numbers, stated because they bound them.** The captures contain
> **frame-counter seams** — `216_fast`, `120_sparse` and `105_sparse` each span two segments, and reading
> across a seam produced a wrong answer once (a spurious "two echo templates"). Every EON/EFB figure above
> is therefore **per segment**. And **FLG (`$6C`) is unresolved**: EON bit 5 is set in `$7D`/`$DF` while
> FLG reads `$00`/`$10`, so FLG is **not** used here as an echo-enable indicator; the probe that would
> settle it is `scratch/ff6/D/spc_view.py`. *(The snapshot-side EON values, which differ per song — `$FF`,
> `$7F`, `$3E`, `$E7`, `$BD`, `$1F`, `$33`, `$00` — are recorded in §9.3.)*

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
| `216 uh` | `$07` / `$03` (live) | `$19` `$19` | `$46` | `7F 25 14 90 0A 22 FF E0` (first of **82** distinct vectors) | `$CD` | `$05` |

**Reading the templates:**

* **The taps move during a song, and in *every* song sampled.** Across the eight traces there are
  **105 to 325 distinct FIR tap vectors**, rewritten every **60 to 192 frames**; in `216 uh` the
  most-used vector `7F 25 14 90 0A 22 FF E0` is held for 192 frames. So FF6 does not have four fixed echo
  presets the way FF4 has (docs/31: FF4 has four 8-byte presets at `$1891`) — **the FIR is animated, and a
  decoder that sets it once will not match.**
* **The first byte is always `$7F` and the last two never move** (`$FF $E0`/`$FF $EC`), across every
  vector of every trace. *(A READER must not generalise that to the whole fixture set: only 155 of 166
  snapshots begin `7F` and 119 of 166 end `FF F0`/`FF E0`, so it is a property of the 82 measured live
  vectors, not of the format.)*
* **`EVOL` is `$19`/`$19` in most snapshots and captures, but not all** — `216 uh`'s second window reads
  `$23`/`$23`. So it is near-constant rather than fixed.
* **`EFB` varies between capture windows of the same song** (`$46`, `$50`, `$64` for `216 uh`), so feedback
  is per-song and time-varying.
* **`ESA = $CD`, `EDL = $05`, `DIR = $1B`, `MVOL = $3F`** are constant across all eight traces. **`ESA`
  differs from FF5's ($D2)**, so the echo buffer's ARAM location is not shareable across the two games'
  fixtures.
* **Echo *enable* and echo *configuration* are independent.** The dense `216 uh` capture runs with EON
  `$03`/`$07` while the FIR changes many times — a song can animate its echo filter far more often than it
  changes which voices are echoed.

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

### 10.1 `216 uh` — the user's recollection was RIGHT, and this document's first answer was wrong

> **A correction, and it is the most instructive one in this document.** An earlier draft of this section
> said `216 uh` does not slide, on the strength of a ROM decode showing zero `$C8` in its command stream
> **and** a live capture that found no mid-note pitch movement. The live capture was **aliased**, and the
> conclusion was therefore wrong. The user's memory was right.

**[V] The ROM decode is correct as far as it goes:** `216 uh` is ROM header `0x098E16` with 8 tracks, all
decoding cleanly, and its command stream contains **zero `$C8`, zero `$D2`, zero `$C9`, zero `$E4`**. That
part stands, and it is genuinely useful — it says the effect is not commanded from the sequence.

**[V] But the voice does slide, and the dense capture proves it.** `D_mesen.md` §2.4, from a **1.000
rows-per-frame** free-run capture of 4,563 frames:

```
v0 frames 1743..1749   6 steps   2542 -> 2578   (ratio 65/64)   srcn 32   ENVX 127 on all 7 frames
```

**`ENVX = 127` on every frame of the run means the note never restarted and never decayed** — the driver
rewrote `PITCH` seven frames running while the voice held. That is a slide. **209 such runs** in that
trace, and the ratios are the second, independent proof: `65/64`, `34/35`, `51/53`, `36/37` are values **no
twelve-tone pitch table contains**, so the register is passing *between* table entries — which only a slide
does.

### 10.2 Why the first answer was wrong: a 2-frame sampling stride aliased the effect to a constant

**This is the part worth keeping.** The earlier capture stepped at **2.00 emulated frames** per row, and
the modulation has a period of **about 2 frames** — so every sample landed at the *same phase* and the
oscillation **aliased to a constant**. Measured:

| trace | sampling interval | mid-note pitch changes (all 8 voices) |
|---|---|---|
| stepped | 2.00 frames | **0** |
| stepped | 2.00 frames | **0** |
| dense free-run | **1.00 frame** | **1133** (615 on voice 0 alone) |

**The stepped trace did not blur the answer — it reported the opposite answer**, with 99.9 %
frame-exact rows and no error anywhere. It still found 164–226 slide *candidates*, because a 2-frame stride
keeps every other point of a 7-frame ramp; what it could not support was any **per-frame continuity** claim
— which is exactly what "the note is still sounding while the pitch moves" is.

> **The general lesson, and it belongs beside docs/44 §5A.** `[V]` A sampling rate at or near the period of
> the thing being measured does not average it out; it can make it look **static and perfectly clean**. Two
> separate measurements agreed with each other and were both wrong about the same fact, because one was a
> ROM decode (which correctly shows no command) and the other was an aliased capture (which correctly shows
> no movement at the sampled phase). **Agreement between two instruments is not confirmation when they
> share a blind spot.**

### 10.3 And the slide is real, so what drives it? `[?]`

The command stream issues nothing, and the pitch moves anyway. Two facts constrain the answer:

* **There are 209 runs of 6–7 frames**, i.e. the modulation period is roughly **2–4 frames**.
* **`$E4`/`$C9`/`$C8`/`$D2` are all absent**, so this is not a commanded vibrato or portamento.

**The most likely reading is that the driver carries a default LFO state that runs without a `$C9`**, with
its increment near the top of the grid (docs/50 §2.1: `increment = (rate+1) x 256`, so a 4-frame period is
`rate` 63 — the fastest step). **That is a hypothesis, not a finding**, and it is now open question 1 in
§14. What is `[V]` is that the movement exists, is not commanded by the sequence, and is fast.

> **The honest form of the answer to the user.** Their recollection of bass slides in `216 uh` is
> **correct**, and the reason the sequence data does not show a `$C8` is that the effect is not commanded
> there. The song that *does* command portamento is `205 Slam Shuffle` (871 of the soundtrack's 1,853
> `$C8` sites, track 2 from tick 792 every 48 ticks to tick 45,144, operands `[8, 3]`) — so both readings
> are now on record: **`216 uh` slides from driver state; `205 Slam Shuffle` slides from the sequence.**

## 11. Effects the user listed, and the honest status of each

| the user's list | status | where |
|---|---|---|
| **Expression** | **No `$C4`-style expression event exists in FF6's V4 tail.** VGMTrans maps `addExpression` (`EVENT_VOLUME_ALT`) for FM/CT/RS3/GH/BSGAME only, and **not** for `AKAOSNES_V4_FF6`, whose `$F4` is `MasterVolume`. `[V]` | §9; docs/49 §4 |
| **Expression fades** | **Follows from the above: if there is no expression event for FF6, there is no expression fade either.** The closest are `$C5 VolumeFade` (per-voice volume) and `$F3 PanFade`. `[C]` | §9 |
| **Vibrato** | **Yes.** `$C9` on / `$CA` off, `(delay, rate, depth)`, rate law derived: `f = 0.144 x (rate + 1)` Hz. Used in **61 of 77 songs**. `[D]` + `[?]` on the constant | §2, §10 |
| **Tremolo** | **Yes.** `$CB` on / `$CC` off, identical arithmetic to vibrato, its own state block. **6 songs.** `[D]` | §3, §10 |
| **Portamento** | **Yes.** `$C8 (length, semitones)`; a per-note ramp accumulated into the pitch addend. No "off" command in V4. **1,853 occurrences in 15 songs**; `205 Slam Shuffle` holds 871 of them. **And `216 uh` slides too — from driver state, not from a command** (§10.1–10.3), which is what the user remembered. `[D]`+`[V]` | §5, §10 |
| **Slurs** | **Yes, and more than FF5 had.** `$E4`/`$E5` slur plus `$E6`/`$E7` legato. **The slur's primary effect is suppressing the KEY-OFF** (the held latch `$0059` is re-set by every note byte while the flag is on, and `$034C` `bne`-skips the key-off) **and its secondary effect is suppressing the key-on** after its one-shot gate. Only a REST clears the flag. **9,415 occurrences in 45 of 77 songs.** `[D]`+`[V]` | §6, §10 |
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
| GAIN, live trace of *216 uh* | `$A0` in **356,616 of 356,616 voice-frames** across all eight traces, 1 distinct value, **0 changes**, and ADSR1 bit 7 clear in **0** of them |
| GAIN, task-1's scan of 165 snapshots | `$A0` on all 8 voices in every file |
| ADSR1, live trace | `$FF` on every voice throughout |
| outlier | `ff6FierceBattle_test.spc` has GAIN `$00` — and it is not an FF6 song (docs/49 §1) |

**`$A0` is the mode selector with a non-zero gain value** — `0xA0 = 1010 0000`: bit 7 set (fixed/ADSR-mode
select), direct-gain mode, **GAIN value `$20` = 32**, which is *set* and then never used because ADSR1's
bit 7 puts the voice in ADSR mode. So the constant that *is* there is a configured-but-inert gain, not a
gain envelope. **And the S-DSP's power-on GAIN is `$00`, so a non-zero GAIN is positive evidence that a
write happened** — which is what makes the snapshot census a real measurement rather than a coincidence.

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
| kind | vibrato / tremolo / pan slide / pitch slide | `[D]` |
| rate unit | **6-bit code, 0–63** | `[D]` |
| rate law | `increment = (rate + 1) x 256` at `depth = 255`, so `f = 0.144 x (rate + 1)` Hz | `[D]`, `[?]` unconfirmed |
| rate range | `0.144 Hz` (rate 0) up to `9.25 Hz` (rate 63) | derived |
| rate direction | **a larger `rate` is a FASTER LFO** | `[D]` |
| depth unit | 8-bit code, **not independent of rate** — the same operand is the divisor in the rate law | `[D]` |
| delay unit | 8-bit **tick** count | `[D]` (the countdown at `$0111+x`) |
| polarity | the increment is negated and the accumulator incremented while the voice index is in `[$80,$C0)`, which is the sign flip at the half-period | `[D]` at `$1371`–`$1381` |
| scope | per voice, per half (`X < $10` / `X >= $10`) | `[D]` |
| cadence | **the tick**, via the `$042E` dispatcher — not the note | `[D]` |
| enable/disable | control byte `$0151+x` (vibrato), `$0170+x` (tremolo) — nonzero = active | `[D]` |

**The rate grid is the headline number for conversion:** FF6's vibrato covers 0.144 Hz up to 9.25 Hz in 64
near-equal steps, i.e. roughly 6 % per step. **FF4's slowest expressible rate is 4.28 Hz (docs/32), so most
of FF6's grid — everything below about 4 Hz — is outside FF4's range entirely** — exactly the rate-grid
loss the schema exists to surface. It runs the *opposite* way from the FF4→FF7 case docs/32 records: that
one lost range at the fast end, this one loses it at the slow end.

### 12.2 Rules, with their losses

**Rule V-1 — vibrato and tremolo convert by rate, not by code.**
Convert `rate` through the physical law `f = 0.144 x (rate + 1)`, then re-quantise into the target's rate
grid. *Loss:* at the slow end the target may not reach `0.144 Hz`; report the nearest achievable and the
error rather than silently clamping.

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
FF6 has **105–325 distinct FIR vectors per song, rewritten every 60–192 frames**; FF4 has four presets. A converter that maps FF6's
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
| 1 | **Why does `216 uh`'s pitch slide when the sequence commands no `$C8`/`$C9`/`$D2`?** (`[V]`: 209 runs of 6–7 frames with `ENVX` constant at 127, ratios like `65/64` that no 12-tone table contains) | the vibrato/portamento model, and any song that moves pitch without commanding it | watch ARAM alongside the DSP registers to see which driver state moves, or read the per-tick consumer at `$0754`–`$0776` to the end |
| 2 | **Is `f = 0.144 x (rate + 1)` right?** | every vibrato/tremolo conversion | capture a voice's `PITCH` for a known `rate` with the note stream known, at **1.000 rows per frame** — see §10.2 for why the stride matters |
| 3 | **The cents-per-depth-unit law** | depth conversion | the same capture, at two depths |
| 4 | **Does a `$D4`/`$D2`/`$D0` bitmap apply per voice or per voice *group*?** The handlers branch on `X < $10`, i.e. a semitone half — but the bitmaps are then merged with `$83`/`$84`, so the granularity may be finer than the branch suggests | echo, noise and PMON routing | a song that echoes some voices and not others, traced |
| 5 | **The FIR preset table's address** and the meaning of `$F8`'s filter index | the echo templates | search the driver for the index → eight-tap lookup, or watch which bytes change when `$F8` fires |
| 6 | **The PMON source/destination pairing** | `$D2` conversion | a song that uses it — `205 Slam Shuffle` or `303 The Fierce Battle` — traced live |
| 7 | **Does the pan slide run to completion or reverse?** (task-3 reports the slide ALU reverses the step on expiry) | `$CD` conversion | one live capture of a `$CD` site |
| 8 | **Which of `dp $4C`/`dp $4D` is echo left** | the echo templates | the mirror table, or one live `$F2` write |
| 9 | **Why `$E5`/`$E7` point at a `ret`** | slur intent | a song that uses them, traced — they are issued 4,173 and 438 times, so the driver *does* dispatch them |
| 10 | **Is `dur = len - 2` a release-timing rule everywhere, or is it also a length rule?** §6.2 reads the key-off firing when the counter reaches 2; whether the note's *sounding* length is also shortened needs one trace | the duration model | trace one note's envelope start and `KOFF` against the ladder value |

---

## 15. Round record — the rate law's operands, the depth law, and `$DB` (2026-10-13)

**Shape: measured / changed / unknown / retracted.** This section CORRECTS §2.1, §2.2, §12.1 and §14 above;
where it disagrees with them, this section is the newer measurement. Nothing above has been rewritten in
place, so a reader can see what was claimed before and why it moved.

### 15.1 The rate error was an OPERAND-ROLE INVERSION, not a wrong law

**The detector.** The converter's own rate-error ledger read **`worstLfoErrorCents = 3072.34`**, and

```
1200*log2( 6.25 / (0.144 * 256) ) = -3072.5 cents
```

which is the figure §2.1's `f = 0.144 x (rate + 1)` produces when a **DEPTH of 255** is fed to it as though
it were a RATE. The ledger was not measuring a slightly-wrong law; it was measuring the wrong operand.

**Which operand is which — from the driver's own instruction, not from the operand order.** The `$C9` handler
at ARAM `$12E3` stores operand 2 with `mov dp,a $98`, and `$133C` (the rate law) reads its **DIVISOR** from
`$98`; it stores operand 3 at `$0151+x`, and `$133C` **begins `and a,#$3f`**. The 6-bit mask is therefore on
**operand 3**, which is the driver saying in its own code that operand 3 is the RATE and operand 2 is the
divisor. So the operands are, by role: **1 = delay, 2 = depth (the rate law's divisor), 3 = rate (0..63)**.

**Measured over the corpus** (`scratch/ff6/lfo_swap.exe`, 300 vibrato sites in all 77 songs):

| role as the driver uses it | values above 63 |
|---|---|
| operand 3 (the one `$133C` masks with `$3F`) | **292 of 300** |
| operand 2 (the one `$133C` divides by) | **1 of 300**, and the rest are 0..24 |

A 6-bit field cannot hold 292 of those values, so the mask must be doing work; and a divisor of 0..24 is what
a shallow vibrato's divisor looks like. **Confirmed to the byte on the live ARAM dump**: `216 uh` voice 2
holds increment **680** at `$F7C0`, and the driver's own law with operand 3 = `0x2F` = 47 and operand 2 = 18
gives `((47+1) * 256 / 18) & ~3 = 680` exactly.

**Changed.** The decoder now writes `rate = raw[2] & 0x3F` and `depth = raw[1]` — the mask applied once,
where the driver applies it — and the converter and census use those roles.
`ff6ConvertLfoRateWithDepth` implements `$133C` step for step, including the `>>2 / <<2` low-bit clear and the
driver's "a zero result is raised to 4" guard, because at the corpus's depths those are the difference
between a vibrato and a siren.

**Measured after:** worst LFO rate error **3072.34 -> 672.34 cents**, 0 operand-width mismatches, 0 unknown
opcodes. The residual 672 cents is FF6 `rate 63` against the target's fastest-code clamp — a real limit of
FF7's grid, not a role bug.

### 15.2 The law itself, and the one part of it that is NOT verified

With the roles right, the driver's law is §2.1's, at the real depth rather than at 255:

```
increment = max(4, floor( ((rate + 1) x 256) / max(depth, 1) ) )   with the low 2 bits cleared
f         = increment x 36.8664 / 512
```

The divisor `/512` is not a free parameter: it is fixed by §2.1's OWN measured case. At `depth = 255` and
`rate = 0` the increment is 256, and §2.1 says that case is `0.144 Hz`; `256 * 36.8664 / 512 = 0.144`. The
same expression therefore holds at the one depth the document's derivation used and at every other depth.

**UNKNOWN, and now the sharpest open question in this document.** At the corpus's most common pair
(operand 3 = 47, operand 2 = 18) that law gives an LFO around **49 Hz** — not a musical vibrato.
`scratch/ff6/lfo_dist.cpp` prints the whole distribution: 207 of 300 sites land in the ~49 Hz bucket. So
either the per-tick dispatcher at ARAM `$042E` does NOT run at the SPC700 timer's `8000/(256-$27)` = 36.8664 Hz,
or those operand pairs are not what the census implies. **The operand-role fix does not depend on which**: a
6-bit mask applied to a value that is out of range at 292 of 300 sites is not a coincidence. §14 item 2's
question ("is `f = 0.144 x (rate + 1)` right?") is therefore **narrowed but not closed** — the law's SHAPE is
now read from the driver, and its ABSOLUTE SCALE is what a trace has to settle.

### 15.3 The depth law (§2.2), corrected, and the "71.5 cents" anchor RETRACTED

§2.2 records that the cents-per-depth-unit relation is **not established**, and that is still true. What
changed is which way the conversion leans, and one measurement was withdrawn.

**RETRACTED: "the cartridge's vibrato is 71.5 cents peak-to-peak".** That figure came from an autocorrelation
over the dense `216 uh` trace (`scratch/ff6/D/trace_216_dense.jsonl`) and it does **not** survive
re-measurement. Reading the same trace's per-voice `PITCH` directly: after excluding note changes and
portamento, the oscillating windows are carried by voices whose pitch moves by **1-2 register units**
(65315 -> 65322 over a ~1,400-frame half period) — on the order of **one cent**, not 71.5. The autocorrelation
was reporting a genuine regularity (r ~ 0.75) over a signal whose entire variance is about a cent, so its
"peak-to-peak" was noise amplified by a near-perfect fit. This is §10.2's aliasing lesson in the opposite
direction: there a stride hid a real modulation, here a fit invented an amplitude.

**Also superseded: the "5.46 Hz" rate figure**, and the "3.85 Hz" reversal-count figure before it. Both treat a
near-constant pitch series as an oscillation.

**Changed.** `ff6DepthToFf7` used to emit FF7 depth **70** (35.6 cents peak-to-peak) from that anchor — about
**35x** the excursion the trace supports. It now maps the corpus's common depth band onto FF7's own standard
`kFf7DefaultVibratoDepth` = **20**, which in `player.cpp`'s narrow branch is `65.1 * 20/128` = **10.17 cents
peak-to-peak** — a documented, hardware-calibrated figure — and scales deeper FF6 values toward the narrow
branch's ceiling. The clamp that keeps **bit 7 clear** is unchanged and remains the fix for the user's
"comically deep" report: bit 7 selects FF7's 840-cent range, a 13x jump no FF6 operand can be asking for.

§14 item 3 (the cents-per-depth-unit law) therefore **stays open**, with its bound stated rather than a law
claimed.

### 15.4 `$DB Tuning` (§12.1's "not established" row) is now established

FF6's `$DB` handler (ARAM `$174E`) is `d5 60 f7` (`mov $F760+x,a`) / `6f` (`ret`): **one operand byte into the
LOW byte of a 16-bit cell**, whose high byte is zeroed at voice init and by `$D3`, so the command is
**absolute**. The pitch routine at ARAM `$0554` adds `$F760`/`$F761` to the pitch register with a carry-aware
16-bit `adc`, so:

```
$DB n  adds  n/65536 OF THE PITCH REGISTER
cents = 1200*log2(1 + n/(65536*k))        k = the note's pitch-table entry / 4096
      = 0.293 cents per unit at the table's unity entry (4096)
```

**Measured over all 77 songs** (`scratch/ff6/db_tuning.exe`): 15 commands in 8 songs, **four distinct
operands — 1 x2, 2 x9, 4 x1, 254 x3** = +0.03, +0.05, +0.11 and +6.70 cents. FF7's `0xD8` is 1/16 semitone
(6.25 cents) per unit, so the three small operands round to zero units and emit nothing and only 254 reaches
one unit: **3 `0xD8` events in 1 song**, against 0 before. **This replaces §12.1's row for `$DB` and closes
§14's `$DB` gap**; the loss the target cannot express is that FF7's value is a flat interval while FF6's is
register-proportional.

### 15.5 Two corrections to §12.1's cross-system table

| field | §12.1 said | this round measured |
|---|---|---|
| rate unit | "6-bit code, 0-63" | **correct, but it is OPERAND 3, not operand 2** (§15.1) |
| depth unit | "not independent of rate — the same operand is the divisor" | **correct; the divisor is OPERAND 2** (§15.1) |
| rate law | "`increment = (rate + 1) x 256` at depth = 255, so `f = 0.144 x (rate + 1)`" | **correct only at depth 255**; the general form is §15.2, and the corpus's depths are 12..255 with the mode in the low band, so the collapse describes a minority of sites |
| `$DB` tuning | "not established" (§12.1 does not carry it; §11 lists `$DB` among the commands) | **established** — §15.4 |





