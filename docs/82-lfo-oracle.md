# 82 — The LFO oracle: every modulator in every AKAO driver, measured

**Purpose.** One document that answers, per driver: what modulators exist, what every operand byte
means in ticks / Hz / cents / units, which waveforms each driver can produce, how modulators start,
restart and compose — and what to write when converting a modulator from any driver into any other.
It exists so that a vibrato bug report has a place to be wrong against: every claim here is either
measured with a cited command or marked open.

**Method.** PS1 drivers (FF7/FF8/FF9) are measured by running the **unmodified game driver** in
`PSF-SPU-Player`'s headless SPU tracer: `tools/lfo_oracle/make_ff7_lfo_fixture.py` builds minipsf
fixtures whose sequence region is overwritten with hand-built sweeps (one long note per case, one
case per operand value), and `psf_spu_trace.exe <song> <out.jsonl> <seconds>` records every SPU
register write with its sample position. The SPU PITCH register is 12.12 fixed point, so any two
values give exact cents (`1200·log2(a/b)`); VOLL/VOLR give tremolo and pan directly. SNES drivers
(FF4/FF5/FF6) are measured through the headless Mesen 2 rig (docs/23, docs/58) and the driver
disassemblies in docs/24/44/49; NES drivers through the APU traces in docs/43.

Evidence tags, as docs/32 uses them:

| tag | meaning |
|---|---|
| **[M]** | measured in this repository on this machine, command cited |
| **[C]** | code reading — a fact about our source at a named location |
| **[D]** | driver reading — the driver's own data or disassembly |
| **[U]** | unverified, with what would settle it |

---

## 1. FF7 (PlayStation, AKAO VERSION_1_0) — fully measured

Every number in this section is [M] unless tagged otherwise. Fixtures:
`scratch/lfo/ff7_*.minipsf` + `ff7_manifest.json` (regenerate with the tool above; the template is
`FF7PSF/105 Tifa's Theme.minipsf`), traces `scratch/lfo/ff7_*.jsonl`, traced 2026-10-18.

### 1.1 The two clocks

| clock | law | evidence |
|---|---|---|
| **effects / LFO clock** | **243.858 Hz** — the driver's timer reload `0x43D1` = 17361 at the PS1 SDK's RCnt2 prescaler: 33 868 800 / 8 / 17361 = 243.858. **Measured 243.65 ± 0.2 Hz** (median interval between the driver's steady-state PITCH rewrites = 181.0 samples @ 44.1 kHz; `[M]` ff7_rate.jsonl). The clock is **tempo-independent** — identical cadence at tempo 8760 and 65535 (`[M]` ff7_tempo.jsonl). | [M]+[D] |
| **sequencer tick clock** | **ticks/s = tempo / 257.99** (tempo = the `0xE8` u16). Measured case periods at six tempo words (8760→65535) give tempo/tick-rate = 257.8–258.6 (`[M]` ff7_tempo.jsonl). Equivalently **BPM = tempo / 206.4** at 48 ppqn. The public wiki constant `tempo/214.998204` is **4.2 % off** against this measurement; note 257.99 × 24/25 = 247.7 and 214.998 × 1.2 = 258.0 — the ratio to the effects clock is exactly 25/24, an unexplained but reproducible factor (`[U]` mechanism, `[M]` value). | [M] |

**Rate law (all three LFOs).** The LFO advances **one table entry per `rate` effects clocks**:
measured write cadence = `rate × 181` samples for rate 1..12 at tempo 65535 (`[M]` ff7_rate.jsonl).
One cycle of shape *s* is therefore

```
period_s = loop_entries(s) × rate / 243.858        f_Hz = 243.858 / (loop_entries(s) × rate)
```

Larger rate = **slower**. `rate` is *not* a sequencer tick count (the cadence did not scale with
tempo — docs/32 §3.3's tempo-independence, now explained) and *not* literal Hz (the literal-Hz
reading in old player code was wrong; the current `lfoRateHzForCode` model form is right).

### 1.2 The 16 waveforms — read from the driver's own tables

The driver stores 16 int16 tables plus a 16-entry pointer table. Both were located and dumped from
the driver inside `FF7PSF/Final Fantasy 7.psflib` (image offsets: table data 0x3A844…, pointer table
**0x3ADCC**) `[D]`, and every form was then **rendered by the real driver and measured**
(`[M]` ff7_form.jsonl, depth 48, base 1362): the measured staircase matched the decoded table
entry-for-entry for every form. Table format: entries until the control triple `0, 0, N`; the loop
restarts at `entry(control_index + N/2)`. 0x8000 = full scale.

| form | entries | loop from | shape (decoded [D], confirmed [M]) |
|---|---|---|---|
| 00 | 8 | 6 | ramp 8191/−8191 → 16383/−16383 → 24575/−24575, then loop **{32767, −32767}** — bipolar square with a 6-step depth fade-in |
| 01 | 2 | 0 | **{32767, −32767}** — pure bipolar square, no ramp |
| 02 | 7 | 5 | ramp 8191/0 → 16383/0 → 24575/0, then loop **{32767, 0}** — **one-sided UP square** with fade-in |
| 03 | 3 | 1 | {32767} head, loop **{0, 32767}** — one-sided UP square, no ramp |
| 04 | 7 | 5 | ramp −8191/0 → … → −24575/0, then loop **{−32767, 0}** — one-sided DOWN square with fade-in |
| 05 | 3 | 1 | loop **{−32767, 0}** — one-sided DOWN square, no ramp |
| 06 | 156 | 117 | **sine with amplitude ramp**: four growing sub-cycles over 117 entries (peaks 8191 → 16383 → 24575 → 32767), then a 39-entry full-scale sine loop. The common game form. |
| 07 | 39 | 0 | one full-scale sine cycle (the tail of 06), no ramp |
| 08 | 64 | 48 | triangle with a 48-entry growing ramp, 16-entry triangle loop |
| 09 | 16 | 0 | plain 16-entry triangle, no ramp |
| 0A | 80 | 60 | sine variant with a 60-entry ramp, 20-entry loop |
| 0B | 20 | 0 | plain 20-entry sine/triangle variant |
| 0C | 256 | 0 | 256-entry pseudo-random noise |
| 0D | — | — | **alias of 09** (pointer table entry 13 = entry 9) [D] |
| 0E | — | — | **alias of 08** (entry 14 = entry 8) [D] |
| 0F | — | — | **alias of 09** (entry 15 = entry 9) [D] |

Corrections this settles against the previous transcription in `core/include/akseq/play/lfo_forms.h`:
**the shipped tables were essentially right** — every form's values and loop segment match the
driver's pointer-table regions (an earlier draft of this document claimed the assignment was wrong
for 01/07/09/0B; that claim came from a first-occurrence search artifact in the verification script
and is retracted here). The only data delta: form 00's ramp is missing its leading +8191 entry (the
driver's form 00 is `8191, −8191, 16383, −16383, 24575, −24575, 32767, −32767`, loop from entry 6;
ours starts at −8191 and loops from 5 — the loop pair {32767, −32767} is the same, so only the
fade-in's first step differs). The 13-vs-16 chart question of docs/32 §9 is **closed**: 13 tables
plus three pointer aliases (0x0D/0x0F → 0x09, 0x0E → 0x08), confirmed from the binary. **Corpus
usage**: FF7 songs use shapes 6 (×1065), 1, 5, 3, 0, 0x0A — docs/10 §10.4 census.

