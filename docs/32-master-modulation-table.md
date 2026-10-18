# The master modulation table — a cross-system modulator schema, measured where we can measure

**Documentation only.** Nothing in this file is implemented, and no product code was touched. Write
scope for this task was `docs/32-master-modulation-table.md` and `scratch/master_*`; `core/`, `ui/`,
`tests/`, `dist/`, `docs/10`, `docs/17`, `docs/24`, `docs/31` and `docs/README.md` were read only.

Task: `task-6` on the team board. Writer: `echo-researcher`.

### Corrections applied 2026-10-10, from the task-7 verification

`scratch/verify_mod_echo.md` (the `verifier` teammate, task-7) tested this document against the raw
hardware TSVs and refuted four things in it. All four are fixed below and the cells they touch are
marked **[CORRECTED task-7]**. Nothing else in the document was found wrong: the FF7 `[M]` row was
re-derived from the raw JSONL by an independent estimator (code 1 = 153.0 ms / 6.536 Hz in two songs
whose tempos differ 2.2×, code 2 = 306–307 ms, write counts exact, write cadence 4.10 ms), the
literal-Hz paths at `player.cpp:1251`/`:1267` were confirmed verbatim, and the rig was confirmed safe
(console PE subsystem 3, no Zone.Identifier, no `.cmd`, nothing killed).

| what was wrong | now | the route |
|---|---|---|
| §2.1 FF4 vibrato `polarity` = "bipolar around the note's pitch" | **unipolar upward** | three independent routes, task-7 §1 (quoted in §2.1) |
| §2.1 / §7 item 6 cadence = "every 3 driver ticks" | **every 2** | `$11D0: DEC / BNE / reload 2`, test after the decrement — task-7 R3, and docs/24 §13.5 |
| §2.2's row omitted `scope` (and `kind`, `rate_law`, `tally`); §2.1's omitted `system`, `depth_law` | all 17 schema fields are now rows | this document's own §1 rule |
| §2.1 / §4's rate-grid loss quoted only the measured 6.53 Hz law | **both** the measured-law and the shipped-constant numbers | task-7 §5 |

The task-7 items are therefore resolved in this document. Two further points from the same report are
carried as honesty notes rather than corrections: §3.3's depth-15 window sensitivity, and the tick
attribution of `102a`'s rate-2 event.

---

## 0. Why this exists, and the rule it imposes on itself

Converting a modulator between two music systems is not a byte copy, and this session produced three
independent proofs of that — each one a constant that looked plausible and was wrong:

| the constant | where it lived | what it claimed | what measurement says | error |
|---|---|---|---|---|
| `6.25 / rate` | `player.h:141` `kAkaoVibratoRate1Hz` | FF7 vibrato rate | **6.53 ± 0.02 / rate** (§3) | 4% slow — and **34×** slow when FF4's rate operand is fed into that field |
| `63.97 / (rate + 1) ms` | `akao_snes_v1.cpp:1444-1461` | S-DSP GAIN decay | a rate→period table: rate 3 → **71.6 s** to −60 dB | **~4400×** too short |
| the tuning byte as a 16.16 pitch fraction | `docs/11` §11.18.3 | ±0.09 cents, "inaudible" | one octave over a signed byte: ±5.6 semitones | **60×** too small |

Every one of them was *reasonable*. That is the failure mode this schema is designed against: a
conversion that routes through a canonical description cannot hide a unit error, because the unit is a
required field of the description and the inverse law back to the source's raw bytes is another.

**The rule, therefore, and it is not optional:** every field of every row carries an evidence tag, and a
field with no evidence is written as UNVERIFIED rather than filled with a plausible number.

| tag | meaning |
|---|---|
| **[M]** | **Measured**, on real hardware or a real emulator, with the probe and the command in this file. |
| **[C]** | **Code reading** — what this repository's code does today, quoted with file:line. It is evidence about *our* implementation, not about the hardware. |
| **[D]** | **Driver reading** — read out of the FF4 driver's own disassembly (docs/24) — evidence about the source system, not a measurement of its audible output. |
| **[U]** | **Unverified.** Named, with what would settle it. Never guessed. |

The distinction between [M] and [C] is the one that matters most for FF7: **the FF7 side has now been
measured for the first time** (§3), but only for the vibrato's rate and depth. Everything else in the
FF7 row is a code reading, and it is marked as such.

---

## 1. THE CANONICAL FIELDS

One row per **modulator instance**, not per opcode: a song that arms a vibrato on track 3 at tick 480
and a tremolo on track 5 at tick 1200 is two rows even if both are "modulation". The fields below are
the whole schema; a converter that cannot fill one of them has to say so.

| # | field | unit / domain | required content | evidence |
|---|---|---|---|---|
| 1 | `system` | enum | the source music system (`ff4`, `ff7`, `ff8`…) | [C] registry |
| 2 | `source_opcode` | hex + operands | the exact command and its operand bytes | [D]/[C] |
| 3 | `kind` | enum | `vibrato_pitch`, `tremolo_volume`, `pan_lfo`, `pitch_slide`, `volume_fade`, `expression_fade`, `envelope_gain`, `envelope_adsr`, `echo_send`, `echo_global`, `tuning` | [D]/[C] |
| 4 | `scope` | enum | **per_note \| per_voice \| per_track \| per_song \| global** — plus *who can change it* and *what a note-on does to it* | [M]/[D]/[C] |
| 5 | `rate_hz` | Hz | the LFO frequency in real time, **not** in ticks, **not** a raw code | [M] or [U] |
| 6 | `rate_law` | formula | the source's `code → Hz` law **and** its inverse (field 14) | [M] |
| 7 | `depth` | cents p-p (pitch) \| dB or linear fraction (volume) \| signed pan units | the physical excursion, with the pitch or level at which it was measured | [M] or [U] |
| 8 | `depth_law` | formula | `operand → depth`, and whether it is **absolute** (a fixed register offset) or **relative** (a fixed interval) | [M] |
| 9 | `delay_s` | seconds | delay to LFO phase zero, **and what restarts it** (note-on, or the cue's own time) | [M]/[C] |
| 10 | `shape` | index + table id | waveform, and **what the target must do when it cannot match** (nearest form / sine / refuse) | [D]/[C] |
| 11 | `polarity` | enum | `bipolar` \| `unipolar_+` \| `unipolar_-` \| `unipolar_0..1` | [M]/[D]/[C] |
| 12 | `composition` | enum + formula | what the modulator is *combined with*: added to a running register, multiplied into a note's own value, or substituted for it | [M]/[D]/[C] |
| 13 | `cadence` | Hz + driver | how often the modulator updates, and what drives that clock (sequence tick, fixed timer, audio sample) | [M] for FF4 / [U] for FF7 |
| 14 | `enable_pairing` | opcode set | the on/off commands, and **exactly what "off" clears** (one byte? the volume? the pitch?) | [D]/[C] |
| 15 | `inverse_law` | formula | raw bytes ← physical units, i.e. the direction a converter needs | [M] |
| 16 | `expr` | enum | `expressible` \| `lossy(reason, magnitude)` \| `not_expressible(reason)` **per target system** | derived |
| 17 | `tally` | enum | which converter counter reports the loss: `dropped_` / `clamped_` / `folded_` / `operandDropped_` / `undetermined_` | [C] `akao_snes_v1.cpp:611-615` |

### 1.1 The polarity compensation rule (field 11), stated once

A unipolar source on a bipolar target (or the reverse) is a **composition** bug, not a scaling bug, and
it has exactly three legal answers:

1. **The unipolarity is only in the cents mapping** — e.g. a hardware register that can only *raise*
   pitch, whose musical effect is "vibrato upward". Then the correct conversion is to map it to the
   bipolar target's *positive half* (`depth_target = depth_source`) and leave the centre where it is;
   no offset is needed, because the source's own centre is the note's pitch.
2. **The source is a magnitude that a bipolar target applies symmetrically** — e.g. a hardware GAIN
   decay (envelope falls from full scale to zero, unipolar−) converted to a bipolar tremolo
   (`volume × (1 + swing)`). Then the target must be given **half the depth and a static offset of
   −depth/2**, i.e. `swing = −depth/2 + (depth/2)·wave`, or the note is pitch-shifted/level-shifted by
   `depth/2` for the whole note. This is the case the rule exists for.
3. **The source cannot be made bipolar at all** (a one-shot decay with no return) — then it is not a
   vibrato/tremolo at all and must be converted as an **envelope**, not as a modulator. `docs/27` and
   `docs/24` §12 are the two worked examples: FF4's GAIN writes are a decay, and the conversion's
   correct home for them is the articulation's decay/release, not a tremolo.

A converter that picks answer 2 when answer 1 holds will detune the whole note by half the depth; one
that picks 1 when 2 holds will clip half the waveform. Both are silent, and both are cheap to check:
the check is *"does the converted note's centre pitch/level match the source's centre?"* — the two hard
cases in §6 are where this project has already paid for that lesson.

**Both cases now have a measured instance, and they are the two FF4 modulators:**
[**CORRECTED task-7** — this document's §2.1 previously called the FF4 vibrato bipolar, which made its
own case 1 unreachable.]

* **case 1 is FF4's vibrato (`D8`)**: unipolar upward, base = the note's own pitch, mean +D/2. The
  target's own unipolar form supplies the offset, so the conversion needs the **shape index**, not a
  depth change — FF7's shape 2 (0…+32767, mean +0.437·D) rather than shape 0 (−32767…+32767, mean
  +0.03·D). Measured: hardware p-p 10.07–10.59 c with mean +4.6…+5.2 c at x = 20; shape 2 with the
  depth unchanged gives 10.17 c p-p and +4.45 c mean; shape 0 gives 20.34 c p-p and +0.32 c mean
  (docs/24 §13.4, task-7 §2).
