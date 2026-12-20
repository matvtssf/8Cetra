# 168 — N64 MML/Audioseq import: phased implementation plan

> **2026-12-20 capability audit:** this is an earlier round's record. Statements about a driver having no output writer (FF8/FF9, FF4-6/SNES, N64, GC, IT, FFX, ...) describe that round, not today: 22 output writers are registered (19 writable, 3 read-only). The current state is `docs/247-effects-destination-capability-audit.md`.

Date: 2026-11-08. Status: **plan** — forward-looking; check `docs/STATE.md` before acting and the design of
record in [docs/167](167-n64-import-design.md) before implementing anything. This is deliverable C of the
N64 research round.

**Evidence tags:** **[C]** code read with `path:line` · **[M]** measured in this checkout · **[D]** decision /
recommendation · **[U]** unresolved · **[?]** format fact pending the research docs (docs/165/166/170).
Every new file list below is *proposed*; nothing here is implemented.

**The format-fact dependencies.** N0 (the format reference docs) is not this plan's work: docs/165 (SM64),
docs/166 (OoT/MM) and docs/170 (ROM extraction/census) are being written in parallel this round, with
docs/169 for the optional USF dev oracle. Every increment below that consumes a format fact names the doc
section it must cite, and **no increment starts before the fact it needs is written down** — the project's
own precedent is that docs/121 was committed before the NDS implementation so the code had one reference to
follow [C: docs/121 §7.3].

---

## 168.0 The answer in one page

| # | Increment | Product LOC | Test LOC | Rounds | Depends on | User-visible result |
|---|---|---:|---:|---:|---|---|
| **N0** | Format reference docs (docs/165, docs/166, docs/170; docs/169 separate) | 0 | 0 | (parallel research round) | — | the laws the code cites |
| **N1** | MML parser + canonical-model mapping + synthetic tests + `psfinfo --n64-tracks` | ~1,900 | ~700 | 1.5 | N0 (F1–F5, F7 — all landed) | a headless sequence census |
| **N2** | VADPCM decoder + two bank models + transcode + synthetic waves + `psfinfo --n64-bank` | ~2,450 | ~700 | 2 | N0 (F8–F13, F16 — all landed), N1 | a transcoded PS1 bank with pinned rows |
| **N3** | Full import + playback + hub adapter + `--n64-import`/`--n64-render` | ~800 | ~250 | 1.5 | N1, N2 | **the first audible N64 song** |
| **N4** | Extracted-set import path (`n64_set`, CLI/headless product route) | ~870 | ~300 | 1 | N1–N3 | `psfinfo --n64-import <dir>` on a user set |
| **N5** | ROM import: byte order + Yaz0/dmadata + two locator routes + the two registered drivers | ~890 | ~460 | 1.5–2 | N0 (F15 — landed), N4 | a `.z64/.v64/.n64` opens headlessly |
| **N6** | Catalogue/UI: registry rows, shell open route, locales, guards | ~300 | ~100 | 1–1.5 | N3–N5 | a song opens in the app |
| **N7** | SFX import (font lists + game sound-id inventories) + SFX tab rows | ~720 | ~420 | 1–1.25 | N4 (F14 — landed) | the second Song List tab |
| **Total** | **N1–N7** | **~7,930** | **~2,930** | **~10–11** | | |

Plus (separate estimates, §168.11): **OoT +1.5–2 rounds / +1,200–1,800 LOC**, **MM +0.5–1 round / +300–600
LOC**, **MusyX spike 1 round** (then 4–6 rounds if pursued), **output-to-N64: O1 0.5 round, O2 2–3 rounds,
O3 deferred**. So the *whole N64 MML family including OoT and MM* is **~12–13.5 rounds / ~9,000–11,500 new
LOC**, excluding MusyX and output.

**The best first increment is N1**, with these exact files:

```
core/include/akseq/codec/n64/mml_abi.h        (new)
core/include/akseq/codec/n64/mml_seq.h        (new)
core/src/codec/n64/mml_seq.cpp                (new)
core/include/akseq/codec/n64/n64_import.h     (new)
core/src/codec/n64/n64_import.cpp             (new)
tests/n64_import.cpp                          (new)
core/CMakeLists.txt                           (register the four codec files)
tests/CMakeLists.txt                          (register n64_import)
tools/psfinfo/main.cpp                        (--n64-tracks / --n64-import, sequence-only)
```

Why N1 and not the ROM locator or the bank: the parser is (a) **provable with zero fixtures** — a synthetic
stream assembled from the same ABI table the decoder reads; (b) **the cheapest falsifiable unit** — the
pinned tick/note/tempo multisets fail on one wrong width byte; (c) **the census producer** — its output is
the number docs/165/166 can be checked against, so it closes the research loop instead of waiting on it;
(d) **the input every later increment reads** — the bank builder needs its program-use list, the hub needs
its notes, the catalogue needs its track counts. The ROM locator (N5) is deliberately not first: it has the
least format-independent verification and no committed fixture.

---

## 168.1 Calibration: what the NDS round actually cost

Estimates below are calibrated on the most recent comparable family, measured in this checkout [M]:

| Measurement | Value | Evidence |
|---|---|---|
| NDS codec sources today | 5,318 LOC in 4 files (`nds_bank.cpp` 2,385, `nds_import.cpp` 1,247, `nds_seq.cpp` 862, `nds_sdat.cpp` 824) | [M] line counts, 2026-11-08 |
| NDS codec headers today | 1,098 LOC in 5 files (`nds_envelope.h` 310, `nds_bank.h` 262, `nds_import.h` 175, `nds_seq.h` 167, `nds_sdat.h` 184) | [M] |
| Main implementation commit | `c9dd499` — **7,109 insertions / 21 files** (incl. `tests/nds_import.cpp` 626, `tests/psf_2sf.cpp` 343, `tools/psfinfo` +133, catalogue/locales/CMake +~250) | [M] `git show --stat c9dd499` |
| Follow-up rounds | `991a2a0` ADSR-by-measured-time (+284 header, +~200 tests, 2026-10-21), `02ed895` (+15), `562d44f` (+~537, 2026-10-21), `9f0ca6b` exact-grid loop rewrite (+598/−192, 2026-10-24) | [M] `git show --stat` |
| Recorded rounds (implementation half) | **4** (2026-10-21 ×3, 2026-10-24) | [M] commit dates |
| Phase-A research doc | **2,569 lines** (docs/121), written before the code | [M] |
| Test gate today | `tests/nds_import.cpp` **1,287 LOC**, fixture-gated `SKIP_RETURN_CODE 3`, `AKSEQ_DS_DIR` | [C] `tests/CMakeLists.txt:2107-2119` |

**N64 deltas against that calibration**:

* **Bigger:** the ROM locator + byte-order container (§167.8) — the NDS had a ready PSF-family container and
  no ROM at all; the SFX path is a separate increment (the NDS round had none); the hub adapter is new work
  (the NDS round shipped no hub adapter [C: `core/include/akseq/hub/` has no `nds_*`]).
* **About the same:** one sequence decoder + one bank builder + one importer + one model mapping — the four
  files that were 5,318 LOC for the DS. VADPCM is a smaller decoder than the DS's IMA + two PSG synthesisers,
  but the soundfont/instrument/tuning structures are richer than SBNK.
* **Smaller:** no PSG synthesis, no container format to design (the set image is an envelope, not a
  compression format), no PSF parser work, and **no SourceDriver/bridge work at all** on the chosen route
  (§167.3.3) — the NDS round's neighbours that used source-byte models paid for bridges; this route does not.

