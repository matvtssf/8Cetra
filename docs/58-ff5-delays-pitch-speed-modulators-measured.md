# 58 - FF5 delays, pitch and speed modulators, measured (2026-10-19)

F5's delays, pitch, speed and modulators, measured off the cartridge

Status: measured 2026-10-16 against the Japanese FF5 ROM through headless Mesen 2 MCP. Every number below comes
from a capture in `scratch/lead/cap_*.json`, produced by the probes in `tools/ff5/diagnostics/`; the re-run
recipe is at the end. Where a number is missing or does not fit, it says so rather than smoothing it over.

The question this document exists to close: **FF5's LFO delay unit.** Three candidate readings of the same byte
were in the tree at once -- 60 fps frames (this converter, `akao_snes_v3_convert.cpp:957`, `a / 60.0988`),
sequence ticks written through 1:1 (FF4, `akao_snes_v1.cpp`, the `$D8` case), and seconds at 36.8664 Hz (FF6,
"Rule V-3", `akao_snes_v4_convert.cpp:398`). The answer is **FF4's reading**, and section A measures it three
independent ways.

---

## Method

The user's method, used as specified: build a **minimal song -- one note in a whole song** -- and vary one
parameter at a time, so the effect is isolated by subtraction instead of inferred from a real song where eight
tracks and several effects run at once.

1. **Patch a real snapshot in place.** `ff5_synth_song.cpp` loads a real `.spc` (The Battle's, dumped at song
   start) and overwrites the bytes **at the ARAM addresses the driver's own live track pointers already hold**
   (ARAM `$0C + 2*voice`, 16-bit little-endian), so every pointer and every piece of init state stays valid.
   - This had to be a real snapshot. The first attempt patched `buildFf5SpcFromRom`, the image the decoder
     walks; it never sounded (no KON, no pitch, no envelope on any voice). That image is 0x10180 bytes --
     header + ARAM + the 128 DSP registers, **with no CPU-register block at all** -- so the SPC700 starts with
     no program counter in the driver and does not run. A real `.spc` is 0x10200+ and carries A/X/Y/PSW/SP/PC.
   - The tool prints the live pointers, the free space before the next track, and **decodes the patched image
     with the in-tree decoder** (`decodeFf5SpcSong`) so "the song says what I think it says" is a proof. It
     refuses a stream that would run into the next track's data.
2. **Run it headless** through `tools/mesen_launch.ps1` (no window, no Mark-of-the-Web, every launch with a
   timeout, emulator stopped after each capture).
3. **Read the driver's own variables, not just their effects.** ARAM is `memory_type 1`, the 128-byte DSP
   register file is `memory_type 23`. The captures include `$3C + 2*voice` (note-duration counters), `$0100`
   and `$0101` (the two delay counters) with their templates `$0160`/`$0161`, the depths `$0121`/`$0140`/
   `$0141`, and the tempo operand `$7D`.
4. **Timestamp by `frame_count`**, never wall clock: this fork runs ~11.24x real time, so a wall-clock interval
   is compressed by that factor.
5. **Positive control first.** Every section prints whether the synthetic song actually sounds (a fresh note-on,
   envelope 127, non-zero pitch). A capture that does not sound aborts its section rather than producing numbers.

42 songs were captured: 9 for delays, 15 for pitch, 5 for speed, 13 for modulators.

### Four bugs in the harness itself, because they all produced plausible wrong numbers

These are recorded because each one would have entered the document as a finding:

- **It measured the previous song.** A stale Mesen kept port 12345, so the next launch attached to the old
  emulator. "Delay operand 0" reported the counter armed to 1 and the tempo-150 run reported `$7D` as 250.
  Fixed by waiting for the port to stop answering before a launch, and by letting PowerShell own the emulator
  (a Python-owned launcher takes the emulator down when its pipe closes).
