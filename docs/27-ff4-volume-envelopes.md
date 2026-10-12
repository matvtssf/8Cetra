# 27 — FF4's volume envelopes: what the driver actually programs, and how to convert it

**Status: the mechanism is research-complete, and the `0xDC` half of the conversion is IMPLEMENTED** (see
docs/17 section 17.9.55): the programs are read from the ROM, one `0xA9` ExpressionFade is emitted per
monotonic run, and across all 70 songs 62 use `0xDC`, 674 fades are emitted and every target is one of the
ROM's own levels. The **GAIN rate -> PSX rate fit is still open** (section 5.1), so the per-instrument
decay/release times are unchanged. Written because the user asked for it: *"all samples have no ADSR
applied to them. FF4 was a special case using Gain envelope for most of its default volume control only
switching to ADSR when notes were released. When converting FF4 to any other system, we should be trying to
convert that GAIN envelope to the equivalent ADSR ... what about the fade outs? ... Our biggest issue is we
need to understand how FF4's gain envelopes are programmed, so that will require research."*

Everything below was read out of the ROM driver and a real snapshot (`01 The Prelude.spc`): the driver is
at ROM `0x020687` → ARAM `0x0800`, the dispatch table at ARAM `$17ED` (16-bit handlers) with `$1849` as
the "handler present" bytes, and the DSP write routine at `$10E9` (`MOV $F2,Y / MOV $F3,A / RTS`).
Probe scripts: `scratch/ff4_envelope_handler.py`, `ff4_envelope_tables.py`, `ff4_envelope_programs.py`,
`ff4_envelope_consumer.py`, `ff4_envelope_level.py`, `ff4_gain_probe.py`.

---

## 1. There are TWO envelope mechanisms, not one

This is the finding that resolves the user's question. FF4 uses

1. **a hardware envelope** — the S-DSP's GAIN register, written only at note-on and at release; and
2. **a software envelope** — a byte program per voice, walked one step at a time, whose value is folded into
   the voice's VOLUME, not into any DSP envelope register.

They are easy to confuse because both are "the volume control", and only the second one is what `0xDC`
selects.

## 2. The hardware envelope: GAIN, in two places only

There are exactly two writes to a voice's GAIN register (`$x7`) in the whole driver:

| where | what it writes |
|---|---|
| note-on, `$0C56`–`$0C6D` | `SRCN ← $02C1+x`, `ADSR1 ← $FF`, `ADSR2 ← $E0`, then **`GAIN ← $02E1+x`** |
| release, `$0925`–`$0934` | **`GAIN ← $B1`** (or the value `0xDD` put there), then **`ADSR1 ← $00`** |

So a note is keyed on in **ADSR mode** with an instant attack and an *infinite 100 % sustain*
(`ADSR1=$FF`, `ADSR2=$E0`), and the GAIN written at note-on sits unused until something clears `ADSR1` —
which happens at release, and also at the end of a software envelope program (§3). `ADSR2 = $E0` is
sustain level 7 (100 %) with sustain rate 0 (never decreases), which is why the note does not fade on its
own: **all audible decay in FF4 is GAIN or software, never ADSR decay.**

`$02E1+x` is a per-voice GAIN byte. Read from snapshots it is always an **exponential decrease**
(`0xA0`–`0xB3`, i.e. mode `%101` with rate 0–19), and it differs per song and per voice:

```
01 The Prelude   $02E1 (stride 2, per voice): B3 A3 A3 A3 A3 A0 B3 B3
05 Prologue      A3 A3 A3 A3 A3 A3 A8 AD
08 Fight 1       A0 A0 A3 A3 AD A0 AD A0
04 Theme of Love A0 AF A3 A3 A0 A0 A8 AD
```

What is NOT yet established: **who writes the *initial* `$02E1` values.** In the driver, `$02E1` is written
only by `0xDD` (below), so the values seen at snapshot time were either set by `0xDD` commands in the song
or initialised by a loader routine that this round did not locate. That gap matters for converting the
default decay (it is the difference between "this instrument decays at rate 3" and "the song said so").

### `0xDD GainRelease` — the release rate, and it is a table lookup

Handler at `$0F2D`:

```
$0F2D: MOV Y,A
$0F30: MOV A,!$18C0+Y      ; the release-GAIN table
$0F33: MOV !$02E1+X,A      ; -> the voice's GAIN byte
$0F36: RTS
```