One **round** is a focused work session of the size docs/ uses (the NDS implementation is the calibration:
~7,100 LOC + one 1,300-line gate in one round, then three follow-up rounds). LOC below are additions unless
noted; "changed" lines are counted in the increment that owns them.

---

## 168.2 The increment map and the critical path

**Decisions locked (Lead, 2026-11-08 — docs/167 §167.11.1 is the record):** Q1 the loader-built set bundle
inside `InputBytes::image`, with no `InputBytes` extension (the raw-ROM route keeps `InputKind::RomImage`);
Q3 the **canonical-model landing** (NDS route; lossy at the model boundary, every loss carried in the report
and the hub fidelity ledger, a future native path may add a source-byte anchor without changing the import
contract); Q4 the N64 registry group between PSX and PS2 with the system word `"N64"`; Q6 reverb sends
carried by default with the aux-bus character named as an approximation and **no** `driverSupportsReverb`
change; Q2 and Q5 accepted as recorded. The increments below are written to those decisions.

```
N0 (docs: F1–F16)  ──► N1 (parser)  ──► N2 (bank)  ──► N3 (playback+hub) ──► N4 (extracted set)
                          │                              │                     │
                          └──────────────┬───────────────┘                     ├──► N5 (ROM) ──► N6 (UI)
                                         └─────────────────────────────────────┴──► N7 (SFX)
```

* **N1 is the only entry point.** No bank work before the program-use list exists; no ROM work before the
  set image exists (N4).
* **N2 and N3 are the longest pole.** N3 is the first round whose acceptance is *audible* (a rendered WAV).
* **N5 is the risk increment** (±0.5 round) and is **off the critical path for the user story**: the
  extracted-set path (N4) already gives a user-visible, verifiable N64 import. N5 is additive on top.
* **N6 is the release gate**, not the proof: registry/UI rows without a working import are a promise, and
  docs/84 §5 says not to flip a row to `Current` before it plays.
* **N7 (SFX)** can land after N4 and in parallel with N5/N6 — it depends on the importer, not on the ROM.

---

## 168.3 N0 — the format reference docs (the hard prerequisite)

**Owner:** the parallel research workstreams (not this plan's code work). **Rounds:** the current research
round. **STATUS 2026-11-08: N0 is COMPLETE — all six docs/165-170 exist in the tree** (165 SM64, 166 OoT/MM,
167 this design, 168 this plan, 169 dev-only USF oracle, 170 extraction/census). docs/167 §167.1 now cites
each fact to a doc section; the only remaining `[?]` markers are the docs' own open items (MM has no local
ROM, SM64 seq 0's runtime-only entries, SM64's absolute pitch reference, OoT's decay-table and
note-frequency laws). The ABI tables N1 implements are docs/165 §6 (SM64) and docs/166 §5 (OoT/MM), and
docs/170's independent decoder counted **0 unknown opcodes over all 144 sequences** (35 SM64 + 109 OoT) with
0 count mismatches against docs/166 §5 — the completeness check for the tables.

| Deliverable | Contents the code needs | Consumer |
|---|---|---|
| `docs/165-n64-sm64-mml-format.md` | **landed**: SM64 ABI opcode reference (§5-§6), the `ALSeqFile` container + ROM offsets (§2), the `.ctl`/`.tbl` bank model (§10), VADPCM (§11), the tick/tempo law (§4.3/§9), tuning/pitch (§7.1), envelope/release law (§7.4), vibrato/portamento (§7.5-§7.6) | N1, N2, N5, N7 |
| `docs/166-n64-oot-mm-mml-format.md` | **landed**: the OoT/MM ABI tables + deltas (§5/§6), `AudioTable` (§3), soundfont/samplebank records + resolution order (§7), VADPCM + test vectors A-D (§8), execution/timing (§4) | N1, N2, N5, N7 |
| `docs/170-n64-rom-extraction-and-census.md` | **landed**: reproducible extraction routes (§2-§3), the opcode/bank census with 0 unknowns (§5-§6), bank/instrument/sample censuses (§7-§8), the SFX-vs-music classification + id inventories (§8.2/§9), independent cross-checks (§11) | N5, N7 |
| `docs/169-n64-usf-oracle.md` | **landed**: the recompiled USF player + headless state dumps, all under gitignored `scratch/`, never committed/never linked; dev-only oracle | (verification aid only) |

**Acceptance (the only check that matters for N0):** every constant the N1/N2 code uses has a `path:line`
citation to one of those docs in its header comment, and **a deliberate change to a doc's opcode table is
the only place an opcode value appears** — the `MmlOpRule` table (§167.2.2) is the code's single copy. A
grep for the opcode literal in `core/` returns only `mml_abi.h`.
**Break it:** if a value is hardcoded in `mml_seq.cpp` instead of the table, the review/grep fails and the
increment is refused — the plan treats an unsourced constant as a defect, not a shortcut.

---

## 168.4 N1 — the MML parser + canonical-model mapping + synthetic tests

**Dependencies:** ALL RESOLVED — N0 completed 2026-11-08. OoT/MM: docs/166 §1/§3.1 (stream bounds from the AudioTable), §4.1 (three contexts, `stack[4]`), §4.3 (`SEQTICKS_PER_BEAT = 48`, `tempo = bpm*48`, tick 1.25/BPM s), §4.6 (squared velocity, gate %), §5 (the SEQ/CHAN/LAYER command tables). SM64: docs/165 §5 (encoding rules), §6 (opcode reference), §4.1-§4.4 (four contexts, tick model, unguarded stack), §4.3/§9 (240 Hz, comparator 14360).
**Rounds:** 1.5. **LOC:** ~1,850 product + ~700 test.

### Files touched

| Path | New/modified | Contents |
|---|---|---|
| `core/include/akseq/codec/n64/mml_abi.h` | new (~280) | `MmlAbiId`, `MmlCommandKind`, `MmlOpRule`, `MmlAbi` (per-ABI timing constants, bank model, instrument-operand ranges), the SM64/OoT/MM rows as constexpr tables transcribed from docs/165 §6 and docs/166 §5; `mmlAbi()`, `candidateAbis()` |
| `core/include/akseq/codec/n64/mml_seq.h` | new (~200) | `MmlCommand`, `MmlLayer`, `MmlChannel`, `MmlTempo`, `MmlSequence`, `MmlDecodeOptions`, `MmlDecodeStats`, `decodeMmlSequence()` |
| `core/src/codec/n64/mml_seq.cpp` | new (~760) | the section-stack walker, delta/time law, call/loop expansion with depth bounds, totality/refusals |
| `core/include/akseq/codec/n64/n64_import.h` | new (~230) | the options/stats/result types (§167.2.7) and `importN64SequenceOnly()` |
| `core/src/codec/n64/n64_import.cpp` | new (~400 in N1) | `MmlSequence` → canonical `codec::akao::Sequence` mapping: notes/ties/rests, tempo `0xE8` period, volume/pan/bend/vibrato/reverb/priority commands, loop pairs, transpose bake; the report/stats |
| `tests/n64_import.cpp` | new (~700 in N1; grows in N2–N5) | synthetic fixtures assembled from the ABI table (§167.9.1) + the sequence-only assertions |
| `core/CMakeLists.txt` | modified (+6) | the two codec .cpp files, one comment each, after the NDS block at `:294-301` |
| `tests/CMakeLists.txt` | modified (+8) | `n64_import` register/link/flags/`add_test` (copy `:2114-2119`); the `AKSEQ_N64_DIR` define lands here but is unused until N4 |
| `tools/psfinfo/main.cpp` | modified (~120) | usage rows (`:1304-1318` region) + the route (copy the NDS block shape at `:5097-5162`): `--n64-tracks <file> [abi]` prints the command/note/tempo census; `--n64-import` sequence-only in N1 |

