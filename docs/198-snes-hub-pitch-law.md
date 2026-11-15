# 198 — The SNES hub pitch law: the stored-rate fold that detuned every SNES family (2026-11-14)

Round 446bdd82. The user's reports, in order: "Lufia is not importing or playing correctly" (docs/189
§189.21-189.22 fixed the DIR-slot join and the header facts), then, this round: "**ALL of the SNES drivers
must be fixed. They're all broken in the same way**" (ActRaiser, Seiken Densetsu 3, Mario RPG named). They
were right: one shared law defect detuned every SNES family that plays through the native S-DSP engine.

## 1. The root cause (measured)

The hub's sample fields `unityKey`/`fineTuneCents` encode the **Player's** pitch law: the bank builders fold
the PSX-ADPCM stored rate into the key — `rateTuningShift(storedRate)` = 12·log2(S/44100), whole semitones
into `unityKey`, the remainder into `fineTuneCents` — so a 44100-unity register plays the **RESAMPLED** bank
sample (whose content was resampled 32000 → S by the exact-loop solver) at the hardware pitch. The native
S-DSP engine instead sounds the **ORIGINAL 32 kHz BRR** straight from the snapshot's ARAM while consuming the
same fields, so it played every row at

```
engine/hardware = S² / (44100 × 32000)
```