**Two clocks, measured.** The pitch *write* cadence and the LFO *step* cadence are not the same
clock: writes arrive at 181-sample intervals (243.86 Hz), but form 06's audible cycle is 6378
samples = 144.6 ms (6.92 Hz) — 39 table entries at 163.5 samples/entry (269.7 Hz) — while form 09's
cycle is exactly 16 × 181 samples. The measured steady value sequence *is* the table's loop through
the integer depth law, sampled by the write clock, with a beat pattern where the two clocks disagree
(`[M]` ff7_form.jsonl: value-change intervals of 181/122/59 samples). The practical consequence for
a model that steps one entry per tick: form 09 and friends reproduce exactly at 243.86 Hz, form 06
renders 9.6 % slow. The implementation carries a measured per-form effective loop (form 06 → 35.2
write-steps) rather than resolving the driver's internal clocking, which stays open in §8.

**Why vibrato "fades in" (the depth ramp).** The ramp is **table data, not a setting**: forms
00/02/04/06/08/0A begin with 6–117 entries whose amplitude grows from zero to full, so at rate 1 the
vibrato reaches full depth after 6–117 × 4.1 ms ≈ 25–480 ms of *gradually deepening* wobble; forms
01/03/05/07/09/0B/0C have **no ramp** and do snap on at (nearly) full depth. The delay operand is
separate: it is the silence **before** the LFO starts at all. A musician timing the swell "to the
beat" is choosing delay + rate so that `delay×tick + ramp_entries×rate×(1/243.858)` lands where they
want; there is no beat-aware logic in the driver. [M: the form-6 trace shows sub-cycles +6/−4 →
+14/−8 → +20/−11 → +28/−15 growing over the 117-entry head; ff7_form.jsonl]

### 1.3 Depth — the bit-exact law

Let `pitch` be the voice's current SPU PITCH register, `d` the raw 0xB5 byte, `v` the table value
(−32768..32767). The driver computes (integer arithmetic, `>>` arithmetic floor):

```
depth16 = ((d & 0x7F) × ((pitch × 15) >> 8)) >> 7        if d < 0x80
depth16 = ((d & 0x7F) × pitch)              >> 7        if d ≥ 0x80   (bit 7 = coarse mode)
offset  = (depth16 × v) >> 16
written = offset < 0 ? offset : offset × 2             (positive offsets doubled)
```

Verified against the traced registers **to the unit** at depth 48 (+28/−15 vs +28/−15), depth 127
(+76/−39 exact) and depth 0xFF (+1350/−676 exact) `[M]` ff7_depth.jsonl; the same law is documented
from FF8's disassembly in docs/64 §6.4. Consequences:

- **Depth is pitch-relative** (cents roughly constant across the keyboard): the excursion scales
  with `pitch`. The old wiki reading "bit 7 = ±50 vs ±700 cents" is **wrong**: bit 7 is a ×17.07
  coarse range (15/65536 → 1/256 of pitch per unit), measured pp at base 1362: 115 units at d=127
  vs 2026 at d=0xFF.
- **The waveform is asymmetric by design**: positive offsets are doubled, so the audible swing sits
  ~2:1 sharp-over-flat around the note (mean ≈ +⅓·pp). A converter that renders a symmetric LFO
  loses this — the note sounds centred when it should sit slightly sharp.
- Cents per depth unit at base 1362: ≈ 1.46 c p-p (0.9 × d units; one unit = 1.272 c there).
  Our player's `centsRange = 65.1`/`840.0` model approximates this at one pitch only and loses the
  doubling — replace with the integer law.

### 1.4 Delay — ticks, counted from key-on

`0xB4` operand 1 is a delay **in sequencer ticks, counted from the note's key-on**, not from the
opcode's own tick: measured first-deviation = `delay / (tempo/257.99)` + ~0.02–0.06 s (the ramp's
sub-unit head) at both tempo words (`[M]` ff7_delay_t*.jsonl: d=24@17520 → 0.3548 s vs 0.3534
predicted; d=96 → 1.4152 vs 1.4136). During the delay the voice's pitch register stays at the plain
note pitch (frozen LFO). **The delay restarts at every key-on**: with delay 96, five consecutive
10-tick notes never wobbled (`[M]` ff7_short_t*.jsonl). docs/32's recording-based restart rule is
confirmed from the driver itself.