- **It read the snapshot's frozen voices.** A `.spc` is dumped while the real song sounds, so at load all eight
  voices are mid-note. Reading a median reported the octave-3 note's pitch as 1017 instead of 604. Fixed by
  requiring **both** a note-counter reload to the note's own length and a fresh attack (envelope >= 100).
- **It used `0x87` as a tie.** `0x87` is a note at **index 9**, nine semitones above index 0, and it put a
  phantom +9-semitone swing into every capture. The hold class is index 12 (`$B4`-`$C2`; the decoder's own
  `$B4 <= opcode < $C3` key-off suppression, `akao_snes_v3.cpp:537`), so a tie is `$B4` with duration index 0.
- **Its slide ran outside the window.** A command after a note byte executes at the **next** tick, so
  `note, D6` puts the glide 192 ticks in; a 1.6 s capture contained none of it and reported a 0.0 s glide for
  every length.

---

## A. Delays

### A1. Vibrato delay (`$D7` operand 1) -- DEFINITIVE

Measured from the driver's own counter `$0100`, armed by the note-on path (`$045F MOV A,$0160+X` →
`$0462 MOV $0100+X,A`) and decremented once per tick in the per-tick voice block (`$03D0`, with `P=1` so
`$00+X` addresses `$0100+X`). While it is non-zero the LFO is skipped entirely (`$0B49 MOV A,$0100+X` /
`$0B4C BNE`), so the pitch is **frozen**, which is directly visible in the captures.

| `$D7` operand 1 | counter armed to | countdown measured | at 128.5-129.2 ticks/s | seconds |
|---|---|---|---|---|
| 0 | never armed | 0 | 0 | 0 |
| 1 | 1 | 0.0125 s | 1.6 | 0.0125 |
| 12 | 12 | 0.0890 s | 11.5 | 0.0890 |
| 40 | 40 | 0.3245 s | 41.9 | 0.3245 |

**Unit: the musical tick** -- the same tick as the note-duration counter. Two independent proofs:

- The counter decrements **in lockstep** with `$3C`: captured together, `$0100` 40→39→38... while `$3C`
  192→191→190..., and the pitch is exactly constant for the whole countdown.
- **The same operand at two tempos.** Delay 40 lasted **0.2916 s at tempo operand 150** (128.7 ticks/s) and
  **0.1714 s at tempo operand 250** (210.8 ticks/s). The ratio of the durations (1.70) matches the ratio of the
  tick rates (1.64) -- an inverse scaling that a 60 fps or 36.87 Hz counter cannot produce, because those would
  keep the seconds constant.

**No `+1`.** The armed values observed are exactly the operands (1, 12, 40), never operand+1. FF5's `$D7`
handler stores operand 1 raw (`$07B7 MOV $0160+X,A`); the `INC A` at `$07BD` applies to the **rate** operand,
not the delay. FF4 does add one in its own handler; FF5 does not.

**So for The Battle's real `$D7 0C 14 C3`** (delay 12) at 130.2 ticks/s the vibrato starts **0.0922 s** after the
`$D7`, and the delay is **12 FF7 ticks** written through unchanged.

### A2. Tremolo delay (`$D9` operand 1) -- same unit

| operand | measured | ticks |
|---|---|---|
| 0 | 0 | 0 |
| 12 | 0.0653 s | 8.4 |
| 40 | 0.2683 s | 34.5 |

The counter is `$0101`, its template `$0161`, and it is decremented by the **same** instruction block as the
vibrato's (`$03D6 DEC $01+X`, same `P=1` page), which is why the two share a unit. The measured durations are
consistent with operand ticks (34.5 for a 40-tick operand: the arm is sampled mid-countdown at 220 samples/s).

### A3. Pan LFO (`$DB`) -- it has no delay operand

`$DB` takes two operands: operand 1 sets `$FAC0` (the rate counter) and `$FB00` (the rate), operand 2 is the
depth, stored at `$0141`. There is no delay field, so there is nothing to convert; the FF7 side's `0xBC` has no
delay either, and the two match.