### Falsifiable acceptance

1. **`ctest --test-dir build-ui -R n64_import --output-on-failure` is green with no fixtures present**, and
   the test prints the pinned numbers it asserted (the "what this would catch" header discipline of
   `tests/nds_import.cpp:14-20`).
2. **The census is pinned**: the minimal fixture prints exactly
   `tracks=2 notes=6 tempo=120.0 endTick=192` (or whatever the fixture's hand-computed values are) and the
   per-track (tick, key, duration) multiset is compared element-wise. The tempo pin is against
   docs/166 §4.3's arithmetic (`tempo = bpm*48`, tick = `1.25/BPM` s), so a 120 BPM fixture must land on
   the same tick grid as the model's 48 PPQN with **zero drift** (the 1:1 claim). **Break it:** make the walker advance
   time on a note's gate instead of on the delay command → the multiset check fails with
   `FAIL n64_import: track 0 ticks: expected 0,24,48,96 got 0,48,96,144`, exit 1.
3. **The ABI probe refuses the wrong table**: decode the OoT fixture with the SM64 ABI id → the first
   command is not legal in the sequence section → `Result` error `UnsupportedValue` with the offset in the
   detail text; the CLI prints `error: N64 import: UnsupportedValue: command 0x?? at offset 0 is not legal
   in section 'sequence' (abi sm64)` and exits **1** (gate failure; usage errors are 2, missing fixtures 3
   [C: `tools/psfinfo/main.cpp:12`]).
4. **Depth bounds are refused, not hung**: the >4-deep call fixture reports `depthRefusals == 1`, the
   branch is dropped, the rest of the song imports, and the process finishes (the NDS "bounded generally,
   report, do not hang" rule [C: docs/121 §4.7 item 5]).
5. **Totality**: a stream with an unknown-but-width-known opcode imports with `unknownCommands == 1` and the
   report line names the offset; an unknown **width** stops that channel only. Also required: the
   **short-note fixture** (``short`` mode + `shortdvg`/`shortdv`/`shortvg` + the 16-entry velocity/gate
   tables) decodes — the OoT corpus is 100 % ``noshort`` [C: docs/166 §4.5], so this is the only test that
   exercises that path.
6. **A truncated stream is a refusal**: `length` shorter than the first section's needs returns
   `TooSmall`/`CorruptHeader`; the CLI exits 1 and prints the code name.
7. **The canonical-model invariants hold**: `sequence.driver == SourceDriver::Akao`; every note event has
   `duration >= 1` and `key >= 0`; every tempo point's `0xE8` operand equals `lround(BPM*214.998204)` (the
   NDS conversion law [C: `nds_import.cpp:460-462`]); the report lines are exactly the expected ordered set
   (the gap accounting for `priorityEvents`, velocity bake, etc.).

**What N1 does NOT claim:** no bank, no sound, no UI. Its `--n64-import` prints a census with
`bank: EMPTY (sequence-only)` — the NDS hunk's `hasBank` flag convention [C: `nds_import.h:142`].

---

## 168.5 N2 — VADPCM decode + soundfont/bank transcode + synthetic waves

**Dependencies:** N0 F8–F13 (soundfont layout, codecs, VADPCM, loop, envelope, tuning), N1 (program uses).
**Rounds:** 2. **LOC:** ~2,150 product + ~650 test.

### Files touched

| Path | New/modified | Contents |
|---|---|---|
| `core/include/akseq/codec/n64/vadpcm.h` | new (~110) | `VadpcmBook`, `VadpcmLoop`, `VadpcmFormat`, `decodeVadpcm()`, options/result |
| `core/src/codec/n64/vadpcm.cpp` | new (~330) | 4-bit frame decode + the 2-bit variant, predictor state at the loop, bounds/refusals |
| `core/include/akseq/codec/n64/n64_bank.h` | new (~240) | `SoundfontSample`, `TunedSample`, `SoundfontInstrument`, `SoundfontDrum`, `Soundfont`, `N64ProgramUse`, `N64TranscodedSample`, `N64BankBuild`, `N64BankOptions`, `buildN64Bank()` |
| `core/src/codec/n64/n64_bank.cpp` | new (~1,550) | **two bank models**: the Zelda64 soundfont parser (counts/ids from the AudioTable descriptor [C: docs/166 §3.2/§7.2]) AND the SM64 `.ctl` parser (`ALSeqFile` of 38 bank records with 16-byte headers + offset tables, `sampleAddr` into `.tbl` [C: docs/165 §0 facts 11-12, §10]); use resolution (key zones/drums/SFX list/synthetic waves per the per-ABI instrument-operand ranges), VADPCM→PCM16→`resamplePcm`→`encodeSpuAdpcm`, exact-grid loops, tuning fold (§167.5.4), key-split/drum program bake, **synthetic-wave synthesis** (9 forms OoT / 4 SM64), ARAM fit policy, diagnostics |
| `core/include/akseq/codec/n64/n64_envelope.h` | new (~200) | `MeasuredEnvelope`, `measureN64Envelope()`, `choosePsxEnvelope()` (§167.2.6) |
| `tests/n64_bank.cpp` | new (~700) | **docs/166 §8.6 vectors A-D** as the analytic cases, differential reference decoder, malformed-book refusals, bank-row pins, loop grid assertions, SNR floor, synthetic-wave determinism |
| `tests/n64_import.cpp` | modified (+~150) | the synthetic one-sample bank path through the importer |
| `core/CMakeLists.txt` | modified (+4) | `vadpcm.cpp`, `n64_bank.cpp` |
| `tests/CMakeLists.txt` | modified (+8) | `n64_bank` registration (fixture-free; no SKIP needed) |
| `tools/psfinfo/main.cpp` | modified (+80) | `--n64-bank <set-dir|file>` prints the bank census (rows, source/encoded bytes, SNR, loop cents, fit) |

### Falsifiable acceptance

1. **The analytic frame test**: a hand-computed `order=1, npredictors=1` book + frame decodes to an exact
   `int16` vector (all 16 samples). **Break it:** shift the scale exponent by one (`1<<(header>>4)` →
   `1<<((header>>4)-1)`) → the exact vector differs and the test prints
   `FAIL n64_bank: vadpcm analytic frame: sample 0 expected 1234 got 617`, exit 1.
2. **The differential test**: the production decoder and the in-test literal reference decoder agree
   **bit-for-bit** on 10,000 seeded random frames across random valid books. **Break it:** ignore the
   predictor page (`header & 0xF` fixed to 0) → the two decoders disagree from the first multi-page book;
   the failure names the frame index and the first differing sample. **Corroboration:** docs/170 §4.4/§11
   already matched **135/135 real loop-state decode cases** between two independent implementations, so the
   loop-state path has measured evidence beyond the synthetic vectors.
3. **The malformed refusals**: a book whose coefficient count is not `8*order*npredictors`, a frame
   truncated mid-payload, a loop start past the sample end, and an unknown codec each return a named
   `Result` error (`CorruptHeader`/`UnsupportedValue`/`TooSmall`) — the test asserts the **code and the
   detail substring**, never "it failed".
4. **The transcoded bank's numbers are recomputed independently**: the test sums the encoded bytes from
   `N64TranscodedSample::encodedBytes` and asserts it equals `N64BankBuild::encodedSampleBytes`, and the
   same for the articulation count vs `bank.articulations.size()`. **Break it:** drop one row from
   `encodedSampleBytes` → the equality fails with the two figures printed.
5. **The loop is on the PSX grid**: for the looped fixture, `bank.articulations[n].spuLoop` is a multiple of
   16 bytes (a 28-sample block), the encoded sample end is a block boundary, and the decoded wrap step is
   bounded by the body's own median step (the loop_alignment law [C: `loop_alignment.h:15-19`]). **Break
   it:** force the naive snap (encode at 44.1 kHz without the solver) → the loop cents/pitch residual
   assertion exceeds its pinned bound and prints the residual.
6. **The ARAM budget is enforced and reported**: a fixture whose encoded size exceeds
   `aramBudget - spuBase` yields `fitsAram == false`, a report line naming the song and both numbers, and
   the builder still returns a bank (no truncation, no silent drop). **Break it:** remove the check →
   `fitsAram` is true on the over-budget fixture and the test's expected report line is missing.
7. **The envelope residual bound**: for each scripted envelope class the chosen PSX fields' measured
   segment times (`play::measurePsxEnvelope`) are within the pinned residual of the script's measured
   times, and a script slower than the PSX's ceiling sets `saturated` and produces the report line. **Break
   it:** convert by rate-code position instead of measured time → the residual bound fails on the
   slow-release fixture (the NDS "release cuts sharp" defect [C: docs/121 §8.4 D12]).

---

## 168.6 N3 — the full import, playback, and the hub adapter

**Dependencies:** N1 (model), N2 (bank). **Rounds:** 1.5. **LOC:** ~800 product + ~250 test.

### Files touched

| Path | New/modified | Contents |
|---|---|---|
| `core/src/codec/n64/n64_import.cpp` | modified (+~420) | complete `importN64Set`/`importN64SequenceOnly` path: program changes per resolved (program, key), velocity bake, reverb sends, drum/percussion tracks, report tally, `versionText`/`bankLabel`/`instrumentModel` fill |
| `core/include/akseq/codec/n64/n64_import.h` | modified (+~20) | final option surface (layer policy, bank options) |
| `core/include/akseq/hub/n64_projection.h` | new (~90) | `N64ProjectionOptions`/`N64ProjectionResult`, `projectN64Sequence()` (§167.3.5) |
| `core/src/hub/n64_projection.cpp` | new (~270) | wraps `projectPsxSequence` and appends the N64 gap/report lines |
| `core/src/hub/project_hub.cpp` | modified (+18) | the HUB0 dispatch branch before the `else` at `:86` |
| `tests/n64_import.cpp` | modified (+~150) | end-to-end synthetic import (sequence + one-sample bank), note/program/bank counts, report-line set |
| `tests/n64_hub.cpp` | new (~100) | projection: schema round-trip, note/track counts equal the model, tempo point equals the tempo command, **every gap report line present**, `planHubScore`+`auditFidelityLedger` complete for `ff9` and an unknown target |
| `tests/CMakeLists.txt` | modified (+8) | `n64_hub` registration |
| `tools/psfinfo/main.cpp` | modified (+60) | `--n64-import` complete (census + `bank:` line), `--n64-render <file> out.wav [seconds]` through the real `play::Player` |
| `core/CMakeLists.txt` | modified (+2) | `hub/n64_projection.cpp` |

### Falsifiable acceptance

1. **The audible check** (the NDS §8.3 shape [C: docs/121 §8.3]): `psfinfo --n64-render <synthetic-set>
   out.wav 3` exits **0**, prints `render: <seconds> s, peak <dbfs> dBFS, RMS <dbfs> dBFS` with a
   **non-silent** peak/RMS floor, and the WAV header/rate are asserted by the test. **Break it:** drop the
   bank (empty articulations) → the render is silent; the peak floor fails with
   `FAIL n64_render: peak -inf dBFS (expected > -40)` and the test exits 1.
2. **The census matches N1/N2**: the end-to-end fixture's printed counts (tracks, notes, programs, samples,
   encoded bytes, dry/reverb send count, priority events, velocity-baked notes) equal the pinned values in
   `tests/n64_import.cpp`; any drift fails with the two numbers printed.
