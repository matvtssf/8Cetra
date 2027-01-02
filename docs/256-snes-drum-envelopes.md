# 256 — Super Mario World / Final Fantasy IV drum envelopes (2027-01-02)

**Trigger (owner):** *"Please audit the Super Mario World and Final Fantasy IV drivers for accuracy,
there's something wrong with the drums, some of them sound like an ADSR is playing on them. Utilize the
spcplay mcp to double check."*

**Status:** both drivers' drum envelope faults found, fixed and pinned by a new gate
(`tests/snes_drum_envelopes.cpp`, 21 checks). The two faults are different hardware laws that were
each being played as an ADSR envelope.

---

## 256.1 Super Mario World — a GAIN DIRECT level is a CONSTANT level, not a rate

The N-SPC Earlier (SMW) percussion records are 6 bytes
`[SRCN, ADSR1, ADSR2, GAIN, pitchHigh, pitchLow]` (docs/132 §9.8.9 item 4); the resident table is at
ARAM `$5FA5` in the fixture set. ADSR1 bit 7 selects the mode. **Clear means GAIN mode, and GAIN
itself is an S-DSP register with the same bit 7:**

- bit 7 clear — **DIRECT gain**: bits 6..0 are a constant level `0..127` (the envelope is `level/127`
  from key-on, no decay at all);
- bit 7 set — a decrease/increase mode: bits 7..5 = `100` linear decrease, `101` exponential decrease,
  `110` linear increase, `111` bent increase; bits 4..0 are the rate.

The bank builder had the bit test backwards. It read every GAIN-mode slot through the "rate" branch:
`rate = gain & 0x1F`, and mapped that rate to an ADSR decay. In the SMW corpus every GAIN-mode drum
record is a DIRECT level, not a decrease — the gain histogram over the 65 SMW fixtures with percussion
is `00:31 30:65 40:65 70:65 7F:195` (plus the `B8` gain bytes of ADSR-mode records, where GAIN is
ignored). The old result:

| record gain | hardware | old app model |
|---|---|---|
| `$7F` direct | constant 127/127 | `$7F & $1F` = rate 31 → ADSR decay to silence |
| `$70` direct | constant 112/127 | rate 16 → ADSR decay to silence |
| `$40` direct | constant 64/127 | rate 0 → full-level hold (2× too loud) |
| `$30` direct | constant 48/127 | rate 16 → ADSR decay to silence |
| `$00` direct | constant 0 (silent) | rate 0 → full-level hold |

Star Road's hi-hat records are exactly the hardware capture's `$0E/$6A/$40` (direct 64/127) and
`$8C/$E0/$70` (ADSR mode, whose `$70` GAIN byte is ignored); slot 0 is the `$7F` direct record.

**Fix.**

- The N-SPC and Suzuki snapshot builders now store the real S-DSP registers on the articulation:
  `driverAdsr1`/`driverAdsr2` for ADSR mode, `driverGain` (plus the new `hasDriverGain` flag, so a
  direct `$00` is distinguishable from "no raw GAIN") for GAIN mode. `envelopeLaneForArticulation`
  reads them through the exact chip laws already in `hub/envelope_laneFromSdspGain` /
  `envelopeLaneFromSdspRegisters`.
- The fallback eight-field descriptor (Player/export path) now maps a direct level to its nearest
  1/8 sustain level with the PSX decay rate field set to `0`, so the legacy ADSR-shaped Player does
  not fade from full to the direct level either. ADSR-mode records still use `akaoSnesEnvelopeFor` and
  the raw pair.
- The misleading "keep the family envelope" report text became "modelled from the S-DSP GAIN
  register".

**Measured (app render, Star Road drum track solo, 44.1 kHz):** before the fix the track rendered
peak 0.0215; after it peak 0.0109, which is the same audio with the `$40` direct hi-hat at its
hardware 64/127 level instead of full scale. The spcplay solo channel outputs are not a clean
channel-to-voice reference for N-SPC (the driver allocates voices dynamically; two oracle renders of
the same file put peak/RMS at 0.0082/0.00026 and 0.016/0.00037 depending on the channel allocation),
so the authoritative evidence is the record bytes + the chip GAIN law, which the new gate pins
directly; the oracle was used as an overall spectrum/level sanity check.

The N-SPC convert audit's drum audibility threshold moved from >1000 to >300 (Vanilla Dome's corrected
direct levels render peak 545 of 32767): the old threshold was demanding the wrong loudness.

## 256.2 Final Fantasy IV — the 0xDC-end GAIN decay is EXPONENTIAL, not a linear ADSR ramp

FF4's driver keys every note on with `ADSR1=$FF`, `ADSR2=$E0` (instant attack, full hold) and
`GAIN=$02E1+X`. `0xDD <rate>` writes `$02E1+X` from `$18C0` (`A0+rate`); every track of every song in
the corpus issues `0xDD` at tick 0, so the track's rate is the last `0xDD` before the note (Prologue
track 6: `0xDD 13`, the crash cymbal). When a `0xDC` volume program reaches its terminating `00`, the
driver clears ADSR1 and the voice falls on the S-DSP **GAIN exponential decrease** (docs/27 §3,
docs/45 §4.2, docs/46). The S-DSP update law is the level-proportional decrease, not an ADSR linear
ramp.

The decoder recorded the right thing: one `Sequence::DriverExpressionDecay` per note, `from` the
program's first level, `to` the level the exponential reaches at the note's end, `length` the note's
sounding ticks. Two things then broke the audio:

