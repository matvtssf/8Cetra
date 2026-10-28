# 135 — Chrono Trigger's SNES sound effects, audited against the game's own captures: the resident-bank tuning fold, SNES-exact pitch modulation, and the backup-noise sample

**Status: in progress this round (2026-10-23).** The user's request:
*"Audit Chrono Trigger SNES sound effects. Utilize Mesen 2 MCP to verify oracles at i:\music work\spc\ctsoundfx
with the imported sound effects in 8cetra."* The reports attached to it were: **pitch modulation is wrong**
("the 'Voice of Lavos' being a song that is also affected; tuning the pitch modulation to be SNES perfect may
fix a lot of songs"), the **backup/secondary noise sample** the AKAO drivers stream through ARAM ("on SNES
drivers it is a driver feature, so importing it must not affect our ARAM count; on PS1/PS2 it should be a real
sample that eats the ARAM budget, and its long loop point must be found"), and **"Cursor" selection**, which
*"sounds like the right sample but the note is off tune"*.

Oracles: the 183 `.spc` captures in `I:\Music Work\SPC\CTSoundFX` (Dirtie/JLukas, Chrono Compendium 2005) played
through the **Mesen 2 MCP** headless fork (`F:\InfinityTester\SNES Version\mesen-mcp`, port 12345, `get_state` /
`read_memory` memory types 21 = ARAM and 23 = the 128-byte S-DSP register file, plus the recorder methods for a
WAV of the emulator output), and 8Cetra's own **in-app MCP** (`--mcp-port`, `akseq_status` / `akseq_track` /
`akseq_bank` / `akseq_cue_log` / `akseq_render` / `akseq_snapshot`). The 8Cetra side was verified in the
canonical binary `build-ui\ui\akseq-qt.exe` and in the packaged build when it ships.

---

## 1. "Cursor selection": the right sample, the wrong note — a stored-rate fold the resident bank was missing

**What the user described.** *"the sound effect Cursor sounds like the right sample but the note sounds off
tune."* Both halves are literally true in the data: the effect selects the right DIR slot, and the row's tuning
was wrong by a constant 413.6 cents.