and `$18C0` is simply `A0 A1 A2 A3 … B7`: **operand = the exponential-decrease rate**, 0–23. So the
operand is not an ADSR field at all — it is the GAIN rate, and the default release (`$B1`, rate 17) is what
the release path uses when the song never sent `0xDD`.

## 3. The software envelope: `0xDC` selects a program of VOLUME levels

Handler at `$0F1E`:

```
$0F1E: ASL A                ; the operand is a PRESET INDEX, doubled for the 2-byte table
$0F1F: MOV Y,A
$0F20: MOV A,!$1D00+Y      ; a 16-bit pointer from the preset table
$0F23: MOV !$0320+X,A      ; -> the voice's pending envelope pointer, low
$0F26: MOV A,!$1D01+Y
$0F29: MOV !$0321+X,A      ; -> high
$0F2C: RTS
```

The `ASL A` matters and was missed on the first pass of this disassembly: songs use odd preset indices as
well as even ones, and reading the table at the index itself picks up a misaligned pointer and lands in the
middle of some other program. That mistake is what produced fade targets the ROM does not contain when the
conversion was first written (docs/17 section 17.9.55).

`$1D00` holds **pointers**, not levels: `F900, F91B, F98C, F9B0, F9FD, FA9E, FAD0, FADB, FAF9, FB24, …` up
to `$FBC2`. They point at envelope programs in the driver's data area, and the programs are sequences of
**volume levels** — ramps, staircases, dips and two-stage curves, ending in `0x00`:

```
$F91B: 26 28 2A 2C 2E 30 … 52 54          a linear ramp up (small steps)
$FA9E: 40 50 62 72 81 92 A0 B0 BF D0 E0 F0 FF   a fast ramp up
$FB83: 10 10 10 20 20 20 30 30 30 40 40 50 50 60 70 80 A0 C0 E0 FF 00   a staircase swell
$FB98: FF FF F0 F0 E0 E0 D0 D0 C0 C0 … 10 10   a descending ramp (a fade-out)
$FB24: DF E5 EB F1 F6 FF FA EF E8 E0 D6 D0 CA C5 C2 BD C0 C6 CC D3 DB 00   rise, fall, rise
$FB3A: FF FF FF FF FF 00                  a flat hold (no change) then end
```

The pointer is consumed by the stepper at `$11D0`–`$1210`:

```
$11D8: MOV A,!$0340+X      ; the voice's ACTIVE pointer (copied from $0320/$0321 at note-on, $0C3C)
$11DD: MOV A,!$0341+X
$11E6: MOV A,[$22]+Y       ; read the program byte and POST-INCREMENT the pointer
$11E8: BNE $1204           ; nonzero: a level to apply
$11EA: MOV !$0341+X,A      ; zero: end of program, clear the pointer
$11F7: MOV A,X / XCN A / LSR A / OR A,#$05
$11FC: MOV $F2,A / MOV $F3,#$00   ; ... and switch THIS VOICE to GAIN mode (ADSR1 <- 0)
$1204: MOV !$0360+X,A      ; otherwise park the level at $0360+x
```

and `$0360+x` is then **multiplied into the voice's volume** (`$134E`: `MOV A,!$0360+X` … `MUL YA` against a
per-voice factor), not written to an envelope register. That is what makes it a *volume/expression*
envelope: a per-voice level that the driver scales the voice's VOL register by.

So the two mechanisms are cleanly separated:

| | hardware GAIN | software program (`0xDC`) |
|---|---|---|
| where it lives | the DSP GAIN register | bytes at `$F900+` in ARAM |
| what it does | exponential decay of the envelope | a level multiplied into the voice's volume |
| set by | note-on (`$02E1`) and `0xDD`; engaged when `ADSR1` is cleared | `0xDC` selects it; the stepper walks it |
| shape | exponential decrease to silence | any sequence of levels: ramp, staircase, dip, tremolo |
| per | voice/note | voice/note, but a *program* the sequence chooses |

## 4. So what about the fade-outs?

The user's question was: fade-*ins* convert to expression fades — what about fade-outs? The answer is that
they are the same mechanism, and the command that carries them is already converted:

- **`0xF2` (volume set / fade)** is the explicit one, and it is already handled: `fade == 0` → FF7 `0xA3`
  Volume; `fade != 0` → FF7 `0xA9` ExpressionFade to the target volume
  (`core/src/codec/snes/akao_snes_v1.cpp:880`). It is direction-agnostic — the target volume is whatever
  the song wrote — so **a fade-out through `0xF2` already converts correctly today.**
- **`0xDC` (the program) is dropped today**, with a diagnostic that says the preset table "is not
  established anywhere here". It is established now (§3): a chain of volume levels over time. A
  **descending** program is a fade-out, and the conversion is the same one already used for `0xF2`: one
  `0xA9` per monotonic segment (a multi-segment program needs a chain, which is where the work is), ending
  at the program's final level — `0x00` meaning silence.
- **The hardware GAIN is not an expression fade and must not become one.** It is per voice and per note:
  the default exponential decrease (`$02E1`) and the release decrease (`$18C0[0xDD]`) both decay *to
  silence* independently of how long the note is held, and several voices do it at once. On the PSX that is
  the **articulation's ADSR**: `decay` for the default decrease and `release` for the release path, with
  **sustain level 0** because GAIN decays to zero rather than to a sustain level. The converter already
  emits `0xB2 AdsrReleaseRate` for `0xDD`, but with the *raw* operand — the GAIN rate — so that mapping
  needs a rate table rather than a cast.

The practical rule, which is the thing to implement:

| FF4 source | shape | PSX home |
|---|---|---|
| `0xF2` with a fade | volume ramp, either direction | `0xA9` ExpressionFade (already done) |
| `0xF2` with no fade | instant volume | `0xA3` Volume (already done) |
| `0xDC` program | one or more level segments | a chain of `0xA9`s (to do) |
| `$02E1` default GAIN | exponential decrease from note-on | ADSR **decay** to sustain 0 (to do) |
| release GAIN (`0xDD`) | exponential decrease at note end | ADSR **release**, rate mapped from the GAIN rate (partly done) |

Per instrument, which of the two applies is answerable **from the song**: if a track sends `0xDC`, its
diminishing is a program (→ expression fade); if it does not, the diminishing is the GAIN default at
`$02E1` (→ ADSR decay). The strings and the dbass the user named are exactly the two cases to check first,
and the check is one census per song over the decoded events plus the `$02E1` values above.

## 5. What is still unverified, and how to close it

1. **The S-DSP GAIN rate → time constant.** The mapping table (rate 0–23 → PSX decay/release rate) needs
   the hardware's own curve. It is documented in the S-DSP specification and measurable on an emulator; it
   is NOT derivable from the ROM alone. Until then the release mapping stays approximate, and any table
   should say it was fitted, not derived.
2. **Who writes the initial `$02E1`.** Locating that loader routine is what turns "the default decay" from a
   snapshot observation into a per-instrument table the converter can read from the ROM.
3. **The exact scale of the `$0360+x` level.** The multiply chain (`MUL YA` with `$0201+x`) means the
   program byte is a *factor*, not a final volume; matching the expression-fade targets to it needs that
   chain read end to end.
4. **How many `0xDC` operands the songs actually use**, and whether every pointer in `$1D00` is reachable —
   a census over the 70 songs' decoded events (the converter already decodes them, so this is one probe,
   not a disassembly).

## 6. What this changes about the current converter

`0xDC` is currently dropped with the note *"that preset table is not established anywhere here"*. That
sentence is now false: the table is `$1D00` → programs at `$F900+`, read above. The instrument ADSR is a
single hardcoded field set for all 22 instruments (`ff4AdsrFields`), which is why the user hears "no ADSR
applied" — the FF4 articulations all share one synthetic envelope, and the GAIN data that would
differentiate them is not read at all. Both are conversion work, not research work, and neither is done
here.

## 7. MEASURED: the intro of Main Theme is a CRESCENDO on hardware and a DECRESCENDO in our import

The user: *"FF4 Main Theme, can you measure the volume crescendo in the intro of the song in mesen and the
psf spu apps via mcp? it seems like the volume fades are going the wrong direction."* Measured on both
sides, and the direction IS inverted.

