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
| FF6 `C9` | increment = max(4,((rate+1)×256/max(depth,1))&~3); f = increment×stepHz/131072 [stepHz still open, docs/50] | excursion = 1×increment; cents/unit open [U docs/49 R-2] | triangle → 09 | ticks at 36.8664 Hz [D docs/50] |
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

**The rig.** The SNES twin of the PS1 measurement exists as a recipe:
`tools/lfo_oracle/measure_spc_lfo.py` polls the S-DSP registers over the Mesen MCP while an `.spc`
snapshot plays (docs/48's protocol; Mesen loads `.spc` directly). **It is unvalidated on this
machine** — the trusted Mesen MCP build (`C:\InfinityTester\...`) is absent, and AGENTS.md forbids
fresh downloads; the prior SNES measurements below came from that rig on the machine that had it.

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

FF6 (docs/49/50): vibrato `C9 delay depth rate` (roles swapped vs FF4/FF5 — the rate law's divisor
is the *depth* operand), increment = max(4,((rate+1)×256/max(depth,1))&~3), excursion = one
increment, triangle; the absolute step constant has moved twice (124.07 → 1910.0 in code) and the
3.366× timer conflict is open — **the Mesen fixture settles it.** Tremolo `CB` same shape; `$CD/$CE`
is a pan *slide*, not an LFO; no other pan LFO exists.

### 3.1 The one-note SPC sweep rig (built 2026-10-19; first trace taken)

The output drivers now make the cartridge's own driver playable with an arbitrary one-note song, so
the laws above can be measured instead of inferred. `tools/lfo_oracle/snes_lfo_sweeps.cpp` builds
the fixtures:

```powershell
# 86 fixtures: 4 delays x 5 rates x 4 depths, plus controls, long notes and single notes
build-ui\tools\snes_lfo_sweeps.exe --base "FF6SNES/316 The Prelude.spc" --out scratch/lfo/ff6-sweeps
```

Each fixture is the exporter's output on the user's **unmodified** snapshot (driver, tables, sample
bank and DSP intact) with two patches: the `$C9` operands are overwritten to the exact grid values
(the exporter's inverse law is the thing under test, so it must not choose them), and the driver's
live track cursors are pointed at the new song. `scratch/lfo/ff6-sweeps/README.md` carries the
listening and measurement guide.

**FIRST MEASUREMENT, 2026-10-19, Mesen 2 MCP at `F:\InfinityTester` (headless, no MOTW).**
Tracing the DSP PITCH register of `ff6_singlenote_r23_x18.spc` — `$C9 delay 0, depth 18, rate 23` —
after the song starts:

* **waveform: a triangle**, smooth 1608 → 1620 → 1608 pitch units, not a two-level square;
* **period 0.163 s → 6.14 Hz** (median of 26 peak intervals; troughs agree at 0.1631 s);
* **depth ≈ 12 pitch units peak-to-peak ≈ 12.9 cents** at that pitch (1614).

Two things this settles and one it does not. **Settled: the waveform.** The driver produces a
triangle, while our FF6 import emits FF7 shape 0 — a **square**. That is a certain audible mismatch
and the likely "not proper vibrato". **Settled: the law's shape.** The old two-song measurements
(4.94 Hz at rate 23/depth 18; 7.51 Hz at rate 35/depth 18) and this one have the same
increment ratio (1.52 vs 1.50), so f is linear in the increment as coded. **Not settled: the
absolute step constant.** This rig gives 1.24× the old rig's frequency for both points (4.94 → 6.14;
7.51 → 9.3 expected), which is either the headless fork running ~1.24× faster than real time or the
old rig running ~0.81× — no independent emulated-time reference was captured before the instance's
bounded lifetime expired, so **no constant is changed**. The existing 1910 Hz matches the old rig;
this rig implies ~2360 Hz; the truth is one of them, not a number to guess between.

**The measured fix this implies, and why it is not applied here.** The import must emit a triangle:
FF7 shape 9 (16-entry loop) with `code = round(243.858 / (f × 16))`. That changes what the *exporter*
must invert — its `lfoOperandsFor` assumes a 2-entry loop — and `ff6_spc_encode.cpp` is exactly the
SPC-driver file this round's conflict guard forbids editing while another agent's work is fresh. The
import and export changes must land together or exports will be 8× off; the specification is recorded
here for that single change.

**Measurement mechanics worth keeping.** The driver had already loaded the base song when the
snapshot was taken, and it reloads its cursor table from the header at its own song loop: the live
direct-page words `$02..$10` were observed holding the *base* positions, then switching to the
fixture's values at the loop, after which voice 0 played the fixture's note. Traces before that
switch are the base song's tail reading the rewritten bytes — they must be discarded. KON is not
readable as an event (it is a write-trigger register); ENVX at voice+8 is the envelope observable,
though this fork returned values above 0x7F at times and it was not relied on.

Tremolo `CB` and the FF6 pan behaviour are not exercised by these fixtures yet; the generator is
structured so a `$CB` variant is a second `exportSpecial` call.

**Reading a sweep (the equations, so the first trace that lands is immediately usable).** From a
headless trace of one fixture: the 384-tick key-on spacing gives the tick rate; key-on → first pitch
deviation gives the delay in seconds; 1/autocorrelation gives the LFO frequency; `1200·log2(max/min)`
gives the depth in cents p-p; and the step constant is `S = f × 131072 / increment` with
`increment = max(4, ((rate+1)×256/depth) & ~3)`. Several `(rate, depth)` pairs agreeing on one `S`
is the constant that has moved twice in code (124.07 → 1910). The six-short-note file settles
per-note restart by whether any note after the first wobbles. `scratch/lfo/ff6-sweeps/README.md`
carries the same instructions for whoever runs the emulator.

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
| FF6 triangle | **shape 09** | staircase | square (loses triangle) | — | — |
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
| FF6 → FF7 | the `$C9` values through the measured laws: the ending theme renders 10.16 Hz vs the cartridge's 9.91, delay 0.86 s exact | [M] `tests/ff6_lfo_audit.cpp`, 62 songs, worst rate error 3 %, worst delay error 0 % |
| FF4 → FF7 | `$D8` → shape 2 + loop-aware code (r=50 → 4.35 Hz, +1.3 %), delay = operand+1 ticks | [M docs/32] + the loop law |
| FF5 → FF7 | `$D7` → shape 1, rate 20 → code 23 (5.30 Hz, +0.2 %), delay raw ticks | [M docs/58] |
| NES → FF7 | pitch envelope → shape 1, 5.008/7.511 Hz → codes 24/16 (±1.5 %), per-note depth | [M docs/43] |

Source-side common settings, for reference (the "defaults" the user asked to know): FF4 r = 50,
x = 20; FF5 rate 20 (128 of 134 events), depth 195; FF6 rate 47, depth 18 (254 of 300); FF7 96/1/6
depth 10; NES env 7 (⅔ of uses). They are what each game's own songs most often say — and the
conversion carries them, per song, through the measured laws above.

## 7. Fixtures and how to regenerate everything

```powershell
# PS1: build the sweeps and trace them (real driver, headless)
python tools/lfo_oracle/make_ff7_lfo_fixture.py --template "FF7PSF/105 Tifa's Theme.minipsf" --out scratch/lfo
python tools/lfo_oracle/make_ff8ff9_fixtures.py --game ff8   # (and --game ff9)
# trace: psf_spu_trace.exe scratch/lfo/<fixture> <out.jsonl> 70
```

SNES/NES fixtures go through the Mesen rig (docs/47 §3.1 safety rules; tools/mesen_launch.ps1) and
the custom-ROM toolchain (tools/make_ff5_rom_songs.py family) — **[to be added as measured]**.

## 8. Open items ledger

| # | item | what settles it |
|---|---|---|
| U-1 | FF7 tremolo bit-7 mode; tremolo delay restart | one fixture each |
| U-2 | FF7/FF8 pan law table (exact pan swing shape) | extract `panLaw[256]` from the driver image |
| U-3 | FF8 forms 0/13/14/15 exact data; FF9 E4/E5/E6 semantics | confirmation fixtures (this round, §2) / FF9 driver disassembly |
| U-4 | FF6 absolute LFO step constant + the 3.366× timer conflict | Mesen fixture with a known-rate vibrato song |
| U-5 | FF4/FF5 tremolo and pan-LFO laws | Mesen fixtures |
| U-6 | NES FF2 audible trace + the 24-frame-delay off-by-one | Mesen APU trace of an FF2 song |
| U-7 | FF7 sequencer tick 25/24 factor mechanism | driver tick-accumulator disassembly |