### 1.5 Phase

The LFO **resets to table entry 0 at every key-on**: the first pitch write of each form case equals
exactly entry 0's offset for that case's form (six forms, six matches) `[M]` ff7_form.jsonl. The LFO
is not free-running across notes. (An armed-but-delayed LFO writes the plain pitch until the delay
expires, then starts from entry 0.)

### 1.6 Tremolo (`0xB8`/`0xB9`/`0xBA`)

- Same LFO machinery: same clock, `rate` = effects clocks per entry, same form tables, same ramp
  behaviour (`[M]` ff7_trem_rate.jsonl: cadence = rate × 181 samples).
- Depth: `vol = base × (1 ± depth/128)` — measured pp/base = **depth/64 exactly** for depths 4…120
  (pp 472 at d=4 → 14174 at d=120, ratio 118.1/7559 = 1/64.0) `[M]` ff7_trem_depth.jsonl. This is
  the docs/64 `(operand & 0x7F) << 8` scaling confirmed at register level. Bit 7's coarse mode is
  **[U]** for tremolo (one data point, mechanism unresolved).
- The delay operand behaves like vibrato's (per-note, from key-on) — inferred from the identical
  operand layout and the shared block structure; **not separately measured** `[U]`, settle with one
  short-note fixture.

### 1.7 Pan LFO (`0xBC`/`0xBD`/`0xBE`)

- **No delay operand** (two operands: rate, shape) — matches docs/64's handler map.
- Same clock/rate machinery. Measured depth swing (centred pan, base vol 7559): pp(L−R) ≈
  100 × depth units for depth 32…127 (6428 at d=64, 12858 at d=127), i.e. a per-side swing of
  ≈ `depth/302` of the base volume at that gain `[M]` ff7_pan_depth.jsonl. The SPU pan law between
  L and R is a driver table (docs/64 §8.4.1), so the audible swing is table-shaped; the exact FF7
  pan table extraction is **[U]** (recipe: locate `panLaw[256]` in the psflib image; the FF8
  address is in docs/64).
- Small depths are quantised hard by the pan registers (d=8 → pp 716 ≈ ±1.5 units).

### 1.8 What this changes in our model (implementation ledger)

| item | was | now (measured) | where | state |
|---|---|---|---|---|
| rate law | `kAkaoVibratoRate1Hz = 6.25 / code` | `243.858 / (loopLen × code)` — the loop length is part of the law | the player's shape-aware form already had it; the **converters** were the bug | **SHIPPED**: every converter (FF4/FF5/FF6/NES) now emits loop-aware codes — the FF4 14× buzz is fixed (commit 59eabf4) |
| form tables | 13 transcribed arrays | driver pointer-table dump (§1.2): **shipped tables were essentially right**; only form 00's ramp misses its leading +8191 | `lfo_forms.h` | form 00 delta noted; [U] whether worth regenerating (loop pair identical) |
| depth | `centsRange` 65.1/840 by bit 7 | integer law §1.3 incl. doubling | `player.cpp` applyModulation | **SHIPPED** (51f4218) |
| delay | per-note from key-on | confirmed from the driver | `player.cpp` | already right |
| phase | per-note restart | resets to entry 0 | `player.cpp` | already right |
| tremolo | `vol × (1 ± depth/128)` | measured identical (§1.6) | `player.cpp` | already right |
| tempo | `tempo/214.998204` (wiki) | `tempo/257.99` ticks/s against the real driver | internal tempo map self-consistent | recorded; only matters for driver-exact ms |

### 1.9 Conversion laws into FF7 (the exporter's table)

| source | rate | depth | shape | delay |
|---|---|---|---|---|
| FF7 native | code | byte | index | ticks |
| FF8/FF9 native | same vocabulary (§2) | same law (§2) | 13 shared tables + 3 FF8-only | ticks |
| FF4 `D8` | f = 214/r Hz [M docs/32] → `code = round(243.858/(f×loop))` with the chosen shape's loop | absolute-register offset, unipolar up [M docs/32] → shape 02/03 + depth from the note's pitch via §1.3 inverse | 02 (measured staircase≈ramped square) | operand+1 ticks [M docs/32] |
| FF5 `D7` | f = 111.1/(op+1) Hz [M docs/58] | cents = (op&0x3F)×(bit7?3.164:1.537) p-p [M docs/58] → invert §1.3 at the note's pitch | measured two-level square, bipolar → **01** | raw ticks (no +1) [M docs/58] |
| FF6 `C9` | **measured 2026-10-19**: `f = 102.63 / raw[1]` Hz, independent of raw[2] and of tempo (§3.1) | p-p = `0.7276 × (raw[2] & $3F)` units at C4, **pitch-relative** (§3.1) | triangle, unipolar up → **09** preferred, 0B/0 when the target's rate grid cannot hold the frequency | music ticks (identity in the model's tick domain) [M §3.1] |
| NES FF2/FF3 | 60.0988/(2×halfFrames) Hz | period-linear: 1200·log2((p+d)/p) c p-p per note | square in period space → 03 (up-only per the hardware trace) or 01 | frames×3.2 ticks |
| FF1 | — | envelope zigzag ±4/15 | → tremolo 01 | — |

---

## 2. FF8 (VERSION_3_1) and FF9 (VERSION_3_2) — confirmation measurements

The user's working assumption — "FF8 and FF9 follow FF7's LFO system" — is **confirmed on every
axis we can measure**, with one numeric difference that matters:

| axis | FF7 | FF8 / FF9 | evidence |
|---|---|---|---|
| opcode vocabulary | `B4/B5/B6`, `B8/B9/BA`, `BC/BD/BE`, `DD/DE/DF` | identical (docs/77 §2) | [D] |
| wave tables | 13 tables + 3 aliases | shapes 1–12 byte-identical; 0/13/14/15 are FF8-specific (docs/64 §8.4) | [D] |
| depth law | §1.3's integer law | **the same law**, read from the FF8 driver at `0x8001CE14`/`0x8001D164`: `depth16 = ((d&0x7F) × ((pitch×15)>>8))>>7`, bit `0x8000` coarse mode, offset `(depth16×v)>>16` (docs/64 §6.4) — and that law reproduces FF7's registers to the unit (§1.3) | [D]+[M-FF7] |
| effects/LFO clock | **243.858 Hz** (`0x43D1`) | **240.000 Hz** (`0x44E8`): measured write cadence 184 samples = 239.67 Hz in both the FF8 and FF9 rate fixtures (`[M]` scratch/lfo/ff8_rate.jsonl, ff9_rate.jsonl; matches docs/63 §63.8.2's RCnt2 arithmetic exactly) | [M] |
| sequencer tick | tempo/257.99 | tempo × 240/65536 (docs/63 §63.8.1, driver-measured) | [M-FF8] |
| pan LFO | no delay operand | same (docs/64: `BC` has no delay field) | [D] |
| rate fades | — | `DD/DE/DF` are DEPTH fades (closed, docs/64 §6.6); FF9's `E4/E5/E6` remain [U] | [D] |

So: a conversion written against FF7's laws is correct for FF8/FF9 **except the clock constant**
(243.858 → 240.000; a 1.6 % rate error if ignored) and the three FF8-only form tables. Fixture
caveat recorded honestly: the confirmation traces were taken by patching the songs' own `B4/B5`
operands inside dense mixes, so the per-form waveform match for FF8's exclusive forms 0/13/14/15 is
**[U]** (docs/64's starting-value transcription stands unconfirmed by us); isolating them needs a
solo-voice fixture or the driver's decompressed image.

---

## 3. FF4 / FF5 / FF6 (SNES) — current state of evidence

**The rig, and it works on this machine again (2026-10-19).** The SNES twin of the PS1 measurement is
`tools/lfo_oracle/measure_spc_lfo.py` polling the S-DSP registers over the Mesen 2 MCP while an `.spc`
snapshot plays. The trusted headless build is
`F:\InfinityTester\SNES Version\mesen-mcp\bin\win-x64\Release\Mesen.exe` (`DOTNET_ROOT`
`F:\InfinityTester\SNES Version\.dotnet`); `C:\InfinityTester` was the former location and is gone, so a
script that still names it fails loudly instead of finding nothing. Check
`Get-Item <exe> -Stream Zone.Identifier` before every launch (AGENTS.md forbids a Mark-of-the-Web
binary), launch with `--testRunner --timeout=<s>` (headless; `--help` starts an emulator with no ROM, so
read `tools/mesen_launch.ps1` instead of asking it), and never call the MCP `load_rom`.

**Four things about this fork decide whether a trace is a measurement at all, all learned the hard way:**

1. **Call `start_apu_trace` on the connection's first request.** In headless mode there is no audio
   device, so `AudioPlayerHud`'s silence auto-advance fires on every track and the audio player RELOADS
   the console after `AudioPlayerSilenceDelay` (~5 s). That reload resets `frame_count` and the DSP state
   and looks exactly like a driver bug. `start_apu_trace` sets `ApuRegisterTrace::suppressTrackAdvance`
   and pins the track; the trace never sees a reload and the process lives for the whole `--timeout`.
2. **Timestamp by `frame_count`, never wall clock.** `--testRunner` sets `EmulationFlags::MaximumSpeed`,
   so the fork runs 9.1–9.9× real time and wall time is 9–10× slower than emulated time; an earlier
   round's wall-clock trace is precisely what produced the retracted 6.14 Hz / 0.163 s and the dead
   `kFf6LfoStepHz = 2359.45`. Emulated seconds = `frame_count / 60.0988` (NTSC SNES), and 12–16 polls per
   emulated frame are obtainable at ~8,000 polls/s over one socket.
3. **Connect before the ROM settles.** The MCP server starts in `Emulator::Initialize`, before
   `TestRunner` loads the `.spc`, so a client that launches the process itself can connect at frame 0–20
   and capture the driver's whole run. A late connect (frame ~143) caught the fixture's note tail and
   produced a trace with the note already over; that is why `scratch/lfo/trace_invalid_late_connect_*` is
   kept beside the good traces.
4. **Poll the registers at decimal addresses over one socket** (docs/48): `memory_type 23` is the 128-byte
   S-DSP register file, `memory_type 21` is ARAM, and the fork answers `result.data` (some builds answer
   `value`); responses must be matched by `id` because the server may push unsolicited lines.

The FF6 measurement used exactly this protocol: 43 frame-stamped traces of 113 one-note fixtures built by
`tools/lfo_oracle/snes_lfo_sweeps.cpp` onto the user's **unmodified** `FF6SNES/316 The Prelude.spc`
(driver, tables, sample bank and DSP byte-identical to the base; every fixture re-probes as FF6, every
`$C9` operand reads back the value its name claims, and the eight live track cursors are asserted on the
new song). Traces, fit scripts and the per-fixture table live in `scratch/lfo/` (fixtures are never
committed); the laws are §3.1 below and the gate is `tests/ff6_lfo_measured_law`.

FF4 (docs/24, docs/32 §2.1 — Mesen-measured): vibrato `D8 d r x` unipolar-up staircase,
f = 214±1/r Hz, depth ≤0.52×x cents p-p above the note, delay = operand+1 ticks, cadence every 2
driver ticks at 214.6 Hz; tremolo `D7`/pan `D9` share the block structure (rate law measured only
for the vibrato) `[U]` — Mesen fixtures for these two are the top SNES gap.

**The FF4 "inconsistent vibrato" report, root-caused and fixed.** The converter emitted FF7 shape 2
(a 2-entry loop) but computed the rate code with shape 6's 39-entry-loop law, so the standard
r = 50 vibrato rendered at ~60.9 Hz — a 14× buzz — on the real driver and in our player alike. With
the measured rate law (cycle = loop × rate / 243.858) the loop-aware code is 28 (4.35 Hz, +1.3 %),
and the "unavoidable 24 % rate loss" of docs/32 §4 disappears for the shape-2 path (commit 59eabf4).

FF5 (docs/58 — Mesen-measured): vibrato `D7 delay rate depth`, delay = raw ticks (no +1), rate =
111.1/(op+1) Hz, depth = (op&0x3F)×(bit7?3.164:1.537) cents p-p, bipolar two-level square; tremolo
depth `[U]`; pan LFO `DB rate depth` (no delay), depth = 0.75 pan units/unit, rate `[U]`.

FF6 (docs/49/50 — **re-measured 2026-10-19; §3.1 is the measurement and it CORRECTS the operand-role
reading docs/49/50 carried**): vibrato `C9 delay op2 op3`, where **op2 = raw[1] is the FREQUENCY knob**
(`f = 102.63 / op2` Hz, tempo-independent) and **op3 = raw[2] & $3F is the AMPLITUDE knob** (a
pitch-relative p-p of `0.7276 × op3` register units at C4, ≈0.783 cents/step). The driver's `$F7C0`
increment `max(4, ((op3+1)×256/op2) & ~3)` is real but sets the AMPLITUDE, not the frequency; the
"3.366× timer conflict" was a wall-clock artefact and is closed. The waveform is a TRIANGLE, unipolar up
from the note's own pitch. `$CB` tremolo shares the rate machinery (its own output unit is still `[U]`);
`$CD/$CE` is a pan *slide*, not an LFO; no other pan LFO exists.

### 3.1 The FF6 LFO, MEASURED (2026-10-19) — the laws, the rig, and what they changed in the converter

**The fixtures.** The output drivers write a song back into the user's **unmodified** `.spc` while
keeping the cartridge's driver, so a one-note song with one LFO setting is playable ground truth.
`tools/lfo_oracle/snes_lfo_sweeps.cpp` builds 113 fixtures on `FF6SNES/316 The Prelude.spc` and is gated
by ctest `snes_lfo_sweeps`:

```powershell
build-ui\tools\snes_lfo_sweeps.exe --base "FF6SNES/316 The Prelude.spc" --out scratch/lfo/ff6-sweeps
```

The **original 86-fixture grid** is named `ff6_d<delay>_r<A>_x<B>`, and ITS NAMES ARE SWAPPED relative to
the driver's roles: reading `r<A>_x<B>` as (rate, depth) writes `$C9+2=B` and `$C9+3=A`. That is why the
old "rate series" measured a constant frequency and a changing amplitude — which is the clue that broke
the old model. The 27 operand-sweep fixtures added by the measurement are named by the raw bytes:
`ff6_o2_<raw1>_o3_<raw2>[_t<tempo>][_k<key>]`. Every fixture is verified on write: it re-probes as FF6,
the `$C9` operands read back exactly, the tempo operand is asserted, and the driver's eight live track
cursors are rewound onto the new song (the exporter leaves them alone, so a snapshot otherwise resumes the
base song's position).

**How the trace is taken.** The rig protocol is §3's four rules: headless `--testRunner` from
`F:\InfinityTester\...`, connect early, call `start_apu_trace` first, poll `memory_type 23` plus
`frame_count`, and convert with `frames / 60.0988`. Each measured fixture was traced on both of its notes
(the note is 192 ticks; ENVX is not a reliable key-on signal on this fork, so the note boundaries come from
the pitch series and the known 384-tick spacing).

**The laws.** All `[M]`, from `scratch/lfo/trace_frame_ff6_o2_*.jsonl`; the per-fixture table and
residuals are `scratch/lfo/measurements_2026-10-19.md`.

| axis | measured law | evidence |
|---|---|---|
| **frequency** | `f = 102.63 / raw[1]` Hz. `K = f × raw[1]` = 102.632 mean (102.448…102.748 over raw[1] = 8…48, **0.29 % spread**); 25.67 / 12.83 / 8.62 / 5.705 / 4.28 / 3.21 / 2.15 Hz at raw[1] = 4 / 8 / 12 / 18 / 24 / 32 / 48. **Independent of raw[2]** (5.705 Hz at amplitude operand 8, 18, 23, 47 and 63 alike) and **tempo-independent** (5.7048 / 5.7041 / 5.6981 Hz at tempo operands 46 / 70 / 140, 0.12 % spread). | `[M]` o2/o3 sweeps |
| **amplitude** | p-p = `0.7276 × (raw[2] & $3F)` S-DSP PITCH register units at C4 (pitch register 1608), max residual 0.33 units; **pitch-relative** (key 48/60/84 with raw[2]=18: 6/13/54 units but 12.9/13.9/14.5 cents; raw[2]=63: 48.8/49.4 cents). The waveform is a **triangle, unipolar UP** from the note's own pitch (base 1608 from the no-vibrato control; every fixture min = base, max = base + p-p; rise/fall 10.798/10.741 frames). raw[2]=127 measures the SAME p-p as 63 ⇒ **the driver masks the amplitude operand to six bits**. | `[M]` o3 sweep, key sweep |
| **delay** | `raw[0]` counts MUSIC TICKS, in the same domain as note lengths: 24/48/96 → 26/51/103 frames = 0.4326/0.8486/1.7138 s → 56.1 ticks/s at tempo operand 70. | `[M]` d24/d48/d96 |
| **onset ramp** | When `raw[0]` is NON-ZERO the vibrato does not start at full depth: its first four cycles peak at **1/4, 2/4, 3/4 then full p-p**, and the ramp REPLAYS at every note's key-on. For (frequency 18, amplitude 23) the measured peaks are **+3, +8, +12, +16/17** register units. With `raw[0] = 0` there is **no ramp** (the first cycle is already full). 337 of the corpus's 340 sites have a non-zero delay (305 of them 48). | `[M]` d24/d48/d96 and d1, both notes; `ff6_d0_*` unramped |
| **tick/tempo** | **SURVIVES**: 384 ticks at tempo operand 70 = 411 frames = 56.15 ticks/s; tempo 46 → 36.93, tempo 140 → 112.03. That is VGMTrans' `BPM = 60000000/(48×125×$27×256) × operand` (56.09 ticks/s at 70) within 0.1 %. | `[M]` grid + tempo sweep |

**The mechanism, from the driver's own ARAM cells** (`scratch/lfo/probe_cells_*.jsonl`, voice 0 sampled
per poll): `$F6C1` is a countdown RELOADED FROM raw[1] (18 at 18, 8 at 8) and decremented at a fixed
**205.3 events/s**; each wrap flips the triangle's direction, so the cycle is `2 × raw[1]` events and
`f = 205.3/(2·raw[1]) = 102.63/raw[1]` — tempo-independent, which is what the tempo sweep then confirmed.
`$F7C0` holds `((raw[2]&$3F)+1)×256/raw[1]` (measured 128/340/680/768 for the expected operand pairs) and
`$F8C0` is the unipolar `0..p-p` output the pitch law consumes. **The increment cell is real; it is the
AMPLITUDE scale, not a frequency.**

**The onset ramp (the "ramp up" the listening test reported).** The delay fixtures' first note does not
reach full excursion at once: with `$C9` delay 24/48/96 (frequency operand 18, amplitude operand 23, p-p
17 units) the successive cycle peaks are +3, +8, +12, +16/17 — the quarters of p-p — over the first four
cycles, and the same sequence replays on the fixture's second note (so it is a per-note restart ramp, not a
one-time song-start effect). A probe with delay patched to 1 shows the same four-cycle ramp, and the
`ff6_d0_*` fixtures (delay 0) show NONE: their first cycle is already full. That is the driver's own
shape: FF7's RAMPED forms 08 (triangle), 0A (sine) and 00 (staircase+square) are exactly three ramp
sub-cycles at 1/4, 2/4, 3/4 of full into a full loop, with the SAME loop length as their plain variants
(09/0B/01) — so the converter emits the ramped variant when the delay operand is non-zero and the plain
one when it is zero, with no change to the rate code. Measured evidence:
`scratch/lfo/trace_frame_ff6_d24/d48/d96_r23_x18.jsonl` and the delay-1/rate/amplitude variants traced for
it; the gates are `tests/ff6_vibrato_law` [2b], `tests/ff6_lfo_measured_law` [7b] and the corpus count in
`tests/ff6_opcode_widths` (337 delayed sites = 337 ramped forms, 3 unramped).

**The staircase, and what it refutes.** The DSP PITCH register is rewritten ONCE PER MUSIC TICK (~52–56
writes/s at tempo 70), so the visible triangle has `tickRate/(2f) = 0.2737 × raw[1]` dwell steps per half
cycle (≈5 at raw[1]=18, 8.8 at 32, 17.5 at 64). `65536/(2×increment)` predicts 96 steps/half at the
corpus's common setting and is **REFUTED as an observable** — the phase accumulator is real but the write
cadence hides it. There is no `increment → Hz` law to fit, and no `S = f × 131072/increment` constant.

**What the conversion now does** (`core/src/codec/snes/akao_snes_v4_convert.cpp`,
`ff6_spc_encode.cpp`, gates `tests/ff6_lfo_measured_law`, `tests/ff6_vibrato_law`,
`tests/ff6_lfo_audit`, `tests/ff6_spc_export`):

* **frequency**: the measured law is inverted into FF7's shape-aware rate grid
  `f = 243.75 / (code × loopOf(shape))`. A shape is chosen per event: **the 16-entry triangle** if its
  nearest code is within 250 cents, else **the 20-entry sine**, else **the 2-entry square** for the fastest
  sites. The rate code is the nearest on the chosen shape's grid IN CENTS, and the residual is reported
  (`Ff6LfoConversion::errorCents`) and counted in the conversion report.
* **onset**: the ramped variant of that shape (**08 / 0A / 00**) when the `$C9` delay operand is non-zero
  — the measured four-cycle 1/4…full fade-in — and the plain variant (**09 / 0B / 01**) when it is zero.
  The ramp shares the plain form's loop length, so the rate code and frequency do not move; it is the
  cartridge's own onset law and it is why the earlier build's vibrato started too abruptly.
* **the grid cost is stated, not hidden**: FF6's corpus-dominant 5.70 Hz lands on the triangle form's
  code 3 = 5.078 Hz, **−10.9 % (−200 cents)**. FF7's triangle loop is 16 entries, so 243.75/16 = 15.23 Hz
  is its top and the slow-end grid is coarse; a 2-entry square would hold the rate but is the wrong
  waveform. The 62-song audit's worst rate error is therefore **17 %** (the 51.3 Hz site, where the
  square's own grid is 300 cents away), not the 7 % the old square-only conversion claimed — that number
  was accurate only because every site was a square.
* **amplitude**: inverted through the player's own integer depth law (`ff7LfoRenderedCentsPp`, the exact
  law in player.cpp §1.3), so an FF6 amplitude operand maps to the FF7 depth whose rendered p-p is nearest
  in cents. Corpus mode raw[2]=47 → 36.8 cents → FF7 depth 32 (renders 36.5 cents); raw[2]=23 → 18.0 →
  depth 15 (17.2); raw[2]=63 → 49.4 → depth 43 (49.3). The old `486/depth` anchor is gone: it mapped the
  FREQUENCY operand as though it were depth and landed the corpus at ~27 cents regardless of rate.
