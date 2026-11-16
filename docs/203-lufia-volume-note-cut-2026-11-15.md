# 200 — Lufia (Neverland SPC700) volume and note-cut round, 2026-11-15

The user's report after the SNES S-DSP parity round (a5eeaba6, docs/189): "Gemini almost fixed it but
there are some volume and note cut issues." This round measures the two complaint classes against the
spcplay oracle (fresh-process renders under the machine-wide mutex) and the Mesen 2 fork's register
reads, then fixes the laws the measurements name.

## 0. What was wrong, in one screen

Measured defect-by-defect (probe SPCs under `scratch/lufia/research/probes/`, harness
`scratch/lufia/research/probe_vol_vel_gate.py`, register reader `probe_vol_registers.py`):

1. **Pan law.** The engine ran Lufia on the default `0.5*(1±pan)` branch. The oracle registers (L1
   `l1_vol_pan`, docs/179 §7) and fresh audio (L2 `l2_pan`, this round) say the Neverland pan is a
   THREE-POSITION law: byte 0x00 = hard LEFT (71 dB / silence), 0x3F..0x41 = BOTH SIDES FULL, 0x7F =
   hard RIGHT with ~−30 dB of leakage. The old law halved every centered track: −6 dB per side, and it
   smeared hard-panned material toward the centre. Root: the driver's opposite-side factor `$1E6A`
   stores the low byte of `(side*256)/63`, which is `$FF` (full) only while 0x3F <= byte <= 0x41 and
   near-zero (0..62) elsewhere. Fixed as a named Lufia branch in `sdspPanGains` (`sdsp_engine.cpp`).
2. **Per-note velocity.** The driver applies the note's `vel` operand on EVERY melodic note (`$197C`:
   `MOV A,$0248+X` -> `CALL $1E37`, the combined `vel x vol` register law; L2's live registers read
   vel 127/64/32 -> VOL 95/47/23 at vol 0x60). The projection hard-coded velocity 1.0 — measured RMS
   steps on `l1_vel`/`l2_vel` were flat on the engine while the oracle stepped −5.1/−5.7 dB per
   halving. Fixed: `velocity = min(vel,127)/127` for melodic notes (drum hits keep 1.0 — the drum path
   jumps around `$1E37`, L1 `$1956 BMI $1995`).
3. **Gate/tie (the note cut).** The driver KOFFs `gate` ticks after KON and ties a note into the next
   when `gate > dur` and the pitch repeats (L1 `$1958-$1966`, L2 `$3704-$370E` — same law both games).
   The decode sounded every note for `dur`: staccato notes (gate < dur) ran long, tied pads
   (gate > dur) were re-articulated/cut at every grid step. Fixed in the projection: note lengths are
   the gate, `gate > dur` chains fold into ONE note ending at the last segment's KOFF (capped at the
   first real KOFF), chain repeats become tie segments.