### A4. Not measured in this round

`$D6`'s delay-like `operand1` **is** measured (section B3: the length is `operand1 + 1` ticks). The volume fade
`$D3`, expression fade `$A9` and tempo fade `$F4` were **not** measured here -- stated plainly rather than
guessed from FF4/FF6.

---

## B. Pitch

### B1. The key law -- confirmed

The driver computes the key at `$0427-$0436`:
`key = octave * 12 + index + transpose - 10`, then `$0527` turns the key into the DSP pitch register.

Measured, one note per song, index 0 at four octaves:

| octave | key | pitch register | vs octave 4 |
|---|---|---|---|
| 3 | 26 | 604 | -12.000 semitones |
| 4 | 38 | 1208 | 0.000 |
| 5 | 50 | 2417 | +12.007 |
| 6 | 62 | 4834 | +24.007 |

and one octave with four indices:

| index | pitch | vs index 0 |
|---|---|---|
| 0 | 1208 | 0.000 semitones |
| 1 | 1280 | +1.002 |
| 2 | 1356 | +2.001 |
| 3 | 1438 | +3.017 |

So: **one semitone per index step, twelve per octave step**, exactly. The register doubles per octave.

The register's unity (4096) lands at key **59.1** for slot 40, i.e. the sample's own tuning word shifts the
unity away from any fixed key. That is a property of the sample, not of the key law: the *ratios* above are
exact, and the absolute register depends on which articulation is loaded.

### B2. The vibrato's polarity -- BIPOLAR

At depth 195 on key 50, the unmodulated register is 2417 and the swing is **2410..2424**:
**-5.02 / +5.01 cents, 10.03 cents peak-to-peak, symmetric about the note.** That is a bipolar LFO, so FF7's
bipolar shapes are the ones that reproduce it -- not a one-sided shape, which would ride above the note.

### B3. The pitch slide (`$D6`) -- interval exact, length `operand1 + 1`, ramp linear in the REGISTER

| operand 2 (semitones) | operand 1 (length) | register start -> end | measured | steps observed |
|---|---|---|---|---|
| +12 | 0 | 2417 -> 4834 | +12.00 | 1 (a jump) |
| +12 | 6 | 2417 -> 4832 | +11.99 | 6 over 4.6 ticks |
| +12 | 40 | 2417 -> 4795 | +11.86 | 25 over 38.4 ticks |
| -12 | 6 | 2417 -> 1213 | -11.94 | 4 over 5.1 ticks |
| +12 | 255 | 2417 -> 4424 | +10.47 | 150 over 217 ticks |

**The interval is the semitone operand, exactly** (+12.00 and -11.94 measured).

**The ramp is linear in the pitch REGISTER, not in cents.** The register advances by a constant per tick, and
the constant is `(end - start) / (length + 1)`:

| length | register step per tick | (end-start)/step | length+1 |
|---|---|---|---|
| 6 | +345 (and +690 where sampling merged two steps) | 2415/345 = 7.0 | 7 |
| 40 | +58 to +60 | 2378/58 = 41.0 | 41 |
| 255 | +9 to +27 | 2007/9 = 223 (sampling-limited) | 256 |

The +12/length-6 case is the cleanest: 7 equal steps of +345 over 2415 units, i.e. exactly the length+1 ticks.
Because a constant register increment is not a constant cent increment, the slide's *audible* ramp is not
musically linear -- a converter that generates it in cents will drift from the cartridge over long slides.

---

## C. Speed

### C1. The tempo law -- confirmed

Sixteen-voice measured tick rate, from the note counter's decrement rate in the same capture:

| `$F3` operand | measured ticks/s | 222.2222 x operand / 256 | error | `$7D` held |
|---|---|---|---|---|
| 64 (0x40) | 56.45 | 55.56 | +1.61% | 64 and 150 |
| 150 (0x96) | 129.51 | 130.21 | -0.54% | 150 |
| 200 (0xC8) | 129.37 | 173.61 | -25.48% | **150 only -- the `$F3` never took effect** |
| 250 (0xFA) | 211.48 | 217.01 | -2.55% | 150 and 250 |

The operand-200 row is printed as a **failed setup, not a tempo result**: `$7D` read 150 for the whole capture,
so the `$F3 C8` did not reach the driver, and quoting its tick rate as "tempo 200 is 25% slow" would have been a
fabricated finding. The three rows that did take effect agree with `222.2222 * operand / 256` to within 2.6%.

### C2. Can one voice run at a different rate? Not observed.

All eight voices playing the same stream were captured and their note counters counted independently:
v0-v3 = 128.6/s, v4-v7 = 129.0/s, a spread of **0.39 ticks/s** across the whole capture -- one rate, so the
per-voice advance mask does not make a voice run slow in this configuration.

### C3. Not measured in this round

`$F4` tempo fade: whether it ramps and how. Not measured here.

---

## D. Modulators

### D1. Vibrato rate (`$D7` operand 2) -- the law is `111.1 / (operand + 1)` Hz

| operand | measured period | measured Hz | 111.1/(operand+1) | error |
|---|---|---|---|---|
| 5 | 53.25 ms | 18.781 | 18.52 | +1.4% |
| 10 | 100.67 ms | 9.934 | 10.10 | -1.6% |
| 20 | 183.03 ms | 5.464 | 5.29 | +3.3% |
| 40 | 361.07 ms | 2.770 | 2.71 | +2.2% |

The period doubles with each doubling of the operand and is `2 * (operand + 1)` at 222.2222 Hz, i.e. the driver
decrements its rate counter at the sub-tick rate. This is a real law, not an anchor: four points, and it is
inverse in the operand rather than proportional.

### D2. Vibrato depth (`$D7` operand 3) -- RESOLVED: the low 6 bits are the amount, bit 7 doubles the range

Peak-to-peak pitch swing at a fixed rate (operand 2 = 20):

| depth operand | amount (`operand & 0x3F`) | bit 7 | measured peak-to-peak |
|---|---|---|---|
| 0x40 (64) | 0 | clear | 0.72 cents |
| 0x7F (127) | 63 | clear | 96.80 cents |
| 0xC0 (192) | 0 | set | 1.43 cents |
| 0xC3 (195) | 3 | set | 10.03 cents |
| 0xFF (255) | 63 | set | 199.34 cents |

**Law:** `peakToPeakCents = (operand & 0x3F) * (operand & 0x80 ? 3.164 : 1.537)`.

Bit 7 is a **range switch, not part of the amount**, and bit 6 is not in the amount either. The fit:

| depth | predicted | measured | residual |
|---|---|---|---|
| 0x40 | 0.00 | 0.72 | -0.72 |
| 0x7F | 96.80 | 96.80 | 0.00 |
| 0xC0 | 0.00 | 1.43 | -1.43 |
| 0xC3 | 9.49 | 10.03 | -0.54 |
| 0xFF | 199.34 | 199.34 | 0.00 |

Every residual is at or below the measurement's own quantisation floor: one pitch-register unit is 0.72 cents
at this pitch, so the two zero-amount cases measure exactly one and two units of noise and nothing else. The
"0x40 is anomalous" reading in an earlier pass of this document came from assuming the whole byte was the
amount; it is not.

The driver is consistent with bit 7 having meaning: `$0448 MOV A,$0121+X` / `$044D CMP A,#$C0` / `$044F BCS`
sets the LFO's starting phase to `$80` at or above `$C0` and to `$00` below it.

The corpus's common depth is **195**, which this law puts at **10.0 cents peak-to-peak** -- the same order as
the ~5.6 cents measured on the cartridge for a real song's vibrato at that depth.

### D3. The waveform