* **delay**: unchanged — the identity in the shared tick domain, which the measurement confirms.
* **the exporter's inverse** (`lfoOperandsFor`) uses the model shape's OWN loop and inverts the measured
  frequency and amplitude laws; the import and export halves landed together, and a round trip of an FF6
  setting moves the raw operands by at most one grid step (`tests/ff6_spc_export`).

**What the measurement refuted / retired**, in one place so it is not re-derived:

* `kFf6LfoStepHz = 2359.45`, `kFf6LfoPhaseWord`, and every `increment → Hz` form;
* the 6.14 Hz / 0.163 s frequency, and the "0.81× slow rig" story built on it — the 2359.45 constant was
  itself 7.2 % high because the trace behind it used WALL-CLOCK timestamps on an unpinned rig;
* docs/49 §15.1's operand roles ("operand 2 = depth divisor, operand 3 = rate"): the roles are the other
  way round — raw[1] is the frequency knob and raw[2] the amplitude knob. The corpus evidence that
  prompted the old reading (raw[2] exceeds 63 at 292/300 sites) is exactly why the 6-bit mask on raw[2]
  exists;
* the belief that a larger FF6 "depth" means a shallower excursion (`docs/49` §14.5u): amplitude depends
  on raw[2] alone, and increasing raw[2] makes the vibrato DEEPER.