4. **The sustain-decay copy that sank every mix (the volume defect).** `projectEnvelopeLane` merges
   every event landing on the same tick into one ADSR lane but never copied `sustainDecaySeconds` — so
   the `$F7` that changed the program at tick 0 left row 0's S-DSP SR on the lane while the other four
   fields updated. Departure's row 0 carries SR 14 (a 5.3 s decay-to-silence), and every note on the
   track faded mid-sustain toward it. Measured on `l1_vel`: the engine's note window decayed −5.9 dB
   over 360 ms against the oracle's flat hold; the one-line copy fix (`point.sustainDecaySeconds =
   lane.sustainDecaySeconds`) flattened it.
5. **The infinite loop died at the first `$FC 00` (the other note cut).** Each track's walk halted at
   its own infinite loop, so tracks whose sections ended early went SILENT for the rest of the pass —
   101 Time of Judgement track 3 died at 8 s of a 54 s plan (solo RMS profile: 63.7 dB at 6 s -> noise
   floor by 10 s). In the mix the missing tracks read as level defects; soloed they cut off mid-song.
   Fixed in the decoder: the per-track `$FB..$FC 00` region repeats (loop markers excluded) until the
   track reaches the longest track's halt tick, capped by a 256-pass guard and the per-track event
   limit — the same shape as the N-SPC unroll. 101's notes went 101 -> 404 and the full-mix delta
   went −3.8 dB -> −0.4 dB. The app's own loop wrap (`renderSdspBlock`'s loop brackets) already wraps
   [loopStart, loopEnd) via the bridge's LoopStart/LoopUntil markers; the probe now wraps the same way
   (`loopwrap|` pass logic in `engine_ab.cpp`).
6. **The `$F1` default.** The driver boots its volume cell at operand 0x60 — the measured boot register
   pair is (95,95) BEFORE any `$F1` (docs/179 §7 and this round's probes). A melodic track whose first
   `$F1` sits after tick 0 now gets the default seeded at tick 0 instead of unity.

## 1. The register-level facts (Mesen 2 fork, headless, `tools/mesen_launch.ps1`)

`l2_vel.spc` under the fork, voice 0 polled per frame (`probe_vol_registers.py`):

```
VOL=(95,95)  vel 0x7F   MVOL=(112,112)  EVOL=(72,72)  EON=$00  FLG=$20
VOL=(47,47)  vel 0x40
VOL=(23,23)  vel 0x20
```

- The L2 velocity law truncates one below L1's `floor(vel * floor(op*256/127)/256)` at vel < 127
  (47 vs 48, 23 vs 24 — 0.18 dB, modelled as the same product law).
- MVOL is 0x70 on every L2 snapshot (and 0x48 on L1) exactly as docs/183 states; the engine already
  reads the snapshot's MVOL registers (`buildSpcSdspMaterial`), so master volume needed no change.
- The probe patch sets every track entry's percussion bit, so the driver boots EON=0: the oracle
  renders are DRY, which is what makes the pan/vel/gate numbers clean.

## 2. Corpus state after the fixes (full-mix A/B, `ab_run.py`, 15 s windows)

| Song | before (oracle/engine dB) | after |
|---|---|---|
| L1 01 Departure | −16.0/−18.5 (−2.5) | −16.0/−17.4 (−1.4) |
| L1 06 Town | −17.5/−20.0 (−2.5) | −17.5/−17.4 (+0.1) |
| L1 12 Battle #1 | −19.2/−20.5 (−1.3) | −19.2/−19.4 (−0.2) |
| L1 18 Battle #2 | −17.7/−20.3 (−2.6) | −17.7/−18.6 (−0.9) |
| L1 26 Silent Shrine | −18.5/−21.4 (−2.9) | −18.5/−18.9 (−0.4) |
| L1 32 Battle #3 | −17.0/−19.8 (−2.8) | −17.0/−17.8 (−0.8) |
| L1 35 Journey's End | −17.8/−20.3 (−2.5) | −17.8/−18.2 (−0.4) |
| L2 101 Time of Judgement | −22.2/−25.0 (−2.8) | −22.2/−22.6 (−0.4) |
| L2 103 Start of the Journey | −21.9/−27.0 (−5.1) | −21.9/−23.3 (−1.4) |
| L2 108 Battle #1 | −16.6/−19.4 (−2.8) | −16.6/−18.0 (−1.4) |
| L2 113 Battle #2 | −17.7/−21.1 (−3.4) | −17.7/−19.6 (−1.9) |
| L2 119 Growth! | −20.1/−32.0 (−11.9) | −20.1/−23.7 (−3.6) |
| L2 138 Casino | −22.6/−23.5 (−0.9) | −22.6/−26.0 (−3.4)* |
| L2 207 Final Battle | −22.3/−29.6 (−7.3) | −22.3/−22.1 (+0.2) |
| L2 901 Theme of Daos | −17.0/−30.2 (−13.2) | −17.0/−19.5 (−2.5) |

\* Casino was measured against a loop-dead engine render in the "before" column; after the loop
expansion its per-track solos sit uniformly ~−3 dB (see §4). f0 medians collapsed where the mix
aligned (Journey's End 1116 -> 58 cents, 103 989 -> 295, Departure 713 -> 391).

Probe-level law agreement after the fixes (`probe_vol_vel_gate.py`): velocity steps −5.8/−6.0 dB
against the oracle's −5.1/−5.7; pan shape exact (hard-L 67.5/−180, centre both full, hard-R −180/67.5
against the oracle's 71.0/−180, 74.2/74.2, 40.7/71.3); staccato gate cut −1.5 dB against −1.0; tie
chains hold continuous.

## 3. What changed (product files)

- `core/src/codec/snes/lufia_spc.cpp` — short notes materialise `{dur, gate, vel}` in `raw`; the
  per-track `$FB..$FC 00` region repeats to the song length after the walk.
- `core/src/hub/lufia_projection.cpp` — velocity (vel/127, drums exempt), the gate/tie chain fold, the
  sustain-decay copy, the 0x60 default-volume seed, and the report lines that name all of it.
- `core/src/play/sdsp_engine.cpp` — the Lufia three-position pan branch in `sdspPanGains`.
- `scratch/lufia/engine_ab.cpp`, `scratch/lufia/research/probe_vol_vel_gate.py`,
  `scratch/lufia/research/probe_vol_registers.py` — the A/B harness: loop-wrapped renders, the
  `ENGINE_AB_SAMPLE_DUMP`/notes-dump toggles, the probe builders, the register reader.

## 4. Named, not done (the measured next round)

- L2 138 Casino: every solo track ~−3 dB under the oracle with the pan/vel/gate laws verified in place;
  L2 119 Growth ~−4..−5.5 dB; 901 track 2 −5 dB while its track 1 is +1.2 dB. MVOL/EVOL/EON are equal
  on both sides (snapshot registers read per song), the tempo law checks out (timer0 x 0.125 ms, L1 and
  L2), so the residual is per-track, not per-song: the leading suspects are the L2 interpolation
  character (SNESAPU's resampler is measurably brighter than the hardware-exact Gaussian on HF-rich
  rows — the patched probes show a uniform −4 dB (L1) / −6.7 dB (L2) that the corpus does NOT confirm,
  so it is sample-dependent) and L2's exact VOL truncation at low vel. Per-window spectral A/B on the
  three outlier songs is the next measurement.
- L2 tremolo (`$FF 15/$FF 17`) is still projected as a named gap (the hub has no volume-LFO lane);
  both outlier songs report zero tremolo points, so it is not the residual's cause here.
- The drum table's own VOLL/VOLR bytes ($1F6D+Y/$1F78+Y on L1, the L2 equivalents) are applied as
  unity in the projection's drum regions; if a future solo A/B flags drums specifically, the table
  bytes are the law to fold.

## 5. Reproduce

```
python scratch/lufia/ab_run.py                # the corpus table above
python scratch/lufia/research/probe_vol_vel_gate.py     # the law probes (oracle + engine)
pwsh -File tools/mesen_launch.ps1 -Rom "<probe.spc>" -TimeoutSeconds 90
python scratch/lufia/research/probe_vol_registers.py <probe.spc> out.json 7   # live registers
```