* **case 2 is FF4's GAIN decay (`DD`/the instrument's GAIN byte)**: unipolar−, and it must *not* be
  converted to a tremolo at all — that is case 3, and its home is the articulation's decay/release.

---

## 2. THE TWO ROWS WE CAN FILL NOW

### 2.1 FF4 (SNES, S-DSP via the AKAO SNES V1 driver)

Source of the [M] column: the Mesen 2 MCP session in `scratch/mesen_verify_report.md` (headless
`--testRunner`, `MainWindowHandle` 0, four song sessions and a controlled register bench). This
document repeats the numbers and does not re-run the rig.

| field | vibrato (`D8`) | tremolo (`D7`) | pan LFO (`D9`) | pitch slide (`D6`) | envelope (`DC`/`DD`, GAIN) | echo send (`EA`/`EB`) |
|---|---|---|---|---|---|---|
| `system` | **`ff4`** — AkaoVersion `Unknown`, SNES S-DSP, 8 voices, 64 KiB ARAM (`driver.h:190-191`); the source of this row is the SPC snapshot + the driver's own disassembly | ← same | ← same | ← same | ← same | ← same |
| `source_opcode` | `D8 d r x` | `D7 d r x` | `D9 d r x` | `D6 d len semi` | `DC prog`, `DD rate` | `EA`/`EB` |
| `kind` | vibrato_pitch | tremolo_volume | pan_lfo | pitch_slide | envelope_gain | echo_send |
| `scope` | **per_voice** (track t = voice t in the 8-track songs; a single-track jingle refutes universality — `scratch/mesen_verify_report.md` §2) | per_voice | per_voice | per_voice | per_voice | per_voice, aggregated into a **global** register |
| `rate_hz` | **f = 107.0 ± 0.5 / (r >> 1) = 214 ± 1 / r** [M]; r = 50 → **4.293 Hz** | [U] — same block structure and the same `$10C7` divide, but **no tremolo rate was measured** | [U] — same shape, operand 2 stored raw (its `LSR` is dead code, docs/24 §11.1) | n/a (one-shot) | n/a (a decay rate, not a frequency) | n/a |
| `rate_law` | `r` is a **divisor on a fixed base**, and the base is *not* the sequence tick: the modulation body runs **once every 2 driver ticks** (`$11D0: DEC dp $49+X / BNE / MOV A,#$02 / MOV dp $49+X` — reload 2, test after the decrement) [D, **CORRECTED task-7**]; one LFO step = `2 × (operand2 >> 1)` ticks, and the measured 14-frame cycle at r = 50 fixes the tick rate at **214.6 Hz** [M-derived, docs/24 §13.5] | same | same | — | rate = the GAIN rate field (0..31) | — |
| `depth` | **≤ 0.51–0.53 × x cents p-p**, an excursion that sits **above** the note's own pitch with mean ≈ **+D/2** at pad pitch (hardware x = 20: p-p 10.07–10.59 c, mean +4.6…+5.2 c) [M]. It is an **absolute pitch-register offset**, so the cents depend on the note: x = 20 → 10.1–10.6 c at pad pitch but **7.60 c** on a high trumpet [M] | [U] | [U] | semitones, one-shot | −60 dB times: rate 0 → **holds**, 3 → **71.6 s**, 13 → **7.07 s**, 17 → **2.44 s**, 31 → **~0.10 s** [M] | wet level from `D4`, feedback and FIR from `D5` |
| `depth_law` | **absolute register offset**: the driver's 16-bit accumulator `$05A0/$05A1` is what the pitch offset is derived from, so a fixed operand gives a *pitch-dependent* cents excursion (above) [M]/[D] | [U] — same accumulator shape at `$0500` | [U] — same, `$04A0` | semitones, one-shot | rate → time-to-−60 dB, per the measured table above [M] | n/a (wet level in EVOL units) |
| `delay_s` | **operand 1 + 1, in TICKS [D, CONFIRMED 2026-10-16]** — `$0EC0: INC A` -> `$03E1`, loaded into the live `$0400` at every key-on (`$0BCA`), and `$0400` steps once per **sequence tick**. docs/24 §13.10.1 read it as video frames off ONE song (`04 Theme of Love`, 76.0 BPM = 60.8 ticks/s, within 1% of 60.0988 frames/s, so that capture could not separate the two); on `07 The Final Battle` (175.8 BPM = 140.6 ticks/s) `$0400` measures **138-140 counts/s**, i.e. the tick rate. The converter emitted frames-scaled ticks until then and was **2.3x too late** at that tempo; it now writes `operand1 + 1` through, like the D6 and D7 handlers beside it (docs/24 §13.12, `tests/ff4_import.cpp` [5b]) | operand 1 + 1 | operand 1 + 1 (and this is the one the converter drops) | operand 1 | — | — |
| `shape` | a **rising staircase**, ~5–8 steps per cycle, measured — **not the sine that the converter's shape 0 asks for** [M] | [U] | [U] | linear slide | exponential / linear per the GAIN mode | 8-tap FIR from four coefficient sets at ARAM `$1891` (docs/31 §5) |
| `polarity` | **UNIPOLAR UPWARD** [M, **CORRECTED task-7**] — the register swings from the note's own value up to +D and never below it. Three routes: (a) with the note's own pitch *before the accumulator's first non-zero sample* as the reference, **47/47** vibrato-like segments have **zero** samples below it; (b) segmentation-free over **26,556** samples with `acc != 0`, only **79 (0.30%)** fall below a local reference and **all 79 are in `04 Theme of Love` v5**, the melody voice docs/24 excludes — excluding that voice, zero; (c) none of the **14** voices that modulate ever exceeds 32767. The `65535` values are an untouched `$FFFF` block on non-modulating voices (7 occurrences, always `scale = 0`, constant accumulator) — an idle sentinel, not the other half of a bipolar swing. This is §1.1 **case 1** below | [U] | [U] | unipolar (one direction per command) | **unipolar −** (full scale → 0) [M] | per-voice enable, global wet level |
| `composition` | **adds a non-negative offset to the note's own pitch register** (0 … +D, mean +D/2), which is why the note is momentarily *sharp* rather than centred on it | multiplies the voice's volume | scales the two sides oppositely | displaces the note | **substitutes** the envelope | gates the voice into/out of the echo line |
| `cadence` | **every 2 driver ticks** [D, **CORRECTED task-7**] — `$0420` is decremented inside the body and reloaded from `$0401` = `operand2 >> 1`, so one LFO step = `2 × (r>>1)` ticks = 4.66 ms at r = 50 (**214.6 Hz** tick rate) [M-derived]; the driver's own increment is measured as `floor(x·256/(r>>1))` [M] | same block | same block | per tick | per envelope update (32 kHz domain) | rewritten **every frame** from `dp $7E` (docs/31 §3.2) |
| `enable_pairing` | `E8` clears the rate block's high byte `$0401` (the "not armed" test at `$0BB3`) | `E7` clears `$03C1` | `E9` clears `$0381` | `E6` | `DD` sets the release rate | `EB` clears the voice's bit **and, when the last bit clears, sets FLG bit 5 and zeroes EVOL** |
| `inverse_law` | `r = 214 / f` (then `r >> 1` is the countdown) | `r = 214 / f` (assumed; [U]) | [U] | bytes → semitones | rate table (docs/24 §12) | see docs/31 |
| `expr` | FF7: **lossy** — FF4's common `r = 50` → **4.280 Hz** (measured 4.293), and FF7's integer rate codes give **3.265 Hz** (code 2, **−23.7%**) or **6.530 Hz** (code 1, +52.6%), so the best code is **24% low**. **With today's shipped constant (6.25, not 6.53) the same conversion renders at 3.125 Hz = −27.0%, and code 1 at 6.25 Hz = +46.0%** — the constant update is a separate, unapplied change, so both numbers are stated [M-derived, task-7 §5] | FF7: lossy | FF7: **not_expressible** — the delay operand has no FF7 counterpart in `0xBC` | FF7: lossy (one-shot only) | mapped to the articulation's decay/release, not to a modulator | **per-channel → global**: the loss documented in docs/31 |
| `tally` | `dropped_`/`clamped_` as today | `dropped_` | `operandDropped_` (`0xD9`) | `clamped_` (`0xD6` length) | `dropped_`/`folded_` (`0xDC`) | `folded_`/`operandDropped_` (`0xD5`) |