| side | how | the intro |
|---|---|---|
| **hardware** (Mesen 2 MCP, the `07a Main Theme` SPC) | `scratch/vol/hw_volume_sampler.py` sampling the S-DSP register file once per emulated frame from **frame 0**; the port opens in `Emulator::Initialize`, so the sampler must connect *while Mesen boots* — a launcher-gated sampler starts ~210 frames (3.5 s) late, which is what the first attempt lost | **RISING from silence**: voice 1 `3 → 7 → 13 → 18 → 21` over the first 4 s; voice 2 `0 → 5 → 9 → 14 → 16`; voices 0/3/4/5/6/7 enter from 0 at ~4 s. `MVOL` 64 and `EVOL` 35 are **constant**, so the fade is per-voice VOL, not a global one. |
| **ours** (PSF-SPU-Player MCP → `tools/spu_volume_trace.py`) | the imported `Main Theme` played by the PSX SPU: 611 `VOLL` writes over 12 s | **FALLING**: voice 1 `9631 → 4958` monotonically over the first 2.3 s, then held; voice 2 `4695 → 3691`. |

**The mechanism, and why the sign is what it is.** FF4's `0xF2` (this document's section 4) ramps the
**driver's per-voice volume** from wherever it currently is — and at a song's start that is *low or zero*,
which is what the hardware shows — up to the target. The converter maps that fade onto FF7's
`0xA9 ExpressionFade` (`akao_snes_v1.cpp:1090`), which ramps the **expression**, and the expression starts
at the player's default of maximum. So the hardware ramps `low → target` while we ramp `max → target`: same
target, opposite direction. The export says it plainly - track 6's intro is

```
tick 0    A3 Volume 67
tick 384  A3 Volume 15          <- the source's volume came DOWN to 15
tick 384  A9 ExpressionFade length 96 target 110   <- and our fade starts from expression 127
```

**THE FIX, AND WHY IT IS NOT A SIGN TO FLIP.** FF4's volume now rides the **expression** dimension for the
whole `0xF2` path, and the ramp's START is established explicitly:

* `0xF2` with `fade == 0` (a set) → `0xA8 Expression <volume>` (was `0xA3 Volume`).
* `0xF2` with a fade → `0xA9 ExpressionFade <len> <target>`, which ramps from wherever the expression is —
  and every `0xF2` above keeps that equal to the driver's own volume, so the ramp now runs from the source's
  current volume to the source's target.
* The first `0xF2` on a track first emits `0xA8 Expression 0`, because the driver's volume is 0 after reset
  (the hardware shows the intro climbing out of silence) while the player's expression starts at 127. That
  one event is the whole difference between a crescendo and a decrescendo.

Two reasons this is the right home for the value. `0xA9` is the only ramp opcode in the format, so the
quantity a fade can move *is* the expression — and that is exactly how the real FF7 songs write a fade-in
(docs/11 section 17: `A8 Expression 0` then `A9` targets climbing). And a **staircase of `0xA3 Volume` steps
was tried first and cannot work here**: `pushFf7` leaves `deltaTime` at 0 and the encoder writes deltas, so a
burst of future-tick events appended at the current tick all encode at tick 0. That was measured, not
assumed — the export carried 64 steps, every one at tick 0, while `AKSEQ_FF4_FADE_TRACE=1` showed the ticks
computed correctly as 6, 12, ... 384.

**Verified against the hardware capture the same way it was found** — our own playback, traced through the
PSF-SPU-Player MCP, in the same window:

| t | hardware voice 1 (of 127) | ours voice 1 (of 16383) | hardware voice 2 | ours voice 2 |
|---|---|---|---|---|
| 0.0 s | 3 | 0 | 0 | 0 |
| 1.0 s | 7 | 2308 | 5 | 1593 |
| 2.0 s | 13 | 4234 | 9 | 3130 |
| 2.5 s | 18 | 4958 (held) | 14 | 3691 (held) |
| 3.0 s | 21 | 4958 | 16 | 3691 |

Both rise, and both hold after the fade completes; the remaining voices enter from silence at ~3.5-4 s on
both sides. Before the fix ours fell (voice 1 `9631 -> 4958`). The acceptance files are
`scratch/vol/hw_intro2.tsv` (hardware, 1500 frames from 0) and `scratch/verify/psf-cache/ours5.12s.jsonl`
(ours), with `scratch/vol/analyze_volume.py` and `tools/spu_volume_trace.py` to print either.