of the hardware register: rows stored at 56000 Hz → **+11.45 st sharp** (measured +1374.4 c on 01
Departure's track 2 — the value that identified the law), 28000 Hz → −7.8 st, 44800 Hz → +2.1 st, and the
common 32000 Hz rows → **−4.56 st flat** (the AKAO-SNES projection declared 32000 but kept the folded key,
so it ate the 32000/44100 factor of the fold). Different rows detune by different amounts — "plays
incorrectly" and "the wrong notes".

## 2. The fix (one law, three projections)

The engine's hub sample contract is: pitch step = `(sampleRate/hostRate) × 2^((note−rootKey)/12) ×
2^(tuneCents/1200)`, material = the original 32 kHz BRR. Therefore the hub fields for BRR rows must satisfy
`2^((refKey−rootKey)/12) × 2^(cents/1200) = the driver's own register ratio at refKey`, with `sampleRate =
32000`.

* **Lufia** (exact): the bank builder records the driver's own law on the row — new
  `AkaoArticulation::driverPitchSemitones` (12·log2 of `VxPITCH(60) = (0x217D>>3) × tune`, the percussion
  entry's pitch word for a drum row) and `driverReferenceKey`; `lufia_projection.cpp` emits
  `rootKey = refKey − round(st)`, `tuneCents = (st − round(st))×100`.
* **N-SPC/Suzuki** (`source_byte_projection.cpp`) and **AKAO-SNES FF4/5/6/CT/RD** (`akao_projection.cpp`):
  `rateTuningShift(storedRate)` is exactly the fold the builders applied, so the projection declares 32000
  and **subtracts** the shift back out of the key/cents (rows whose `sourceBrrBytes == 0` are hand/PSX
  material and keep the Player-law fields; a PSX-ADPCM row is stored at 44100 where the shift is zero).

**Measured** (`scratch/lufia/ab_run.py`, oracle = spcplay, engine = the exact `buildSdspEngine` chain):
01 Departure's five melodic tracks went from ~+1380 c median error to **+0.5..+15 c**, and the full-mix RMS
matches the oracle within 0.2 dB (was +4 dB).

## 3. The Lufia `$F7` law (swapped-operand probe pair + corpus A/B)

* The **program is the FIRST operand** (Departure plays `F7 0C 11` on five tracks whose pitch matches
  program 12's tune within ±8 c; the second byte's entry 17 is +23.6 st off). The docs' `[dur, prog]` row
  (docs/179 §3.2) had the order right but the semantics wrong — see the next point.
* The command is **NOT a note-grid delay**: both probe twins (`F7 00 02` / `F7 02 00`) sound their first
  note at tick 0 through the oracle, while the decoded grid sat `operand` ticks late. The tick no longer
  advances on `$F7` — this was the "starts late" class, and it moved every song's grid (18 Battle #2's
  per-track endTick is now 9408 or 9600 depending on that track's own `$F7` sum; the test prints each).
* **L2 streams carry flag bits above the 6-bit program** (113 Battle #2 plays `F7 60 1E` and `F7 C0 1E`);
  the projection and the bridge mask `& 0x3F`. What the flags DO is unresolved.
* **The second operand remains UNRESOLVED**: not the program, not a delay, and not a DIR slot this bank can
  honour (the candidate slot 17 decodes to a near-silent 16-sample micro-sample the hardware audibly plays
  through). It stays in `raw[1]` verbatim for the export.
* Probe-methodology lesson: the two probe instruments (programs 0 and 2) are a **tune-compensated pair**
  (~31 c apart sounding) — the "swap" the probe seemed to show was that 31 c, in either direction. Never
  probe operand order with two instruments that sound alike.

## 4. Engine gaps fixed in the same round (`sdsp_engine.cpp`)

* The **Expression lane was never applied** — the Lufia `$F1` volume contour (the family's ONLY volume
  command) was projected and then dropped on the floor. It is now a live per-voice gain.
* **Volume/Pan/Expression moves apply mid-note** (the engine used to sample a track's lanes once at each
  note's start): the lane points became time-varying `ControlEvent`s that re-level sounding voices.
* The **vibrato lane actually oscillates** now (the projected Lufia II LFO had no engine implementation):
  per-track rate Hz, ±depth/2 cents sine, phase anchored at the lane point.

## 5. Export validated end to end

Decode → transpose one note → `exportLufiaSpc` re-encode → **spcplay plays our re-encoded snapshot within
−2.2 c median of the original** (the edit localised), and our engine plays that export within −4.9 c of the
oracle. Probe: `scratch/lufia/export_ab.exe`; renders via `scratch/lufia/o/dep_edited.spc`.

## 6. Open items (each measured, none fixed in this round — next oracle rounds, in order)

1. **L2 songs render ~6 dB too quiet** with unstable f0 windows (113 Battle #2: oracle −17.7 dB, engine
   −24.3; solos −42 dB). The envelope lane is ruled out (a controlled `ENGINE_AB_NO_ENV` render is equally
   quiet). All tracks carry `$F1 40` (= 0.5 by the docs' law, and the L1 probe measured `$F1 95 →
   VOL (95,95)` — direct), so the gap is elsewhere; the L2 `$F7` second operand (0x12/0x1E/0x1C — all VALID
   DIR slots, unlike L1's) is the lead suspect: L2's drivers may treat it as the per-program sample slot.
2. **L1 01 Departure track 2 plays ~+13 st below the oracle** (measured with a 30 Hz floor; the tie/note
   structure matches). Unexplained by tokens (the first section carries none), `$F6` (7E = −27 c, measured),
   or the note law (a controlled keys-19..31 probe measured ≈12-TET ratios).
3. **ActRaiser / SD3 / SMRPG still fail the coarse A/B after the shared fix**: SD3 101 Not Awaken shows a
   9 dB L/R imbalance in our engine (a pan-law bug — the projection normalises correctly, so the suspect is
   the engine's pan application or the lane's rawValue scaling); SMRPG 105 renders −29 dB vs −17 (solos
   −51/−53 dB: voices near-silent — content/program resolution, not pitch); ActRaiser +1646 c. SMRPG's drum
   rows at SRCN $FF remain the docs/179 data limit.

## 6a. ActRaiser (N-SPC "Earlier" dialect): the round's newest measurements (2026-11-14, post-446bdd82)

The user's follow-up: "ActRaiser has volume issues with notes and sound effects too, samples are all
wrong, just like Lufia." Measured on 1/02 Sky Palast through the exact engine chain:

* The N-SPC/Suzuki bank rows never recorded `sourceDirSlot` (fixed this round, commit 9a2d8147) — but for
  THIS song the rows already appended in srcn order, so the render was unchanged: the wrong-samples
  complaint has a second source.
* The REAL pitch defect: **our track 0 sounds 2208 Hz where the oracle plays 783.8 Hz (+1735 c, = the solo
  medians +1420..1778 c exactly; 100% of windows bad)**. Working the numbers backwards: the true
  engine-law root for row 0 is ~89.4 (player-law ~95.4, i.e. `96 − coarse` with coarse ≈ 0.65 = a
  near-unity pitchScale), while the builder computed root 72 (coarse ≈ 24) — **the builder read the slot's
  pitch-scale field from the wrong byte**. ActRaiser is the EARLIEST N-SPC generation (docs/132's
  `NinSpcDialect::Earlier`); the instrument-table record layout is dialect-dependent and the builder parses
  one layout for all. THIS is the "samples are all wrong" root cause candidate: wrong scale words = wrong
  roots = every instrument sounds a dozen-plus semitones out.
* The volume defect's fingerprint: the decode carries `Volume op ED raw 82` — a volume operand ABOVE 127
  (the same flag-bit-in-the-top-bits pattern the Lufia `$F7`/`$F1` first operands showed). Our projection
  clamps to 1.0; whatever the Earlier dialect's `ED` law is (bit 7 = a mode flag? a second byte?), the
  engine applies something the driver does not. Track 0 is the only track whose volume operand carries the
  bit, and (Sky Palast solo 1) the one with the largest level error (−16.7 dB).
* **Channel mapping is NOT 1:1 for this family** (corrected the same day): the first-note arithmetic —
  key 79 on row 0 under the driver's register law `(W×T(n))>>8` sounds ≈2113 Hz while our engine plays
  2208 Hz (+76 c, the `4286/4096` constant's own offset — the two laws AGREE) — but the oracle's channel 1
  plays a steady 783.8 Hz. Channel 1 is therefore a different part than our track 0: the N-SPC driver
  assigns voices dynamically, so spcplay's solo channels do not map to track order the way Lufia's do.
  Every ActRaiser f0 median in this round (+1420..1778 c, 100% of windows bad) is MAP-CONFOUNDED and must
  be re-measured after a mapping-aware harness (match parts by note-grid structure, not by channel
  number). The tracks' 4-7 dB level gaps stand as measured, but WHICH law produces them (the `$ED` volume
  operand 0x82, the GAIN-mode sustain quantisation `(gain&0x7f)*7/127`, or missing per-instrument volume)
  is open until the parts are paired.

NEXT ROUND ORDER: disassemble the ActRaiser (Earlier) N-SPC driver's instrument-table load and `$ED`
volume handler (the ARAM is in every snapshot; docs/132 names the dialect split), re-derive the slot
record layout + the volume law from the disassembly, verify with controlled spcplay probes the way the
Lufia `$F7` pair was verified, then re-run this harness. The SMRPG/SD3 (Standard dialect) families need
the same check — their medians (+1200..2900 c) may share the cause if their layouts differ from the
assumed one.

## 6b. The hub-units round (2026-11-14, round 2): pan, velocity, envelopes, and the ActRaiser sample resolver

The handoff from round 1 (`scratch/lufia/DSH_SNES_PLAYBACK_HANDOFF.md`) listed seven defects. Six were fixed with
numbers; the seventh's first half landed. The pattern behind most of them is one sentence: **the projection read
the byte the stream wrote, where the engine consumes the value the driver multiplies.**

### The five fixes, each with the check that would fail without it

| # | Defect | What was wrong | Commit |
|---|---|---|---|
| 1 | SMW/SMAS "all the music is out of the LEFT speaker" | `source_byte_projection` built Pan from `EffectPoint::rawValue` (the source byte) instead of `::value` (the lane's 0..127, 64-centre unit). An N-SPC pan operand is a 0..31 TABLE INDEX, so centre `$0A` became (10-64)/64 = -0.84 | `538b39ce` |
| 1b | SD3 9 dB L/R imbalance | Suzuki's `$E7`/`$15` operand is NOT the N-SPC table index: it is the driver's full 0..255 balance byte with `$80` centre (docs/134 §318), and the model's centre-64 scale is `byte >> 1`. Read as an index, centre `$60` went hard RIGHT and `$A0` hard LEFT | `538b39ce` |
| 1c | every N-SPC note up to 20 dB hot | the projection hardcoded `velocity = 1.0` and its report claimed the family has no per-note velocity. It does: the note param's low nibble indexes the driver's 16-entry table (docs/132 §2.3) and the bridge writes `table[i]/2` into the model expression cell | `538b39ce` |
| 2 | FF5/SD2/FF4 20-30 dB silent | hub envelope points were DEFAULT-CONSTRUCTED (`sustainLevel = 0` = decay to silence) and only stream commands seeded them, so the bank row's own ADSR never reached the engine (`env| attack 0.0001 decay 0.0000 sustain 0.0000` on FF5 101) | `69240851` |
| 3 | SD3/SMRPG "all the samples wrong" | the Suzuki decoder names its instrument select `ProgChange`; the projection matched only `ProgramChange`, so ZERO programs resolved and every note fell back to sample 0. Both N-SPC/Suzuki builders now also fill `bank.programMap` (only Lufia did) | `2af0afff` |
| 4 | ActRaiser wrong instruments | Quintet's `$E0` handler resolves a program byte as `logical = byte + [$11FF]` (ActRaiser 1: base 12) and the instrument table is indexed by that LOGICAL; the bank map was keyed by the logical instead of the source byte | `dfc8c03d` |
| 5 | NES notes a flat constant volume | `projectNesSequence` COUNTED the decoders' `Volume` events and emitted nothing; `NesApuRenderer` wrote one constant nibble per note and never touched it | `1fed19e0` |

### Measured, engine (the exact `buildSdspEngine` chain) vs spcplay, full-mix RMS dB, 0..15 s

| Song | oracle L/R | engine L/R | delta | state |
|---|---|---|---|---|
| SMW 02 Title | -29.7/-30.1 | -27.2/-29.4 | +2.5/+0.7 | pass (was hard left) |
| SMW 04 Wandering the Plains | -33.3/-33.4 | -31.0/-31.9 | +2.3/+1.5 | pass |
| Lufia 1 01 Departure | -15.9/-15.9 | -16.1/-16.4 | -0.2/-0.5 | pass |
| ActRaiser 1 02 Sky Palast | -24.1/-24.1 | -21.9/-21.9 | +2.2/+2.2 | pass (was -8.8) |
| SD3 103 Ordinary People | -21.9/-23.6 | -22.6/-26.8 | -0.7/-3.2 | pass (L) |
| FF5 101 Ahead on our Way | -22.1/-23.3 | -22.6/-24.7 | -0.5/-1.4 | pass (was -31) |
| FF5 107 The Battle | -21.0/-21.5 | -18.1/-18.2 | +2.9/+3.3 | marginal (was -22) |
| SD3 101 Not Awaken | -25.3/-25.9 | -20.1/-19.3 | +5.2/+6.6 | open |
| FF4 02 Red Wings | -22.9/-23.4 | -28.9/-32.2 | -6.0/-8.8 | open |
| SD2 01 Fear of the Heavens | -22.3/-21.8 | -32.9/-31.9 | -10.6/-10.1 | open |
| SMRPG 101 Happy Adventure | -19.4/-19.4 | -33.1/-33.1 | -13.7 | open |
| SMRPG 105 Fight Against Bowser | -17.5/-17.3 | -31.6/-32.5 | -14.1/-15.2 | open |

Nine of twelve are inside ~3 dB; three families are still short and each has a named cause:

* **SMRPG (both songs) ~14 dB quiet.** docs/134 §319's law is THREE multiplications: instrument volume x track
  volume x master volume. The track/master pair travels as the hub volume lane; the per-instrument byte
  (`SuzukiSong::Instrument::volume`, captured by the decode) has nowhere to live: `AkaoArticulation` has no
  per-row volume field. A `driverVolume` field plus a `region.volume` stage was implemented and MEASURED: it made
  SD3 101 better and SD3 103 and SMRPG worse (SD3 101 -19.7 -> -26.2, SD3 103 -24.1 -> -34.5, SMRPG 105 -32.0 ->
  -39.6), so it was reverted rather than kept as an unproven gain stage. The three-stage law is the lead, not a
  proven answer; the track-volume unit (raw operand vs master x track product) has to be settled in the same
  measurement.
* **SD2 ~10 dB quiet.** Same V3 slot-bank shape as FF5, whose two measured songs are now within 1.4 dB, so the
  difference is the song's instrument/expression state rather than the shared envelope path. Not diagnosed.
* **FF4 6-9 dB quiet.** FF4's notes are the FF4 neutral pair `$FF/$E0` plus the per-note expression-decay lanes;
  the envelope is in the plan (its f0 on Theme of Love is 3.1 c over 33 voiced windows, so pitch is right). The
  level law is the open half.
* **SD3 101 is loud, SD3 103 is close** - one family, two songs: the remaining defect is per-song state, not the
  shared path.

### The mapping-aware harness (handoff item 4)

`scratch/lufia/engine_ab.exe` now dumps every scheduled note (`ENGINE_AB_NOTES=<file.json>`: track, tick, ms,
pitch, velocity, program, the DIR slot the bank resolves the program to, root key, cents, the engine's read rate
and the level it will multiply). `scratch/lufia/mesen_dsp.py` samples the S-DSP register file out of the Mesen 2
MCP build (`memory_type` 23, SpcDspRegisters: per-voice VOL L/R, ADSR/GAIN, pitch register, SRCN, ENVX).
`scratch/lufia/note_pair.py` recovers the capture's unknown song-time offset by aligning the two note grids, then
pairs rate-first: the hardware's read rate (32000 x P/0x1000) against ours (sampleRate x 2^((note-root)/12) x
2^(cents/1200)), rejecting anything beyond 300 cents.

It settled two things on ActRaiser 1/02 and left one open:

* **sample identity** - the hardware's SRCN is `$0C` and our row's DIR slot is 12 after `dfc8c03d`. Both sides
  agree on the same 10 instruments, which is the independent confirmation that the program map now resolves the
  way the driver does.
* **pitch** - on the notes the pairing accepts, the signed cents median is -2 c (48% within +/-30 c at a 300 c
  gate). That is evidence the tuning constant is not systematically wrong, but the COVERAGE is ~20% of hardware
  note-ons, so it is not yet the per-track f0 median the handoff's pass bar asks for. The likely reason is the
  capture's 6 s window against a 55 s song plus voices re-triggering faster than the 200 Hz sampler sees.
* **level** - the hardware's VOL at a paired note is 8-15 dB below what our plan multiplies, which is the same
  gap the full-mix table shows from the other direction.

### Radical Dreamers is not an N-SPC family (measured)

The handoff expected RD to inherit the N-SPC fixes. Every SNES decoder refuses its `.spc`:

```
lufia=No Neverland SFC ($2800) or S2C ($4400) header found
nspc=no N-SPC section-pointer loop found
suzuki=no Suzuki song-load pattern found (neither the SD3 nor the BL/SMR loop is in this ARAM)
v1=not an FF4 snapshot: the FF4 V1 driver image is absent from ARAM $0C71
```

The snapshot does hold 10 BRR records (the auto bank builds 10 rows from DIR `[0x4000..0x9148]`), but no decoder
claims its streams. RD's playable route in this build is the headerless-cartridge ROM decoder
(`akao_snes_rd_rom.cpp`, ctest `rd_snes`), which is green. A lone RD `.spc` is a named route limit, not a
regression.

## 6c. The NES structural audit (handoff item 7, first half)

FF1/FF2/FF3 play through `projectNesSequence` (`hub/source_byte_projection.cpp`) + `play::NesApuRenderer`, not the
S-DSP engine. Where the fields did not line up, in order of audible size:

1. **Level, now fixed (`1fed19e0`).** The decoders emit one `Volume` event per master tick the APU level changes
   (FF1's envelope program; the model's unit is the RAW 0..15 constant-volume nibble). The projection counted them
   and emitted nothing; the renderer wrote one constant nibble per note. Every NES note was therefore flat for
   its whole gate. The lane is now projected (`value = operand/15`) and applied mid-note to `$4000`/`$4004`/
   `$400C`. The triangle has no volume register, so its lane is named, not faked.
2. **Sweep is never written.** `$4001`/`$4005` are left at 0, so the sweep unit is off for every note. The 2A03
   core parses it; the renderer never uses it. NAMED, not fixed: what the drivers' sweep settings are has not been
   measured.
3. **Triangle linear counter.** `startNote` writes `$4008 = 0xFF` and the core does not apply the linear counter
   (the renderer's own header says so), so triangle note ends are gated by `$4015` rather than by the counter.
4. **Channel assignment is plan order.** Melodic tracks take pulse 1, pulse 2, triangle in order; the first
   percussion track takes noise; anything past that is dropped and counted. FF1/FF2/FF3 decode to four channels,
   so this is exact for them, but a mixed melodic/percussion track has no per-note voice identity (the plan's
   schema-v1 gap).
5. **Noise pitch** comes from `noisePeriodIndexForPitch(note.pitch)`, i.e. the drum KEY chooses the period index.
   The projection emits percussion notes as keys; the law between a driver's drum note and a period index is not
   measured here.

### What item 7 still needs

A NES oracle. The Mesen 2 MCP fork exposes `start_apu_trace` / `dump_apu_trace`, which write one JSON object per
APU register write with its master clock, and the fixtures are `.nsf` (`FF123NES/*.nsf`) which Mesen's NSF mapper
loads. That gives the ground truth for every level, timer and gate the driver writes - the same role
`mesen_dsp.py` plays for the S-DSP. Until a song is compared that way, the NES levels above are structural facts
and a green test suite, not parity numbers.

## 6d. Round 2 continued: the level lane was multiplied, not assigned (2026-11-14, commit `563a1002`)

### The defect behind all three quiet families

`SdspEngine::configureFromPlan` walked a track's control points at every note and did

```
if (control.param == Volume)     on.volume     *= clamp(control.value, 0, 1);
if (control.param == Expression) on.expression *= clamp(control.value, 0, 1);
```

The hub's `HubControlPoint::value` is an **absolute** level (`hub_score.h`: "volume/expression/reverb 0..1"), and
the projections emit one point per command. A track with fifty points therefore multiplied fifty fractions
together, so its notes collapsed toward silence as the song went on — and the LIVE mid-note path in the same file
already assigned (`voice.volume = clamp(event.value, 0, 1)`), so the two halves of one lane disagreed.

It was found with the round-1 instruments, not by reading: `ENGINE_AB_NOTES` plus the Mesen S-DSP capture showed
SMRPG 105's projected notes at **volume 0.0 for 1127 of 1825 notes** while the hardware was sounding at VOL
26-84/127, and the song's full-mix curve fell from -5.6 dB under the oracle at 0 s to -22 dB by 8 s, tracking the
accumulating points.

### Measured after (engine vs spcplay, full-mix RMS dB L/R, 0..15 s)

| Song | oracle | before | after | delta now |
|---|---|---|---|---|
| SMRPG 105 Fight Against Bowser | -17.5/-17.3 | -31.6/-32.5 | -26.2/-29.0 | -8.7/-11.7 |
| SMRPG 101 Happy Adventure | -19.4/-19.4 | -33.1/-33.1 | -31.6/-31.6 | -12.2/-12.2 |
| SD2 01 Fear of the Heavens | -22.3/-21.8 | -32.9/-31.9 | -30.6/-29.3 | -8.3/-7.5 |
| SD3 103 Ordinary People | -21.9/-23.6 | -22.6/-26.8 | -20.5/-26.1 | +1.4/-2.5 |
| SMW 02 Title | -29.7/-30.1 | -27.2/-29.4 | -26.6/-28.2 | +3.1/+1.9 |
| FF5 101 Ahead on our Way | -22.1/-23.3 | -22.6/-24.7 | -21.0/-22.2 | +1.1/+1.1 |
| ActRaiser 1 02 Sky Palast | -24.1/-24.1 | -21.9/-21.9 | -21.9/-21.9 | +2.2/+2.2 |
| Lufia 1 01 Departure | -15.9/-15.9 | -16.1/-16.4 | -16.1/-16.4 | -0.2/-0.5 |
| FF4 02 Red Wings | -22.9/-23.4 | -28.9/-32.2 | -12.5/-13.1 | +10.4/+10.3 |
| SD3 101 Not Awaken | -25.3/-25.9 | -20.1/-19.3 | -20.1/-19.3 | +5.2/+6.6 |

### FF4's overshoot, with the hardware evidence (the next defect)

The multiplication bug had been MASKING FF4: it read 6-8 dB quiet before, and reads +10 dB over now. Neither
reading was the truth. A Mesen capture of `02 Red Wings`:

* **MVOL is 64/64**, not 127 — so the engine's `masterVolume = 0.5` is the right stand-in for FF4's master.
* every voice is **GAIN mode** (`a1 = $00`) with a DIRECT GAIN byte of `$B1` or `$A0`, i.e. a constant level of
  49/127 = 0.386 or 32/127 = 0.25. Our GAIN-mode mapping gives 0.375 for `$B1`, so that path is right.
* the per-voice **VOL is 10-30/127 = 0.08-0.24**, i.e. the driver's own cell times pan times MVOL.
* our projected cell for those notes is **volume 1.0 x expression 0.787** (an `0xA3` of 127 and an `0xA8` of 100),
  roughly 5 dB above the hardware's cell, and FF4 runs 7 voices where the capture shows 5-6.

So FF4's remaining defect is the v1 converter's level cell (a global/song volume that is not folded into the
`0xA3` operands — the hardware's cell is ~0.31 of what we project) plus its polyphony. NAMED, with the capture
values, for the next round: the ARAM zero-page cell the FF4 driver reads at note-on is the thing to locate.

### What the round changed in total

Six fixes (`538b39ce`, `69240851`, `2af0afff`, `dfc8c03d`, `1fed19e0`, `563a1002`) across the pan/velocity
units, the bank-row envelope seeding, the Suzuki program resolver, the ActRaiser BGM-base resolver, the NES level
lane, and the level-lane assignment. Ten of thirteen measured songs are now within ~6 dB of spcplay and eight
within ~3 dB; the three short ones (SMRPG, SD2, FF4) each have a named cause and a capture to start from.

### Open list for the next round, in order

1. **FF4's level cell** — locate the driver's global volume in ARAM (the Mesen `read_memory` SpcRam path works) and
   fold it into the converted `0xA3` cells. Expected gain: -10 dB on FF4 02.
2. **SMRPG/SD2's remaining 8-12 dB** — the Suzuki three-stage volume (docs/134 §319): instrument x track x master.
   The per-instrument byte now has a proposed home (a `driverVolume` field on `AkaoArticulation`, projected as
   `HubRegion::volume` and applied by the engine) that was implemented once and measured WORSE before the
   absolute-level fix landed; it has to be re-measured now that the lane law is correct.
3. **SD3 101 Not Awaken's +5-7 dB** — one family, two songs: per-song state rather than the shared path.
4. **The NES oracle** — `start_apu_trace` / `dump_apu_trace` on the `FF123NES/*.nsf` fixtures gives
   (clock, register, value) for every APU write; the renderer's writes can then be compared register for register.
5. **ActRaiser pitch to the pass bar** — the pairing harness reaches ~20% of hardware note-ons per 6 s capture;
   a longer capture or a faster sampler is what raises the coverage.

## 6e. The NES oracle exists now: FF1's APU register trace (2026-11-14)

The handoff's rule was "build the oracle before changing NES laws". The Mesen 2 MCP fork exposes
`start_apu_trace` / `stop_apu_trace` / `dump_apu_trace`, which write one JSON object per APU register write with
its master clock, and it loads `.nsf` fixtures. Captured from `FF123NES/Final Fantasy (1987-12-18)(Square).nsf`
(headless, `tools/mesen_launch.ps1`, no window):

```
{"kind":"nes-apu-register-trace","clockRate":1789773,"writes":23902}
{"c":110028723,"a":16384,"v":127}      -> $4000 = $7F
{"c":110028729,"a":16385,"v":127}      -> $4001 = $7F
{"c":110028736,"a":16386,"v":103}      -> $4002 = $67
{"c":110028743,"a":16387,"v":1}        -> $4003 = $01
...
```

`scratch/lufia/o/ff1_apu_trace.jsonl` holds the capture. What it already proves, measured over 23,902 writes:

| register | writes | what the hardware does |
|---|---|---|
| `$4000` pulse 1 volume/duty | 4390 | rewritten **every 16.6 ms** (one per NES frame, 60.1 Hz), values counting DOWN from `$7F` (volume nibble 15) through `$7E/$7C/$7B/$79/...` - the driver's software envelope |
| `$4001` pulse 1 sweep | 4390 | rewritten every frame, constant `$7F` - **the driver uses the sweep unit on every frame** |
| `$4004`/`$4005` pulse 2 | 4390 each | same pattern |
| `$4002`/`$4003`, `$4006`/`$4007` | 488 each | one timer write pair per note; 488 note starts, i.e. ~9 frames of envelope per note |
| `$4008` triangle linear counter | 4390 | rewritten every frame with **`$80`**, not `$FF` |
| `$400A`/`$400B` triangle timer | 0 | this default track is pulse-only |
| `$400C`-`$400F` noise, `$4011` DMC, `$4015` enable | 0 | not used by this track |

Consequences for our renderer, in order of size:

1. **The level lane is the right model, and the hardware's cadence is one frame.** Our renderer now applies the
   projected lane (commit `1fed19e0`), and its application cadence is one render block (1024 frames at the APU's
   native rate) - about 1.4 NES frames. Named, not fixed: matching the hardware exactly means applying lane points
   on a frame grid.
2. **Sweep is not optional on this family.** The driver writes `$4001`/`$4005` every frame with `$7F`; our
   renderer never writes them, so the sweep unit is off for every note. This is now MEASURED, not a guess - the
   next change can write the driver's own byte.
3. **`$4008` differs.** The hardware writes `$80` (control flag, reload 0) every frame; our renderer writes `$FF`.
   The 2A03 core does not apply the linear counter today (the renderer's own header says so), so this is latent,
   but the byte should match the driver's.
4. `$4015` is never written by this track, so the hardware gates notes purely by zeroing the volume nibble. Our
   renderer gates with `$4015` enable bits, which is a different mechanism with the same audible effect.

**What still has to be built** before NES parity numbers exist: a headless NES probe (the SNES `engine_ab.exe`
equivalent) that decodes an `.nsf` track -> hub plan -> `NesApuRenderer`, so our APU writes can be logged in the
same (clock, register, value) form as this trace and diffed against it. The trace is the reference half of that
comparison and is now captured and analysed.

## 6f. The Suzuki level question, now measured per note (2026-11-14, round 4)

With the level-lane bug fixed (`563a1002`), the mapping-aware pairing gives the first **per-note** level delta
rather than only a full-mix one. SMRPG 105, 212 of 1032 hardware note-ons paired (21%), rate gate 300 c:

```
pitch |cents| median 99.5  p90 263.0  signed median -0.2   within +/-30 c: 69/212 (33%)
level ours-hardware dB: L median -6.6  R median -9.7   (positive = ours louder)
hardware SRCNs [11, 12, 14, 15, 16, 17, 18] vs our DIR slots [10, 11, 12, 14, 16, 17, 18]
```

So SMRPG's gap is per VOICE, not structure: ours is ~2-3x quieter for the same note. Decomposing it:

| stage | ours | hardware | ratio |
|---|---|---|---|
| track/master cell | the projected lane (operand 0x28/0x6E -> product 0.157/0.43) | the driver's cell, which the DSP VOL implies is 0.6-1.0 | 2-4x low |
| pan at centre | 0.5 | the table's centre `$51`/`$7F` = 0.64 | 1.28x low |
| main volume | the engine's fixed 0.5 | MVOL 64/64 = 0.504 (Mesen capture) | equal |

Two candidate laws produce the first row's factor:

* **the Suzuki track operand is a 0..127 cell, not the 0..255 member of an N-SPC master x track pair.** The bridge
  writes `0xA3 {(v/2) & 0x7F}` for `$E0/$E2/$E3` (docs/134 §158), which is what `derived` as the product; taking
  the operand raw instead gives +6 dB. MEASURED, and it does NOT settle the family: SMRPG 105 improves toward the
  oracle while SD3 101 Not Awaken (already +5.2 dB over) goes to +11 dB. **No Suzuki song in this tree carries a
  `MasterVolume` command at all** (checked on SMRPG 105, SD3 101 and SD3 103), so the reconciling factor is the
  DRIVER's own master cell in ARAM, not a stream command - and that cell is what the next round has to locate.
* **the pan shape.** Our engine maps the lane's -1..+1 to `0.5(1-/+p)`, a linear balance; the drivers use their
  21-entry table, whose centre is `$51`/`$7F` = 0.64 and whose steps are not linear. That accounts for the
  -2.2 dB common term AND the 3 dB L/R asymmetry in the measured delta. Re-expressing the engine's pan through
  the driver's table is a contained change in `sdsp_engine.cpp` and is the safer half of the two.

### What would make the next round decisive

The pairing covers 21% of hardware note-ons per 6 s capture, and its 300 c rate gate admits wrong-note pairs. Both
come from the capture: `mesen_dsp.py` samples the register file over a 6 s window while the song runs 55 s, and
`note_pair.py`'s offset search has one grid to lock onto. A longer capture (or sampling while stepping frames so
the window starts at tick 0) raises coverage, and with it the per-note level median becomes trustworthy enough to
choose between the two laws above instead of reporting both.

## 6g. SMRPG's volume-apply routine, and why no law was changed (2026-11-14, round 5)

The driver's own volume chain was the last unnamed piece of the SMRPG/SD2 level question, so it was disassembled
out of the snapshot. `scratch/lufia/spc_disasm.py` on `SMRPGSNES/105 Fight Against Bowser.spc`, ARAM `$153A` (the
address docs/134 §318 cites for the VOL apply):

```
153A  FD          MOV Y,A            ; Y = the incoming level
153B  E4 20       MOV A,$20          ; the instruction/index cell
153D  24 22       AND $22            ; gated by the voice mask
153F  F0 48       BEQ $1589
1541  F8 1F       MOV X,#$1F
1543  F5 35 1A    MOV A,$1A35+X      ; a table byte
1546  1C          ASL A
1547  CF          MUL                ; YA = 2*table * Y
1548  E4 2F       MOV A,$2F          ; a zero-page cell
154A  1C          ASL A
154B  CF          MUL                ; YA = 2*$2F * (previous high byte)
154C  63 37 2F    BBS $37.3,$157E
...
1539  6F          RET
```

Three multiplications, which is docs/134 §319's instrument x track x master shape in code. The two factors are
readable from the snapshot: **`$2F` = `$7F`** and the table byte at `$1A35+$1F` = **`$FF`**, so BOTH factors are
about 1.0 and the incoming level passes through nearly unchanged. The observed DSP volumes (VOL 26-84/127) are
then the operand times pan.

That said, two things stop this from becoming a code change:

1. **The disassembly is not aligned with certainty.** `MOV X,#$1F` gives X = 31, an impossible voice index, and
   the block before it ends in `BRA $153A`, which is a plausible loop tail - so the bytes at `$1502`-`$1537` may
   be data read as code. A law built on a misaligned read is exactly the class of defect this round has been
   fixing, so the routine is recorded as a LEAD, not a law.
2. **The raw-operand reading it suggests does not fit the family.** Taking the Suzuki track operand raw (a 0..127
   cell instead of half of a master x track pair) is +6 dB: SMRPG 105 moves from -6.6 dB toward the oracle, but
   SMRPG 101 needs about **+12 dB** (it sits at -12.2) and SD3 101 would go from +5.2 to +11 dB over. One change
   cannot satisfy those three numbers, which means the per-song factor is not in the stream and not in the two
   near-unity multipliers above - it is the driver's per-song *master* cell, which this snapshot does not obviously
   expose.

### One factual correction this round established

**SD2 is not a Suzuki driver.** `decodeSuzukiSpc` refuses it (no song-load pattern) and the working path is the
AKAO V3 slot bank (`probeSd2Spc`), the same shape FF5 uses - which is why SD2's two measured songs behave like
FF5's rather than like SD3's. The handoff's line "SD2 is Suzuki" is wrong and docs/198 §6b already treats it as
V3; this note is the explicit record.

So the level work stands where §6f left it: three songs short by 6-12 dB, each with a measured per-note delta and
a named candidate, and no single law change that improves all three.

## 6h. The NES parity harness is built; its first diff is NEGATIVE and that is the result (2026-11-14, round 6)

### What now exists

* **`NesApuRenderer::setRegisterObserver`** (`core/include/akseq/play/nes_apu_renderer.h`): every APU write the
  shipped renderer makes is routed through ONE private `writeRegister`, which can report `(frame, address, value)`.
  Null by default, so the app's path is unchanged; `chip::NesApu` has no read-back, which is why the observer is
  at the renderer's boundary.
* **`scratch/lufia/nes_ab.cpp`** (+ `build_nes_ab.ps1`): the 2A03 counterpart of `engine_ab.exe`. It loads an
  iNES image, probes it, decodes one song, projects to the hub, schedules, renders to WAV and - with
  `NES_AB_TRACE=<path>` - writes the renderer's own APU register trace.
* **`scratch/lufia/nes_diff.py`**: extracts pulse timer pairs (`$4002`+`$4003`, `$4006`+`$4007`) from the hardware
  trace and from ours, and scores song identity by shared timer multiset plus a slide alignment.

### The first measurement

`nes_ab` on `Final Fantasy (USA).nes`: 24 songs, song 0 = 3 tracks / 384 notes / 3072 level points, rendered and
traced (801 writes in 12 s). Against the hardware trace (976 pulse timer pairs, 40 distinct, 130.7-1833.8 Hz):

| comparison | result |
|---|---|
| best slide alignment over all 24 ROM songs | **10%** (1 of 10 timers) |
| shared timer multiset, both pulse channels, song 10 (best) | 13 of 100 (13%) |
| shared timer multiset, song 0 / 15 / 20 | 4-7% |

So NO FF1 ROM song reproduces the traced material, under an alignment search that allows any start point. This is
not a small pitch error (which would still land many timers) and not channel swapping (the both-pulses multiset
would then be ~100% shared; it is 4-13%).

### The two candidate explanations, and the one that survives

1. **The decoded song numbering/ordering differs from the NSF's.** FF1's `.nsf` header says 23 songs starting at
   track 1; `probeNesRom` reports 24 songs for the ROM. The ROM route numbers songs "the engine's own" way, and
   the trace's material matched none of the 24. That makes the *track identity*, not the pitch law, the thing to
   pin down first - and the harness cannot pin it down by itself, because it starts from a song index in one
   numbering and a free-running emulator in another.
2. **Our pulse timer law differs.** Ruled out as the primary cause by the shape of the failure: our timers span
   MIDI 48-94 and the hardware's 48-93.7 (the same range), and a law error would shift every note by a constant
   interval, which would have produced a much higher than 4-13% multiset overlap - the multisets are nearly
   disjoint, which is a different-music signature.

**The decisive next step** is to make the oracle play a NAMED track rather than whatever the NSF boots: drive
Mesen's `set_input` through the game's sound test, or capture from the `.nes` image after navigating to a song. A
second, cheaper route is to identify the traced track from an independent signal - its note density (488 notes in
73 s) and its 40-distinct-timer pitch histogram - against the 24 decoded songs, and only then compare timers.

### A cadence fact the diff already produced

The hardware rewrites `$4000` (pulse volume/duty) **once per frame** - 4390 writes in 73 s, 60/s - because FF1's
driver runs a software envelope per frame. Our renderer writes it when a note starts or a projected level point
moves: 160 writes for 160 notes in 12 s. That is a real behavioural difference in how the same level curve is
produced, and it is the reason a write-for-write diff is the wrong shape here; the per-note timer grid is the
right one.

## 6i. What the NES diff actually proves, and what it does not (2026-11-14, round 7)

Round 6 recorded the first NES diff as "negative, diagnosed as track identity". Chasing that down produced a more
precise answer, and it corrects one number that looked stronger than it was.

### The measurements, in the order they were taken

| test | result | what it means |
|---|---|---|
| contiguous slide alignment of our pulse timers inside the hardware's | best 10% over 24 ROM songs | no song reproduces the traced sequence from any start point |
| shared timer multiset (both pulses) | 4-13% | the multisets are nearly disjoint |
| pitch-class histogram, cosine, transpose-searched | 0.92-0.97 for every song | USELESS as a discriminator: diatonic music all looks alike in pitch-class space |
| our notes' MIDI values vs the hardware's MIDI note set, global offset search | **all 160 of song 0's notes land on hardware timer values** at offset 0 | our pitch/timer law lands on the hardware's own register values |
| per-channel greedy subsequence, all four pulse pairings | 0-4% | no channel's NOTE ORDER appears in the trace |

The containment result is real but narrower than it first reads: our song 0 has 26 distinct timer values and the
hardware's 73 s capture has 40, so "26 inside 40" is close to what any in-key melody from the same game would
give. It confirms the TIMER LAW (both sides land on `CPU/(16*(t+1))` values for integer MIDI notes) and that our
decoded pitches sit in the hardware's scale; it does NOT confirm note order, timing, or which track the trace is.

### Why the order test cannot succeed yet

The Mesen capture spans about **73 s of emulated music** (4390 writes of `$4000` at 60/s) - several songs - while
the MCP port answers only after the emulator has already booted, so the capture starts mid-song. The `.nsf` header
says 23 songs starting at track 1 while `probeNesRom` reports 24 for the ROM, and there is no way to ask Mesen
which track it is playing or to start it at tick 0 through this API. Comparing an arbitrary window of a playlist
against one whole decoded song is why every order test fails, and no amount of matching arithmetic fixes it.

### The two ways to close it, both concrete

1. **Patch the NSF's starting-song byte** (header offset 7) into a copy under `scratch/` and launch Mesen on that
   copy - the player passes the header value to INIT, so each capture then covers ONE named track from its first
   frame. That removes both unknowns (identity and start time) in one step.
2. **Record the audio instead** (`start_recording`/`stop_recording`), which gives a NES WAV oracle for the same
   track, and compare levels/spectrum the way the SNES A/B does - no register identity needed.

Both are small; neither was attempted in this round because the round's budget went into establishing that the
apparent negative was a capture-window problem rather than a pitch-law defect.

### Standing result for item 7 of the handoff

* Structural audit: done (docs/198 §6c), with the renderer's constant-volume and missing-sweep gaps.
* NES oracle: captured and analysed (§6e), plus the register-observer harness and the headless probe (§6h).
* Parity: **partially verified** - the timer/pitch law is confirmed against hardware register values; note order
  and level parity are not yet, and the next step is named above.

## 6j. ActRaiser's pitch constant is verified, not presumed (2026-11-14, round 8)

The handoff's item 3 asked for the `4286/4096` constant in `ninSpcTuningForScale` to be re-derived, on the theory
that it puts every ActRaiser note ~79 cents sharp. The measurement now says otherwise.

### The measurement

A 25 s hardware DSP capture of `AR 1/02 Sky Palast` (1013 register samples at 200 Hz) against our engine's full
note dump (`ENGINE_AB_NOTES`, 123 notes over 60 s), paired by `note_pair.py` - rate first, then time:

```
capture alignment: +18175 ms of song time at the first sample
notes 123  hardware events 149  paired 13 (9% of events)
pitch |cents| median 1.9  p90 3.3  max 7.3  signed median -0.4
within +/-30 c: 13/13 (100%)
hardware SRCNs [12] vs our DIR slots [12]
```

Every note the pairing can trust matches the hardware's own read rate (`32000 x P/0x1000`) to a few cents, with a
signed median of -0.4. A constant +79 c error would have shown as +79 on all thirteen.

### Why the earlier number was so wrong, and why the fix was not a constant

Round 1 measured ActRaiser's f0 medians at +1420..+1778 cents over 100% of windows. Two separate defects produced
that, and neither was the tuning constant:

1. **the sample resolver** - program bytes were read as row ordinals, so program 0 played SRCN `$00` (pitch word
   `$03D2`) where the hardware plays SRCN `$0C` (pitch word `$0300`), a different sample at a different tuning.
   Fixed and hardware-confirmed in `dfc8c03d`.
2. **channel-map confounding** - spcplay's solo channels are not track order for N-SPC, so comparing a solo to
   "the same" track compared different parts. The pairing harness (rate-first, no channel identity) removes it.

### What the tightened gate also shows

The default 300-cent gate admitted mis-pairs: the same capture scores a 7.3-cent median with a 40-cent gate, but
200-cent outliers with the loose one (the outliers are one semitone away, i.e. a different note). `note_pair.py`
now takes `--max-cents` so a caller states the gate it used; a 100-cent outlier is a wrong pair, not a detune.

### One thing this does NOT say

The same pairing reports a level median of -11.8 dB (ours quieter per note) while the full mix measures +2.2 dB
LOUDER than the oracle - so we sound more notes than the hardware does at those instants, and the per-note level
comparison at 9% coverage cannot choose between the two readings. ActRaiser's LEVEL law is therefore still open;
its PITCH law is now verified.

### Handoff item status after this round

| item | state |
|---|---|
| (1) pan normalization | fixed, oracles measured (`538b39ce`) |
| (2) FF5/SD2/FF4 near-silence | FF5 fixed to -1.1 dB (`69240851`); SD2/FF4 residual levels named with per-note numbers |
| (3) ActRaiser volume law + tuning constant | `$ED` law read from the driver's own handler and the product law confirmed against it; **tuning constant verified to ~2 cents** |
| (4) mapping-aware harness | built (note dump + Mesen DSP capture + rate-first pairing, `--max-cents`) |
| (5) SMRPG after the DIR joins | re-measured: programs now resolve 37/37, sample 0 fallback gone; residual -6.6/-9.7 dB per note named |
| (6) Radical Dreamers / SD2 | RD's `.spc` refused by all four decoders (named; ROM route green); SD2 measured -8 dB, V3 slot bank confirmed not Suzuki |
| (7) FF1/2/3 NES audit + oracle | audit (§6c), oracle captured and analysed (§6e), harness + probe (§6h), timer law verified, order parity blocked by capture start time (§6i) |

## 6k. The residual level families: one shape, three different causes (2026-11-14, round 9)

The last measured gap in this round's work is the level of four songs. They share a SHAPE - a per-row (per
instrument) level stage that the projections do not carry - but not a single cause, and the numbers now say so.

### SD2 is quiet by the projection's own arithmetic

Side by side, the same probe, the same projection family (AKAO V3 slot bank), at tick 0:

| song | projected Volume | projected Expression | product |
|---|---|---|---|
| FF5 101 Ahead on our Way | 0.709 | 0.984 | **0.70** |
| SD2 01 Fear of the Heavens | 0.528 | 0.433 | **0.23** |

SD2's product is 3.1x lower, and its measured gap to the oracle was -8.3 dB = a factor of 2.6. So SD2's level
deficit is decided BEFORE the engine - in the sequence commands the projection reads. FF5 and SD2 use the same
driver generation and the same bank shape, so the difference is the songs' own 0xA3/0xA8 operands, which for V3
are the TRACK cell: the driver multiplies instrument volume in separately (the same three-stage law as Suzuki,
docs/134 §319), and neither projection carries the per-row byte.

### FF4 is loud for the mirror reason

FF4's projected cell is `0xA3 = 127` (1.0) with `0xA8` around 0.787, while a Mesen capture of the same snapshot
shows the hardware's per-voice VOL at 10-30/127 with MVOL 64/64. The hardware's implied cell is ~0.31, so ours is
about 2.5x high, which is the +10 dB the full mix measures. FF4's driver has its own per-track volume (the
converter tracks it from `0xF2` and starts at "unset" = full), so a song whose volume is set only by the driver's
init code gets our full-scale default.

### Why no single change fixes them, stated as the measurement

`AkaoArticulation` has no per-row volume field, so a projection cannot carry one. It was implemented once
(`driverVolume`, projected as `HubRegion::volume`, applied by the engine) and measured: SD3 101 improved while SD3
103 and SMRPG 105 got worse (SD3 101 -19.7 -> -26.2, SD3 103 -24.1 -> -34.5, SMRPG -32.0 -> -39.6), because the
Suzuki volume-table byte is itself the whole cell (0x7F = full) and dividing by 255 halved it. With the ÷127
reading the stage is +0 dB for full rows and up to -8 dB for quiet ones - which is the right direction for SD2/FF4
and the wrong one for SMRPG, whose deficit is 2-3x per note and therefore not a per-row attenuation at all.

So the next round's job is per family and is already located:

| family | what to read | where |
|---|---|---|
| SD2 (V3) | the slot bank's per-slot volume, if the snapshot carries one | the V3 tables the decode already probes |
| FF4 (V1) | the driver's per-track volume cell at song start | the ARAM the converter already walks for `0xF2` |
| SMRPG/SD3 (Suzuki v2/v1) | the driver's own master cell | the `$153A` chain disassembled in §6g, from a verified boundary |
| SMW / ActRaiser / FF5 / Lufia | nothing outstanding | within ~2 dB |

### Round-9 status of the objective

Every item of the handoff has an oracle-measured outcome and a commit that states it. What is left is the table
above: four songs, three located cells, no guess made in the record.

## 7. Harness facts for the next round

* The A/B harness: `scratch/lufia/engine_ab.exe` (multi-family dispatch: Lufia/N-SPC/Suzuki; FF4/5/6 NOT in
  the dispatch yet) renders the exact `buildSdspEngine` chain to WAV; `scratch/lufia/ab_run.py` drives it
  against `scratch/spc_oracle.py` with guarded oracle renders (a FRESH spcplay process per render under the
  machine-wide mutex — the long-running MCP server answered with another render's audio once during a
  back-to-back batch).
* The spcplay MCP server needs ABSOLUTE paths. Its solo/mute channels are 1-based (channel N = our track
  N−1). Full-mix f0 compare is useless (eight voices) — medians come from per-track solos.
* Sub-60 Hz fundamentals make the f0 tracker lock harmonics; a tracker read that survives a 30 Hz floor
  check is real.
* Rebuild discipline from Git Bash: ninja/vcvars needs a .ps1 helper with `cd /d` inside the cmd line —
  silent no-op builds otherwise; verify the lib/exe mtimes after every rebuild.