**The one-line summary of the FF4 row:** rate is a *divisor* on a fixed base, stepped every **2** ticks;
the pitch excursion is an **absolute register offset applied upward only** (unipolar, mean +D/2, ≤0.52·x
cents p-p); the envelope is a **decay, not a modulator**; and the echo enable is per voice while the echo
itself is global.

### 2.2 FF7 (PlayStation, SPU, AKAO VERSION_1_0)

**Which entries are measurements and which are code readings is the point of this table.** The vibrato
rate and depth are now [M] (§3). Everything else is [C], because the FF7 side has never been measured
the way FF4 has.

| field | vibrato (`B4`/`B5`) | tremolo (`B8`/`B9`) | pan LFO (`BC`/`BD`) | pitch slide (`A4`), expression (`A8`/`A9`), tuning (`D8`) | reverb (`EA`, `C2`/`C3`) |
|---|---|---|---|---|---|
| `system` | **`ff7`** — AkaoVersion `V1_0`, PlayStation SPU, 24 voices, 512 KiB (note: the BUDGET is the driver's, the tracks are the song's — `driver.h:129-144`) [C] | ← same | ← same | ← same | ← same |
| `source_opcode` | `B4 delay rate shape`, `B5 depth` | `B8 delay rate shape`, `B9 depth` | `BC rate shape`, `BD depth` | `A4`, `A8`, `A9`, `D8` | `EA depth16`, `C2`/`C3` |
| `kind` | vibrato_pitch | tremolo_volume | pan_lfo | pitch_slide, expression_fade, tuning | echo_global (+ per-voice send in the source systems) |
| `scope` | **[C] per_TRACK in our player** — `modulation_[cue.track]` (`player.cpp:1221`) applied to `voiceOfTrack_[t]` (`player.cpp:1335-1337`), i.e. only the track's PRIMARY voice; the hardware's LFO is per-VOICE, so a track whose notes spill onto a second voice (the `0xF4` overlay path, `driver.h:62-68`) gets **no modulation on that second voice**. Re-armed per note (the delay/phase count from the track's last key-on, `player.cpp:1348-1357`) but the depth/rate persist across notes [C] | [C] per_track, same as vibrato | [C] per_track, same | [C] per_track (expression/fades are the track's own level) | **[C] GLOBAL** — one `songReverbEnabled_` boolean and one depth for the whole song, decided by the last applied `C2`/`C3`/`EA` cue (`player.cpp:1290-1298`); the cue records the track and nothing reads it. FF4's EON is per voice, so this is the scope loss docs/31 §6 documents |
| `rate_law` | `f = k / code` — **measured k = 6.53 ± 0.02**, shipped k = **6.25** (`player.h:141`), so the model form is right and the constant is 4.2–4.4% low [M]/[C]. **Not** tick-locked: the measured 153.0 ms is identical at tempo 17520 and 38763 [M] | **[C] no division** — `player.cpp:1251` uses the code as literal Hz; if the FF7 rate field has the same divisor semantics as `0xB4` (which the census's 1/2/3/10 values suggest but does not prove), this is wrong by a factor of the code [C+inference] | **[C] no division** — `player.cpp:1267`, same flag; the `0xBC` census (6/12/16/24) only reads as a pan speed under the divisor law [C+inference] | [C] n/a (one-shot / absolute values) | [C] n/a |
| **`rate_hz`** | **MEASURED: `f = 6.53 ± 0.02 / code` Hz** — code 1 → **6.536 Hz** (11 notes, two songs, r 0.91–0.98), code 2 → **3.257 Hz** (2 voices, r 0.97–1.00) [M] | **[C] WRONG AS CODED** — `player.cpp:1251` assigns `m.tremoloRateHz = (double)cue.a`, i.e. the raw code as **literal Hz**; the vibrato path right beside it divides (`player.cpp:1231`). The census shows tremolo rates 1, 2, 3, 10, so as coded a rate-1 tremolo wobbles at 1 Hz where the vibrato's rate 1 is measured at 6.536 Hz | **[C] WRONG AS CODED** — `player.cpp:1267` also assigns the raw code as literal Hz, and `0xBC`'s census is rates **6, 12, 16, 24** — as coded those are 6–24 Hz pan sweeps; under the divisor law they are 0.27–1.09 Hz, which is what a pan sweep is [C+inference] | [C] `A4` is one-shot semitones; `A8` expression 0..127; `D8` tuning is a signed byte spanning one octave (`player.cpp:786-793`) | [C] `EA` is a 16-bit wet level; `C2`/`C3` are one global boolean |
| `depth` | **MEASURED: code 10 → 9.82–11.06 cents p-p** (median 10.38, four measurements at base pitch registers 1718–4995, re-measured independently within 0.5%); **code 15 → 15.6–17.45 c p-p depending on the measurement window** (§3.3's window note; three measurements at 4975–12535) [M]. `player.cpp:1394-1398` produces **10.17 c p-p at depth 10** (median measured is **2% above** it, with the individual measurements spanning −3% to +9%) and 15.26 at depth 15 (**10–13% below** the measured median) | [C] [U] | [C] [U] | [C] | [C] |
| `depth_law` | measured p-p is close to *constant in cents* across a 7× range of base pitch (depth 10: 10.05 c at base 1718 vs 10.71 c at 4995; depth 15: 16.97 c at 4975 vs 17.45 c at 12535, or 16.91 vs 16.28 at the narrower window — the constancy holds either way), i.e. the driver scales the offset with the pitch — so a **relative (cents)** model is the right shape, unlike FF4's absolute-register model [M] | [C] `volume × (1 + swing)`, `swing = (depth&0x7F)/128 × scale × wave` (`player.cpp:1405-1416`) | [C] `volume_L × (1−swing)`, `volume_R × (1+swing)`, `swing = depth/128 × wave × scale` (`player.cpp:1418-1449`) | [C] | [C] |
| `delay_s` | [C] `player.cpp:1242` — `cue.c / sampleRate`; `cue.c` is `frameOf(tick + raw[0]) − frameOf(tick)` (`player.cpp:739-745`), i.e. **tempo-aware ticks → frames**. **The delay is counted from the track's last key-on, not from the cue** (`player.cpp:1354-1359`) — and that restart rule came from a *recording*, not from this rig [C, with a measurement behind it] | [C] same structure, explicitly **not measured** (`player.cpp:754-757` says so) | [C] none — `0xBC` has two operands | [C] | [C] |
| `shape` | [C] `player.cpp:1232` — the driver's own 16 form tables in `core/include/akseq/play/lfo_forms.h`; **measured**: the hardware's pitch steps through discrete register values, a staircase with a handful of levels per cycle, so shape 6 is a staircase and the table is the right vehicle [M for the staircase, C for the table] | [C] same tables | [C] same tables | [C] | n/a |
| `polarity` | [C] **bipolar** — `semitones = (centsRange/100) × fraction × scale × wave`, `wave ∈ [-1,1]` | [C] **bipolar** — `1 + swing`, `swing` signed | [C] bipolar balance | [C] unipolar (expression 0..127; tuning signed) | [C] on/off + wet level 0..10240 |
| `composition` | [C] multiplies the note's own pitch (`voiceBasePitch_`), so it composes with transpose and tuning | [C] multiplies the note's own per-side volume | [C] multiplies the note's own per-side volumes | [C] `A4` **displaces** the note (a ratio), `D8` composes with transpose | [C] global effect on the summed mix, **not** a per-voice send (`player.cpp:2478-2496`) |
| `cadence` | [M] the pitch register is rewritten every ~4.1 ms at code 1 (244 writes/s — measured as the median interval between writes, so this is the *write* cadence, not the value-change cadence); the step-by-step slice shows the value changing every ~12–48 ms, a staircase a handful of levels deep; the LFO is **not** locked to the sequence tick — the same 153.0 ms period was measured in songs at tempo 17520 (81.5 bpm) and 38763 (180.3 bpm) [M] | [U] | [U] | per tick | per chunk, at the render rate [C] |
| `enable_pairing` | [C] `B6` clears `m.vibrato` | [C] `BA` clears `m.tremolo` | [C] `BE` clears `m.panLfo` | [C] `A9`/`AB` are fades; `0xC0` transpose | [C] `C3` sets `songReverbEnabled_ = false` for the whole song |
| `inverse_law` | **[M] `code = 6.53 / f`** (rounded to an integer — this is where FF4's vibrato rate gets lost, §2.1) | code = 6.53 / f (assumed by symmetry; [U]) | code = 6.53 / f (assumed; [U]) | [C] | [C] |
| `expr` | source row | source row | source row | source row | **PSX has no per-voice echo bit; FF4's EON cannot be expressed** (docs/31 §6) |
| `tally` | [C] `clamped_` when the code rounds a source rate, `folded_`/`operandDropped_` for what the shared `0xB4` field cannot carry (§4) | [C] `folded_` (the depth arrives separately) | [C] `folded_`; `operandDropped_` for a source delay | [C] `folded_` for tuning, `clamped_` for a 16-bit source fade length | [C] **needs the scope counter §4 proposes**, not a tally: "N tracks had echo on, the target can express 1" |

**The one-line summary of the FF7 row:** the vibrato's rate law is now measured as `6.53/code`, which
is the *same form* as the code's `6.25/code` and 4% off, so the model was right and the constant was
slightly small; the depth model is +2% at depth 10 and 10–13% low at depth 15 (the range is the window
sensitivity §3.3 records); the modulators are **per-track** in this player while the hardware's are
per-voice, and the reverb is **global** while FF4's echo enable is per-voice; **and the two modulators
implemented as literal Hz — tremolo and pan — are the ones most likely to be wrong, because the
measurement says the rate field is a divisor.**

---

## 3. THE FF7 MEASUREMENT (attempted, run, and reported honestly)

### 3.1 The rig, and the safety check that let it run

`docs/23` names the headless PSX rig: `C:\AI_Work\PSF-SPU-Player` — `tools/mcp_server.py` wraps a
console program built from the player's own SPU core, `source/app/psf_spu_trace.c`, built as
`source/build/mingw32-release/psf_spu_trace.exe`. Its own header says it runs "with no window, no audio
device and no user". Checked and run under the same rules as the SNES rig:

```powershell
# 1. the trusted-path / MOTW check, BEFORE launching
Get-Item 'C:\AI_Work\PSF-SPU-Player\source\build\mingw32-release\psf_spu_trace.exe' -Stream Zone.Identifier
#    -> no stream (local build, 2026-10-08). Result: safe to run.
# 2. the trace, headless, output to a file. Console program, no window, never a .cmd, no kill.
$exe = 'C:\AI_Work\PSF-SPU-Player\source\build\mingw32-release\psf_spu_trace.exe'
& $exe "C:\AI_Work\Akao_Sequencer\FF7PSF\105 Tifa's Theme.minipsf" `
       "C:\AI_Work\Akao_Sequencer\scratch\master_ff7_tifa.jsonl" 20
#    -> traced 882000 frames (20.000 s): 6453 register writes, 28800 voice snapshots  (exit 0)
```

No window was created, no process was killed, no fallback was needed, and no approval prompt appeared.
(The `mcp_server.py` MCP layer was *not* used: the console program takes
`<song.minipsf> <out.jsonl> [maxSeconds]` directly, which is one less moving part.)

### 3.2 What the trace gives, and why the pitch register is the measurement channel

* `k:"w"` — **every** SPU register write with its sample position. Not decimated. This is the
  measurement channel: AKAO writes the voice's PITCH register on every LFO step.
* `k:"v"` — a full voice snapshot every 735 samples (60 Hz), too coarse for a 6.5 Hz LFO but useful as
  context.

The SPU PITCH register is 12.12 fixed point and its value is the voice's playback *rate*, so an
interval between two values is `1200·log2(a/b)` cents. Analysis: `scratch/master_ff7_vibrato.py`
(period by autocorrelation of the 1 kHz-resampled, note-segmented pitch series; depth as the **median
peak-to-peak inside one-period sliding windows**, which is robust to note boundaries and to LFO
excursions large enough to look like a note change).

### 3.3 The results

Songs traced, and what the sequence says they ask for (`psfinfo --disasm`):

| song | tempo | `B4` events | `B5` depth |
|---|---|---|---|
| 105 Tifa's Theme | 17520 | `delay 96 rate 1 shape 6` ×many | 10 |
| 106 Barret's Theme | 15987 | `delay 96 rate 1 shape 6` ×many | 10 |
| 102a Opening ~ Bombing Mission | 21462 | `rate 1 shape 6` (depth 15, and depth 20 at tick 3264) and **`rate 2 shape 6`** (depth 10) | 15 / 20 / 10 |
| 408 Hurry, Faster! | 38763 | `rate 1 shape 6` ×many, plus one `delay 0 rate 3 shape 3` at tick 3120 (depth **127**) | 10, and 127 |

Two windows matter here and neither was wide enough for everything: the depth-20 event sits at tick 3264,
which at this song's recorded tempo is ≈40.9 s while the trace is 24 s, so **the voices measured at depth
15 are the ones active earlier, and the depth-20 event was not measured** (task-7 §4 flags the same tick
attribution as UNVERIFIABLE without a tempo/beat column in the trace, since a mid-song tempo change would
explain it). And `408`'s rate-3/depth-127 event starts at ≈21.6 s; §3.4 records why its voice could not be
identified.

**Measured (all [M], from the three output files `scratch/master_ff7_vibrato_*.out.txt`):**

```
RATE — the vibrato, rate code 1 (Tifa's Theme, 6 notes with r>0.3):
  v1  1261 writes  6.536 Hz  r=0.98   windowed p-p 13 units @ base 2286 ->  9.82 cents
  v2  1229 writes  6.536 Hz  r=0.98   windowed p-p 13 units @ base 2379
  v5   484 writes  6.536 Hz  r=0.71
  v6   491 writes  6.536 Hz  r=0.88   v7 795 writes 6.536 Hz r=0.91
  median period 153.0 ms -> 6.536 Hz

RATE — the vibrato, rate code 1 (Hurry, Faster!, 10 of 10 notes):
  v12 2117 writes  6.536 Hz  r=0.91..0.98   windowed p-p 10 units @ base 1718 -> 10.05 cents
  median period 153.0 ms -> 6.536 Hz      <-- tempo 38763 vs Tifa's 17520: SAME period

RATE — the vibrato, rate code 2 (Opening ~ Bombing Mission, r=1.00 and 0.97):
  v8   722 writes  3.257 Hz  r=1.00   windowed p-p 31 units @ base 4995 -> 10.71 cents
  v9   201 writes  3.257 Hz  r=0.97   windowed p-p 16 units @ base 2496 -> 11.05 cents

DEPTH — code 15 (the same song's rate-1 voices):
  v6  1511 writes  6.494 Hz  r=0.99   windowed p-p 100 units @ base  9954 -> 17.31 cents
  v14  960 writes  6.494 Hz  r=0.99   windowed p-p 127 units @ base 12535 -> 17.45 cents
  v7   558 writes  6.536 Hz  r=0.99   windowed p-p  49 units @ base  4975 -> 16.97 cents
```

**Window sensitivity, stated because it is real:** the depth-10 figures are robust — task-7 re-measured
them from the raw JSONL within **0.5%** (9.80 / 9.77 / 10.69 / 11.04 c). The **depth-15** figures are
not: a narrower window gives 56/108/49 units instead of 100/127/49, i.e. 15.58 / 16.28 / 16.91 c, so
that row's median is somewhere in **15.6–17.3 c** depending on the window width. The depth-10
conclusion ("the player's 10.17 c is essentially right") does not depend on the choice; the depth-15
conclusion ("the player is 13% low") does, and should be read as "10–13% low".

**Two laws fall out, and both are [M]:**

1. **`f = 6.53 ± 0.02 / code` Hz.** Code 1 → 6.536 Hz (153.0 ms); code 2 → 3.257 Hz (307.0 ms);
   `f × code` = 6.536 and 6.514. The player's `kAkaoVibratoRate1Hz = 6.25` is **4.2–4.4% low** — the
   same formula, a slightly small constant.
2. **The LFO is not tick-locked.** The same 153.0 ms period was measured in two songs whose tempos
   differ by 2.2× (17520 → 81.5 bpm, 38763 → 180.3 bpm). `player.h:138-140` says the driver "steps the
   LFO table once every `code` ticks via a countdown divisor register at 120($s0)"; if the countdown
   were the *sequence* tick, the period would have scaled with tempo. It did not. **The measured fact
   is tempo-independence**, which the `6.25/code` form happens to get right; whether the countdown is
   some other fixed-rate clock is [U].

**Depth, and the shape of the law:** code 10 → 9.82/10.05/10.71/11.06 c p-p (median **10.38**);
code 15 → 15.6–17.45 c p-p depending on the window (16.97/17.31/17.45 at the one-period window used
here; 15.58/16.28/16.91 at a narrower one — see the note above). The p-p in *register units* varies with pitch
(10, 13, 16, 31, 100, 127 units) while the p-p **in cents stays nearly constant** across a 7× range of
base pitch — so FF7's depth is a *relative* excursion, unlike FF4's absolute register offset (§2.1).
The player's model (`player.cpp:1394-1398`) yields 10.17 c at depth 10 (median measured 10.38, **+2%**)
and 15.26 c at depth 15 (measured median 15.6–17.3 depending on the window, **10–13% low**). Two points
is not a fitted law; the honest statement is "+2% at depth 10, 10–13% low at depth 15, and a third depth
would settle whether the slope is 1.02 or ~1.45 c per unit".

**The waveform [M, qualitatively]:** the pitch steps through discrete values rather than following a
sine — Tifa's voice 1 runs 2289…2293 and Hurry's voice 12 runs 1718…1724, i.e. a staircase with a
handful of levels per cycle. That is the shape vehicle the driver's own `LFO_FORMS[]` tables carry in
`lfo_forms.h`, so the vehicle is right even though the converter's *FF4* path asks for shape 0.

### 3.4 What the FF7 measurement could NOT get, and why (no fallback, no guess)

1. **Rate code 3 — [U].** The only rate-3 vibrato in the 90-song set is `408 Hurry, Faster!`
   `+0xCCB delay 0 rate 3 type 3` + `B5 depth 127` at tick 3120 (≈21.6 s). The predicted period is
   `6.53/3 = 2.18 Hz = 459 ms`. In the 22–45 s window the only voice with a fittable period is **v12**,
   the rate-1 voice, whose peaks are 153 ms (r 0.86) and its harmonics 306, 460, 614 ms — the 460 ms
   peak is the **third harmonic of 153 ms**, not a rate-3 fundamental
   (`scratch/master_ff7_rate3_check.py`, output in `scratch/master_ff7_rate3_check.out.txt`). The voice
   carrying the depth-127 vibrato could not be identified from the trace alone: the trace records SPU
   voice indices, not track numbers, and `psfinfo --voice-trace` reports the player's tracks without the
   SPU voice it allocated. **What would settle it:** a trace window starting at 21.6 s with the *track*
   → SPU-voice allocation logged, or `psfinfo` growing an allocation column.
2. **Tremolo — [U].** `408 Hurry, Faster!` has exactly one tremolo (`B8 delay 0 rate 3 type 5`,
   `B9 depth 120`) at the same tick; its voice's VOL_L series autocorrelates with a *forest* of peaks
   (21, 49, 70, 89, 129, 153 ms at r 0.94–0.98) dominated by 153 ms — the note rhythm and the rate-1
   vibrato's period, not a clean 2.18 Hz tremolo. Reporting any of those as "the tremolo rate" would be
   exactly the kind of plausible-looking wrong constant this document exists to prevent, so the tremolo
   rate is **UNVERIFIED** (`scratch/master_ff7_tremolo_check.py`,
   `scratch/master_ff7_tremolo_check.out.txt`).
3. **Pan LFO — [U].** Only 23 `0xB8`/`0xBC` events exist across the 90 songs and none was traced.
   Its rate operand census (6, 12, 16, 24) is the *inference* behind §2.2's "wrong as coded", not a
   measurement.
4. **Barret's Theme produced no fittable period** — only 1823 register writes in 20 s and no voice with
   ≥40 pitch writes, i.e. its notes are too long for the LFO to complete cycles inside the window. It
   is not evidence against anything; it is a window that was too short.

---

## 4. THE LOSS / CAPABILITY MODEL

For each kind, what each system cannot express, and **which counter should say so**. The counters
already exist and already carry a reason string (`akao_snes_v1.cpp:562-583`):

```cpp
  void reportTallies() {
    auto report = [&](const std::map<int, DropTally>& tallies, const char* verb) {
      ... "FF4 " + hex(opcode) + " " + commandName(opcode) + " " + verb + " N time(s): " + reason;
    };
    report(dropped_, "dropped");        // an event with no target at all
    report(folded_, "folded");          // the information moved somewhere else (a loop, an envelope)
    report(operandDropped_, "lost an operand");
    report(clamped_, "clamped");        // a range limit
    report(undetermined_, "undetermined");
  }
```

| kind | FF4 → FF7 gap | PSX/FF7 → FF4 gap | where the loss should be reported |
|---|---|---|---|
| vibrato (pitch) | **rate quantisation**: FF4 `r = 50` → 4.280 Hz (measured 4.293), and FF7's integer codes give 3.265 (code 2, **−23.7%**) or 6.530 (code 1, +52.6%) — the nearest FF7 code is **24% low** [M-derived]. **With the shipped constant (6.25) the same two codes render at 3.125 Hz (−27.0%) and 6.250 Hz (+46.0%)**, so the magnitude depends on whether the constant update lands [M-derived, **CORRECTED task-7**] | expressible: FF7's 6.536 Hz maps to FF4 `r = 32`, giving 6.688 Hz (**+2.3%**) [M-derived] | `clamped_` is the wrong verb for this: it is a **nearest-grid** loss and needs its own reason string with the percentage, e.g. *"FF4 D8 rate 50 = 4.28 Hz; nearest FF7 0xB4 rate code 2 = 3.27 Hz at the measured constant (−24%), 3.13 Hz at the shipped one (−27%)"* |
| vibrato depth | FF4's depth is an absolute register offset, so its cents depend on the note; FF7's is a relative cents range. A single FF7 depth cannot match both a pad and a trumpet | FF7's depth 15 (17.3 c) is finer-grained than FF4's 0.52·x grid | `folded_` today; the schema wants the **note-dependent magnitude** printed, not just the fact |
| tremolo | same as vibrato | same | `dropped_`/`folded_` |
| pan LFO | **the delay operand has no FF7 operand** (`0xBC` takes rate and shape only) — already tallied as `operandDropped_` for `0xD9` | FF7's pan LFO has no delay either | `operandDropped_` ✓ already correct |
| pitch slide | FF7's `0xA4` has no `Off`, but the ARM maps onto one `0xA4` per note it covers and `E6` ends it; the delay is expressible after all — the note is split at it (docs/24 §13.11) | FF7's `0xA4` is the per-note shape FF4 arms | `folded_` (`0xD6`, the arm -> one ramp per note) + `folded_` (`0xE6`, the disarm) ✓ |
| volume / expression fade | FF4's fade lengths are 16-bit, FF7's one byte → `clamped_` | — | `clamped_` ✓ |
| envelope (GAIN) | FF7 has no per-voice envelope automation: the PSX ADSR is per-articulation, so FF4's per-voice GAIN decay has to become the articulation's decay/release (docs/24 §12, docs/27) | — | `folded_` with the **rate→time** number, which is the constant that was wrong by 4400× |
| echo send | **the S-DSP's per-voice EON has no PSX counterpart at all** — the PSX reverb is global with a wet level. This is not a scaling loss; it is a *scope* loss (docs/31 §6) | — | needs a scope flag, not a tally: the conversion should report **"N tracks had echo on, the target can express 1"** |
| shape index | FF4 has one vibrato command with no shape operand; its waveform is the driver's own staircase. So an FF4 → FF7 conversion should force the shape to the measured staircase form, not ask for a sine | FF7's 16 forms are far richer; the FF4 driver's own table is the only form it has | `folded_` with the shape actually chosen |

**Two rules for the loss model, both learned this session:**

1. **A dropped operand and a wrong unit are different failures, and only the first is currently
   reported.** The 4400× decay error carried no tally because nothing was dropped — the *law* was
   wrong. The schema's `inverse_law` field (15) is what makes a unit error checkable: if two systems
   each publish their inverse law, a converter can assert `physical(source) ≈ physical(target)` and
   fail loudly when it does not.
2. **A loss of scope is not expressible as a loss of precision.** "Some channels echo" → "the whole
   song echoes" (§7) cannot be written as a clamp or a drop; it needs its own report line, and
   `docs/31` §6 is the worked example of what happens when it is not reported at all.

---

## 5. THE SEQUENCING (documentation first — **NOT IMPLEMENTED**)

**Step 1 — this document.** The canonical fields (§1) and the two rows (§2) exist before any code, so
the table is reviewable as prose. Nothing has been implemented in this task.

**Step 2 — one `constexpr` registry table, in the style of `core/include/akseq/config/driver.h`.**
That header is the precedent: a portable, windowless, I/O-free table (`kDrivers[]`, `driver.h:149`) whose
entries are asserted rather than eyeballed, with the reasoning in the comments beside the data and a
clear "what is NOT claimed" paragraph. The modulation registry should be the same shape:

```cpp
// NOT PRESENT - this is the proposed shape, not existing code.
struct ModulatorLaw {
  std::string_view system;          // "ff4" | "ff7"
  std::string_view opcode;          // "D8" | "B4"
  ModulatorKind    kind;
  ModulatorScope   scope;
  double           base;            // Hz: FF4 214.0, FF7 6.53
  double           unitPerCode;     // 1.0 for a divisor law; documented per system
  Evidence         evidence;        // Measured{probe} | CodeReading{file, line} | Unverified{how}
  std::string_view source;          // "scratch/mesen_verify_report.md s1" | "player.cpp:1394"
};
```

Two properties matter more than the field list, and both come from this session's failures:

* **the evidence field is an enum with a payload, not a comment**, so a table entry cannot be written
  without saying where the number came from;
* **the base and the law are separate fields**, because `6.25` and `6.53` differ only in the constant
  while `214/r` and `6.53/code` differ only in the direction — and a single "rate" number conflates the
  two, which is exactly how FF4's 50 was fed into a field expecting an FF7 code.

**Step 3 — the transforms**, one per (kind, source, target), each required to publish its inverse.
A transform that cannot fill a schema field must return "not expressible" rather than a nearest guess.

**Step 4 — the tallies**, wired so that every transform's "lossy" or "not expressible" answer lands in
`dropped_`/`folded_`/`operandDropped_`/`clamped_` (or a new scope counter) with the *magnitude* in the
reason string. Today the reasons are prose written by hand at each site; the schema makes the magnitude
mechanical.

**Step 5 — a gate.** One test per row of the registry that asserts the law at a known point
(`6.53/code` at code 1 = 6.536 Hz; `0.52 × x` cents at x = 20) against a constant stored *beside its
probe*, so a future edit that changes a constant without a measurement fails the test rather than the
listener. `docs/04`'s "every format claim gets an oracle-backed test" is the same rule.

---

## 6. THE TWO HARD CASES

### 6.1 Scope: the same word means five different things

Both of this session's hardest bugs were **scope** bugs, and neither was a units bug:

| what the source says | what it actually applies to | what our target has | what went wrong |
|---|---|---|---|
| FF4 `DC VolumeEnvelope` (per **voice**) | one voice's envelope | FF7 expression is per **track** (`0xA9`) and the PSX ADSR is per **articulation** | mapping a per-voice envelope onto a per-track expression makes two voices on one track share a fade (docs/24 §11) |
| FF4 `EA`/`EB` (per **voice**, via EON) | which voices feed the echo line | the PSX reverb is a **global** effect with one wet level | the conversion emits a global `0xC2`/`0xC3` per track, so *the last EA/EB in global tick order wins* — one track's `EB` silences every other track's echo (docs/31 §0.4/§6.0) |
| FF7 `B4` vibrato | per **track** in the player (`modulation_[track]`) | the SPU LFO is per **voice** in the hardware | fine while one track = one voice; wrong the moment a track's notes spill onto a second voice (the `0xF4` overlay path, `driver.h:62-68`) |
| FF7 `C2` reverb on | **global** | FF4 EON is per voice | the reverse direction of the same loss |
| FF4 GAIN envelope | per **voice** | per **articulation** on the PSX | the envelope has to move to the articulation, which is why `docs/27` exists |

The schema's answer is to make `scope` a required field with a value from a closed set, **plus a second
field naming what can change it** (a note-on, a track's own command, the song header). A converter that
is asked to move a `per_voice` modulator onto a `per_track` target must report the widening; the report
is the deliverable, not the silently-widened result.

### 6.2 Composition and polarity: a vibrato is not a vibrato

The measured rows disagree about what a vibrato *is*, and the disagreement is not in the units:

* **FF4's vibrato is UNIPOLAR UPWARD** [M, **CORRECTED task-7**]: the register swings from the note's
  own pitch up to +D and never below it (three routes in §2.1's `polarity` cell), so the note sits
  **D/2 sharp on average** while the vibrato is armed. **This is §1.1 case 1** — the unipolarity is in
  the mapping, not a defect to compensate with half the depth.
* **FF4's depth is also an ABSOLUTE register offset** — the same operand 3 gives 10.6 cents on a pad and
  7.60 cents on a high trumpet [M]. It is a *register* wobble as well as a one-sided one.
* **FF7's shape 0 is BIPOLAR** (`kForm00`, −32767…+32767, 24-step mean +1024 = +0.03·D), so feeding a
  unipolar FF4 vibrato into it **doubles the p-p** (at depth 20: 20.34 c against the hardware's
  10.07–10.59 c) and loses the +D/2 mean. FF7's **shape 2 is the unipolar one** (`kForm02`, 0…+32767,
  24-step mean +14336 = +0.437·D): with the depth operand *unchanged* it reproduces both the p-p
  (10.17 c) and the mean (+4.45 c) — so for this pair the fix is the **shape index alone**, and
  docs/24 §13.8's "shape 2 **plus** a ~0.5 depth scale" would halve it again (task-7 §2, R2).
* **FF7** produces an excursion that is nearly **constant in cents** across a 7× base-pitch range
  (depth 10: 10.05 c at base 1718 vs 10.71 c at base 4995; depth 15: 16.97 c at 4975 vs 17.45 c at
  12535) [M]. It is a *musical* wobble.
* **The player's model** is the FF7 shape (a fixed cents range scaled by depth), so converting an FF4
  vibrato with it is *correct in magnitude only where the two happen to agree* — wrong on a high
  trumpet (absolute-offset source), and wrong in *polarity/shape* until the shape index becomes part of
  the conversion.
* **Tremolo** is a *multiplicative* swing around the note's own level in the player
  (`volume × (1 + swing)`, bipolar) while FF4's audible diminuendo is a GAIN *decay* (unipolar−). Convert
  the decay as a tremolo and the note's centre level moves by half the depth — §1.1's answer 2, applied
  where §1.1's answer 3 is correct.
* **Pitch slide vs vibrato** are already kept apart in the player (`slideRatio` composes with the
  vibrato's ratio rather than replacing it, `player.cpp:1382-1400`) — that is the *right* pattern and
  the schema should name it: **composition is a field, not an implementation detail**, because the bug
  it prevents (one modulator overwriting another's contribution) is invisible until two are armed
  together, and 1043 of the FF7 set's 1114 modulation spans never turn off (`modulation` census).

> **Why this is the case the schema exists for, in one line.** Both systems call it "vibrato", both
> send a rate and a depth, and the conversion is still wrong three ways at once — offset (0…+D vs
> −D/2…+D/2), shape (staircase-up vs sine), and unit (absolute register vs fixed cents). A byte copy
> cannot see any of the three; the `polarity`, `shape`, `depth_law` and `composition` fields are what
> make each one a value a converter has to state.

---

## 7. WHAT IS STILL UNKNOWN

1. **FF7 rate code 3 and above — [U].** Measured: 1 and 2 (§3.3). The single rate-3 event's voice could
   not be identified from the trace. *Would settle it:* a track→SPU-voice allocation column in
   `psf_spu_trace`, or a trace started after 21.6 s with the voice known from a register trace.
2. **FF7 tremolo and pan-LFO rate and depth — [U].** §3.4 items 2–3, with the blocker for each. The
   strong suspicion that both are divisors on the same 6.53 Hz base (making `player.cpp:1251` and
   `1267` wrong as coded) is an **inference from the operand census**, not a measurement.
3. **FF4 tremolo and pan-LFO rate and depth — [U].** The Mesen rig measured the vibrato and the GAIN
   law; the other two share the block structure and the same divide, but no song window was measured for
   them.
4. **FF7 depth at a third depth value — [U].** Two points (10 → 10.38 c, 15 → 15.6–17.3 c, the range
   being §3.3's window sensitivity) do not distinguish a 1.02 c/unit slope from a ~1.45 c/unit one, and
   the player uses 1.02.
5. **The FF7 delay's restart rule — [C] with a recording behind it, not this rig.** `player.cpp:1354`
   counts the delay from the track's last key-on because a user recording showed it; the trace shows
   the *delay is tempo-aware* but the measured window could not isolate a note-by-note restart.
6. **What FF4's tick IS — [U].** The gate is now settled: `$11D0: DEC / BNE / reload 2` runs the
   modulation body **once every 2 decrements** (2 driver ticks), and docs/24 §13.5's derivation fixes
   that tick at **214.6 Hz** from the measured 14-frame cycle at r = 50 [**CORRECTED task-7** — this
   document previously said "every 3 driver ticks", which task-7 R3 refuted and which contradicted its
   sibling document]. What is *not* settled is what that clock is: 214.6 Hz is not the sequence tick
   (FF4's tick rate at ordinary tempos is ~80–120 Hz), so it behaves like a fixed-rate timer — but no
   measurement isolates it.
7. **FF7's rate law in ticks — [U].** Two songs at 2.2× different tempos gave the same 153.0 ms, which
   rules out the sequence tick as the direct driver *of the measured period*, but not a fixed-rate
   countdown that the driver labels a tick.

---

## 8. Sources and probes

**Measurements quoted in this document**

* `scratch/mesen_verify_report.md` — the FF4 hardware session (vibrato rate/depth law, GAIN decay table,
  EON masks), by the `verifier` teammate through the headless mesen-mcp fork.
* This document's own FF7 session, run by this task:
  * `scratch/master_ff7_vibrato.py` — the rate/depth fit (period by autocorrelation, depth by windowed
    p-p); per-song outputs `scratch/master_ff7_vibrato_{tifa,hurry,opening,barret}.out.txt`.
  * `scratch/master_ff7_rate3_check.py` — the targeted rate-3 search
    (`scratch/master_ff7_rate3_check.out.txt`).
  * `scratch/master_ff7_tremolo_check.py` — the tremolo autocorrelation spectrum
    (`scratch/master_ff7_tremolo_check.out.txt`).
  * Raw traces: `scratch/master_ff7_{tifa,barret,opening,hurry}.jsonl` (5.7, 5.7, 7.0 and 13.4 MB —
    scratch material, not committed; regenerate with the one-line command in §3.1).
  * `scratch/master_ff7_modulation_census.txt`, `scratch/master_ff7_rate_songs.txt`,
    `scratch/master_ff7_trempan_census.txt` — the operand censuses from `psfinfo --modulation`,
    `--vibrato` and `--disasm`.

**Code read for the [C] column**

* `core/include/akseq/play/player.h:132-146` — `kAkaoVibratoRate1Hz = 6.25` and its claimed provenance.
* `core/src/play/player.cpp` — the cue construction at `732-785`, the state application at `1223-1277`
  (including the literal-Hz tremolo and pan rates), the render-time arithmetic at `1330-1449`.
* `core/src/codec/snes/akao_snes_v1.cpp` — the FF4→FF7 emission and the five tallies (`562-615`).
* `core/include/akseq/config/driver.h:1-199` — the registry style the sequencing section proposes.
* `core/include/akseq/play/lfo_forms.h` — the driver's own 16 LFO form tables.
* `docs/10` §10.4 (the FF7 modulator chart and its census), `docs/24` §11–12 (the FF4 handlers and the
  hardware verification), `docs/31` (per-channel echo), `docs/27` (FF4 volume envelopes).

---

## 9. The candidate BASE SET: the PS1 common vibrato LFO types 0-15

> **CORRECTED 2026-10-18 (docs/82 §1.2, the measured audit).** The reconciliation this section
> demands is **done**: the driver's own pointer table (driver image 0x3ADCC in the FF7 psflib)
> aliases 0x0D/0x0F → 0x09 and 0x0E → 0x08, so there are 13 tables and no missing three. The badge
> chart has been regenerated from that state: 0D/0E/0F are drawn as their alias targets, FF5's badge
> is MEASURED (docs/58: a bipolar two-level square → shape 01, replacing the amber "reported shape
> 00"), FF6 arrives (docs/50: a phase-accumulator triangle → shape 09), and FF7's census gains
> shapes 3 and 0x0C (the noise form IS used — five sites in the uncapped census). FF2/FF3's vibrato
> badges now map to shape 03: the hardware trace in docs/43 shows the period alternating base−1/base,
> an up-only square. The one table data delta found: form 00's ramp was missing its leading +8191
> (fixed in lfo_forms.h; the loop pair was already right).

**Proposal from the user, recorded not implemented:** *"It looks like FF7 and FF8's vibratos look the same
based on BRR890's twitter post, so maybe we should use that as our 'base modulator' reference that all games
need to link to?"* The chart itself is now kept with this document at
`docs/images/ps1-common-vibrato-lfo-types-0-15.jpg` (external research, BRR890), showing 16 types with their
table offsets.

**IT IS THE SAME TABLE THIS PROJECT ALREADY PARSES, WHICH IS WHY THE PROPOSAL IS CREDIBLE.** The external
chart's type 12 is a dense pseudo-random form, and `lfo_forms.h`'s index `0x0C` is documented in the header
as "a 256-entry pseudo-random noise form" - and our generator parses that form as **259 entries = 256 + the
three control entries**, which is the same object seen from the other end. Two independent readings agreeing
on the noise form is the strongest evidence available that the PS1 table is one shared table rather than a
per-game invention, and it is what makes "base set, other games link to it" plausible rather than hopeful.

**WHY IT FITS THE SCHEMA.** docs/32's canonical fields already have a place for this: a base set is the
canonical `shape` vocabulary, and every other system gets a mapping row that says which base form (if any)
its own modulator corresponds to, with the capability loss where none does. FF4's measured vibrato is the
first worked row - unipolar upward, which maps to shape 2 rather than shape 0 - and its rate is the first
recorded loss (FF4's 4.28 Hz at r=50 cannot be expressed by FF7's integer rate codes within 24%).

**THE FIRST THING TO RECONCILE, BEFORE ANY TABLE IS BUILT.** Our parsed set has 13 addressable shapes
(`LFO_FORM_00`..`LFO_FORM_0C`); the chart shows 16 (0-15), and several of its types name the SAME table
offset (09/13/15 at +0x358, 08/14 at +0x2D0), which suggests the higher types are aliases or
different-length reads of tables we already have. So the reconciliation is: does our `kForm00..kForm0C` cover
the chart's 0-15 with aliases, or are three genuinely missing? That is a reading task against
`lfo_forms.h` and the driver, not a guess - and it should come before anything links to a shape index that
might mean two different things.

**STATUS: NOT IMPLEMENTED.** No table, no registry, no mapping code. Recorded here so the decision and its
evidence are findable, per the user's own sequencing (documents first, then the table in the style of
`config/driver.h`, then the transforms).

**THE BADGE CHART EXISTS: `docs/images/akao-modulator-shapes-by-driver.png`**, generated by
`python tools\make_modulator_badges.py` from `lfo_forms.h` (so the shapes cannot drift from the code), in the
same dark style as the external chart the user supplied. Sixteen panels, one per type; thirteen drawn from our
own table and three placeholders, each saying WHY (types 0D/0E/0F are the external chart's +0x358 / +0x2D0
entries, which our extraction does not carry - the 13-vs-16 reconciliation above is what clears them).

**THE BADGE RULE, which is the point of the chart:** each panel carries one badge per driver that uses that
shape, and the badge shows THAT DRIVER'S OWN index for it - so the panel for the shape we call 02 reads
`FF4 02`, and the panels FF7's census actually observed read `FF7 00`, `FF7 01`, `FF7 05`, `FF7 06` and
`FF7 0A`. A badge is **teal when this repository measured or counted it** and **amber when it was reported**
- FF5's `00` is amber, because the user reports it and nothing here has measured FF5. Panels no driver uses
carry "no driver uses this shape today" rather than being left blank, which is itself information: FF7's
census found it using only five of the thirteen shapes.

**WHAT THE CHART ALREADY SHOWS THAT IS WORTH KNOWING:** FF4's measured vibrato maps to shape 02 (and the
converter now emits it), FF7's does not touch that shape at all, and FF7 and FF5 both land on 00 - which is
exactly the situation a base set exists to make visible, because "both use 00" is a fact about the shared
vocabulary rather than a coincidence about two games.

### 9.1 The NES rows (added 2026-10-10): FF2 and FF3, read from their own engines — docs/37 §3.2, docs/38 §4

The Final Fantasy NES drivers (FF1 1987 / FF2 1988 / FF3 1990, all documented in docs/36–38) have **no
shape indices at all** — every modulator is software running on the 60 Hz frame budget (docs/35 §2), so a
NES row is a *mapping* onto the base set, not an index citation. The chart's badge for them is blue
(**DRIVER-READ**, a third evidence class between REPORTED and MEASURED: read from the engines' own data
this session via the Quantam specifications and the FF3 disassembly — stronger than a report, weaker than a
measurement), and the badge text carries an **arrow** (`FF3 →05`) because the index shown is the base
shape it maps to, not one the driver itself knows about.

| NES modulator | implementation (source docs) | closest base shape | the fields docs/32 §1 requires, compressed |
|---|---|---|---|
| FF2 vibrato (looping **pitch** envelope) | square wave in **period-offset space**, depth ±1 period unit typical, half-periods 3–4 frames (≈7.5–10 Hz), 7–15 frame delays, two envelopes with growing depth | **01** (bipolar square) | rate `60.0988/(2·halfFrames)` Hz [D]; depth **period-linear** — ±6.8 c/side at A440, doubling per octave up [D-derived, 2× figure conflict with the spec flagged [U] in docs/38 §4.1]; delay in frames [D]; polarity bipolar; composition additive-on-period, with the `$100`-boundary centre-drift artifact [D] that a conversion loses |
| FF3 vibrato (same mechanism, indexed envelopes) | same square-in-period-space family; the 16-entry table is dumped in docs/38 §4.1 | **01** | same fields; the depth-1 unit ≈ ±3.3 c per the spec vs ±6.8 c derived — [U], settle by rendering |
| FF3 tremolo (looping sustain/release modification) | square wave in **level** space, unipolar-**down** (subtracts from a decaying level; never above it), depth up to the full envelope volume, fastest 2-frame loop = 30 Hz | **05** (unipolar-negative square) | depth in envelope-volume units → dB conversion at conversion time; polarity per docs/32 §1.1 **case 2** (half depth + offset on a bipolar target) |
| FF2 tremolo (longhand pulsing sustains) | the engine supports looping volume envelopes and **no envelope uses the loop** [Q], but several envelopes **write the tremolo out longhand**: `$BE87` alternates `15:3/12:3` (≈10 Hz), `$BD99` `15:1/12:1` (≈30 Hz), `$BD43` `15:2/13:2` (≈15 Hz) — two-level squares, **one-sided downward** from the `$E1–$EF` base (final vol = floor(base×scale/15) can only dip below it) | **05** (unipolar-negative square) | depth = scale-unit difference; rate = 60/cycle-frames, tempo-independent (envelopes step in frames while notes count ticks — docs/37 §2.4); no delay field; per-note restart |
| FF2/FF3 pitch slides | one-shot envelopes, not LFOs — they are `D6`/`A4` material, not shape rows | — | docs/39 §4.2 |
| FF1 tremolo (envelope patterns `$EC–$EF`) | a **triangle wave in level space riding a decay** — zigzag volume patterns with an **8-step up/down cycle**, depth **±4/15 of full scale, symmetric around the decaying trend**; rate = steps-per-frame × 7.512 Hz where steps-per-frame = `lut_EnvSpeeds[$F8 operand]/8` (16-entry LUT, top entry = 16 steps/frame; which speeds the songs use: **[U]**, docs/36 §5) | **09** (triangle) | polarity: **bipolar around a falling mean** — the note dies underneath the zigzag, so unlike any AKAO tremolo the centre level is not steady; no depth/rate parameters (both baked into the table + `$F8`); composition caveat recorded in docs/36 §5 |
| FF1 vibrato | **does not exist** — no pitch modulation of any kind in the engine (docs/36 §5) | — | recorded as absent, not as a gap |
| pan (all three) | **cannot exist** — the 2A03 output is mono (docs/35 §3) | — | source row `not_expressible (source has no pan)`; answers the standing panbrello question |

**What this changes about the chart:** type 01 now carries `FF2 →01` and `FF3 →01` beside `FF7 01`,
type 05 carries `FF2 →05` and `FF3 →05` beside `FF7 05`, and type 09 carries `FF1 →09` — all
regenerated from the updated `tools/make_modulator_badges.py`, so the picture and the code still
cannot disagree. The four NES engines land on **three different base shapes for their modulators**
(01 square vibrato, 05 unipolar-down tremolo, 09 level-triangle tremolo) — which is the base set
doing its job: engines that never shared a vocabulary now share a chart, and the *absences* (no FF1
vibrato at all, no pan anywhere) are recorded as facts rather than left silent.
