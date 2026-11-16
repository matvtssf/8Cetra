# 202 — SMRPG post-hub detune: the transcode's loop-grid correction does not belong to the native-BRR engine

2026-11-15. The user's report: SMRPG has been broken since the central-hub move ("Gemini tried to fix it
but ran out of tokens"); two symptoms named — **missing drum-kit samples** and **out-of-tune notes**.
Audited against the spcplay oracle (`scratch/spc_oracle.py`, fresh-process renders via
`scratch/lufia/ab_run.py`'s mutex; the new probes live in `scratch/smrpg/`).

## The measured root cause (pitch)

`transcodeSnesBrrSample` stretches a looped BRR row so its loop lands on the PSX-ADPCM block grid; the
stretch detunes the STORED sample and the builders fold the compensating cents into
`AkaoArticulation::fineTuneCents` (`+ transcoded.loopPitchCorrectionCents`). That is correct for any
consumer that sounds the TRANSCODED sample (the old Player's 44100-unity register, the IT/PSX exports).
The hub's native S-DSP engine instead sounds the ORIGINAL BRR straight from the snapshot's ARAM — a loop
that is already byte-exact and needs no compensation. The 2026-11-14 stored-rate unfold (docs/198,
commit 446bdd82) stripped `rateTuningShift` but LEFT the loop correction in, so every row whose
transcode had to stretch played sharp by exactly its own correction.

Flower Garden 103, track 0 (the oracle's own reference solo from docs/134 §15):

* program 30 → row 13: tuning table coarse −3 fine 185 → the driver's law is root 72, +72 cents;
* its 44100 Hz store folded a **+417.7c** loop-grid correction (hub sample read +490c before the fix);
* the engine played the lead **+415..+428c sharp** (plateau medians), while the same track's 32000-stored
  bass rows (correction ≈ 0) played +0.0..+3.3c — one defect, two rows, one song.

## The fix

`AkaoArticulation::loopPitchCorrectionCents` now carries the correction as its own fact. Every bank
builder that folds it into `fineTuneCents` (the N-SPC/Suzuki/CT/FF4/FF5-slot/Lufia rows in
`snes_auto_bank.cpp`, FF4 in `akao_bank.cpp`) records the same value on the field; the BRR-declaring
projections (`source_byte_projection.cpp`, `akao_projection.cpp`) subtract it together with the rate
shift. The Player-law fields are untouched: a consumer of the PSX transcode still reads the folded
`fineTuneCents` and stays in tune. Lufia's primary projection branch builds from
`driverPitchSemitones` (no correction involved) and was not modified this round; its `else` branch
still reads the folded fields and is left to the active Lufia audit row.

Measured after the fix (plateau instrument: stable f0 segments ≥ 4 windows paired by time overlap,
`scratch/smrpg/plateau_ab.py` — the window-aligned `spc_f0_compare` medians are alignment artifacts
when the oracle's loop expansion sits at different absolute times than the hub's unrolled render):

| song / channel | before | after |
|---|---|---|
| 103 Flower Garden ch1 (lead) | +417c median, 24/39 plateaus > 200c | **+0.2c median, 38/38 ≤ 30c** |
| 103 Flower Garden ch4 | +416c median (window) | **+0.3c median, 51/51 ≤ 30c** |
| 103 Flower Garden ch2 | +119c median (window) | **+2.8c median, 22/22 ≤ 30c** |
| 112 Hello Happy Kingdom ch1 | +322c median (window artifact) | **31/31 plateaus, ±0.9c max** |
| 105 Fight Against Bowser ch1 | — | **−0.4c median, 11/14 ≤ 30c** |

Hub sample 13 of Flower Garden reads `root 72 cents +72` after the fix (was `+490`).

## The drum-kit symptom

* Routing: a corpus sweep (`engine_ab` over all 60 SMRPG snapshots) shows **every percussion hit routes
  to its own bank DRUM row** — 0 unrouted anywhere. The pre-hub "drums play as sawtooth notes" class was
  already fixed by the drum alias rows (255a6e7c).
* Material: hit-by-hit A/B (`scratch/smrpg/drum_ab.py`) — Hello Happy Kingdom ch6 13/13 pairs with
  spectrum correlation r≈0.999; Fight Against Bowser ch6 **348/348 pairs, r median 1.000**, engine-only
  onsets 0. Bowser's Castle 104 (whole kit unmapped) matches the oracle within ~2 dB in 40–250 /
  250–2000 / 2000–8000 Hz band energy over 20 s.
* Pitch: the drum alias rows copied the correction too; the same fix strips it, so pitched drums land
  with the melodic rows.
* The genuinely absent drum samples: kit entries whose base program's DIR entry is undecodable in the
  snapshot (`kitRow −1` — e.g. Hello Happy Kingdom 6/12, Bowser's Castle 7/7) are samples the game
  DMA-loads at hit time; the snapshot cannot carry them, **the oracle cannot sound them either**, and no
  routed hit in any corpus song references one. Unchanged data limit (docs/134 §14); the real fix
  remains bank augmentation from the cartridge route (parked).

## Pins

`tests/source_byte_projection.cpp`: the synthetic "horn" row now carries `fineTuneCents −2+418` with
`loopPitchCorrectionCents 418` at a 44100 store (zero rate shift, isolating the term); the projection
must read −2. 67 checks green. Scoped suites green: `source_byte_projection`, `hub_schema`,
`suzuki_spc` (676), `lufia_spc`, `sd2_suzuki_export`.

## Harness additions

`scratch/smrpg/`: `ab_probe.py` (solo/full A/B driver reusing the guarded oracle render), `plateau_ab.py`
(the stable-segment pitch instrument; do NOT trust window-aligned medians across loop-boundary
differences), `drum_ab.py` (onset-paired hit spectra), `pitch_probe.exe` (`build_pitch_probe.ps1`;
prints the whole pitch chain: tuning-table read → programMap → row fields → hub sample fields).
