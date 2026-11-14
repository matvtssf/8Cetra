# 197 — The SNES hub pitch law: the stored-rate fold that detuned every SNES family (2026-11-14)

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