3. **The gap accounting is complete**: the report-line set is compared as an **ordered exact list**. **Break
   it:** delete the priority gap line → the set comparison fails naming the missing line, exit 1. (This is
   the check that keeps G2/G3/G4/G5 from silently disappearing.)
4. **The hub round trip**: `projectN64Sequence` → `hubScoreToJson` → `hubScoreFromJson` equals the original;
   note/track counts equal the model's; the tempo point equals the sequence's own tempo; and
   `planHubScore`+`auditFidelityLedger` report `complete == true` for `ff9` and for a target that does not
   exist. **Break it:** drop the velocity projection → the audit reports a `missing` entry and the test
   fails with its name.
5. **HUB0 regeneration**: a synthetic project (canonical model + transcoded bank + N64 source id) regenerates
   a HUB0 JSON whose `provenance.sourceDriver`/`nativeAnchor` are the N64 values; after an edit the anchor
   staleness rule flips (`canExportNativeByteExact() == false`). **Break it:** point the dispatch at the
   PSX branch → the provenance id is wrong and the check fails by name.
6. **No Player reverb gate regression**: an N64 song played under an NDS/IT target is dry (the existing
   target-side gate), and the N64 source id is **not** in `driverSupportsReverb`'s list — a test asserts the
   list/behaviour (§167.0 item 9). 

---

## 168.7 N4 — the extracted-set import path (CLI/headless product route)

**Dependencies:** N1–N3. **Rounds:** 1. **LOC:** ~870 product + ~300 test.
**Decision applied (Q1, Lead 2026-11-08):** the extracted-set route is the loader-built bundle inside
`InputBytes::image`; `n64_set` documents the bundle layout and the raw-ROM route keeps
`InputKind::RomImage`. **No `InputBytes` extension is made** — extending it was considered and deferred
past this family (the bundle gives one input type for both providers).

### Files touched