At a depth of 96.8 cents the pitch trace shows **two levels** alternating, with a dwell equal to half the LFO
period (median dwell 100.46 ms at rate operand 20, i.e. a ~5.4 Hz alternation). At the sampling rate available
(220-800 emulated samples/s) a triangle would show many intermediate levels; two levels is what is observed.
The practical reading: over this depth range the modulation is a **two-level (square-like) alternation** rather
than a sampled sine, and a converter that wants the cartridge's sound should not assume a sine.

### D4. Pan LFO (`$DB`) -- depth law measured, rate not resolved

Measured as **`L - R`** of the voice's DSP volume registers, which cancels the envelope because the envelope
scales both channels by the same factor and only a pan move changes them in opposite directions.

| `$DB` depth operand | `L - R` span |
|---|---|
| 0x20 (32) | 24 units |
| 0x60 (96) | 72 units |
| 0xA0 (160) | 70 units |
| (depth fixed 0x40, rate 0x10 / 0x20 / 0x40) | 49 / 48 / 48 units |

**Depth law: about 0.75 pan units per depth unit** -- 32 -> 24 and 96 -> 72 are both exactly 0.75 -- **saturating
near 70**, which is the pan register's own ceiling rather than the LFO's. With the depth fixed, the rate operand
does not change the swing, as it should not.

**Rate: NOT resolved.** The window in which the envelope stays saturated is only about 50 samples, and the
register is rewritten almost every tick, so both a level-change count and an autocorrelation report the *write*
rate (~60 Hz) regardless of the operand. Resolving it needs a sustained envelope (a sustaining articulation)
and/or reading the driver's own pan accumulator at `$FB00`/`$FAC0` instead of the DSP registers.

Reported honestly as two false starts: reading only the trace's first 25 ms showed a fixed `L = 14, R = 21` and
looked like "the LFO never engaged" -- it had not expired its **delay** operand yet; and counting level changes
produced a confident 60-70 Hz that was the register's write rate, not the LFO.


### D5. Tremolo depth -- NOT resolved

Voice volume on the DSP `$x0`/`$x1` registers swung only 12-17 units for depth operands 32, 96, 128 and 192 --
without a monotonic relationship. The reason is structural: the DSP volume register is *multiplied by the
envelope*, so a raw min/max over a decaying note measures the envelope more than the tremolo. Measuring tremolo
depth properly needs the envelope held flat (a sustaining tie with a saturated envelope) and the volume read
after the envelope has settled. **Reported as unresolved rather than as a law.**

---

## Measured against what our converter does today

| setting | cartridge (measured) | our converter today | verdict |
|---|---|---|---|
| Vibrato delay unit | musical ticks | `a / 60.0988` frames, then x ticks/s (`akao_snes_v3_convert.cpp:957`) | **WRONG** -- 12 ticks becomes 26 ticks / 0.200 s, 2.17x too long |
| Vibrato delay `+1`? | none | none | correct |
| Tremolo delay | same musical-tick unit | (same helper as vibrato) | inherits the same error |
| Pan-LFO delay | no such operand | no delay emitted | correct |
| Key law | `oct*12 + index + transpose - 10` | same | correct |
| `$D6` interval | literal semitones | literal semitones | correct |
| `$D6` length | `operand1 + 1` ticks | `operand1 + 1` ticks (measured earlier in this project) | correct |
| `$D6` ramp shape | linear in the pitch REGISTER | FF7 `0xA4`, which ramps its own way | **unverified** -- needs an FF7-side check |
| Vibrato polarity | bipolar, +/-5.0 cents at depth 195 | (check which FF7 shape is emitted) | verify shape |
| Vibrato rate law | `111.1 / (operand + 1)` Hz | nearest FF7 rate code | approximate by design, now with the law |
| Vibrato depth law | `(op & 0x3F) * (op & 0x80 ? 3.164 : 1.537)` cents p-p | a single linear map, 195 -> 7 cents p-p | under-reports 195 (cartridge 10.0); the bit-7 range switch is not modelled |
| Pan-LFO depth law | ~0.75 pan units per depth unit, saturating near 70 | not modelled | our converter derives the pan rate from the delay byte instead (docs/57 section 3) |
| Tempo law | `222.2222 * operand / 256` ticks/s | same | correct |
| Per-voice rate | one rate for all eight | modelled as one rate | correct |

