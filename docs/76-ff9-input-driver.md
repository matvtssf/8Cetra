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
| Headless modes | `tools/psfinfo/main.cpp`: `--ff9-import`, `--ff9-render`, `--ff9-no-merge`, `--ff9-library` |
| App wiring | `ui/shell.cpp` (`openSong` FF9 branch, mapping modal, `dialogForCheck("ff9map")`), `ui/command_line.cpp` (shot-dialog help), `locales/en.txt` + `locales/ja.txt` (three status keys) |
| Capacity/library groundwork | `censusFf9Document()` in the importer + `psfinfo --ff9-library` (docs/75's census) |

The public API is the FF8 twin's: `looksLikeFf9Image`, `importFf9(image, imageVma, options)` →
`Ff9Import { Sequence, AkaoBank, Ff9ImportStats, programArtIds, instrumentRows, programRow }`,
`arrangeFf9BankOnFf7`, and `Ff9ImportOptions { mergeEmptyTracks = true, maxSeconds = 0 }`. Plus the
census entry point `censusFf9Document`.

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
  changes; drum notes become programs on mapping row 300. `105` renders 2,992 region notes and 1,002
  drum notes through 40 programs.
* The song's collection becomes one contiguous synthesized bank (ADPCM copied verbatim, addresses
  recomputed, composed ADSR registers, unity key, cents fine tune). Every real sample of the collection
  is copied, not only the used ones.
* Loops are unrolled in execution order (counted loops expanded, forward jumps followed, alias jumps
  inlined); >24 tracks are merge-with-handoff-resets when the option is on, otherwise alias-first drop.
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
| Builds clean | `ninja -C build-check` (all targets) on 2026-10-17: **zero warnings from `ui/`, `core/`, `tools/` and `tests/`**, except one **pre-existing** `C4456` in `tests/nes_ff3_diag.cpp` (a file this round did not touch). `build-check` was used because the user's running `akseq-qt.exe` (PID 45324) holds `build-ui\ui\akseq-qt.exe`; killing it is forbidden, so the second tree was configured with the same generator/prefix and packaged instead. |
| Every test passes | `ctest --test-dir build-check`: **93/93 passed**, including `ff8_import` and the new `ff9_import` (2.19 s). `ff9_import` itself reports **1,785 checks, 0 failures**: 108/108 documents import; per-document sequence/bank invariants; the 416/119/209 corner documents; the census totals; the arrange redirection; and a 2-second real-Player render of 105 with RMS above the noise floor. |
| All 108 import from the tool | `psfinfo --ff9-import` over `FF9PSF\*.psf` (PowerShell loop): **108 ok, 0 fail**, 1.6 s total. |
| It makes sound | `psfinfo --ff9-render "FF9PSF\105 Vivi's Theme.psf" scratch\ff9\vivi.wav 20`: `peak 7074, RMS 1278.3`, WAV written. |
| The census reproduces docs/75 | `psfinfo --ff9-library FF9PSF`: **108 documents, 10,240 arts, 7,720 regions, 2,033 unique sample payloads, 28.54 MiB per-song / 25.42 MiB unique (10.9 % saving)** — the numbers `tests/ff9_import.cpp` asserts. |
| The song opens and draws | `akseq-qt.exe "FF9PSF\105 Vivi's Theme.psf" --screenshot shots\ff9-song.png --exit-after 3500`: **looked at** — title `105 Vivi's Theme.psf`, 22 tracks, 1,611 notes, tempo 85 BPM, 4/4, ARAM `55K/512K`, notes drawn in rows. |
| The modal is real and photographable | `--shot-dialog ff9map --shot-dialog-dir shots`: **looked at** — instrument rows `#0..#9` (scrolls to 16 slots + kit), TRANSPOSE column, INPUT/OUTPUT audition buttons, and the merge switch checked at the bottom right. |
| The >24-track path works in the shell | `AKSEQ_FF9_NO_MERGE_DEMO=1` + `416 Final Battle.psf --screenshot shots\ff9-416-nomerge.png`: **looked at** — 24 tracks, 1,584 notes, 6:04 (the 354 s tag), the 32-source-track song reduced to 24 with the reimport path exercised and no crash. |
| Selftests | `--selftest-dividers`, `--selftest-ui`, `--selftest-transport` → exit 0; `--selftest-edit "<FF7 song>"` → PASS exit 0; `--selftest-nes-import --nes-rom "<FF1 .nes>"` → PASS exit 0; `--selftest-snes-modal --rom "<FF4 .sfc>" --spc "<FF4 .spc>"` → PASS exit 0; `--selftest-reverb-bank --rom "<FF4 .sfc>" --snes-song 1 --replace-bank` → PASS exit 0; `--selftest-songlist-preview` (added 2026-10-18 with the FF8/FF9 preview fix) → exit 0, ff7/ff8/ff9 all `PASS: the preview produced audio`. (These flags need their fixture arguments; without them they correctly report "nothing to measure" and exit 1 — which is why the earlier fixture-less run is not the bar.) |
| `--ui-strings` in both locales | `--locale en --ui-strings` and `--locale ja --ui-strings`: exit 0, 65/65 keys resolved (the package step prints the same count); the three new `status.ff9.*` keys are in both catalogues. |
| Packaged | `tools/package_dist.ps1 -BuildDir build-check`: promoted `dist\8Cetra\8Cetra.exe`, **24 files, 34.8 MB**, zip `8Cetra-<hash>-win64.zip` (14.9 MB) with its SHA-256 printed. The package rebuilds and its own check step resolves the UI strings. |
| The committed HEAD itself builds, not just the shared working tree | A fresh `git worktree` at the commit (`9334d0d`) configured and built `akseq-qt`, `psfinfo` and `ff9_import` with **exit 0** — this matters because the shared working tree also holds another agent's uncommitted UI work, so the commit had to be proved on its own. |
| The packaged binary carries FF9 | `dist\8Cetra\8Cetra.exe "FF9PSF\105 Vivi's Theme.psf" --screenshot shots\ff9-packaged.png --exit-after 3000`: exit 0, and the screenshot (looked at) shows the same 22-track/1,611-note song, tempo 85, 4/4, ARAM `55K/512K`. The package was produced from the clean HEAD worktree build (`8Cetra-9334d0d-win64.zip`), so it does not contain the other agent's in-flight edits. The user's *currently running* `build-ui\ui\akseq-qt.exe` is stale and cannot be relinked while it runs; `run-cetra.cmd` rebuilds it from these sources on the next launch. |