**Still open** (ledger §8): the tremolo output unit (`$CB` shares the measured rate machinery, but what
its `0xF8C0` output means for volume is unmeasured — the converter reuses the vibrato amplitude law as a
stated stand-in and counts it); the mechanism that produces the measured ONSET RAMP (the effect is
measured and reproduced in both directions, but which driver cell counts the four cycles is not read to
the end); and FF7's triangle-grid quantisation of FF6's slow vibrato rates, which is a target limitation
rather than a measurement gap.

## 4. FF1/FF2/FF3 (NES) — current state of evidence

docs/43 (with its own hardware trace): FF1 has **no** vibrato (tremolo only, via envelope zigzags
`$EC–$EF`, triangle, ±4/15, rate = steps/frame × 7.512 Hz); FF2/FF3 vibrato is a **square in APU
period-offset space** (±1 period unit typical), envelope steps counted in 60.0988 Hz frames
(tempo-independent), FF3's dominant envelope = 5.01 Hz, 6-frame half-periods, 24-frame delay
(measured 23 — off-by-one open); depth is period-linear (`1200·log2((p+d)/p)` c p-p at period p) —
the ±3.3 vs ±6.8 c dispute was a one-sided-vs-p-p confusion, both right.

## 5. The cross-driver matrix (what can play what)