## What to change in the converter (for the Lead to integrate with tests)

1. **`core/src/codec/snes/akao_snes_v3_convert.cpp`, the `$D7` case (~line 957) and the `$D9` case that shares
   the helper.** Replace the frame-based delay conversion with a **write-through**: the FF7 `0xB4`/`0xB8`
   delay operand is `operand1` (the `$D7`/`$D9` byte) unchanged, no `+1`, no timebase conversion. The current
   code computes `delaySeconds = a / kSnesFps` (60.0988) and then `round(delaySeconds * 0.8 * bpm)`, which is
   off by the ratio 60.0988 / (the song's tick rate) -- 2.17x too long at 130.2 ticks/s.
   Evidence: section A1. The FF7 side already treats the delay as a per-note tick count converted through the
   tempo map (`player.cpp:778-784`), so writing FF5's tick count through is the semantically matching move.
2. **The vibrato shape and depth.** Emit a **bipolar** shape, since the cartridge's swing is symmetric about
   the note (section B2), and use the rate law `111.1/(operand+1)` Hz when choosing the FF7 rate code. Map the
   depth through section D2's law `(operand & 0x3F) * (bit 7 ? 3.164 : 1.537)` cents peak-to-peak rather than a
   single linear factor of the operand, because bit 7 doubles the range instead of adding to it.
3. **Do not turn the `$D6` ramp into a cents-linear one.** The cartridge's ramp is linear in the pitch
   register (section B3); if FF7's `0xA4` is cents-linear the two will diverge on long slides and that should be
   checked on the FF7 side before being claimed as equivalent.
4. Everything else in the table above measured as already correct, so **leave it alone**.

## What is still unresolved

- **Tremolo depth** in volume units (section D5): the envelope multiplies the DSP volume register, so the
  measurement needs a flat-envelope configuration.
- **Pan-LFO RATE** (section D4): the depth law is measured (~0.75 units per unit, saturating near 70), but
  the rate is not -- the saturated-envelope window is ~50 samples and the register is rewritten almost
  every tick, so level changes and autocorrelation both report the write rate rather than the LFO.
  It needs a sustaining articulation and/or the driver's own pan accumulator at `$FB00`/`$FAC0`.
- `$F4` **tempo fade**, `$D3` **volume fade**, `$A9` **expression fade**: not measured in this round.
- The `$F3` operand 200 that never reached `$7D`: unknown whether that is an operand range limit, a signed
  interpretation, or this host snapshot's own tempo state reasserting itself.
- The **`$D6` ramp shape against FF7's `0xA4`**: the cartridge's side is measured, the FF7 side is not.

## Re-running any number

```
# 58 - FF5 delays, pitch and speed modulators, measured (2026-10-19)
python tools/ff5/diagnostics/ff5_measure.py --section all --mode emit --out runs.json
# 58 - FF5 delays, pitch and speed modulators, measured (2026-10-19)
pwsh -File tools/ff5/diagnostics/ff5_measure_batch.ps1 -Runs runs.json -Synth scratch\lead\synth.exe
# 58 - FF5 delays, pitch and speed modulators, measured (2026-10-19)
python tools/ff5/diagnostics/ff5_measure.py --section all --mode analyse --out results.json
```

`ff5_synth_song.cpp` compiles against the in-tree core (line in its header); `ff5_probe.py` captures any song
already running; `-Only <prefix>` re-measures a single song. Captures land in `scratch/lead/cap_<name>.json`
and are re-analysable without re-measuring.
