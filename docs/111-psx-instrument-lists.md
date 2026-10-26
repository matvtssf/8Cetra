# 111 — PSX instrument lists from the SNES counterparts (FF6 PSX, CT PSX), 2026-10-20

The user: *"99 percent of FF6's and CT's PSX samples should match, or at least be VERY CLOSE to their SNES
counterparts (there are some exceptions). Can you please make PSX instrument lists for FF6psx and CTpsx
based on their SNES counterparts? note, Square sucked at converting these soundtracks so some of the
samples might be so garbled or low quality (rsnare for example) that they might miss. If that's the case I
can fill those in"*

This is the analysis that produced the lists. Nothing is wired into the importer yet: the lists are the
fill-in artefacts (the user asked to fill the misses), and §7 is the proposed way to surface names in the
app. All measurement artefacts live under `scratch/psxresearch/psx_sample_names/` (untracked); the
user-editable name manifests are committed beside the PSX fixtures:
`FFAPSX/FF6/sample_names.json` and `CTPSX/sample_names.json`.

## 1. What the lists contain

| file | rows | shape |
|---|---|---|
| `FFAPSX/FF6/sample_names.json`, `CTPSX/sample_names.json` | 76 / 69 unique PSX sample bodies | proposed manifest, format `akseq-psx-sample-names`; keyed by `sampleSha256` (SHA-256 of the exact copied PSX-ADPCM body), with `name` (the matched SNES name, `""` = fill-in), `snesRow`/`snesName`, `score` (NCC), `rateRatio` (the PSX/SNES rate ratio found), `confidence` (`exact`/`near`/`garbled`/`ambiguous`/`no-match`), `method`, and provenance |
| `FFAPSX/FF6/psx_instruments.json`, `CTPSX/psx_instruments.json` | 987 / 762 PSX instrument records | one row per SNTp record: `document`, `record`, `sampleId`, the matched name and confidence, plus the record's own volume/pan/tuneWord/tuneKey/scalePos/scaleNeg/adsr1/adsr2/other12/flags and `sampleSha256` |
| `FFAPSX/FF6/psx_samples.json`, `CTPSX/psx_samples.json` | 76 / 69 bodies | per-body matches plus usage counts (`nRecords`, `nSongSampleRefs`) |

The committed `sample_names.json` is the list the user fills in; the record-level lists are for auditioning
and for wiring later.

## 2. Method (measured, not assumed)

1. **Extract the PSX sample bodies** exactly as the SNTp importers copy them: the shared library bank
   (FF6 `ff6.psflib`, CT `ct.psflib`), the `u16` sample-offset table, `table[sid]*8` through the END-flagged
   ADPCM block. Extraction reproduces the importer's own counts: FF6 987 records / 677 sample uses /
   3,144,000 ADPCM bytes; CT 762 / 539 / 2,846,448 (docs/107 §4.2), per song and in total.
2. **Decode PSX ADPCM** with the project's own algorithm, validated against the hand-derived known-answer
   vectors of `core/src/chip/test_spu_adpcm.cpp` (9 block + 6 shift cases) — an earlier wrong predictor /
   nibble order was caught and fixed this way.
3. **Decode the SNES BRR rows** from `FF6SNES/sample_library.json` (71 named rows) and
   `CTSNES/sample_library.json` (87 named rows); the decoder's output equals those libraries' own WAV
   renders (71/71 FF6 rows, 79/87 CT; the rest are pre-trimmed snapshot SFX), and the FF6 BRR payloads are
   byte-identical to the ROM.
4. **Match pitch-invariantly.** The PSX conversion is a resample/re-encode, not a byte copy. The measured
   law: FF6 PSX bodies are the SNES sample at **32 kHz → 44.1 kHz**, rate ratio q ≈ 1.3781 (true pairs NCC
   0.98–0.9996), plus an octave-stored cluster at q ≈ 0.689 (kick etc.). CT is **non-uniform** (bodies
   1.7–5.6× longer — loops stored unrolled/re-trimmed), so CT needed a timbre-anchored search plus a
   wide-scan rescue. Rate resolution matters: a 0.4 % q error halves a long body's NCC; the final search
   refines to ≈0.06 %.
