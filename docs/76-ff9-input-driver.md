# 76 — The FF9 (AKAO VERSION_3_2) input driver: what shipped, and how it was verified

**Status:** the implementation companion to `docs/74`. Written after the code existed and was measured;
every claim below names the binary and the check that proved it. The research set is `docs/69`–`docs/75`.

---

## 1. What shipped

| Artefact | Path |
|---|---|
| FF9 input driver (header) | `core/include/akseq/codec/akao/akao_ff9_import.h` |
| FF9 input driver (implementation) | `core/src/codec/akao/akao_ff9_import.cpp` |
| Tests | `tests/ff9_import.cpp` + a `ff9_import` block in `tests/CMakeLists.txt` |
| Headless modes | `tools/psfinfo/main.cpp`: `--ff9-import`, `--ff9-render`, `--ff9-no-merge`, `--ff9-library`, `--ff9-sample-map` |
| App wiring | `ui/shell.cpp` (`openSong` FF9 branch, mapping modal, arrange branch, `dialogForCheck("ff9map")`), `ui/command_line.cpp` (shot-dialog help), `locales/en.txt` + `locales/ja.txt` (three status keys) |
| Capacity/library groundwork | `censusFf9Document()` in the importer + `psfinfo --ff9-library` (docs/75's census) |
| Oracle audit scripts (scratch, not shipped) | `scratch/ff9audit/audit_ff9_samples.py`, `audit_export.py`, `probe_corpus.py`, `probe_416_adsr.py` |

The public API is the FF8 twin's: `looksLikeFf9Image`, `importFf9(image, imageVma, options)` →
`Ff9Import { Sequence, AkaoBank, Ff9ImportStats, samples, drums, sourceTrackPrograms, programArtIds,
instrumentRows, programRow }`, `arrangeFf9BankOnFf7`, `arrangeFf9SequenceOnFf7`, and
`Ff9ImportOptions { mergeEmptyTracks = true, maxSeconds = 0 }`. Plus the census entry point
`censusFf9Document`.

`Ff9Import::samples` is the oracle audit's source-sample identity table: one `Ff9SampleOrigin` per copied
span, carrying the real FF9 driver's SSA/LSA byte addresses (`collectionSpuDest + art.sample/loop offset`)
next to the synthesized bank's own, the art's unity key / raw pitch multiplier / ADSR base, and every
aliasing art id and its loop. `Ff9Import::drums` exposes the kit records (`relUnity` is the field the real
driver's drum pitch comes from). `sourceTrackPrograms[t]` is the bank-program index of every program source
track `t` creates, in walk order — the invariant the A1-globalisation test checks. `--ff9-sample-map` prints
all of it as TSV for the trace audit.

## 2. What it reads (and the three places it deliberately differs from FF8)

1. **Two fixed structures**: `AKAO` sequence at VMA `0x80100000`, `AKAO` collection at VMA `0x80120000`.
   There is no overlay descriptor (`docs/69` §2, §4); the detection predicate is structural and matches
   **108/108** documents (`psfinfo --ff9-import` on all 108; `tests/ff9_import.cpp` [1]).
2. **Compiled-in tables**, not per-image ones: FF8's static length/FE-width/delta tables plus the V3_2
   entries (`E1=2, E2=1, E4=E5=E6=3`). The image's own copies are per-document runtime state pruned to
   each song's opcodes (`docs/69` §5); with the compiled tables the reconstructed walk terminates
   **1,696/1,696** tracks (`scratch/ff9/probe_walk_static.py`), and the FF9 importer imports all 108
   documents without a desync.
3. **One collection, absolute art ids**: `startArt`/`nArts` from the collection header place the arts in
   a 256-entry space. `105` is 96 arts at 0; `209` is 32 at 96; `119` is 32 at 192. The test asserts all
   three, and that every program's art is inside its window.
4. **Drums** run to the sequence block's end minus its 4-byte pad; the index is the note's absolute key
   with no transpose (`docs/72` §4).
5. **`FE 07`** is consumed and fallen through (counted in `conditionalJumps`), never branched
   (`docs/71` §5).

## 3. Conversion rules (the FF8 rules, restated where FF9 differs)

* One static channel per track; no `0xF4`/`0xF8`/`0xEC`/`0xED` is ever emitted (test [3] asserts it for
  every document).
* Regions and drums are **baked as programs**: an `0xA1` precedes a note when the resolved program
  changes; drum notes become programs on mapping row 300. `105` renders 1,310 region notes and 494 drum
  notes (1,804 total) through 40 programs; the program numbers are **globalised across tracks** before the
  sequence is written (§11 defect 2).
* The song's collection becomes one contiguous synthesized bank (ADPCM copied verbatim, addresses
  recomputed, composed ADSR registers, unity key, cents fine tune). Every real sample of the collection
  is copied, not only the used ones.
* Loops are unrolled in execution order (counted loops expanded — re-entering **after** the `0xC8`, §11
  defect 3 — forward jumps followed, alias jumps inlined); >24 tracks are merge-with-handoff-resets when
  the option is on, otherwise alias-first drop.
* `FE 00` tempo is rescaled `214.998204/218.453333` like FF8; `FE 02`→reverb depth, `FE 15`/`FE 16`→
  meter/measure; `FE 04/05` and the V3_2 `E` opcodes are consumed and counted.
* **The container's `length` tag caps the converted span** when the caller supplies it
  (`Ff9ImportOptions::maxSeconds`); the app and `psfinfo` both supply it. See §5 for why.

## 4. The app path

`MainWindow::openSong` detects FF9 **after** the FF8 check (a FF8 overlay can never be mistaken for an
FF9 document), imports, keeps a real FF7 host image in `flattened_` for export, passes the synthesized
bank to `Playback` as the override labelled `FF9 sample bank (N channels, M programs)`, and sets
`driverId_ = "ff9"`. The mapping modal is the same `InstrumentMappingDialog` with instrument rows (each
valid slot, the direct-`A1` arts the song uses, the drum kit), the transpose column, both audition
columns wired (input = synthesized FF9 bank, output = the locked FF7 project bank), and the
"Merge tracks with empty parts to fit all channels" switch checked by default, label left / indicator
right. `AKSEQ_FF9_ARRANGE_DEMO` and `AKSEQ_FF9_NO_MERGE_DEMO` exercise the arrange and reimport paths
headlessly, mirroring FF8's switches. `dialogForCheck("ff9map")` builds the real modal from
`FF9PSF/105 Vivi's Theme.psf`.

The override is preserved across `commitEdit`/`undoEdit`/`redoEdit`/reverb/MIDI reloads **because those
sites already work generically**: `playback_.bankWasOverridden()` + `playback_.sharedBank()` re-apply
whatever override the Player holds (`ui/shell.cpp` around the edit paths), so no FF9-specific code was
needed there — and the 416 merge-off screenshot below is an end-to-end proof that an override survives a
re-import in a real shell run.

**The Songs tab's preview plays FF9 documents (fixed 2026-10-18).** The sidebar list and the Open modal
share `MainWindow::previewPlaySong`, whose folder branch decoded every `.psf` as FF7; an FF9 image has no
FF7 AKAO header, so the decode failed and the preview was silent (the reported *"FF8 and FF9 music
previewing in the song list ... are not previewing music"*). The branch now detects FF9 with the same
`looksLikeFf9Image` predicate `openSong` uses and previews through `importFf9` — length-tag clamp
included, read from the chain's LAST member exactly as `openSong` reads it — with the song's own
synthesized bank and no mapping modal. FF8's twin branch landed in the same fix; the measured
before/after table is in [docs/68](68-ff8-input-driver.md) §68.5. The check is
`--selftest-songlist-preview`, which drives the Songs tab's own Preview button for one FF7, FF8 and FF9
document and measures the rendered peak (`ff9: started=1 playing=1 peak=2362` after the fix).

## 5. The one behavioural decision that needed a measurement: the length clamp

The FF8 converter's model is execution-order: counted loops are expanded. Applying it to FF9 produced
converted spans far beyond the container's `length` tag. Measured with three models
(`scratch/ff9/probe_loop_model2.py`), comparing predicted seconds against the tag:

| Model | Documents evaluated | Within 3 % of tag | Median tag/predicted |
|---|---|---|---|
| counted loops expanded (`count` = FF8's reading) | 40 | 31 (77 %) | 1.000 |
| expanded with `count-1` | 61 | 34 (56 %) | 1.000 |
| loops not expanded | 101 | 35 (35 %) | 1.064 |

and with the converter itself over all 108 (`psfinfo --ff9-import` before the clamp): **17/108 within
3 %, median 1.70×, 46 documents over 2×, worst 31.8×**. The expansion model is right for the songs whose
counts terminate, but many FF9 sequences repeat sections for minutes; the tag is the window the set
intends a listener to hear. So the converter takes the tag as a **cap** when the caller has it:

* `AKSEQ_FF9_DIR`-driven tests pass the tag (`optionsFor()`), so 105 converts to 171.9 s against its
  172 s tag and 416 to 348 s against 354 s;
* the app reads the tag from the chain in `openSong` and passes it;
* `--ff9-import`/`--ff9-render` read it too;
* without a tag the sequence keeps its control-flow length.

This is recorded as a deliberate, measured choice rather than a hidden behaviour: the diagnostic line
`converted span clamped from X to Y ticks by the container's length tag` is printed by the tool and
carried in `stats.diagnostics`.

## 6. Verification — which binary, which check

| Claim | Proved by |
|---|---|
| Builds clean | `cmake --build build-ui` (all targets, 2026-10-18 after this round's fixes): **exit 0, zero warnings** from `ui/`, `core/`, `tools/` and `tests/`. |
| Every test passes | `ctest --test-dir build-ui`: **97/97 passed, 0 failed** (161 s), including `ff8_import` (0.96 s) and `ff9_import` (2.13 s). The FF9 test reports **2,351 checks, 0 failures** (was 1,839): the six oracle sample/loop tables, the program-globalisation first-use table, the counted-loop bounds, drum relUnity, direct-art ADSR2, the 5,758-tick pad, the export/arrange plan, the tempo fallback, plus the previous corpus/corner/census/arrange/render checks. |
| All 108 import from the tool | `psfinfo --ff9-import` over `FF9PSF\*.psf` (PowerShell loop): **108 ok, 0 fail**; the corpus probe also measured the cross-checks later sections quote (55,575 globalised A1 references, 13 documents dropping 75 source tracks, 57 length-tag clamps, the 413 tempo fallback, max 48 programs, no drum note carrying a track transpose). |
| It makes sound | `psfinfo --ff9-render "FF9PSF\105 Vivi's Theme.psf" scratch\ff9audit\vivi.wav 20`: `peak 6953, RMS 1287.2`, WAV written. |
| The census reproduces docs/75 | `psfinfo --ff9-library FF9PSF`: **108 documents, 10,240 arts, 7,720 regions, 2,033 unique sample payloads, 28.54 MiB per-song / 25.42 MiB unique (10.9 % saving)** — the numbers `tests/ff9_import.cpp` asserts. |
| The oracle audit passes | `scratch/ff9audit/audit_ff9_samples.py` over six traced songs: **110 distinct driver-keyed samples, 0 missing, 3,685/3,685 loop deltas, 0 unexplained envelopes, 3,685/3,685 integer pitch identities (worst fractional key 0.014), 3,436/3,456 converted notes matched to trace key-ons**. The full per-song table is §10; the method and commands are §9. |
| The converted export plays through the real FF7 driver | `105` exported by `akseq-qt --export-psf`, traced with `psf_trace.ps1 -RequireAkao` for 15 s: `akaoDetected=1`, **`akaoDriverType=1`**, `renderFailed=0`, 180 musical key-ons (125 key-on writes), 7 voices in ENVX, every SSA inside the spliced bank window and a record start (7/7). §12 has the table and the arranged twin. |
| The arranged export carries the host bank untouched | The arranged `105` export's bank is **byte-identical to `FF7PSF/101 The Prelude.minipsf`** (same destination 0x1010, 483,216-byte sample section, 99 records, same record-start set), 180 musical key-ons all host record starts, 7 voices in ENVX, `driverType=1`. §12. |
| The song opens and draws | `akseq-qt.exe "FF9PSF\105 Vivi's Theme.psf" --screenshot shots\ff9-song.png --exit-after 3500`: **looked at** — title `105 Vivi's Theme.psf`, 22 tracks, 1,611 notes, tempo 85 BPM, 4/4, ARAM `55K/512K`, notes drawn in rows. (Previous round's screenshot; this round did not change the open path's drawing.) |
| The modal is real and photographable | `--shot-dialog ff9map --shot-dialog-dir shots`: **looked at** — instrument rows `#0..#9` (scrolls to 16 slots + kit), TRANSPOSE column, INPUT/OUTPUT audition buttons, and the merge switch checked at the bottom right. |
| The arranged path runs in the real shell | `AKSEQ_FF9_ARRANGE_DEMO=1` + `105 --screenshot shots\ff9-arranged.png --exit-after 3500`: **looked at** — the song opens with the arranged label (no FF9 bank override; the host FF7 bank is in use) and draws 22 tracks with notes. The export of the same state is the arranged file in §12. |
| The >24-track path works in the shell | `AKSEQ_FF9_NO_MERGE_DEMO=1` + `416 Final Battle.psf --screenshot shots\ff9-416-nomerge.png`: **looked at** — 24 tracks, 1,584 notes, 6:04 (the 354 s tag), the 32-source-track song reduced to 24 with the reimport path exercised and no crash. |
| Selftests | `--selftest-ui`, `--selftest-transport`, `--selftest-dividers` → exit 0; `--selftest-songlist-preview` → exit 0, ff7/ff8/ff9 all `PASS: the preview produced audio` (`ff9: started=1 playing=1 peak=5170`). The fixture-argument selftests from the previous round were not re-run because this round does not touch those paths. |
| `--ui-strings` in both locales | `--locale en --ui-strings` and `--locale ja --ui-strings`: exit 0, **65/65 keys resolved** in both. This round added no UI strings; the FF9 arrange branch reuses the FF8 label. |
| Packaged (previous round) | `tools/package_dist.ps1 -BuildDir build-check`: promoted `dist\8Cetra\8Cetra.exe`, **24 files, 34.8 MB**, zip `8Cetra-<hash>-win64.zip` (14.9 MB). Not re-packaged this round (the Lead commits and packages). |
| The committed HEAD itself builds, not just the shared working tree (previous round) | A fresh `git worktree` at the commit (`9334d0d`) configured and built `akseq-qt`, `psfinfo` and `ff9_import` with **exit 0** — this matters because the shared working tree also holds other agents' uncommitted work. |

## 7. Known limitations (honest, counted)

1. **No dynamic channel allocation.** The >24-track model is merge-or-drop. **11** documents report
   `mergeFailed` and **13** drop source tracks (75 tracks total) — measured across the corpus this round
   (`scratch/ff9audit/probe_corpus.py`). `416` renders that way, and `205`'s 20 unmatched converted notes
   are the same consequence (§13). The real answer is the FF9 allocator, which is a separate design round.
2. **`FE 07` is not branched** (34 events, all in `416` and a few others). Consumed, counted, fall
   through. A PSF-SPU-Player trace would settle whether the CPU condition is taken in playback.
3. **The length tag is a cap, not a model.** Songs whose tag is shorter than the execution-order
   expansion are cut where the set says to stop; songs without a tag keep their control-flow length.
   The measurement behind the choice is §5. 57 documents are clamped.
4. **Region volume (byte 7), drum attenuation (byte 6) and pan** are baked into the converted stream as
   FF7 control events (docs/79 §79.7.2 option A, docs/81), not modelled as instrument fields: the
   articulation has nowhere to put them. Reverb-on is baked the same way.
5. **The `E1`/`E2`/`E4`/`E5` events' semantics** are unknown; only `E6` occurs (9 events, one song) and
   its width is consumed. `FE 0E/0F` (PATTERN/END_PATTERN) never occurs; their widths are inherited and
   marked [UNVERIFIED] in `docs/71`.
6. **No native FF9 player and no sample catalogue names.** The converted FF7-output export IS now shipped
   and proven (§12); the native FF9 output driver and catalogue stay deferred (`docs/75` §9).
7. **The library browser is deferred.** What shipped is the census and its deterministic content hashes
   (`psfinfo --ff9-library`), plus the data model in `docs/75`. The UI grouping/search/assignment is a
   scoped follow-up, not a half-built feature.
8. The `416 Final Battle` text appendix (docs/69 §3) is ignored; the test opens 416 and asserts the
   import reads only declared structures.
9. **One document carries direct-art notes** (`416`, 296 notes). The direct-articulation path is
   exercised there and by the synthetic-image test; the other 107 documents do not select an art directly.

## 8. Reproduction

```powershell
cd C:\AI_Work\Akao_Sequencer
. .\tools\devshell.ps1
cmake --build build-ui                       # zero warnings, all targets
ctest --test-dir build-ui                    # 97/97, including ff9_import (2,351 checks)
.\build-ui\tests\ff9_import.exe
.\build-ui\tools\psfinfo.exe --ff9-import "FF9PSF\105 Vivi's Theme.psf"
.\build-ui\tools\psfinfo.exe --ff9-render "FF9PSF\105 Vivi's Theme.psf" scratch\ff9audit\vivi.wav 20
.\build-ui\tools\psfinfo.exe --ff9-library FF9PSF
.\build-ui\tools\psfinfo.exe --ff9-sample-map "FF9PSF\205 Hunter's Chance.psf"   # the audit's TSV

# ---- oracle audit (needs C:\AI_Work\PSF-SPU-Player; scratch tools, not ctest) ----
$env:AKSEQ_SPU_CACHE="$PWD\scratch\verify\psf-cache"
$env:PSF_SPU_MCP_STATUS="$env:AKSEQ_SPU_CACHE\mcp-live.json"
foreach ($s in @('105 Vivi''s Theme','131 Zidane''s Theme','205 Hunter''s Chance',
                 '409 You''re Not Alone!','119 Fanfare','307 Ceremony for the Gods')) {
  $tag = $s.Substring(0,3)
  $secs = if ($tag -eq '307') { 60 } else { 30 }
  pwsh -NoProfile -File tools\psf_trace.ps1 -Psf "FF9PSF\$s.psf" `
       -Out "scratch\ff9audit\traces\$tag-$secs.jsonl" -Seconds $secs -RequireAkao
}
python scratch\ff9audit\audit_ff9_samples.py       # writes audit-report.{json,md}
python scratch\ff9audit\probe_corpus.py            # corpus cross-checks quoted in 9/11
python scratch\ff9audit\probe_416_adsr.py          # direct-art ADSR evidence (416)

# ---- converted/arranged export through the REAL FF7 driver ----
.\build-ui\ui\akseq-qt.exe "FF9PSF\105 Vivi's Theme.psf" `
    --export-psf "scratch\ff9audit\export\105-converted.minipsf" --exit-after 25000
$env:AKSEQ_FF9_ARRANGE_DEMO="1"
.\build-ui\ui\akseq-qt.exe "FF9PSF\105 Vivi's Theme.psf" `
    --export-psf "scratch\ff9audit\export\105-arranged.minipsf" --exit-after 25000
Remove-Item Env:AKSEQ_FF9_ARRANGE_DEMO
foreach ($f in @('105-converted','105-arranged')) {
  pwsh -NoProfile -File tools\psf_trace.ps1 -Psf "scratch\ff9audit\export\$f.psf" `
       -Out "scratch\ff9audit\export\$f-trace.jsonl" -Seconds 15 -RequireAkao
}
python scratch\ff9audit\audit_export.py     # driverType=1, SSA in bank + record start, ENVX

# ---- shell look ----
$env:AKSEQ_FF9_ARRANGE_DEMO="1"
.\build-ui\ui\akseq-qt.exe "FF9PSF\105 Vivi's Theme.psf" --screenshot shots\ff9-arranged.png --exit-after 3500
Remove-Item Env:AKSEQ_FF9_ARRANGE_DEMO
```

The fixture directory is `FF9PSF/` (never committed); `AKSEQ_FF9_DIR` overrides it for the test, and the
test exits 3 (CTest SKIP) when it is absent. The audit and export scripts live under `scratch/ff9audit/`
and need the external PSF-SPU-Player checkout; they are evidence tools, not part of `ctest`.

## 9. Oracle audit: method, fixtures and commands

The audit's authority is the **PSF-SPU-Player** emulator core running the real FF9 MIPS driver out of the
flattened PSF image (`C:\AI_Work\PSF-SPU-Player`, external checkout, read-only). `tools\psf_trace.ps1`
wraps the provider's tracer and records every SPU register write (`k=w`: SSA/LSAX/PITCH/ADSR1/ADSR2/
VOLL/VOLR/KEYON_LO/HI/EON) and every 60 Hz voice snapshot (`k=v`). An FF9 source document reports
`akaoDetected=1`, **`akaoDriverType=2`**; the exported converted/arranged files must report type 1 (§12).

The importer side of the comparison is its own source-sample origin table, exposed by
`psfinfo --ff9-sample-map`: for every copied sample, the real FF9 driver's address
`collectionSpuDest + art.sampleOffset` (SSA byte; the register is that / 8) next to the synthesized bank's
own address, the art's loop offset, unity key, raw pitch multiplier and ADSR base, every aliasing art id
and its loop, the program rows (with their reconstructed ADSR), the drum kit records, and the converted
timeline (FF7-rescaled tempo map and every note with the program/art/tuning/transpose state that decides
its pitch).

**Fixtures.** Six songs, chosen for coverage rather than volume:

| tag | document | source tracks | why this document | trace |
|---|---|---|---|---|
| 105 | Vivi's Theme | 22 | mixed melodic + drum (1,310 region + 494 drum notes) | 30 s |
| 131 | Zidane's Theme | 28 (4 dropped) | drum-heavy kit; a record whose relUnity is an octave below its art | 30 s |
| 205 | Hunter's Chance | 32 (8 dropped) | the densest document: 42 samples, 13 kit records incl. reverb-off records | 30 s |
| 409 | You're Not Alone! | 18 | region + 2,906 drum notes, 9 keyed samples | 30 s |
| 119 | Fanfare | 16 | **window document**: 32 arts at absolute `startArt` 192 | 30 s |
| 307 | Ceremony for the Gods | 10 | **long-note/fade document**: 5,758-tick first note | 60 s |

**Commands** (traces under `scratch/ff9audit/traces/`, reports beside them; `AKSEQ_SPU_CACHE` and
`PSF_SPU_MCP_STATUS` point under `scratch\verify\psf-cache` so the checkout stays read-only) — the full
list is §8's reproduction block. `python scratch\ff9audit\audit_ff9_samples.py` writes
`audit-report.json` / `audit-report.md`; `probe_corpus.py` walks all 108 documents for the corpus facts
quoted in §11 and §13.

**How each column of §10 is measured.**

* **driver-keyed**: distinct SSA (start address) values in key-ons that are not the provider's 24-voice
  register reset (SSA `0x200` / PITCH `0x3FFF`). Mapped to the origin table, so a mismatch would be a
  sample the importer did not copy. 119's keyed arts are absolute 193..206 — the window proof.
* **missing from the bank**: driver-keyed samples with no origin-table row (0 in every song).
* **loop delta**: LSAX-written key-ons only. A fresh LSAX on every musical key-on in these traces, so
  every key-on is counted; a zero-length placeholder sample shares its start with the next sample but
  keeps its own loop, so the check accepts the loop of any art record that names the start.
* **ADSR**: the traced ADSR1/ADSR2 versus the bank program's composed fields and the art's base bytes.
  `program-composed` = the composed program record; `art-base` = the art's raw bytes (the direct-art path,
  and a region whose fields round-trip to the same bits); `program-composed+attack` = the program envelope
  with the stream's own attack-rate override. 0 unexplained.
* **pitch identity**: `unityKey + 12*log2(PITCH / (4096*multiplier))` must land on an integer driver note
  using the origin table's copied unity key and raw multiplier; worst fractional note over all six songs
  0.014. The cents representation the FF7 articulation stores loses at most 0.50 cents.
* **converted notes -> trace key-on**: the honest direction, per note. Every converted note in the trace
  window (track, tick, key, program/art, plus the track's `0xC0` transpose and `0xD8` tuning state) must
  find a trace key-on of the same sample at the expected pitch. The trace's clock runs at 0.9611x the
  converted timeline on this provider (fitted per song, used only to align the two clocks; sample/pitch/
  loop/ADSR facts do not use it). Unmatched converted notes are counted and explained, not called pitch
  errors: 205's 20 are on the 8 of 32 source tracks the static 24-channel conversion drops (§13).

## 10. Per-song measured sample table

Result over the six songs (110 distinct samples; the numbers are the ones `tests/ff9_import.cpp` [8] bakes
as the `kTrace105`..`kTrace307` SSA/LSAX tables):

| song | driver-keyed distinct samples | missing from bank | loop delta | ADSR | pitch identity | converted notes -> trace key-on |
|---|---|---|---|---|---|---|
| 105 Vivi's Theme | 21 | **0** | 272/272 | 272 composed | 272/272 integer | 254/254 |
| 131 Zidane's Theme | 15 | **0** | 835/835 | 835 composed | 835/835 | 820/820 |
| 205 Hunter's Chance | 35 | **0** | 1,073/1,073 | 1,071 composed + 2 art-base | 1,073/1,073 | 940/960 |
| 409 You're Not Alone! | 9 | **0** | 440/440 | 440 composed | 440/440 | 415/415 |
| 119 Fanfare | 12 | **0** | 848/848 | 848 composed | 848/848 | 794/794 |
| 307 Ceremony for the Gods | 18 | **0** | 217/217 | 217 composed | 217/217 | 213/213 |
| **total** | **110** | **0** | **3,685/3,685** | **0 unexplained** | **3,685/3,685 (worst 0.014)** | **3,436/3,456 (99.4 %)** |

Every driver-keyed sample is present at the driver's own address with the art table's loop; the 0.6 % of
converted notes that do not pair are 205's dropped-track notes, and 103 of the 110 keyed samples are named
by a converted note (the other 7 are 205's, again on the dropped tracks).

**Drum pitch** (the record's relative unity key, not the articulation's). The audit compares each traced
PITCH against the pitch set the records that name that sample's art imply. 105 3/3, 131 4/4, 205 7/7,
409 2/2, 119 4/4, 307 7/7 drum samples agree; 0 mismatches. Example: 131's record naming art 19 has
relUnity 60 against art unity 72, and the traced PITCH is 1393 = 4096*2^((60-72)/12) (the converted note
after the fix is at 60; before it, the oracle matched 785/820). The converted drum-note key is a relUnity
of its art's record on every observed sample (105 3, 131 4, 205 10, 409 2, 119 4, 307 7).

**Reachable**: the converted model names every keyed sample on five of the six songs; 205 names 28/35
because 8 of its 32 source tracks are dropped (§13). No sample is missing from the bank itself.

## 11. Defects the oracle audit found and fixed

Each defect has a regression check in `tests/ff9_import.cpp`; the section numbers below name it, and the
check was proved to fail by reverting the fix (last paragraph).

1. **`seq.id` was 0, which the real FF7 driver treats as "no sequence".** The FF8 round fixed the same
   defect (docs/68 §68.9); FF9 still set `seq.id = 0` to avoid the Player's id-82 One-Winged-Angel
   special case. Measured on the converted 105 export: with id 0 the file opened as `akaoDriverType=1`,
   rendered 15 s with `renderFailed=0` but keyed only **2 key-ons and 0 voices in ENVX** (silent); id 1
   keys the song. Now 1 (82 still avoided). Test [14]; before/after in §12.
2. **Track-local A1 program numbers were not globalised.** `walkTrack` numbers its programs from zero in
   each track's own table; `importFf9` merged the tables but left the emitted `0xA1` operands local, so a
   track's program number named whichever program the merged table stored at that index. Corpus-wide this
   affects **55,575** references; on 105, **451 of the 452 baked program changes** would have named another
   track's program. Fixed with the FF8 round's merge-order remap (`sourceTrackPrograms` exposes the
   invariant). Test [9].
3. **Counted loops re-entered AT the `0xC8` instead of after it.** The driver's LoopStart pushes the
   stream pointer after the opcode; re-entering at the `0xC8` pushed a fresh frame and count every pass.
   205 Hunter's Chance converted to **6,776 notes and 9,337 counted-loop passes**; after the fix
   **7,483 notes and 5,251 passes**, and its converted-note/trace-key-on match went from **396/969
   (40.9 %)** to **940/960 (97.9 %)**. The converted seconds are identical because the file's length tag
   caps the span — the tag clamp hides the inflation in the time figure, which is why the test counts
   notes and passes instead. Corpus-wide the match went from **2,473/3,403 (72.7 %)** to **3,436/3,456
   (99.4 %)** (all six songs, before/after reports under `scratch/ff9audit/audit-baseline-loop.json` and
   `audit-report-final.json`). Test [10].
4. **Direct-articulation notes got a masked ADSR2.** A track that plays an absolute art directly has no
   region, so the driver plays the art's own ADSR1/ADSR2; the first version composed
   `(adsr2 & 0x2000) | (adsr2 & 0x20)` there — only the two bits the region path re-applies — zeroing
   sustain rate/mode and release rate. 416 Final Battle is the one FF9 document with direct-art notes
   (296); its direct arts all carry ADSR2 `0x5FC7`, so the masked form was **`0x0000`** on all 5 direct
   programs. The oracle's 51 direct-art key-ons in the first 30 s show the art bytes, and the fixed bank
   record matches them 51/51 (38/51 whole-register exact; the other 13 differ only by the stream's own
   attack-rate override in ADSR1). Fixed to the whole art. Test [12].
5. **Drum notes were emitted at the art's unity key instead of the record's relative unity key.** The real
   driver pitches a hit from `record + 1` (docs/79 §79.14), and the converted articulation already carries
   art unity + multiplier, so the note must be at `relUnity`. Before the fix the converted-note/trace match
   was 131 **785/820**, 205 **817/960**, 119 **732/794**; after it 820/820, 940/960 and 794/794. The
   measured example is 131's record naming art 19: relUnity 60 against art unity 72, traced PITCH 1393.
   Test [11].
6. **A tie separated from its note by a control event was dropped, cutting long notes short.** The fold
   rule extended a note only while the immediately preceding emitted event was the note; FF9 streams
   interleave parameter changes with the ties of a held note, so every tie after the first interleaved
   control was orphaned. A temporary instrumented build counted ties whose predecessor was not the note:
   **78 of the 108 documents** contain them (e.g. 303 Fossil Roo 4,374 ties, 324 Esto Gaza 4,032,
   128 Far Away in the Twilight 3,703). Measured on 307 Ceremony for the Gods: its opening pad's written
   span is **5,758 ticks (110.7 s)**, the old rule emitted **190 ticks (3.65 s)**, and the real driver
   (PSF-SPU-Player tracer) keys that pad **once at 0.073 s on voice 0 and holds it (ENVX > 0) for the whole
   60 s trace with no key-off and no re-use**. Fixed with the FF8 round's `lastNoteEvent` rule (new note
   replaces, rest clears, controls leave it). Test [13].
7. **Arranged FF9 -> FF7 used a bank redirect and could not be exported.** `shell.cpp` still called
   `arrangeFf9BankOnFf7`, which redirected a copy of the FF7 bank's program map while leaving FF9 program
   numbers in the sequence; the export then tried to splice an FF9-sized bank into the FF7 host and failed
   with **"the replacement bank needs 483232 byte(s) of the host's sample section, which holds 483216"**.
   Implemented the FF8 round's rule instead (`arrangeFf9SequenceOnFf7`): the row mapping rewrites the
   converted sequence's baked `0xA1` numbers to the mapped FF7 programs, playback uses the host FF7 bank
   unchanged (`arrangedOnHostBank_` covers both drivers), and the export carries no bank rewrite. §12
   measures the arranged file: the host bank byte-identical. No hard-coded sample changes. Test [14].
8. **FOUND BY THIS ROUND: a dropped conductor track silenced the song's tempo.** 413 Place of Memory has
   32 source tracks and cannot fit 24 channels; after the counted-loop fix its only `FE 00` tempo lives on
   source track 0 (34 notes), which stopped making the top 24 — so the converted sequence had **no tempo
   event at all** and played at the model's default period: measured span **200.1 s against the file's
   217 s tag**. Tempo is a global stream fact, so when no kept track states it the import writes the
   song's first tempo (raw word 16384 rescaled to the FF7 driver's **16125**) on the first output track.
   Converted span now **216.8 s**, matching the tag. Test [15].

**The regression guards fail when the fix is reverted.** Run
`pwsh -File scratch\ff9audit\prove_regression_guards.ps1` (it reverts each fix, rebuilds, runs the test,
restores): seq.id=0 -> 1 failure; no A1 remap -> 2; loop re-entry at the 0xC8 -> 5; masked ADSR2 -> 1;
drum at art unity -> 1; adjacent-tie rule -> 3; no tempo fallback -> 5. Every failure names the fix's own
test section.

## 12. The converted FF7-output export: the samples are loaded by the real FF7 driver

`Convert Original / Replace Soundbank` exports the FF9 song as a **converted FF7 song**: the converted
sequence laid out as an image-less FF7 sequence at the FF7 host's own sequence VMA (the Prelude host the
import already loaded — `songFolder_/101 The Prelude.minipsf`, else `FF7PSF/101 The Prelude.minipsf`),
plus a **compact copy of the synthesized bank** spliced into the host image by `replaceBankInImage`.
Compact means the exported sequence's baked programs are `maxA1 + 1` records (`compactBankForExport`;
program 0 is included because a track with no initial A1 starts there). The corpus's largest program table
is **48**, so the FF7 host's 128-record table always has room (`tests/ff9_import.cpp` [3] and [14]).