## 7. Known limitations (honest, counted)

1. **No dynamic channel allocation.** The >24-track model is merge-or-drop. **11 of the 14** documents
   with more than 24 source tracks cannot be merged (their parts overlap); the importer reports
   `mergeFailed` and keeps the 24 busiest, and `416` renders that way (screenshot above). The real
   answer is the FF9 allocator, which is a separate design round.
2. **`FE 07` is not branched** (34 events, all in `416` and a few others). Consumed, counted, fall
   through. A PSF-SPU-Player trace would settle whether the CPU condition is taken in playback.
3. **The length tag is a cap, not a model.** Songs whose tag is shorter than the execution-order
   expansion are cut where the set says to stop; songs without a tag keep their control-flow length.
   The measurement behind the choice is §5.
4. **Region volume (byte 7), drum attenuation (byte 6) and pan** are parsed and not mapped; the FF7
   articulation has nowhere to put them, same as FF8.
5. **The `E1`/`E2`/`E4`/`E5` events' semantics** are unknown; only `E6` occurs (9 events, one song) and
   its width is consumed. `FE 0E/0F` (PATTERN/END_PATTERN) never occurs; their widths are inherited and
   marked [UNVERIFIED] in `docs/71`.
6. **No FF9 output driver, no native FF9 player, no sample catalogue names, no FF9 export path.** The
   user's scope; `docs/75` §9 lists them as deferred with the design hooks.
7. **The library browser is deferred.** What shipped is the census and its deterministic content hashes
   (`psfinfo --ff9-library`), plus the data model in `docs/75`. The UI grouping/search/assignment is a
   scoped follow-up, not a half-built feature.
8. The `416 Final Battle` text appendix (docs/69 §3) is ignored; the test opens 416 and asserts the
   import reads only declared structures.

## 8. Reproduction

```powershell
cd C:\AI_Work\Akao_Sequencer
. .\tools\devshell.ps1
cmake -S . -B build-check -G Ninja -DCMAKE_BUILD_TYPE=Release `
      -DCMAKE_PREFIX_PATH=C:/Qt/6.12.0/win64_msvc2022_64
pwsh -File tools\ninja_locked.ps1 -BuildDir build-check
ctest --test-dir build-check --output-on-failure
.\build-check\tests\ff9_import.exe
.\build-check\tools\psfinfo.exe --ff9-import "FF9PSF\105 Vivi's Theme.psf"
.\build-check\tools\psfinfo.exe --ff9-render "FF9PSF\105 Vivi's Theme.psf" scratch\ff9\vivi.wav 20
.\build-check\tools\psfinfo.exe --ff9-library FF9PSF
.\build-check\ui\akseq-qt.exe "FF9PSF\105 Vivi's Theme.psf" --screenshot shots\ff9-song.png --exit-after 3500
.\build-check\ui\akseq-qt.exe --shot-dialog ff9map --shot-dialog-dir shots --exit-after 3000
pwsh -File tools\package_dist.ps1 -BuildDir build-check
```

The fixture directory is `FF9PSF/` (never committed); `AKSEQ_FF9_DIR` overrides it for the test, and the
test exits 3 (CTest SKIP) when it is absent.