| source modulator | FF7 target | FF4 | FF5 | FF6 | NES |
|---|---|---|---|---|---|
| FF7 vibrato (sine 06) | — | staircase ≈ 02/04 family | two-level square 01/03/05 family | triangle 09 | ±1-period square |
| FF4 unipolar pulse | **shape 02/03** (up square) + pitch-scaled depth | — | `$D7` w/ bipolar square (loses unipolarity unless depth halved & centred) | triangle (loses square) | period square (loses register-absolute law) |
| FF5 bipolar pulse | **shape 01** | staircase | — | triangle | period square |
| FF6 triangle | **shape 08/09** (ramped/plain 16-entry triangle) preferred; **0A/0B** (sine) or **00/01** (square) only when the triangle's rate grid cannot hold the frequency; the ramped variant is selected whenever FF6's `$C9` delay operand is non-zero, reproducing the measured 4-cycle fade-in (§3.1) | staircase | square (loses triangle) | — | — |
| FF7 tremolo | — | `$D7` | `$D9` | `$CB` | FF1 zigzag (triangle, fixed depth/rate) |
| FF7 pan LFO | — | `$D9` (has delay) | `$DB` (no delay operand — delay lost) | **impossible** (no pan LFO; `$CD` is a slide) | impossible (mono) |
| pitch slides | `0xA4` | `D6` | `D6` | `C8` | one-shot pitch envelopes |

## 6. Arrangement defaults (the "if I open an FF5 song with FF7 samples" table)

**SHIPPED CONTRACT (2026-10-18, after the FF6 audit — this supersedes the one-day corpus-quad
experiment):** in ARRANGE mode the converters carry the **song's own vibrato through the measured
laws** — the same rate, depth and delay bytes convert mode emits — and the arrangement changes the
**timbre only** (the samples). The interim experiment that emitted FF7's corpus quad (`96/1/6`,
depth 10) for every source was measured against the cartridge with `tests/ff6_lfo_audit.cpp` and
was wrong twice over: FF7's rate-1 sine is 6.25 Hz where FF6's corpus vibrato is ~9.9 Hz (−37%,
"way too slow"), and a fixed 96-tick delay lands 2× late in FF6's slower tick domain (the ending
theme: 0.86 s native, 1.71 s arranged — "the delay is very slow"). FF7's corpus quad remains the
documented FF7-native default and the fallback when a source carries no vibrato values.