| Path | New/modified | Contents |
|---|---|---|
| `core/include/akseq/codec/n64/n64_set.h` | new (~140) | `N64BlobKind`, `N64SetBlob`, `N64SetImage`, `buildSetFromExtractedFiles()`, `parseSetImage()` |
| `core/src/codec/n64/n64_set.cpp` | new (~430) | the set-image envelope (build/validate/refuse), extracted-file packing (role table + layout rules from docs/165/166), a `.8CT`-anchor-compatible serialisation |
| `core/include/akseq/codec/n64/n64_import.h` / `.cpp` | modified (+~120) | `importN64Set` wired (N3's sequence-only path is now the fallback); the set's abi hint and provenance |
| `core/src/driver/builtin_inputs.cpp` | modified (+~90) | the `SetImage` input driver (canRead = envelope validation; read = `importN64Set`) — registered but **not yet routed** by the shell |
| `core/include/akseq/driver/driver.h` | modified (+8) | `InputKind::SetImage = 4` + its doc comment |
| `tests/n64_import.cpp` | modified (+~200) | a synthetic **set** fixture (sequence + soundfont + one-sample bank assembled in-test), the set envelope's refusal tests, the exit-3 real-set section |
| `tests/n64_set.cpp` | new (~100) | set-image envelope round trip, bad magic/version/overlap/truncation refusals |
| `tests/CMakeLists.txt` | modified (+10) | `n64_set` registration + `AKSEQ_N64_DIR` define on `n64_import` |
| `tools/psfinfo/main.cpp` | modified (+~120) | `--n64-import <dir|file>` (the product route: build/locate a set, import the song, print the full census), `--n64-instruments` (the instrument-pane rows), `--n64-render` on a set |
| `.gitignore` | modified (+6) | `*.z64`, `*.v64`, `*.n64`, `Mario64N64/`, `Zelda64N64/` (in the same commit as the first N64 file) |

### Falsifiable acceptance

1. **The set route equals the direct path**: `psfinfo --n64-import <synthetic-set-dir>` and the in-test
   `importN64Set(parseSetImage(bytes))` produce identical track/note/program/sample counts (the adapter-
   equivalence rule [C: docs/84 §6 item 3]). **Break it:** drop a blob in the extracted loader → the counts
   differ and the equality check prints both.
2. **The exit-3 gate**: without `AKSEQ_N64_DIR`, `ctest --test-dir build-ui -R '^n64_import$'` reports
   **SKIP** (`Passed 0.0 s (Skipped)`), never a pass; with it present, the real-set section imports every
   file or names each failure. **Break it:** make the test return 0 on missing fixtures → the fixtureless
   run reports PASS and the CTest SKIP expectation fails (the `SKIP_RETURN_CODE 3` contract
   [C: `tests/CMakeLists.txt:2119`]).
3. **The set envelope refusals**: bad magic, an unknown version, an overlapping blob table, a blob past the
   end and a missing sequence blob each return a named error; the CLI exits **1** with the code name and
   the detail (usage errors stay **2**).
4. **A `.8CT` round trip keeps the anchor**: save a synthetic N64 project, reopen it, and
   `canExportNativeByteExact()` is true and the `NIMG` bytes are sha-256-identical to the set image handed
   in. **Break it:** store the sequence blob instead of the set image → the digest check fails (and the
   anchor export in §168.13/O1 could not work).

---

## 168.8 N5 — ROM import: byte order, locator, and the two registered drivers

**Dependencies:** N0 F15 (byte order + audio tables, docs/170), N4 (set image). **Rounds:** 1.5–2 (the risk
increment). **LOC:** ~800 product + ~420 test.

**Decision applied (Q1, Lead 2026-11-08):** the raw-ROM route keeps `InputKind::RomImage`; the locator
builds the same set bundle N4 defines, so **this increment adds no `InputBytes` change either** — the one
point where the extension would have been needed is answered by "the set image is the input".

### Files touched

| Path | New/modified | Contents |
|---|---|---|
| `core/include/akseq/codec/n64/n64_rom.h` | new (~150) | `N64RomOrder`, `N64RomProbe`, `N64LocateOptions`, `probeN64Rom()`, `normaliseN64Rom()`, `locateN64Set()` |
| `core/src/codec/n64/n64_rom.cpp` | new (~720) | the byte-order table probe (docs/166 §2.1's measured magics), the new-buffer normalisation, **two locator routes**: Zelda64 `dmadata` (docs/166 §2.2) + **Yaz0** + descriptor-table symbol walk (docs/166 §2.4), and SM64's three `ALSeqFile` blobs at measured ROM offsets + `gBankSetsData` (docs/165 §0 facts 1-2, §2/§10.7); a per-version offset table; candidate validation by decode; refusal messages |
| `core/src/driver/builtin_inputs.cpp` | modified (+~120) | the `RomImage` driver (`canRead` = magic + two plausibility fields; `read` = probe → normalise → locate → `importN64Set`), plus the final `kInputs` row order |
| `tests/n64_rom.cpp` | new (~460) | synthetic `.z64`/`.v64`/`.n64` byte-order fixtures (built in-test from one logical image), a synthetic Yaz0 stream checked against docs/166 §2.2's algorithm, a synthetic `dmadata` + AudioTable ROM carrying a synthetic set, **a synthetic `ALSeqFile` SM64-shaped ROM** (magic 1/2/3 headers + gMusicData + gBankSetsData), every refusal, the exit-3 real-ROM section |
| `tests/n64_import.cpp` | modified (+~80) | the "ROM-located set imports identically to the extracted set" equivalence |
| `tests/CMakeLists.txt` | modified (+10) | `n64_rom` registration |
| `.gitignore` | (already in N4) | — |
| `docs/driver-status.md`, `docs/README.md`, `docs/STATE.md` | modified | the driver-status entry when it becomes usable; the index rows (the Lead owns 167/168) |

### Falsifiable acceptance

1. **All three byte orders normalise to identical bytes**: the test builds one logical image, writes it in
   all three dump orders, normalises each, and asserts **byte equality** of the three normalised buffers and
   the same probe result (game code/clock/entry). **Break it:** swap the `.v64` and `.n64` arms → two of the
   three normalised buffers differ and the failure prints the first differing offset.
2. **The locator is validated, not trusted**: on a synthetic ROM whose table names a span that does not
   decode, the locator **refuses** with `CorruptHeader`/`NoSequence` and the detail naming the candidate
   offset — it never returns a half set. **Break it:** skip the decode validation → the refusal test's
   expected error code is not returned and the test fails on "expected refusal, got a set".
3. **ROM and extracted paths agree**: `psfinfo --n64-import <synthetic.z64>` and
   `psfinfo --n64-import <the same set extracted>` print the same track/note/program/sample counts.
4. **The real-ROM gate**: without a user ROM the test SKIPs (exit 3); with one, every located song imports
   or is named. The test never launches an emulator and never writes extracted files into the repo
   (AGENTS §7/§12).
5. **`canRead` stays cheap**: a unit check times/asserts that the ROM predicate reads only the header bytes
   (the predicate is called for every open; a 64 MB scan would be a contract violation [C: docs/84 §2]).

---

## 168.9 N6 — catalogue/UI: registry rows, shell open route, locales, guards

**Dependencies:** N3–N5 (the import must play before the row says `Current`). **Rounds:** 1–1.5.
**LOC:** ~300 product + ~100 test (changed lines dominate in the shared files).

**Decisions applied:** **Q4** (Lead 2026-11-08) — the group sits between PSX and PS2 by the docs/164
hardware-first-release law, with the system word `"N64"` and the compile-enforced static asserts
(`allSystemsAreNamed`, `systemGroupsAreContiguous`, `preferredTargetsAreKnown`, `budgetsAreSane`) plus the
pinned `tests/driver_registry.cpp` arrays moving with it. **Q6** — the reverb default carries the send; the
`driverSupportsReverb` list is **not** touched (it is target-keyed: `ui/playback.cpp:2469`,
`ui/shell.cpp:12799`).

### Files touched

| Path | New/modified | Contents |
|---|---|---|
| `core/include/akseq/config/driver.h` | modified (~90) | `AkaoVersion::N64Mml = 45`; `akaoVersionFamily` case; four `kDrivers` rows (sm64/oot/mm/generic) in the N64 group between PSX and PS2; `driverSystemName` `"N64"`; the two version-name functions; `kSourceOutputTargets` rows → `ff9` |
| `core/src/config/instrument_standard.cpp` | modified (~45) | the `kN64` profile (the `kCtDs` template at `:347-369`), added to `kProfiles[]` at `:489-494` |
| `core/src/edit/tempo_range.cpp` | modified (~6) | `N64Mml` in the model-period group (`:47-60`) |
| `locales/en.txt`, `locales/ja.txt` | modified (~10) | `driver.title.n64*`, `io.filter.n64Rom`, `status.n64.*` |
| `tests/driver_registry.cpp` | modified (~60) | the pinned id-order/system arrays + the version/name/budget/status checks for the four rows |
| `ui/shell.cpp` | modified (~150) | the file-card filter row (`:6934-6953`), the extension branch before the `else` at `:7024`, the new `openN64Rom()` (the `openNesRom` shape at `:18008-18062`), the Song Info import note |
| `ui/shell.h` | modified (~10) | `openN64Rom` declaration + the N64 probe/set state |
| `ui/io_dialogs.h` | modified (~3) | the dispatch doc-comment at `:310-319` |
| `ui/shell.cpp` string table region (`:11481-11639`) | modified (~4) | the new keys in the `--ui-strings` gate list |
| `docs/driver-status.md` | modified (~6) | one entry per supported title once `Current` |
| `--selftest-n64` (in `ui/shell.cpp`'s selftest block) | modified (~80) | the headless open check: opens the synthetic fixture, asserts the song list/track counts and that no modal blocked; prints per-song counts |

### Falsifiable acceptance

1. **Zero-warning build and the whole suite**: `cmake --build build-ui` has **no warnings** (the project
   bar), and `ctest --test-dir build-ui` is green including every `gate_` test, plus `--selftest-*` all exit
   0 and `--ui-strings` resolves in en and ja [C: AGENTS §7]. **Break it:** remove one `driver.title.n64`
   locale key → `--ui-strings` fails naming the key; remove the `driverSystemName` case → the build fails
   on the `allSystemsAreNamed` static assert (`core/include/akseq/config/driver.h:1124-1126`).
2. **The pinned catalogue arrays**: `ctest -R driver_registry` fails if the N64 group position, ids, system
   word or version name is wrong — the test is the second half of the compile-forced proof. **Break it:**
   move a row into the PSX group → the group-contiguity static assert fails the build (not the test), i.e.
   the wrong answer cannot compile.
3. **The open path is real**: `--selftest-n64` opens the synthetic N64 fixture, the Song List shows the
   music rows (and SFX rows once N7), a track is drawn, the Song Info shows `N64 MML` and the N64 driver,
   and the ARAM pane says PSX with the 512 KiB budget (the "numbers must be the thing doing the playing"
   rule [C: `config/driver.h:653-662`]). A **screenshot is looked at**, not merely captured [C: AGENTS §6].
4. **Status honesty**: the row is `Current` only in the commit that lands the working path; the selftest
   refusing to run without the fixture is fine (it SKIPs), but the row must not be `Current` before that
   commit (docs/84 §5).
5. **No `driverSupportsReverb` change**: a diff check asserts the list at `driver.h:283-285` is untouched by
   this increment (§167.0 item 9).

---

## 168.10 N7 — SFX import (explicit increment)

**Dependencies:** N4 (the set image + importer); N0 F14 is **resolved** — docs/170 §8.2/§9 give both games' SFX inventories and the music/SFX classification, docs/166 §7.2/§3.5 the font SFX lists, docs/165 §3.2/§12 SM64's soundref tables. **Rounds:** 1–1.25. **LOC:** ~720 product + ~420 test. **Can run in parallel with N5/N6.**

### Files touched

| Path | New/modified | Contents |
|---|---|---|
| `core/include/akseq/codec/n64/n64_sfx.h` | new (~150) | `N64SfxEntry` (kind: font-SFX-list / game-sound-id / unenumerable), `listN64SoundEffects()` (returns `collection::SongCatalog` rows), `decodeN64SoundEffect()` (returns `N64Import`) |
| `core/src/codec/n64/n64_sfx.cpp` | new (~490) | the three shapes: (a) font SFX lists (SoundEffect = TunedSample), (b) **game sound-id inventories** — OoT 1,263 `NA_SE_*` ids via the four handwritten SFX sequences + seq 0's seven dyntables, SM64 483 `SOUND_*` ids via sequence 0's eight soundref tables / 624 script entries [C: docs/170 §8.2/§9; docs/165 §3.2/§12], (c) the non-enumerable engine-message refusal; the synthetic one-document decode for a row |
| `core/src/codec/n64/n64_import.cpp` | modified (+~40) | the SFX entry point reuses the importer (no second model path) |
| `ui/shell.cpp` | modified (~80) | the N64 SFX rows in the two-tab catalogue (the NES/SNES shape around `:12400-12485`) + the open path |
| `ui/shell.h` | modified (+8) | the SFX count accessor (the `listNesSoundEffects` precedent at `:937`) |
| `locales/en.txt`, `ja.txt` | modified (+4) | the unenumerable-SFX sentence and the family label |
| `tests/n64_sfx.cpp` | new (~420) | synthetic SFX fixtures: font-list entry → document (gate/articulation count pinned); a game-sound-id row decoded through a synthetic dispatch table; unenumerable ABI offers zero rows; the music-tab invariance check; the catalogue's row-count logic against the census numbers [C: docs/170 §9] |
| `tests/CMakeLists.txt` | modified (+8) | `n64_sfx` registration (+ SKIP_RETURN_CODE 3 for its real-set section) |

### Falsifiable acceptance

1. **Each offered row decodes**: every `CatalogSong{kind=SoundEffect}` from a synthetic set decodes to a
   non-empty sequence with one articulation, a gate ≥ 1 tick and a program change; the counts are pinned.
   **Break it:** return the music sequence for an SFX row → the pinned articulation/track counts differ and
   the test prints both.
2. **An unenumerable ABI fabricates nothing**: the test asserts `soundEffects.empty()` and exactly one
   explanatory report line. **Break it:** synthesize a "Sound Effect 01" row → the emptiness assertion fails
   (the docs/124 D3 rule that an effect decodes to a real document, not a placeholder).
3. **The music tab is unchanged**: the catalogue's `music` vector from the same source has the same rows as
   before the SFX increment (the music-list invariance check docs/124 asks for).
4. **The open path treats it like a song**: `--selftest-n64` opens an SFX row and the same panels populate
   (the "treated the same way as a music sequence" requirement [C: docs/124 §124.0]).

---

## 168.11 Separate estimates: OoT, MM, MusyX, output-to-N64

### 168.11.1 OoT (the second ABI, after the SM64 path lands)

| Item | Estimate |
|---|---|
| Files | `mml_abi.h` + the full OoT opcode table as data (**docs/166 §5 already tabulates every command and width** — this is transcription, ~120 LOC); `n64_rom.cpp` + the `dmadata`/Yaz0/`AudioTable` walk (**docs/166 §2 is the measured recipe**, ~200); `n64_bank.cpp` + the AudioTable/soundfont/samplebank/sequence-font reader (docs/166 §3/§7, ~250); `tests/n64_oot_*` (~350); docs |
| LOC | **+1,200–1,800** |
| Rounds | **+1.5–2** (the first ABI table was the expensive one; the second is data + the ROM table walker + fixtures) |
| Acceptance | a real OoT ROM locates its sequence/soundfont/samplebank tables and imports songs; the **OoT table counts are already measured in docs/166 §3.5** (110 sequence entries / 38 soundfonts / 7 sample banks, segment sizes tiling exactly), so the locator can be checked against those numbers without docs/170; the same N1/N2 checks run on the extracted set; the local fixture is `.v64` and must normalise |
| Risk | **reduced by docs/166 §2** (dmadata + Yaz0 + per-version symbol addresses are all documented and measured for OoT ntsc-1.1); the residual risk is other versions/titles, which docs/170's census covers. The Yaz0 decompressor is already in N5's file list, not deferred |

### 168.11.2 MM (the third ABI)

| Item | Estimate |
|---|---|
| Files | `mml_abi.h` MM row (~60-120 data); a small `n64_rom.cpp` delta (MM's table variant); `tests/n64_mm_*` (~150) |
| LOC | **+300–600** |
| Rounds | **+0.5–1** (it is mostly the OoT row with deltas; the deltas are docs/166's job) |
| Acceptance | the same import census as OoT on an MM set; a deliberate delta mutation (e.g. use the OoT table) is refused by the ABI probe, not silently decoded |
| Risk | MM's ABI may share OoT's table entirely, collapsing this to ~0.5 round; docs/166 decides |

### 168.11.3 MusyX (Factor 5) — a decision-gate spike, not a family

MusyX is a different sound system (its own song macro language and project/sound-bank container), not an
MML variant. It shares at most the **sample-transcode half** (VADPCM→PCM16→PSX ADPCM, N2's helpers) — not the
sequence language, not the soundfont, not the sequence semantics.

| Item | Estimate |
|---|---|
| Spike (1 round) | detection + inventory probe in `scratch/` (no product code, or a tiny `psfinfo --musyx-probe`), a doc entry naming the container/song/bank layouts and what transfers | 
| LOC | ~250-400 lines of doc + ≤300 scratch LOC |
| Acceptance | the probe identifies MusyX data in at least one user-supplied title and prints song/sample counts the doc cites; the doc says plainly whether N1/N2 transfer |
| If pursued | its own sequence + bank decode (~4-6 rounds, ~3,500-5,500 LOC) over the same transcode/playback/catalogue halves |
| [D] recommendation | spike only after N4 ships, and only if the owner names a MusyX game; never scope it into the MML round |

### 168.11.4 Output to N64 (writing `.m64`/`.aseq`, and ROM injection)

**Byte-exact re-encode from the model is NOT claimed anywhere in this plan.** The reasons are format
properties (docs/167 §167.10): the stream has no length field, branches/tables are relative offsets, the
language is stateful and can self-modify, and the bank is rebuilt rather than patched. No increment below
promises byte identity for an edited document.

**A source-bytes passthrough anchor IS feasible and is the recommended first export increment**, under
four conditions: (a) the document retains the set image as its native anchor (`.8CT` v1 `NIMG` already
stores a native image [C: docs/155 §155.2]); (b) the export is same-family — it writes the sequence blob
as a file, not a ROM patch; (c) the document is unedited at the hub level, so
`HubDocumentState::canExportNativeByteExact()` is true [C: `core/include/akseq/hub/editor.h:84-91`];
(d) the exporter verifies the anchor (sha-256 over the blob) and writes the original bytes. That is O1
below, and it needs no writer.
**Q3 consequence (Lead, 2026-11-08):** because the import lands in the canonical model, a future **native**
N64 path (O2 and beyond) can attach its source-byte anchor **without changing the import contract** — the
anchor is the retained set image, not the event stream, so editors keep working through the canonical model
while the native writer re-reads the anchor when it exists.

| Increment | Files | LOC | Rounds | Acceptance |
|---|---|---|---:|---|
| **O1 — anchor pass-through export** (recommended first; §167.10) | a same-family export route + the anchor identity check (~200) | ~200 | 0.5 | an unedited N64 document exports bytes **sha-256-identical** to the source sequence blob; after a hub edit the export is refused/marked stale (`HubDocumentState`); no writer needed |
| **O2 — standalone sequence writer** for edited documents | `codec/n64/n64_seq_write.{h,cpp}` (~650-950) + a write→re-import model-comparison test (~300) | ~1,200 | 2.5 (1,150-1,400 with tests: 2-3) | write → re-import → compare the **model** (tracks, notes, tempo, program map, loops); every construct the writer cannot express is counted by class; byte identity is **not** claimed |
| **O3 — ROM injection** | the locator (N5) + a sequence-table/size rewriter + a structural validator (~400-700) | ~600 | deferred | the injected ROM's non-target bytes are unchanged and the target sequence re-decodes identically; **audio/emulator verification is out of scope** (AGENTS §7), so this waits for a real oracle |

---

## 168.12 Risks and open questions

| # | Risk | Why it matters | Mitigation / trigger |
|---|---|---|---|
| R1 | ~~The format docs are in flight~~ — **all six docs/165-170 landed 2026-11-08** (N0 complete) | every law N1/N2/N5 consume now has a doc section; the remaining `[?]` are the docs' own open items (MM has no local ROM, SM64 seq 0 runtime-only entries, SM64 absolute pitch reference, OoT decay-table/note-frequency laws) | the `MmlOpRule` table is the single place a value appears; each increment's check cites the doc section; docs/167 §167.1 records exactly what is still `[?]` |
| R2 | ~~The tick grid is not 1:1~~ — **resolved by docs/166 §4.3**: `SEQTICKS_PER_BEAT = 48`, the model is PPQN 48, tick = `1.25/BPM` s | the residual risk is a wrong tempo conversion to the model's `0xE8` period, not a wrong grid | N1 pins the tempo arithmetic (`tempo = bpm*48`, period = `round(BPM*214.998204)`) and a 120 BPM fixture; a mismatch is a failed number, not a slow song |
| R3 | **VADPCM decode is new DSP** | a wrong predictor/scale produces plausible noise no structural test flags | docs/166 §8.6's vectors A-D + the independent in-test reference decoder (differential, bit-exact) + a snrDb floor through the real PSX encoder (§167.2.4/§168.5); the docs/169 USF oracle can cross-check a real sample's decode (dev-only) |
| R4 | **The ROM locator has no magic** and is the least falsifiable component | false positives (a wrong span that happens to decode) / false negatives on unseen titles | N5 ranks last and is additive; the extracted path (N4) is the product proof; every located span is validated by decoding; the refusals are named. docs/170's census is the calibration |
| R5 | **ARAM budget** — an N64 bank's real size is unknown | a bank that does not fit is silent truncation, the worst outcome | `N64BankOptions::fitAram` from day one, over-budget songs reported by name, the downshift lever tested on a synthetic over-budget fixture (§167.5.7) |
| R6 | **Layer flattening can exceed the target track budget** | a 16-channel song with layers may exceed 24 voices/32 tracks | the layer policy reports the mapping and the overflow; `FirstLayerOnly` is the documented fallback; Q2 asks the Lead for the catalogue figures |
| R7 | **No audio oracle** (no N64 emulator may be launched) | the sound's fidelity cannot be machine-proven | the report carries every approximation (P/G lines); `--n64-render` proves non-silence and structure; the user's ears are the audio gate (the NDS R3 analogue) |
| R8 | **The catalogue/UI bookkeeping is small but wide** (one `AkaoVersion` value touches two exhaustive switches, four static asserts, pinned test arrays, locales) | a partial edit is a build error (good) or a wrong label (bad) | N6 is one commit; the static asserts and `tests/driver_registry.cpp` are the proof; nothing else in the plan depends on the row's status |
| R9 | **Shared-tree coordination** (docs/ and `core/CMakeLists.txt` are touched by parallel agents) | a parallel edit can conflict | the plan's write scopes are narrow, CMake edits are one block per family, and the Lead owns the doc index/STATE/commits (AGENTS §11) |
| R10 | **The set-image contract (Q1 — DECIDED)** | the set bundle lives inside `InputBytes::image` and the raw-ROM route keeps `RomImage`; no `InputBytes` extension is needed by this plan | docs/167 §167.2.8/§167.11.1 record the decision; N4 validates it by comparing the bundle route with the direct call, and N5 is the point where an extension would have been needed (it is not) |
| R11 | **SFX may be non-enumerable** for an ABI (F14) | a tab with fabricated rows is a defect | N7's acceptance: zero rows + one explanatory line is a **pass**; a placeholder row is a failure |
| R12 | **Fixture legality** | ROMs cannot be committed; a `git add -A` incident is one mistake away | `.gitignore` ROM rules land in N4's commit; the tests SKIP; the user's dirs are read-only (AGENTS §9/§12) |
| R13 | **A regression in the shared Player or catalogue** during the parallel rounds | a green N64 test can coexist with a broken shared path | every increment ends with the full `ctest` + `--selftest-*` + `--ui-strings` bar [C: AGENTS §7], not just its own test |

**Open questions** are the ten in docs/167 §167.11.2 (all owned by the format docs). The six contract
decisions are **no longer open**: Q1–Q6 were decided by the Lead on 2026-11-08 and are recorded in
docs/167 §167.11.1 (canonical model; set bundle inside `InputBytes::image`; N64 registry group between PSX
and PS2; reverb sends carried with the character named as an approximation; velocity baked; `Flatten`).
R10 above is kept only as the record of what the alternative would have cost.

---

## 168.13 Total effort, and what would change it

| Scope | Rounds | New LOC |
|---|---:|---:|
| **N1–N7 (the full MML family on one ABI, no MusyX)** | **~10–11** | **~10,400–10,900** |
| + OoT | +1.5–2 | +1,200–1,800 |
| + MM | +0.5–1 | +300–600 |
| **Whole MML family (SM64 + OoT + MM)** | **~12–13.5** | **~11,900–13,300** |
| + O1 anchor export (optional, recommended) | +0.5 | +200 |
| + O2 writer (optional) | +2–3 | +1,200 |
| + O3 ROM injection (deferred) | (2–3) | (~600) |
| MusyX spike (decision gate, separate) | +1 | ≤300 scratch |
| MusyX family if pursued (separate) | +4–6 | +3,500–5,500 |

**Breakdown of the headline number** (product + test, per increment, after the final citation pass added the
per-ABI ABI-row constants to N1, the SM64 `.ctl` bank model + synthetic-wave ranges to N2, the SM64
`ALSeqFile` route to N5, and the game sound-id inventories to N7): N1 ~2,600 · N2 ~3,150 · N3 ~1,050 ·
N4 ~1,170 · N5 ~1,350 · N6 ~400 · N7 ~1,140 = **~10,860** (the table's range reflects the ±10% on N2/N5).

**What would move the estimate down:** the OoT/MM ABIs turning out to be one table with deltas (R2's
opposite — then OoT+MM ≈ 1.5 rounds and +1,000 LOC total); the layer policy never needing `FirstLayerOnly` or
a track-budget fix; the ROM locator finding tables without a decompressor; a user-supplied extracted set
letting N4 skip the directory-layout rules.

**What would move it up:** a title whose audio is behind a **different** compression than Yaz0 (the Zelda
recipe is documented; a zlib/MultiPartERZ title needs another decompressor, +0.5-1 round); VADPCM turning
out to need a codec variant the docs do not cover (+0.5 round); a title whose descriptor tables are not at
per-version symbol addresses (a scan path, +0.5 round); the set-image decision flipping to an `InputBytes`
contract extension (+0.5 round — not the decided route).
**Recommended landing order** (one merged, verified commit per increment, the Lead committing):
**N1 → N2 → N3 (first audible) → N4 (first user-visible) → N5 ∥ N7 → N6 (release row)**, then OoT → MM, then
O1. The first round after N0 should be **N1** (files in §168.0); it is the only increment whose failure mode
is fully contained in one new module and one new test.

## 168.14 The acceptance-check index (what a break must do, in one table)

| Increment | Exact check | Deliberate break | Expected failure |
|---|---|---|---|
| N1 | `ctest -R n64_import` | advance time on the gate | `FAIL n64_import: track 0 ticks: expected … got …`, exit 1 |
| N1 | `ctest -R n64_import` | wrong ABI for the fixture | `UnsupportedValue: command 0x?? at offset 0 is not legal in section 'sequence'`, exit 1 |
| N1 | `psfinfo --n64-tracks fixture.m64` | truncate the stream | `error: N64 import: TooSmall: …`, exit 1 |
| N2 | `ctest -R n64_bank` | scale exponent off by one | pinned int16 mismatch `sample 0 expected … got …` |
| N2 | `ctest -R n64_bank` | ignore the predictor page | differential mismatch at the first multi-page frame |
| N2 | `ctest -R n64_bank` | parse SM64 `.ctl` with the OoT soundfont parser | the SM64 bank fixture's record counts differ (38 vs the file's counts) and the test names the model mismatch |
| N2 | `ctest -R n64_bank` | wrong synthetic-wave range (SM64 4 vs OoT 9) | the synthetic-wave fixture's operand 0x84 refuses (SM64) / resolves (OoT) |
| N5 | `ctest -R n64_rom` | use the OoT locator on the SM64 fixture | `BadSignature`/`CorruptHeader` naming the missing `ALSeqFile` magic |
| N7 | `ctest -R n64_sfx` | drop the sound-id inventory | the catalogue row count is 0 where docs/170 §9's inventory says 1,263 (OoT) / 483 (SM64) |
| N2 | `ctest -R n64_bank` | naive loop snap | loop residual above the pinned cents bound |
| N2 | `ctest -R n64_bank` | remove the ARAM check | over-budget fixture: `fitsAram` true + missing report line |
| N2 | `ctest -R n64_bank` | rate-code instead of measured time | slow-release envelope residual above bound |
| N3 | `psfinfo --n64-render set out.wav 3` | empty bank | `peak -inf dBFS (expected > -40)`, exit 1 |
| N3 | `ctest -R n64_import` | delete a gap report line | ordered report-line set mismatch naming the line |
| N3 | `ctest -R n64_hub` | drop a projected lane | `auditFidelityLedger` `missing: <lane>`, test fails |
| N3 | `ctest -R n64_hub` | point HUB0 at the PSX branch | `provenance.sourceDriver` mismatch |
| N4 | `ctest -R n64_import` without `AKSEQ_N64_DIR` | return 0 on absent fixtures | CTest reports PASS; the SKIP expectation fails |
| N4 | `psfinfo --n64-import dir` | drop a set blob | counts differ from the direct-path counts |
| N4 | `ctest -R n64_set` | store the sequence instead of the set anchor | `NIMG` sha-256 mismatch |
| N5 | `ctest -R n64_rom` | swap `.v64`/`.n64` arms | normalised buffers differ at offset N |
| N5 | `ctest -R n64_rom` | skip decode validation | "expected refusal, got a set" |
| N6 | `cmake --build build-ui` | remove a `driverSystemName` case | static assert `allSystemsAreNamed` |
| N6 | `--ui-strings` | remove a locale key | unresolved key named |
| N6 | `--selftest-n64` | leave the row `Future` while opening | selftest's driver row check fails / the Song Info reports wrong hardware |
| N7 | `ctest -R n64_sfx` | fabricate an unenumerable row | `soundEffects.empty()` assertion fails |