**The oracle.** Effect `0x00` is "Cursor selection" (`soundfx.txt`); its capture is `00.spc`. The saved DSP
block holds KON=`0x80` pending on voice 7 with SRCN=2, PITCH=`0x1B76` (7,030), GAIN mode. A from-t0 probe (no
transient discard) shows the pending KON is this effect's note: voice 7 is the only voice that ever sounds,
dp `$8E`=`0x00`, dp `$20`=`0x3306` (the stream's End byte). The pitch series is an arithmetic sequence in the
**register**: 7,030 → 8,348 → 9,666 → 10,984 → 12,302 → 13,620 (+1,318 per driver tick). 5,716 is exactly
slot 2's measured tuning word (unity 71, −23 cents) at key 77, so 5,716 is the note's own BASE and the saved
7,030 is the base plus **one slide step**: the effect player has already advanced the slide once when it keys
the note on. (The first version of this section read 7,030 as a capture artefact and treated 5,712 as the
start; the third defect below corrects that.)

**The defect, measured in the app.** The CT resident-SFX bank applied the cartridge's `$1F00` tuning word as
`unityKey`/`fineTuneCents` with **no stored-rate fold**. The registers then match the hardware (the word law and
the note ladder give the hardware register value), which is what the previous round measured and why it believed
the bank was right — but a register is not an audible pitch: our chip consumes `(register/4096)*44100` **stored**
frames a second, and the transcoder stores CT's resident rows at its own solved rates. Measured from the real
bank builder: **slots 1,2,3,4,6,7,8 = 56,000 Hz; slots 0 and 5 = 28,000 Hz.** Without the fold:

| rows | stored rate | error |
|---|---|---|
| slots 1,2,3,4,6,7,8 | 56,000 Hz | **−413.58 cents** (flat) |
| slots 0, 5 | 28,000 Hz | **+786.42 cents** (sharp) |

Cursor is slot 2 at 56,000 Hz: audible register 4,501.5 against the hardware's 5,716.2 = −413.6 cents. The
octave copies had the same class of error whenever their own solved rate differed from their base row's
(measured: 14 of 15 copies solve to 44,100 Hz; slot 0's +1 copy solves to 28,000 Hz).

**The fix** (`core/src/play/snes_auto_bank.cpp`, `buildSnesResidentSfxBankForImport`): the base arm now folds
each row's own rate — `unityKey = wordUnity − rateTuningShift(storedRate).semitones`, `fineTuneCents =
wordCents + shift.cents + loopPitchCorrection` (the loop correction is the transcoder's separate term, added
once; measured 0 on all nine base rows). The octave-copy arm folds by the COPY's own rate plus `12*octave`,
which follows from the copy's decimation (`12*log2(factor * baseRate / copyRate)`); inheriting the base row's
freported unity would detune slot 0's +1 copy by 8 semitones. Folded base rows: 79/−9, 70/+59, 67/−9, 67/−9,
65/+14, 70/−11, 63/−25, 65/+14, 60/+36. The generated table's stale "NO rate fold" prose was corrected and the
header re-stamped (data bytes unchanged).

**Verified.** The canonical shell's render of effect `0x00` at t=0 moves **1097.8 Hz → 1394.7 Hz = +413.4 cents
exactly**, and the app's NoteOn register is now 7,260 = 5,716 × 56,000/44,100, whose audible equivalent is
5,716.2 — the hardware word law; the hardware trace's tick-0 pitch predicts/observes 1394–1396 Hz. The test
`tests/ct_sfx_samples.cpp` (1,008 checks) pins the folded values and contains a no-fold control that names the
−413.6/+786.4 cent errors; `tests/snes_sfx.cpp` and `tests/snes_noise_clock.cpp` stay green.

**The effect also carried a second defect, the `$C8` slide.** The effect's pitch slide is *additive in the
14-bit PITCH register* on the hardware (`countdown = L+1`, `target = P0*2^(S/12)`, constant register step —
measured from four CT sites; Cursor's (12,+24) is +1,318 per tick) while our model's `0xA4` was a
linear-in-semitone ramp (2 st/tick). After the fold the note START matched the hardware but the sweep lagged
(−158 cents at tick 1, −536 at tick 3). The fix is a source-aware Player law (`PlayerOptions::
snesAdditivePitchSlide`, set from the SOURCE family by `ui/playback.cpp`'s `applySourcePitchPolicy`, so it
reaches monitor playback, the MCP render and the WAV export alike): for an S-DSP source the `0xA4` cue series
is built as `units(k) = round(192*log2(1 + (2^(S/12)-1)*k/(L+1)))` at ticks `event.tick + k`, k = 1..L+1 —
the hardware register law expressed in the model's 1/16-semitone pitch unit (≤3.1 cents quantisation); FF7/PSX
sequences keep the old ramp byte-identically. **Verified in the canonical binary**: rendered per-tick f0
1397.2 / 1721.5 / 2041.6 / 2368.9 / 2683.4 / 3014.8 Hz against hardware-derived expectations
1392–1394 / 1717.7 / 2039.7 / 2361.7 / 2683.8 / 3005.8 Hz (+6.5 to −0.2 cents; the old build was −158 cents at
tick 1); WAVs and the analysis script are in `scratch/lead/`.

**The third defect (2026-10-23, round 5): the effect's first audible pitch is one slide step in.** The user
still heard the Cursor "pitched downward" after the stored-rate fold, and said the WAV and the SPC both show
the right pitch. They were right, and the missing fact was the oracle's saved state: the app's note-on was
5,716 (the note's base) while `00.spc` saves PITCH 7,030 with KON pending and the from-t0 capture's first
audible value is 7,030 — the base plus exactly one step of the effect's `$C8 (12,+24)` register slide. The app
therefore played the first ~10.4 ms tick of a ~70 ms effect about **3.6 semitones flat** and then caught up
(its end already matched, which is why the earlier per-tick comparison from tick 1 missed it). The fix is a
model fact, not a tuning guess: `Sequence::snesSfxFirstSlideAtKeyOn`, set only by the CT resident-SFX decoder
(`ctDecodeRomSoundEffect`), and the Player's `0xA4` additive AND driver-slide branches turn the series' first
entry into the note-on's pitch reset value and slide the remaining steps one tick earlier. **Verified in the
canonical shell** (MCP render, 00.spc's effect row): the first `PitchSlide` cue now lands on frame 0 with
value 58 (the bare transpose 0 before), the written registers are 8,951 / 10,606 / 12,298 / 13,954 / 15,663 /
17,329 app units = 7,049 / 8,352 / 9,685 / 10,989 / 12,334 / 13,646 hardware-equivalent against the oracle's
7,030 / 8,348 / 9,666 / 10,984 / 12,302 / 13,620 (≤5 cents), and the rendered per-tick f0 is
1,718.8 / 2,031.2 / 2,359.4 / 2,687.5 / 3,000.0 / 3,328.1 Hz against the user's reference WAV
1,734.4 / 2,062.5 / 2,375.0 / 2,703.1 / 3,015.6 / 3,328.1 Hz (≤26 cents; tick 0 was 1,395 Hz = −370 cents
before). The rule is the effect player's, not Cursor's: all four slide sites in `slide_law.json` start at
step 1 (00: 7,030; 5E: 273 after p0 267.6; 4F: 4,269 after p0 4,282; B3: 1,099 after p0 608).
`tests/ct_sfx_samples.cpp` gains 8 checks (decode flag, driver-slide record, first cue frame/value, plus a
CONTROL that fails without the flag and would fail if the Player branch were removed).

---

## 2. Pitch modulation: the S-DSP's own law, and the 4-source-sample ceiling

*(This section records the pitch-modulation round; final numbers are appended when the current measurement
finishes.)* The previous round installed the S-DSP's PMON formula from the hardware emulator's source
(`P = VxPITCH + (((OutX[x-1] >> 5) * VxPITCH) >> 10)`; the interpolation position then saturates at 0x7FFF) and
made the Player wrap the 14-bit register instead of clamping it. The remaining defect is the **ceiling**: a
reference simulation of Mesen's Step4 shows the S-DSP decodes at most ONE BRR group (4 source samples) per
32 kHz DSP sample, so the hardware's effective advance is capped at 4 source samples/DSP sample (register
0x4000) — a pitch register pushed above 0x4000 by PMON simply does not get faster than 4x. Our chip capped the
*app step* at 0x7FFF, which is not the same quantity (the app's pitch is stored-rate-scaled), so PM-pushed
voices over-advanced. Randomized comparison over (base pitch, modulator output):
**before: p99 error 932 cents (max 1,094); after a per-voice cap of `0x4000*storedRateHz/outputRate`: p99
3.9 cents** for a 32,000 Hz-stored row at 44,100 output. The cap is set per voice at note-on from the
articulation's stored rate, and the PSX law keeps its old 0x4000 clip byte-identically.

The measurable target is `CTSNES/999 Voice of Lavos.spc`, whose three PMON pairs (voices 1/3/5 carriers, even
voices modulators) are captured: full-mix WAV + 128-byte DSP register file at ~9.5 kHz for 12 s, plus a
pair-isolated recording (voices 2–7 muted by writing VxVOL/VxVOLR=0 through the MCP).

**Measured results.** The PMON pairing and timing match: hardware PMON `0x2A` from t=0.083 s to 5.537 s, then
`0x0A` → `0x02` → `0x00` by 5.584 s; the app emits the three `PitchModOn` cues on tracks/voices 1/3/5 (the same
mask/pairing). **The driver's clearing mechanism is now measured too (round 4):** the hardware's mask clears at
emulated frames 333-336 (song ticks ~533-538, three bits two ticks apart), and the driver code says how — the
End handler at ARAM `$1D4A` calls the noise-off handler (`$1A68`), the `$D3` handler (`$1AB5`, which clears the
arch's bit from `dp $58`/`$59` and recomputes the PMON shadow `dp $8B`) and the mask-clear routine (`$1A2C`).
The song itself contains no `$D3` commands, which is why the converter emits no `0xC7`: the clear is DRIVER
behaviour, not a sequence command. The app therefore keeps its PM mask after the clearing point, but the
carriers have already been released by then, so the difference is register-level and inaudible; reproducing it
means modelling the driver's track-end/voice-free path in the Player (named residual, exact probe in the
findings file). The cap bites exactly where predicted: pair v0→v1 writes registers
1132..15103 and PMON pushes above 0x4000 on **25.4 % of PMON samples** (effective ceiling 16384 = 128 kHz fetch);
pairs v2→v3 and v4→v5 never reach it.

**VOICE OF LAVOS' WHOLE-SONG PITCH WAS THE SECOND HALF OF THE PM REPORT, AND IT IS NOW FIXED (commits
`65abcc4` + `5ceb233`).** The PM mechanism above was exact while the song still sounded wrong because the
converter modelled a `$C8` slide target as `P0*2^(S/12)`. The driver computes it through its pitch-target
routine at ARAM `$06BD`: pitch-table lookup, per-program tuning, and a shift by octave−4 that **wraps in
sixteen bits** — for Lavos' `C8 0D 4E` (+78) the driver aims at **64,256** where the ratio model aims at
~457,600. The arithmetic was settled by an SPC700 interpreter run against captured live ARAM (three values,
all matching the hardware: 5056 note-on base, 64256 first target, 50432 second target) and is committed as
`ff6PitchTargetRoutine`; the wiring now records each `$C8` slide's own `(base, from, to, length)` on the
converted sequence and the Player emits that register-space ramp, while `writePitch`'s `WrapSnes` path masks
the 14-bit register (modulo `voice.stepLimit` = `0x4000*storedRate/outputRate` app units) instead of clamping
at 0x3FFF. **Measured end to end on the shipped shell** (MCP seam, real `999 Voice of Lavos.spc`): the
converter records two track-1 slides — len 13, base 5056, 5056→64256, and len 132, 5056, 64256→50432 — and
the Player's modulation trace shows plateaus 11837, 17231, 1866, 7247, 12676, 18026 app pitch units against
the hardware's masked positions ×1.2706 = 11795, 17170, 1724, 7097, 12470, 17844 — including the wrap cycles
(1724, 7097) the old model never produced. The carrier sweeps like the cartridge instead of sitting at the
ceiling. Tests: `snes_pitch_target` (41 checks, driver ramp + hardware writes) and `ct_snes` (505 checks,
fixture-gated Lavos records), both green; full suite 157/157.

Named residual from the same measurement, not part of the slide fix: the software vibrato's depth is relative
to the NOTE BASE while the driver's is relative to the CURRENT pitch register, so during a large slide the
vibrato swing is smaller than the hardware's (the trace's plateaus oscillate by up to ~800 units on the
slide's high positions). Separately: (a) the app keeps PMON alive for the song's last ~1 s where the hardware
clears it (`0x2A`→`0x0A`→`0x02`→`0x00` at frames 334/335/337) — the converter emits no `$D3` sites;
(b) FF6 "Strong Wind" app track 1's written-pitch span is 694 cents p-p against the hardware voice-1
register's 1,031 cents p-p — same vibrato-depth item as the residual above. The old `writePitch` ceiling
item from the first version of this section is FIXED by the masking change described above.

---

## 3. The backup / "secondary" noise: a driver feature on SNES, a real charged looping sample on PS1/PS2

The user's follow-up made the trade explicit: *"there are also ARAM-updating streamed samples being used and
the wav file in our workspace can be used to play the backup 'noise' sound that's used in FF5/FF6/CT as a
secondary noise (because the noise clock would be reserved for SFX and this noise would be used as a secondary
noise). If imported, it wouldn't affect our ARAM count because our output wouldn't encode it as a noise sample
on SNES drivers like FF5/6/CT since it's a driver feature. On PS1 and PS2 though it should be used as a sample
that eats the aram budget. And the long loop point needs to be found if used as a sample."*

**The instrument.** The AKAO drivers' music noise is a resident 45-byte BRR sample (payload sha256
`88e538cc12c650ed…`, loop at byte 27) whose CONTENTS the game CPU streams through ARAM; the S-DSP hardware
noise generator is reserved for SFX. 8Cetra already streams the character in the Player from the user's
reference recording; the missing half was the export trade.

**The long loop point, measured.** `wave/noise2.wav` (sha256 `3a4c2629…`, 41,555 samples at 44.1 kHz mono,
peak 30,654, rms 13,188.3) is APERIODIC noise (top autocorrelation 0.0796 at lag 7,429; ~0.01 % exact-equal
runs), so content-continuation is not a discriminator; the wrap-step rule of docs/94 §6E is
(|x[start]−x[end−1]| / median adjacent step; clean ≤ 2, click ≥ 4). Chosen, longest clean loop:
**start 0, end 41,552** (3 samples trimmed to the 28-sample SPU-ADPCM block grid), **length 41,552 = 0.942222 s,
1,484 blocks = 23,744 bytes, wrap 1,099 = 0.662 × median** (encoded seam through the real encoder 0.662 × median;
0.682 after level matching). The next-longest candidates (starts 28/56/84/112) measure 4.81/8.50/12.33/4.27 ×
median = clicks, so the longest representable loop is also the clean one. An earlier 30,632/41,328 candidate
from an invalid window-content criterion is recorded and rejected (1.03 × median but 3.9× shorter). The point
is baked with hard identity/drift checks in `tools/make_streamed_sample_table.py` and the generated header
(`kStreamedNoiseLongLoopStartSample/EndSample/LengthSamples/Blocks/SampleBytes`).

**The export trade, by target** (`play::buildStreamedSampleExportPlan`, one implementation for every writer):
* **SNES (ff4/ff5/ff6/ct):** the exported bank is **byte-identical** to the loaded bank — the target's own
  unmodified driver does the streaming and keeps the noise clock for SFX, so **zero sample bytes are added and
  the ARAM budget is not charged**; the report says exactly that. Verified by a dual export of the real FF6
  snapshot (bytes identical with and without the streamed row).
* **PS1 (ff7 host image via `compactBankForExport` → `replaceBankInImage`; ff8; ff9) and PS2 (ffx PSF2):** the
  exported bank carries the backup noise as **one real looping sample** — the whole reference recording,
  44.1 kHz SPU-ADPCM, looped at the measured point — the streamed rows are redirected to it, and its exact byte
  count is charged to the target's ARAM profile (PS1 512 KiB, PS2 2 MiB). Measured on the real CT Voice of
  Lavos bank: sample bytes 17,472 → 41,216 (**+23,744 = 1,484 blocks × 16**), fits both budgets (7.9 % / 2.0 %);
  the FF7 host-image splice lands at image +0x156000 with 128 records; the FFX PSF2 WD bank grows 18,432 →
  43,008 (charge 23,744 + container padding). Reports state the trade and the charge.

**A real generator bug found while measuring it.** The embedded `kStreamedNoiseReferencePcm[]` stored the WAV's
raw BYTES one array element per byte (peak 255, rms 152.9) — that is the origin of the previous round's "the
reference recording is very quiet" level story, not the file. It now emits signed int16 samples (rms 13,188.3),
so the Player and the PS1/PS2 export carry the user's actual recording with ~unit gain; the level-match
mechanism stays tested with a 1/64 quiet-reference negative control (matched to the captured row's level,
unmatched −36.3 dB).

**Verified.** `tests/streamed_samples.cpp`: 197 checks, 0 failures, including negative controls that fail on the
old behaviour (a bank with no streamed row adds nothing; the old static 80-byte representative is not the long
sample; the quiet-reference level control). Ten related suites green via `tools/devbuild.ps1`
(`streamed_samples`, `snes_auto_bank`, `ffx_export`, `ffx_import`, `ff8_import`, `ff9_import`,
`akao_bank_collections`, `akao_bank_import`, `psf_writer`, `ff5_bank`). Committed `45dd11e`.

**Named limit.** The in-app ARAM meter still shows the LOADED bank (whose streamed row is the captured static
byte count), not the export plan's added sample, so a PS1/PS2-target session's meter under-reports the exported
charge by 23,744 bytes; the export report states the real number. Wiring the meter to the plan is a recorded
follow-up.

---

## 4. The audit: all 183 captures against 8Cetra's imports

**Coverage: 183/183 hardware captures and 183/183 app rows.** The hardware side polled the S-DSP register file
from the resumed APU's first milliseconds (a `.spc` is the snapshot taken at the effect trigger, so a settle
window would discard a short effect's note; `--from-t0`), one headless Mesen instance per capture, with the
launcher's own pid recorded and a port-must-be-free precondition before launch. The app side opened every row
through the shipped `--rom <CT.sfc> --snes-sfx <row>` path and read `akseq_status` / `akseq_track` /
`akseq_cue_log` (the app's own played pitch and PITCH registers) / `akseq_render` + RMS analysis.

**Verdicts (machine table: `scratch/ctsfx/audit/REPORT.md`, `audit_183.json`, `_summary.json`):**

| verdict | count |
|---|---|
| MATCH | 22 |
| MATCH-WITH-SCOPE-NOTE | 160 |
| **MISMATCH** | **0** |
| NOT-MEASURED | 1 (`0xAD`: probe socket reset on three attempts — named, never counted as a match) |
| EXCLUDED | 0 (the 2005 pack's old id-mismatches are resolved by the measured attribution window: the live `dp $8E` timeline plus the next-effect boundary) |

**Independent decode checks, not scored by the hardware verdicts:** 183/183 open as `SNES AKAO V4` / driver
`ct` with the CT resident-SFX bank; app sequence loops **53 = the cartridge's 53 infinite `$E2` loops, zero set
differences**; track count equals the cartridge's effect-stream count for every one; 66 effects are
pitch-scored on their first note — **max |error| 59.4 cents, median 1.3 cents**; no hardware voice ever sounded
a DIR slot the effect's programs do not select. The scope notes are causes, not fudges: 105 `$C8` slide effects
(note START scored, glide is the Player model item — now implemented and verified on Cursor), 104 use the
S-DSP noise generator (compared via NON/NoiseOn rather than SRCN), 9 the PWM slot 16 (served by the synthesised
program-16 row), 7 per-song sample slots 32/33/34/38 (outside the resident bank), 5 first-register
mid-phrase/vibrato cases (recorded, not scored), 3 startup SRCN transients, 2 loops whose own content has rests
(`0xA0` Typing, `0xA7` Enemy sleeping).

**The one remaining song defect, measured further (still open, deliberately not guessed).** Voice of Lavos'
music `$C8` slides are additive in the 14-bit register like the SFX ones, but ct-sfx's first fit made the
music scaling look like "not the SFX law" (+4228/tick vs the law's +66,141 for `C8 0D 4E`; −252/tick vs
−68.16 for `C8 84 F0`; ratios 0.064 and 3.70 are not one constant). Round 2 read the driver's own pitch-engine
state cells live (Mesen headless, ARAM + DSP from the resumed APU) and disassembled the cartridge's driver
image (`scratch/lead/spc700_full.py`; ARAM = ROM `0x0724C5 + $0200`): the mechanism is now **measured**, not
inferred — docs/94 §6C2 has the full listing. The `$C8` handler at ARAM `$17F2` stores countdown `L+1` at
`$F360+X` and the semitones at `$0150+X` (X = 2*track); a slide-arm/update routine `$064B` adds the operand to
the track's virtual-note cell `$F3A1+X`, computes the target through `$06BD` (CT's pitch table at ARAM `$1D6D`,
per-track scale `$F380+X + $F3A0+X`, then a shift by `octave-4` that WRAPS in 16 bits), divides
`target - accumulator` by the countdown with a 16-bit fraction, and the per-tick consumer at `$081C` adds that
step to a **24-bit accumulator = pitch << 8**, writing `(accumulator>>8) & 0x3FFF` to the DSP. On the hardware:
`C8 0D 4E` ramps the accumulator +4228.5/tick from P0 = 5056 (virtual note 59; exactly `$06BD`'s output for
A=59) to 64255 and the writes wrap (9136, 13513, 5586, 13895, 1887, 10345, ...); `C8 84 F0` ramps ~−104/tick
from 64151. So the model error is the **target arithmetic**: the driver's 16-bit table target wraps for large
|S| where the converter uses `P0*2^(S/12)`. **The arithmetic is settled** (commit `65abcc4`): a small
SPC700 interpreter (`scratch/lead/spc700_mini.py`) runs the driver's routine `$06BD` against the captured
live ARAM and reproduces the hardware exactly — A=59 → 5056 (measured base), A=137 → 64256 (measured slide-A
end 64255), A=121 → 50432 (measured slide-B step −104 over 133 ticks) — and the routine is ported as
`ff6PitchTargetRoutine()` (`akao_snes_v4.h`/`.cpp`) with `tests/snes_pitch_target` pinning 21
interpreter-vs-hardware cases. **The wiring shipped in commit `5ceb233`** and is verified on the app: the
converter fills `Sequence::driverPitchSlides` from the snapshot's own ARAM tuning page (the two track-1 records
are 5056→64256 and 64256→50432), the Player emits the driver's register-space ramp
(`snesDriverSlideSeries`), and `writePitch`'s `WrapSnes` path masks the 14-bit register at
`voice.stepLimit` instead of clamping. The app's own modulation trace shows the measured plateau sequence
incl. both wrap cycles (numbers in §2). The named residuals (§2) are the vibrato-depth base-vs-current item,
the PMON-off lifetime, and the per-song-slot exclusions — none of them the slide target.

---

## 5. Verification and limits

* **The binary the user runs.** All app-side claims were verified in the canonical tree (`build-ui`), which was
  fully built (`tools/devbuild.ps1 -All`, exit 0) and re-linked from this source; the packaged build is made in
  the same round with `tools/package_dist.ps1 -BuildDir build-ui`.
* **Full suite:** `ctest --test-dir build-ui` — **156/156 tests passed**, including every `gate_` test. CLI
  selftests: `tools/selftests_all.ps1 -BuildDir build-ui` — **16 run, 0 failed, 0 skipped**, and
  `--ui-strings` resolves in **en and ja** (`--locale en|ja --ui-strings`).
* **Every fix carries a check that fails on the pre-fix behaviour:** the fold (`ct_sfx_samples`' no-fold control
  names −413.6/+786.4 cents), the PM cap (the randomized 932-cent p99 case and a render-path 128-vs-179 sample
  check), the slide law (Cursor's tick-1 1717.7 Hz expectation, the old 1567 Hz rejected), the export trade
  (`streamed_samples` no-stream / static-representative / quiet-reference controls).
* **Two independent witnesses for the Cursor fix:** the Lead's canonical-binary render
  (1397.2/1721.5/2041.6/2368.9/2683.4/3014.8 Hz) and ct-sfx's build-verify render (tick 1 1722.0, tick 2
  2038.0, tick 3 2366.0, tick 4 2682.0, tick 5 3010.0, tick 6 3338.0 Hz) both within 0.5 cents of each other
  and within +6.5/−1.4 cents of the hardware-derived vector.
* **Measurement artifacts are gitignored:** `scratch/ctsfx/audit/` (183 hardware traces + app rows + REPORT +
  `lavos_music_c8.json`), `scratch/ctsfx/pm/` (Mesen reference simulator, captures, REPORT), `scratch/ctsfx/noise/`
  (loop measurement, REPORT), `scratch/lead/baseline/` (before/after WAVs + per-tick f0 script). The committed
  tools are `tools/mesen_sfx_loop_probe.py` (from-t0 / slim / own-instance guards) and
  `tools/sfx_loop_compare.py` (cue-log pitch capture, 183-row sweep), `tools/make_ct_sfx_samples.py` and
  `tools/make_streamed_sample_table.py`.
* **Named limits:** Voice of Lavos' music `$C8` law and the PMON-off lifetime are §2's open items; the ARAM
  meter shows the loaded bank rather than the export plan's added sample (§3); per-song sample slots
  32/33/34/38 remain outside the resident bank (docs/131/132); the audit's scope notes in §4 are causes, not
  matches.

---

## 6. The looped END block's dropped sample: every looped resident row played one period-length flat (2026-10-27)

**The user's measurement.** The user compared Cursor's top tone in chipsynth SFC (cycle-accurate S-DSP) against
8Cetra in Adobe Audition: chipsynth **3,433.64 Hz**, our render measured lower ("2,520.68 Hz" — Audition's f0
detector latched a mid-sweep window on a 9.6 ms-per-step ramp, but the substantive gap was real: our top
register honestly played **3,325.2 Hz**). The register is not in doubt — the from-t0 oracle trace's top write is
13,620, and 32000×13620/4096 = 106,406 source frames a second. The question was the DIVISOR:

* our engine: loop body = 2 BRR blocks = 32 decoded samples → 106,406/32 = **3,325.2 Hz** (−54.0 cents)
* chipsynth SFC: **3,433.64 Hz** = 106,406/**31** = 3,432.5 Hz (within 0.5 cents of the measurement)

**The hardware fact.** The S-DSP's BRR decode ring restarts at the DIR loop address the moment an END+LOOP
block finishes, and that block's 16th decoded sample is overwritten before it is ever output: a loop body of
B blocks sounds **B×16 − 1** distinct samples, not B×16. Every looped resident row in ALL FOUR games carried
the same one-sample error (Cursor is just the row where a pure periodic wave makes it exactly audible).

**The fix** (`core/src/play/snes_auto_bank.cpp`, `buildSnesResidentSfxBankForImport`): when a row's END block
carries LOOP=1, the last decoded sample is dropped before the loop solve and the stored-rate fold see it.
The fold law `12*log2(R/44100)` then lands every looped row on the hardware pitch regardless of which rate
the solver picks — measured: the fold's audible-register cross-checks still pass at ≤1.3 cents against the
hardware registers (slot 5 key 79 −8.2 → unchanged, slot 2 key 72 +1.3, slot 6 key 83 +1.0).

**Verified.** The canonical binary's Cursor render, FFT per step against the hardware register series
through the period-31 law: top step 3,437.8 Hz vs chipsynth's 3,433.64 = **+2.1 cents** (was −54.0). The full
sweep: 1,771.7 / 2,103.8 / 2,436.0 / 2,768.2 / 3,100.3 / 3,432.5 Hz expected, the stable top windows
measuring 3,428.6–3,437.8. `ct_sfx_samples` re-pinned (the loop solver picks new stored rates for the
changed periods — slots 0/5 now 32,000/56,000 Hz — and the fold cancels them; the no-fold slot-0 control
became ~555 cents sharp to match the 32,000 solve): **1,016 checks, 0 failures**.

**Named limit.** The MUSIC banks (FF4/FF5/FF6/CT songs, `buildSnes...SlotBankForImport`) share the same BRR
decoder and keep the 32-sample law today; their loop periods were pinned by music-side measurements, and the
same one-sample question there needs its own oracle measurement before touching them — this section's fix is
scoped to the resident SFX bank the user hears effects through.

### 6a. The PREVIEW never ran the source's pitch laws: an effect auditioned one slide step low (2026-10-27)

**The user, after 6:** *"it plays it fine when it's OPENED but not previewed."* Reproduced from the code and the
running app: the Song List preview builds its own sandbox `Player`, and `MainWindow::applyPreviewOutputTarget`
mirrored only the TARGET-side writes (`allocation`, `reservedVoiceCursor`, `hardwareVoices`, `snesEchoFromModel`,
`pitchRange`). The SOURCE-side laws live in `applySourcePitchPolicy` — which the open path calls and the preview
path did not — so a preview ran with `snesAdditivePitchSlide = false` and `snesPitchModulation = false`.

**Why that is audible on Cursor specifically.** The CT effect player's slide-at-key-on branch lives INSIDE the
additive-slide path (`player.cpp`'s `if (snesAdditivePitchSlide_)`): with the flag false the first slide step is
never pushed into the note-on's reset value, so the effect attacks at its BASE pitch (app register 7,260 /
1,395 Hz) instead of step 1 (8,951 / 1,777 Hz) — about 3.6 semitones low — and the `$C8` ramp follows the
model's linear-in-sixteenths law rather than the driver's register law. The opened effect was right because the
open path applies the policy; only the audition was wrong.

**The fix.** `applyPreviewOutputTarget` now sets `snesPitchModulation` and `snesAdditivePitchSlide` from the same
`sourceIsSnesNative` flag the pitch range already uses, and the FF4/FF5/CT `.spc` snapshot preview core passes
that flag as native. Covered branches: the SNES ROM song/effect preview, the cartridge side of the SNES-on-disc
A/B list, the N-SPC rows (already native), and the `.spc` snapshot previews.

**Verified, with a check that fails without the fix.** `--selftest-songlist-preview` now reports the flags each
preview built its Player with. Measured: `ff4`/`ff5`/`ff6`/`ct`/`actraiser`/`actraiser2`/`smw` report
`additive=1 pmon=1 wrap=1 PASS`; the PlayStation, NES, DS and module rows report `additive=0 pmon=0 wrap=0 PASS`
(a non-S-DSP source must NOT claim the laws, so the assertion runs both ways). FALSIFICATION: with the two
assignments temporarily disabled and rebuilt, the same run printed
`ff4/ff5/ff6/ct: pitch laws additive=0 pmon=0 wrap=1 FAIL: the preview dropped the source's S-DSP pitch laws`
and exited non-zero; restoring them returns 16 PASS lines and 0 FAIL.

**Still open after this.** The Cursor effect now previews with the same laws and the same resident bank the open
path uses, so preview and opened differ only in the mix (sandbox vs transport). A direct f0 comparison for an
EFFECT preview needs the song-list dialog's effect row, which the headless check cannot drive yet — the check
asserts the flags (the fact that was wrong) rather than the audible pitch.

---

## 7. The audio-oracle toolkit, and the in-app gaps it made worth closing (2026-10-27)

**Why.** Every SFX pitch round until now was measured outside the app: the hardware register oracle (Mesen's
MCP) has no audio endpoint, so the audible truth came from chipsynth SFC measured by hand, and the f0 numbers
from ad-hoc numpy scripts. That is now a tool.

**The oracle.** `C:\AI_Tools\spcplay\` holds dgrfactory's SNES SPC700 Player v2.21.3 (`spcplay.exe` +
improved `snesapu.dll`, GPL-2.0, official release, no Mark-of-the-Web streams) and
`spc_oracle_mcp.py`, a JSON-RPC 2.0 MCP server with four tools:

| tool | what it does |
|---|---|
| `spc_render` | `.spc` → `.wav` headlessly (`spcplay.exe -wav -f -q -o`, CUI mode v2.21.3+), with per-channel solo/mute |
| `spc_info` | WAV metadata (rate, channels, frames, peak, rms) |
| `spc_f0` | f0 trajectory (FFT peak with parabolic interpolation, quiet windows skipped) |
| `spc_f0_compare` | aligned per-window cents table between an oracle WAV and a candidate |

Start it with `python C:\AI_Tools\spcplay\spc_oracle_mcp.py --port 8799`; the transport matches 8Cetra's
in-app server, so the same client habits work.

**THE KNOWN DISAGREEMENT, recorded rather than smoothed over.** Rendered on the same `00.spc`, SNESAPU plays
Cursor's top register (13,620) at **3,322‑3,330 Hz** — the 32‑sample law — where chipsynth SFC plays
**3,433.64 Hz** (the 31‑sample law this section's fix adopted). Two accurate emulators disagree on whether the
looped END block's final sample is output; §6 follows the user's chipsynth measurement and their ears. The
oracle is authoritative for envelopes, timing, sweep SHAPES and register-driven comparisons; loop‑period
pitch needs chipsynth or real hardware to adjudicate.

**The in-app gaps closed** (all in `ui/`, so every future measurement can happen through the app):

1. **`akseq_spu_log view=rates`** — each modulation record now carries the sounding row's `stored_rate_hz`, its
   `loop_source_samples`, the `stored_frames_per_sec` the chip consumes, the derived `source_frames_per_sec`
   and `f0_hz`. Measured on the CT Cursor effect: 1,776.4 / 2,104.9 / 2,440.7 / 2,769.3 / 3,108.5 / **3,439.2** Hz
   against the hardware register law's 1,771.7 / 2,103.8 / 2,436.0 / 2,768.1 / 3,100.3 / 3,432.5 — the register
   becomes a Hz answer without leaving the app. The loop body is computed from the row's OWN BRR facts
   (`sourceBrrBytes - sourceBrrLoop`, blocks×16 − 1), not from neighbouring rows, because `articulations` is in
   append order with octave copies between base rows (the first attempt read 496 samples for a 31-sample body).
2. **`akseq_bank`** — every entry now reports `loop_samples` (loop body in stored frames) and `stored_rate_hz`,
   the two numbers that turn a pitch register into Hz (previously only in a builder detail sentence).
3. **`akseq_render`** — optional `window_ms` for a fixed analysis window (default was duration/8, which smeared
   four 9.6 ms slide steps into one) and an `f0_hz` autocorrelation estimate alongside the zero-crossing one.
   Two estimators are reported because the zero-crossing number is demonstrably worse (Cursor's top window:
   zc 5,081 Hz vs f0 3,428.6 Hz vs the truth 3,433.6). Verified: the in-app `f0_hz` trajectory over the Cursor
   sweep reads 1,777.8 → 2,000 → 2,181.8 → 2,400 → 2,823.5 → 3,000 → 3,200 → 3,428.6 Hz, the top within
   2.5 cents of chipsynth; single transient windows can still pick a spurious short lag, which is why the
   trajectory (not one window) is the measurement.