| arranged with | vibrato (both modes now) | evidence |
|---|---|---|
| FF6 → FF7 | the `$C9` operands through the measured laws (§3.1): 5.70 Hz sites emit the cartridge's triangle at 5.08 Hz (−10.9 %, the target's grid), amplitudes within 1.6 cents, delay exact | [M] `tests/ff6_lfo_audit.cpp`, 62 songs, worst rate error 17 % (the 51.3 Hz site's square grid), worst delay error 0 % |
| FF4 → FF7 | `$D8` → shape 2 + loop-aware code (r=50 → 4.35 Hz, +1.3 %), delay = operand+1 ticks | [M docs/32] + the loop law |
| FF5 → FF7 | `$D7` → shape 1, rate 20 → code 23 (5.30 Hz, +0.2 %), delay raw ticks | [M docs/58] |
| NES → FF7 | pitch envelope → shape 1, 5.008/7.511 Hz → codes 24/16 (±1.5 %), per-note depth | [M docs/43] |

Source-side common settings, for reference (the "defaults" the user asked to know): FF4 r = 50,
x = 20; FF5 rate 20 (128 of 134 events), depth 195; FF6 **frequency operand 18** (291 of 340 sites;
5.70 Hz) with **amplitude operand 47** (241 of 340; 36.8 cents p-p), re-measured in §3.1 — the older
"rate 47, depth 18" naming had the two operands swapped; FF7 96/1/6 depth 10; NES env 7 (⅔ of uses).
They are what each game's own songs most often say — and the conversion carries them, per song, through
the measured laws above.

## 7. Fixtures and how to regenerate everything

```powershell
# PS1: build the sweeps and trace them (real driver, headless)
python tools/lfo_oracle/make_ff7_lfo_fixture.py --template "FF7PSF/105 Tifa's Theme.minipsf" --out scratch/lfo
python tools/lfo_oracle/make_ff8ff9_fixtures.py --game ff8   # (and --game ff9)
# trace: psf_spu_trace.exe scratch/lfo/<fixture> <out.jsonl> 70

# SNES (FF4/FF5 input drivers, FF6's output driver): build the one-note .spc fixture set on the user's own
# unmodified snapshot, then trace it headless (safety rules: docs/47 §3.1, tools/mesen_launch.ps1, MOTW
# check first; the rig is F:\InfinityTester\SNES Version\mesen-mcp\bin\win-x64\Release\Mesen.exe)
build-ui\tools\snes_lfo_sweeps.exe --base "FF6SNES/316 The Prelude.spc" --out scratch/lfo/ff6-sweeps
# per fixture: launch `Mesen.exe --testRunner --timeout=<s> "<fixture>.spc"`, connect to 127.0.0.1:12345,
# call start_apu_trace FIRST (pins the SPC track), then poll the DSP file (memory_type 23) + frame_count;
# emulated seconds = frame_count / 60.0988. The driver, machine and traces are §3's, and the fit/table
# scripts are scratch/lfo/ (measurements_2026-10-19.md, fit_laws.py, per_fixture_table.md).
```

NES fixtures go through the custom-ROM toolchain (`tools/make_ff5_rom_songs.py` family) — **[to be
added as measured]**; their Mesen rig notes are docs/43's, and the SNES headless protocol above is the
one that works on this machine.

## 8. Open items ledger

| # | item | what settles it |
|---|---|---|
| U-1 | FF7 tremolo bit-7 mode; tremolo delay restart | one fixture each |
| U-2 | FF7/FF8 pan law table (exact pan swing shape) | extract `panLaw[256]` from the driver image |
| U-3 | FF8 forms 0/13/14/15 exact data; FF9 E4/E5/E6 semantics | confirmation fixtures (this round, §2) / FF9 driver disassembly |
| U-4 | ~~FF6 absolute LFO step constant + the 3.366× timer conflict~~ **CLOSED 2026-10-19 (§3.1)**: the frequency knob is raw[1] with `f = 102.63/raw[1]` Hz, tempo-independent; the "step constant" was a wall-clock artefact; the 3.366× conflict was a 0.81×-slow rig read through the wrong operand. A triangle-step-count model was also refuted — the register is written once per music tick, not once per phase step. | measured; gate `tests/ff6_lfo_measured_law` |
| U-8 | FF6 tremolo `$CB`'s OUTPUT UNIT: the rate machinery is measured (§3.1) but what its `0xF8C0` excursion means for volume is not, so the converter reuses the vibrato amplitude law as a stated stand-in | one `$CB` fixture traced through the S-DSP volume registers (the `$C9` rig already exists; `snes_lfo_sweeps` needs a `$CB` variant) |
| U-9 | FF7's triangle grid cannot express FF6's slow vibrato rates: the corpus-dominant 5.70 Hz renders at 5.08 Hz (−10.9 %) on the triangle form, and the 51.3 Hz site needs the square. This is a TARGET limitation, not a measurement gap | nothing in FF7 can fix it; recorded so the residual is not mistaken for a law error |
| U-10 | FF6's ONSET RAMP IS MEASURED, its MECHANISM IS NOT: with a non-zero delay the cartridge fades the vibrato in over four cycles at 1/4, 2/4, 3/4, full, and the ramp replays per note (§3.1) — reproduced by emitting FF7's ramped forms, but which driver cell produces the four steps is unread | a write-watch/ARAM trace of the depth path during a delayed fixture (the rig and fixtures exist; the ramp itself was measured with them) |
| U-5 | FF4/FF5 tremolo and pan-LFO laws | Mesen fixtures |
| U-6 | NES FF2 audible trace + the 24-frame-delay off-by-one | Mesen APU trace of an FF2 song |
| U-7 | FF7 sequencer tick 25/24 factor mechanism | driver tick-accumulator disassembly |