5. Score = normalised cross-correlation after rate/pitch alignment; confidence bands: `exact` ≥0.98,
   `near` ≥0.93, `garbled` ≥0.60 (named but audibly worse — Square's low-quality conversions), `ambiguous`
   (two or more close rows), `no-match` (<0.60 against everything, left blank).

## 3. Result: FF6 PSX (essentially the user's "99 %")

| measure | result |
|---|---|
| unique bodies named | **71/76 (93.4 %)** |
| instrument records named | **965/987 (97.8 %)** |
| song-sample uses named | 655/677 (96.8 %) |
| confidence (bodies) | exact 35, near 16, garbled 17, ambiguous 3, no-match 5 |
| SNES rows used | 62/71 |

Heavy-use instruments all match: the top-20 bodies cover 76.7 % of records and are 100 % named. The most
shared body is `strings` (180 records / 59 uses), named **garbled** at NCC 0.895 — the conversion is
measurably worse, exactly as the user said. The user's own `rsnare` example is named at NCC 0.884
(garbled band).

## 4. Result: CT PSX (close, with a real residual)

| measure | result |
|---|---|
| unique bodies named | **61/69 (88.4 %)** |
| instrument records named | **684/762 (89.8 %)** |
| song-sample uses named | 466/539 (86.5 %) |
| confidence (bodies) | exact 10, near 21, garbled 22, ambiguous 8, no-match 8 |
| SNES rows used | 48/87 |

CT's conversion is less uniform than FF6's (loops unrolled, bodies re-trimmed, some percussion replaced by
noise-like material), which is why it lands below FF6 rather than at 99 %. The residual is concentrated on
8 non-melodic/noise-like bodies (§5).

## 5. What the user can fill in

FF6 PSX — 5 bodies / 22 records (all non-melodic; wide-scan best NCC <0.6 against every SNES row):
sample ids **40** (13 records), **76** (3), **77** (3), **79** (2), **25** (1).

CT PSX — 8 bodies / 78 records: ids **53** (15 records), **7** (15), **47** (14), **34** (14), **38** (9),
**69** (6), **32** (4), **64** (1).

Names in the `garbled`/`ambiguous` bands are best-effort and flagged for verification — 20 FF6 bodies and
30 CT bodies. The fastest check is to audition `psx_samples.json`'s WAV/local decode for a body and compare
with the named SNES row; typing the corrected name into `sample_names.json` is the only edit needed.

## 6. How to fill a name in

Open `FFAPSX/FF6/sample_names.json` (or `CTPSX/sample_names.json`), find the row by `sampleSha256` (each
row also lists `sampleId` in the per-record list, or match through `psx_instruments.json`), and type the
name into `"name"`. Empty means "not named": a later wiring pass must let an empty name fall back to the
current `Sample NN` placeholder, exactly like the SNES side, so filling one row can never degrade a named
one. The record-level lists then show which songs/instruments use that body.

## 7. App wiring (implemented 2026-10-26)

The wiring this section proposed is now in the build: `codec/psx/psx_sample_names.{h,cpp}` reads
`instruments/<game>.sample_names.json` through the one catalogue resolver
(`config/readInstrumentCatalog(game, "sample_names", …)`), parses it at run time (the alternative this
document offered, chosen over a generated header so the committed manifest stays the single editable
source), and caches `sha256(body) → name` per game. `importSntp` hashes every body it copies — the exact
span from the per-song/global table entry × 8 through the ADPCM END block — and replaces the
`SNTp record N (sample X, vol, pan)` label with the user's name on the articulation, the bank's
`articulationNames` (which feeds BOTH the Instruments list and the sample names, `ui/instrument_panel.cpp`)
and the `PsxInstrumentRow` exposure. An empty name is not a name: the placeholder stays, so the rule in
section 6 holds. The import report now states how many records/bodies were named and from which file.

The record-level lists (`psx_instruments.json`) are still not a dependency: the importer computes the
record → body mapping itself, as this document predicted.

Verification: `gate_psx_sample_names` (fixture-free, 17 checks: parser, both committed manifests resolve,
known body → name pairs, miss is empty) and `tests/sntp_import.cpp` section [4c]/[5b] against the real
fixtures (FF6 101a record 0 = `organl`, CT 102 record 0 = `tsax`, every named label is one of the
manifest's names, a synthetic body not in the manifest keeps the placeholder); the whole SNTp corpus test
(2,742 checks) stays green.

## 8. Verification and named limits

* Extraction counts equal the importer's (FF6 987/677/3,144,000; CT 762/539/2,846,448).
* PSX-ADPCM decoder: ALL known-answer vectors pass; BRR decode equals the SNES libraries' WAVs/ROM bytes.
* Scores are NCC after rate alignment; a garbled name can be right in timbre yet audibly poor — that is
  reported as a band, not hidden.
* CT's non-uniform conversion means a handful of bodies have no single rate ratio that fits the whole
  waveform; those are marked ambiguous/no-match rather than force-matched.
* The analysis is analysis-only: no fixture, importer, UI or test files were changed for it.

## 9. Change log

* 2026-10-20 — requested by the user; extraction/decoders validated, matching run over both corpora, lists
  produced, manifests committed beside the fixtures, wiring proposed (not implemented).
* 2026-10-26 — the user's naming passes finished (FF6 PSX 76/76 bodies, CT PSX 69/69; every record in both
  corpora is named) and section 7's wiring landed: content-SHA-256 join in `importSntp`, runtime parser,
  `gate_psx_sample_names` + importer assertions. `tools/name_psx_samples.py` (2026-10-25) is the editor,
  including the octave-audition buttons that made the fast-stored bodies judgeable.