The host/anchoring/image-less-export fixes the FF8 round made are written against driver id, not "ff8", so
they already applied to FF9 (docs/68 §68.10 defects 5-7); this round proved the FF9 converted file end to
end and fixed the two remaining FF9-specific gates: the sequence id (§11 defect 1) and the arranged path
(§11 defect 7).

**Commands** are §8's export block (`scratch/ff9audit/export/`, traces beside them). Measured on the
exported files with the PSF-SPU-Player oracle, **15 s each**, all three: `akaoDetected=1`,
**`akaoDriverType=1` = the real FF7 MIPS driver**, `renderFailed=0`, `sawPitchWrite=1`:

| export | bank the file carries | key-ons / 15 s | distinct SSA (byte) | SSA range vs bank | activity |
|---|---|---|---|---|---|
| 105-converted | the imported FF9 samples, compacted and spliced (sample section 483,216 B at SPU 0x1010) | 180 musical (125 key-on write events) | 7 | every SSA inside **0x1020..0x76FB0** (the spliced bank window) and equal to a record start (7/7); keyed SSAs 0x3CF0..0x3C570 | 7 voices ENVX>0 (max 32767); max 4 simultaneous keyed voices |
| 105-arranged | **the host Prelude bank, untouched** (byte-identical: same destination, sample section, 99 records, record-start set) | 180 musical (125 key-on write events) | 8 | every SSA is a host art start, byte 0x4150..0x15760 (the Prelude's own starts) | 7 voices ENVX>0; max 4 simultaneous |
| (counter-example) 105 converted with `seq.id = 0` | the spliced FF9 bank | **2** key-ons, 0 musical activity | 1 | register-reset voices only | **0 voices ENVX** — silent |

`scratch/ff9audit/audit_export.py` is the re-runnable check behind the table: driver type, SSA inside the
carried bank and equal to a record start, nonzero PITCH/ADSR writes, voices reaching ENVX, and — the
difference between the two exports asserted, not just observed — the converted bank is **not** the host's
record table while the arranged bank **is** byte-for-byte.

**The arranged-mode rule** (the user's words for FF8, applied to FF9: "arranged mode in FF8 to FF7 music
would just utilize FF7's samples"): arranged music uses the host FF7 bank unchanged; the converted
sequence's baked A1 numbers are rewritten to the mapped FF7 programs (`arrangeFf9SequenceOnFf7`, rows the
modal left unmapped keep the host bank's own program of that number, masked to the FF7 driver's one-byte
128-record space); playback uses the host bank object (no override); export splices **nothing** and flags
the arranged-on-host-bank condition (`arrangedOnHostBank_`). No hard-coded sample changes anywhere.

### The initial-state cluster: the lane-consolidated exports were unrecognised by every player

A second defect in the same export path is the rest of the user's report — *"it seems FF7 PSF exports are not
working (the PSF stream is corrupted and doesn't play music)"*. The files that failed were the
**lane-consolidated** documents, and they failed on IDENTIFICATION, not on playback: the PSF-SPU-Player
still made register writes and keyed notes (87 key-ons in 4 s on 412, exactly the count after the fix), but
reported `akaoDetected=0`/`driverType=0`, which is what an external player shows as a corrupt stream.

The rule applied [D]: `audacious_akao_initial_state_from_track`
(`PSF-SPU-Player/source/src/providers/psf2_provider_audacious.cc`) scans **track 1's first 128 bytes** for
the song's initial state — an `0xE8` tempo with a nonzero period, a valid `0xFD` time signature and an
`0xFE` measure — and requires the three addresses inside one 64-byte window. Lane consolidation copies a
source track's events (its tick-0 globals included) onto a lane track, so the tempo stated on a source track
that lands on a later lane leaves track 1 with only the default FD/FE block. Measured on the exported bytes
before the fix: 412 track 1 is `fd 30 04 fe 01 00 a3 64 ...` and the only E8 is at sequence `+0x404C` on
track 23 (the tick-0 tempo, period 28810); 415 and 416 are the same shape, 416's first E8 on track 2.

**The fix** is `normaliseInitialStateBlock` (`core/src/codec/akao/akao_encode.cpp`), called from
`layoutImageLessSequence` — the one function that gives an image-less (converted/arranged) model its byte
layout. It moves usable **tick-0** `FD`/`FE`/`E8` events from wherever they are to the FRONT of track 1, in
the order FD, FE, E8 (consecutive, so the trio sits inside the 64-byte window); injects `FD 30 04` and
`FE 01 00` only when the model genuinely lacks a usable tick-0 one, and `E8` with the model's first tempo
period (or `0x4444` = 80 BPM when the model has no tempo at all); only tick-0 globals move, so a later tempo
change stays where it is; Loop/Jump/`loopPoint` index bookkeeping is remapped; and a sequence that already
carries a detectable trio is returned **byte-identical** (the NES export's `FD 30 04 | FE 01 00 | ... | E8`
inside its first 13 bytes is the measured example, as are the FF9/FF8 non-consolidated controls). A decoded
FF7 model that carries its own bytes is not touched at all: it re-encodes byte-exactly through
`encodePreservingSource`, and a real FF7 sequence already contains the trio.

Measured through the PSF-SPU-Player oracle, 4 s each, converted and arranged export
(`tools\psf_trace.ps1 -RequireAkao`; files/traces under `scratch/ff7export/matrix/`):

| export | before fix `detected`/`driver` | after fix `detected`/`driver` | key-ons / 4 s | voices ENVX>0 | renderFailed |
|---|---|---|---|---|---|
| 412 converted | 0 / 0 | **1 / 1**, tempo 28810 | 87 | 10 | 0 |
| 415 converted | 0 / 0 | **1 / 1** | 14 | 8 | 0 |
| 416 converted | 0 / 0 | **1 / 1** | 99 | 9 | 0 |
| 412 arranged | not run before | **1 / 1** | 87 | 10 | 0 |
| 415 arranged | not run before | **1 / 1** | 14 | 8 | 0 |
| 416 arranged | not run before | **1 / 1** | 99 | 9 | 0 |
| 105 converted (control) | **1 / 1** | 1 / 1 (not rewritten) | 21 | 5 | 0 |
| 131 converted (control) | not run before | 1 / 1 | 109 | 8 | 0 |
| 205 converted (control) | not run before | 1 / 1 | 175 | 13 | 0 |
| 409 converted (control) | not run before | 1 / 1 | 115 | 8 | 0 |
| 119 converted (control) | not run before | 1 / 1 | 59 | 6 | 0 |

Every one of those documents' **arranged** twin was exported and traced the same way and reports the same
`detected=1`/`driverType=1`/`renderFailed=0` (the arranged file is the same sequence with the baked program
numbers rewritten and the host bank untouched, so its key-on/ENVX figures equal the converted ones). One
crash that the matrix exposed in the largest documents (`205` here, `214`/`407`/`409 The Extreme` under FF8)
is **fixed and measured**. AddressSanitizer placed it in `core/src/edit/song_edit.cpp` (`exportSong`):
the encoded sequence was copied into the SOURCE program unconditionally, but an imported song's source is
the FF7 host container whose overlay is a 0x8000-byte PS-X EXE text - a converted FF8/FF9 sequence is
40-66 KB, so the copy overran the heap (`WRITE of size 65353` for 407, 55915 for 214, 44298 for 409 The
Extreme, 40575 for 205; the Release fail-fast codes 0xC0000374/0xC0000409 were this). Sequence sizes
between 0x8000 and 0x10000 overran the same buffer silently (131/402/317), which is why those files were
still correct - the container is rebuilt from the flattened image and the patched source program is thrown
away. The fix copies only when the sequence fits the source program, skips the redundant copy when the
container will be rebuilt from the flattened image (the file is byte-identical), and otherwise returns a
structured error instead of overwriting the heap. Measured after: **5 consecutive converted + 5 arranged
exports of each of 205/214/407/409 exit 0** with byte-identical file sizes to the known-good files
(205 548742/721215, 214 577657/720935, 407 577608/721026, 409 579523/720588 bytes) and each traced
`akaoDetected=1`/`driverType=1` with music (205 175 key-ons/13 voices, 214 190/7, 407 97/5, 409 59/3).
The ASan run of the pre-fix code fails deterministically in the new regression section
`tests/ff7_export.cpp` [4] (`exportSong` through a synthetic Prelude-shaped host); after the fix the same
test is 195 checks, 0 failures, 0 ASan errors.

The controls' key-on counts are unchanged by the fix because nothing about their playback was changed: the
normalisation is a no-op when track 1 already carries the trio (asserted per control in the test below).
The two arrangements of each lane-consolidated document are the same layout with the baked `A1` numbers
rewritten (`arrangeFf9SequenceOnFf7`), so they take the same path and are traced as twins.

**Regression checks that fail if the normalisation is removed.** `tests/ff7_export.cpp` (new,
fixture-gated on `FF9PSF/`/`FF8PSF/`, exits 3 without them) imports 412/415/416 and the controls, runs the
real export functions, wraps the bytes in a real PSF1 container, parses it back (CRC included) and asserts
from the exported program that track 1 passes a byte-faithful replica of the detector's rule — it does not
need the external PSF-SPU-Player checkout. `tests/akao_encode.cpp`'s `testInitialStateClusterNormalisation`
builds a model whose trio is on track 2 and asserts the serialised bytes move it to track 1's first bytes,
that the events are moved rather than copied, that a second layout is byte-identical, and that an
already-good sequence is left untouched. Measured: `ff7_export` 146 checks, 0 failures; `gate_g2_akao_roundtrip`
45/45.

## 13. Oracle caveats and open items

* **The audit clock is not the model clock.** The provider's traced wall time runs at **0.9611x** the
  converted timeline (same ratio across the six songs), so the note-to-key-on alignment fits a line per
  song. Sample identity, loop addresses, ADSR and pitch identity do not depend on it.
* **205's 20 unmatched converted notes and 7 unreachable keyed samples are the static 24-channel drop.**
  32 source tracks reduce to 24 (8 dropped, 75 source tracks dropped over 13 documents corpus-wide); the
  audit sees the real driver still keying the dropped parts. This is the documented >24-track limitation
  (§7 item 1), not a sample or pitch error: all 35 of 205's kinds are present in the bank, looped and
  tuned correctly.
* **416's pitch identity is 222/248 integer (worst 0.127).** 416's stream applies a per-track detune
  outside the art's unity key + multiplier, which the static identity formula cannot see; the
  converted-note direction — which reads the converted `0xD8`/`0xC0` state — matches 231/236. This is the
  same caveat FF8's §68.11 records for its own dense document, not a defect in the conversion.
* **Two `art-base` ADSR key-ons on 205** are a region whose composed envelope happens to equal the art's
  own bytes; the audit counts them as art-base because it accepts either provenance. 0 are unexplained.
* **The tie corpus count (78/108) came from a temporary instrumented build**, not from product code: the
  fix folds ties into their note, so the orphaned-tie count is not observable in the converted model
  afterwards. The measured example (307) and the regression check are the durable evidence.
* **The converted export is proven end to end on the lane-consolidated documents (§12) and their arranged
  twins**, plus the 105/409/119 controls traced there, and the id=0 counter-example. All 108 documents pass
  the structural export plan in [3]/[14] (max 48 programs, every record inside the spliced section), but
  not every document was traced; the Lead can extend the export-trace table by re-running §8's export block
  per song.
* **Mix fidelity is not claimed.** Region volume and drum attenuation/pan/reverb-on are baked into the
  converted stream (docs/79 §79.7.2 option A, docs/81), so a converted song's mix carries them; sample
  identity does not imply bit-exact mix fidelity and this audit makes no claim about it.
* **`FE 07` remains unbranched and the native FF9 output driver/catalogue remain deferred** (§7).