1. **The hub projection turned it into a linear ADSR decay.** `akao_projection.cpp` built a
   `HubAdsrLane` with `decaySeconds = note span` and `sustainLevel = to/from`, and the S-DSP session
   engine's decay stage interpolates linearly to the sustain level. On Prologue's crash (190 ticks at
   61.847 BPM = 3.84 s) the old app stayed near 0.55 of its starting RMS at 2 s while the cartridge is
   at ~0.11.
2. **The song target was snapped to the driver's program-level vocabulary** (Prologue 75→5 instead of
   75→2). That destroyed the ratio `from/to` the hub has to recover: `to/from = exp(-span/tau)` must
   hold for the exponential, and the snapped 5 gives a τ of 1.42 s where the true GAIN 13 τ is 1.024 s.

**Fix.**

- `recordNoteEnvelope` now always records the continuous exponential end level
  (`max(1, round(start * exp(-span/tau)))`), for songs and effects alike. The comment explaining the
  snap was corrected: the post-program decay is a continuous GAIN function, not a program byte.
- `akao_projection.cpp` projects a `DriverExpressionDecay` as `sustainLevel = 1.0`,
  `decaySeconds = 0`, `sustainDecaySeconds = span * ln(1000) / ln(from/to)`: the S-DSP session
  engine's exponential sustain stage then plays exactly `from` at the note's start and `to` at its
  end. (The 8 ms key-off release stays as before; the recorded GAIN decay shapes the held note.)
- `decodeAram` sets `Sequence::driverExpressionDecaysExponential = true` for songs as well, so the
  Player/export path interpolates the endpoints geometrically rather than linearly (the sound-effect
  import already did this).

**Measured (spcplay oracle `spc_render`, Prologue track 6 solo, 100 ms RMS windows):**

| time window | spcplay (32 kHz) | app BEFORE (linear ADSR) | app AFTER (exponential) |
|---|---:|---:|---:|
| 0.0–0.2 s | 0.01832 | 0.01758 | 0.01653 |
| 0.8–1.0 s | 0.00887 | 0.01507 | 0.00829 |
| 1.6–1.8 s | 0.00334 | 0.01140 | 0.00380 |
| 2.0–2.2 s | 0.00198 | 0.00957 | 0.00258 |
| 2.8–3.0 s | 0.00012 | 0.00584 | 0.00117 |
| 3.6–3.8 s | 0.00002 | 0.00215 | 0.00053 |

The new exponential tracks the oracle through the body of the note; the residual very-low-level tail
is the project's pure-exponential `chip::snes::gainDecayToSilenceMs` law (τ·ln 1000), whereas the
S-DSP's `+1` term truncates the last ~-40 dB earlier. That is a property of the shared chip-law
approximation, named here rather than hidden; the linear-ADSR error the owner heard is gone (the 2 s
ratio fell from ~0.54 to 0.156, oracle ~0.11).

Other FF4 crash tracks were spot-checked with the oracle after the fix: Red Wings (track 7), Fight 1
(track 6), Fight 2 (track 7), Fabul (track 2), The Dreadful Fight (track 6), and Main Theme's
one-shot drums; none regressed, and the one-shot drums (kick/snare/hi-hat) already matched the oracle
because their samples end before the gate.

## 256.3 Verification

- New gate `snes_drum_envelopes` (21 checks):
  - SMW Star Road: all 5 direct-GAIN records are constant levels (64/127, 127/127, 48/127, …), with
    raw `driverGain`, no decay stage (also in the fallback fields, decay rate field 0), and the
    ADSR-mode records keep their raw ADSR pair. `$30 & $1F` = 16 must NOT become a decay.
  - FF4 Prologue: the crash decay records 75→2 over 190 ticks, recovers GAIN 13's τ within 5 %, the
    projected lane has `sustainLevel=1`, `decaySeconds=0`, the exact `-60 dB` sustain time, and no
    old linear decay lane exists at tick 0.
  - The app's own `buildSdspSession` render of Prologue track 6 solo: RMS 0.0–0.2 s = 0.01653,
    2.0–2.2 s = 0.00258, ratio 0.156 (< 0.30; the old linear ADSR is ~0.54, oracle ~0.11).
- Existing gates re-run green after relinking: `ninspc_convert_audit`, `ninspc_spc`,
  `ff4_spc_import` (3025 checks), `ff4_snapshot_bank` (200 checks), `ff4_oracle_compare`,
  `ff4_spc_export`, `ff4_import`, `snes_projection`, `source_byte_projection`, `suzuki_spc`.
  `project_roundtrip` has three pre-existing failures (its version-6 "unsupported" mutation and the
  v2 legacy bank chunk reader, both unrelated to this round — the current `kProjectVersion` is 6).

## 256.4 Files

`core/src/play/snes_auto_bank.cpp` (GAIN record decode for the N-SPC and Suzuki snapshot builders,
new shared helper), `core/include/akseq/play/akao_bank.h` (`hasDriverGain`),
`core/include/akseq/hub/articulation_envelope.h` (use `driverGain`/`hasDriverGain`),
`core/src/hub/akao_projection.cpp` (exponential decay lane),
`core/src/codec/snes/akao_snes_v1.cpp` (continuous GAIN end level, exponential Player flag),
`tests/snes_drum_envelopes.cpp` + `tests/CMakeLists.txt`, `tests/ninspc_convert_audit.cpp`
(audibility threshold), `docs/132-nsnes-input-output.md` (correction), this document,
`docs/README.md`.
