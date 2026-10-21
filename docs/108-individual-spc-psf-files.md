# Individual SPC and PSF files: one file, only the samples it encloses (docs/108)

Status: implemented 2026-10-20. This document is the design and verification record for one user
request; the measurements are in §7.

## 1. The request

The user, verbatim:

> Hello, can we please start supporting individual SPC files PSF files? (without psflibs), the
> difference being that the PSFLibs missing will force the samples to come from the PSF's. Entire sample
> collections can come from ROMs and mini psf/psflibs/ISO's (we don't support importing ISOs yet but we
> will soon) and individual SPCs and PSFs will only take the sample libraries from those files.
>
> You can note on the status bar at the bottom of the application when a song is loaded saying
> "Loading SPC/PSF File, only using enclosed samples. For full sample library, open minipsf, ROM or ISO"
> (well, you can word it better than that to fit but yeah)

Read as three deliverables:

1. An individual `.spc` or `.psf` file must be openable as one file, with the samples it plays taken
   from inside that file - no separate sample collection required.
2. When a PSF still names a `.psflib` that is not beside it, the missing library must not be a dead
   end: the file's own enclosed data is what plays (and if the file cannot play alone, the refusal must
   say which library is missing and why).
3. The status bar must say, while such a song is loaded, that only enclosed samples are in use and
   where a full sample library comes from.

## 2. What already worked, and the three gaps

Before this round the open path's support was uneven (the inventory is in `docs/54` and the code's own
comments):

| Input | Loaded before? | Samples from | Gap |
|---|---|---|---|
| FF7 MiniPSF + `Final Fantasy 7.psflib` | yes | the psflib image | - |
| FF9 `.psf` (108 files, no `_lib`) | yes | the file's own image | no way to pick ONE file, no notice |
| FF1 Origins PSF (inline VAB) | yes | the file's own image | same |
| FF8 self-contained `.psf` | yes | the file's own image | same |
| FF5 PSX / FF6 PSX / CT PSX overlay `.psf` | only with its psflib | the psflib image | a missing psflib was a hard failure |
| FF5 / FF6 / Chrono Trigger lone `.spc` | yes | the snapshot's own ARAM | no notice |
| FF4 lone `.spc` | **refused** | - | FF4's import was ROM-only |

So the gaps were exactly: the single-file **entry point**, the **tolerant `_lib`** load, the **FF4
snapshot** route, and the **status-bar notice**.

## 3. The single-file entry point

`OpenChoiceDialog` had three cards - FC/NES ROM, SFC/SNES ROM or `.spc`, PSX folder. The PSX card
opens a FOLDER; a lone `.psf` was reachable only by putting it in a folder, and the SFC/SNES card's
`.spc` branch discarded `openSpc`'s error, so an unsupported snapshot failed silently.

Added a fourth card, `FILE`, with the user-facing text `open.file` /
`open.file.desc`:

- filter `io.filter.individual` = `*.spc *.psf *.minipsf`;
- extension `.spc` routes to `openSpc` (the SNES snapshot route, which now includes FF4);
- every other extension routes to `openSong` (the PSF route, which decides by magic whether the file
  is a PSF);
- a failure is reported through the existing `status.load.failed` sentence, with the loader's own
  detail. The SFC/SNES card's `.spc` branch now reports its error the same way.

The two stale card labels were corrected on the way: `open.folder` said "FF7. FF8 and FF9 coming
soon" and `open.rom` said "FF5 .spc. FF6 coming soon" although both had shipped.

## 4. A PSF whose `_lib` is not beside it

`akseq::psf::loadChain` is the strict resolver: `_lib`/`_lib2.._lib10` must resolve to sibling files,
in deepest-first order, and a missing sibling is `Code::LibMissing`. That contract is correct for a
NORMAL set and stays (tests/psf_robustness pin it).

Added, next to it:

```cpp
struct ChainLoadReport { std::vector<std::string> missingLibraries; };

Result<std::vector<Psf>> loadChainAllowMissingLibraries(
    const std::filesystem::path& psfPath, ChainLoadReport* report = nullptr,
    int maxDepth = kMaxLibDepth);
```

- a `_lib` naming an absent sibling is **skipped and reported**;
- everything else stays strict - a library that exists but is corrupt, a reference that leaves the
  directory (CORE-10), and depth overflow all still fail;
- with one library missing the chain is `[present library, self]`; with nothing resolvable it is
  `[self]`, which is the individual-PSF case: the file's own flattened image is what plays.

`MainWindow::openSong` tries the strict load first and falls back to the tolerant one **only** on
`LibMissing`, so a normal set's behaviour is unchanged. It also keeps a `ChainLoadReport` for the rest
of the load and appends a sentence naming the missing file to any later importer refusal, so an
overlay-only file (Chrono Trigger PSX's 1-2 KB `.psf`s, whose driver and samples live in `ct.psflib`)
now says:

> ... this file names ct.psflib as its library, which is not beside it, so only the samples it
> encloses could be used

instead of the old bare `chain: LibMissing`. The chain-error sentence itself now carries the library
name too, which it used to drop.

## 5. An individual FF4 `.spc`

FF4 was the one SNES family whose lone snapshot was refused ("FF4 music opens from its ROM on this
card; a single .spc has no song table, so the song cannot be identified yet"). Neither fact is actually
needed:

- **The song needs no identification to play.** The driver has already loaded it; its eight track
  pointers are at ARAM `$2000`, and `decodeSpcToFf7` walks exactly that.
- **The samples are in the file.** The driver keeps its runtime loaded-sample record table at ARAM
  `$1F00` (docs/24 section 4.0): 16 records of `(u16 start, u16 loop)`, terminated by `0xFFFF`. The
  `k`-th record is the sample program `0x40 + k` selects (verified 69/69 against the cartridge's
  per-song sample manifest for the records the manifest covers; docs/24's six documented manifests
  are the cross-check).

Added `play::buildFf4SpcBankForImport(std::span<const std::uint8_t> spc, std::string* detail)`:

- reads the `$1F00` records, decodes each BRR stream from the snapshot's own ARAM (`decodeBrr` stops
  at the END block), and transcodes it through the same `transcodeSnesBrrSample` pipeline the auto
  bank and the CT slot bank use - so the tune, envelope and loop handling are the family's, not a
  parallel copy;
- loop points are **read** (`loop > start` = loop at `loop - start` bytes, a whole number of 9-byte
  BRR blocks); a record with `loop == start` is a one-shot; an impossible loop field is counted and
  the row becomes a one-shot rather than a click;
- `programMap[0x40 + k] = k`, `programMapIsPerSong = true`. The converter, given no ROM manifest, emits
  the raw `0x40 + k` operand (its documented "no manifest" path), so the program selects the record;
- names are `Sample NN`: a snapshot does not carry the ROM's per-sample name/tuning tables, so no name
  or tuning is invented. The detail line says so, and says the tune is the default unity key.

`MainWindow::openFf4Spc` is that route: decode, build the bank first (the converter's program mode
follows the bank that will play), convert, resolve the output target (ff4, same-system, so no mapping
modal), load the FF7 host image like the other SNES routes, play through the snapshot bank, publish
the document, and refresh.

## 6. The status-bar notice

A second **permanent** status-bar label (`enclosedSamplesNotice_`), beside the audio-health warning,
for the same reason that one is permanent: the property stays true for as long as the document is
loaded, while the loaded-song summary is itself a `showMessage` with no timeout, so a timed notice
would be replaced before it was read.

Shown when the loaded document's samples can only be what the file encloses:

| Load | Notice | Why |
|---|---|---|
| `.spc` opened as a file (FF4/FF5/FF6/CT) | **shown** | the snapshot's captured ARAM is the whole sample set it has |
| `.spc` synthesised from a ROM | hidden | the cartridge IS the full library; the user already opened it |
| PSF with no `_lib` (`psfSelfContained_`) | **shown** | self-contained by construction (FF9, FF1 Origins, self-contained FF8, exported FF7) |
| PSF whose `_lib` was missing (tolerated) | **shown** | only the file itself is available |
| PSF whose `_lib` chain resolved | hidden | the full sample bank is beside it |
| ROM / NES / new song | hidden | not a single-file load |

The sentence (`status.enclosedSamples`, English and Japanese):

> SPC/PSF file: enclosed samples only - open a minipsf, ROM or ISO for the full library

The full sentence is also the label's tooltip, so a narrow window clips the visible text but not the
meaning. The state is recomposed in `refreshFromModel` (the one function every load ends in) from the
document kind and the PSF chain size, and the document kind is now published *before* that refresh in
every SPC route - publishing it afterwards made the notice describe the previous load.

## 7. Verification

### 7.1 New core tests

- `tests/psf_library_optional` (fixture-free, synthetic files): 34 checks - strict `LibMissing`
  regression, tolerant `[self]`, reported tag, `[lib2, self]` ordering, flatten round trip, corrupt
  library still refused, `..` traversal still refused, depth overflow still refused, order identical
  to strict on a fully-resolved chain, report clearing/reuse.
- `tests/ff4_spc_import` (fixture-gated, SKIP exit 3 without `FF4SNES`): 75 checks - the `$1F00`
  record table read on real snapshots, the bank built from it, `programMap[0x40+k] == k`, every
  decoded `ProgramChange` operand resolving through the bank, loops read from the table, the
  cartridge-order evidence for The Prelude (records 0-2 = cartridge samples 4, 1, 7, manifest 4, 1, 7)
  and a 69-snapshot sweep, plus a cleared-table snapshot refusing with a detail sentence and no crash.

### 7.2 New shipping-path check

`--selftest-individual` (`individualFileSelfTest`) drives the real entry points and reads the session
and the notice back: a lone FF4 `.spc`, an FF5 `.spc`, a CT `.spc`, a self-contained FF9 `.psf`, a
crafted self-contained PSF whose tag section names a missing `.psflib` (written to
`scratch/selftest-individual/`), the CTPSX overlay whose real library is absent (must refuse and name
`ct.psflib`), and a fully-resolved FF7 MiniPSF + psflib set (notice must be hidden). Registered in
`tools/selftests_all.ps1`.

### 7.3 Measured

All numbers below were taken from a clean worktree at the feature commit (`git worktree add` from the
shared tree, which was carrying another workstream's in-flight edits; the canonical `build-ui` link
was also blocked by a running `akseq-qt.exe` holding it, so the worktree was the honest place to run
the suite - the same procedure docs/89 records).

- **`tests/psf_library_optional`**: `checks: 34 passed, 0 failed`, exit 0.
- **`tests/ff4_spc_import`**: `checks: 75 passed, 0 failed`, exit 0, 0.5 s. Bank figures measured:
  The Prelude 6 rows (4 looped, 2 one-shot, 37,760 SPU bytes), 02 Red Wings 6 (4/2, 33,040),
  08 Fight 1 7 (4/3, 27,296), 43 The Final Battle 10 (6/4, 40,048); every decoded `ProgramChange`
  operand resolves (`0x40..0x42` Prelude, up to `0x46` on the others). Corpus: 69 FF4 snapshots, 65
  located in the cartridge (the other four are duplicates/effects dumps), 0 record-order failures,
  0 manifest misses for the music snapshots, 64 decoded / 1 refused. The refusal cases (cleared
  `$1F00` page, terminator-first table, truncated file) return null with a detail sentence.
- **`ctest` (clean worktree at the feature commit)**: `136/136 tests passed, 0 failed` (the first pass
  under a simultaneous canonical build had `test_spu_quality` and `test_ring_buffer` fail on
  machine-load timing; both pass when re-run alone, 0.48 s / 0.03 s). `ct_snes` initially failed
  because the SHARED `CTSNES/sample_library.json` was being edited by another workstream at that
  moment; re-run against a pristine copy of the tracked fixture it passes, 156/156 checks.
- **`ctest` (canonical `build-ui`, after the process holding the link exited)**: `136/136 tests passed,
  0 failed`, 100.5 s - including the two new tests, `gate_psf_robustness`, `loc_catalog`, and
  `ct_snes` against the then-settled shared fixture.
- **`tools/selftests_all.ps1`**: `14 run, 0 failed, 0 skipped` against the clean-worktree build AND
  against canonical `build-ui`, including the new `selftest-individual` row and every pre-existing flag.
- **The canonical binary the launcher names** (`build-ui\ui\akseq-qt.exe`, `run-cetra.ps1`): rebuilt
  after the stale process holding the link exited - `--selftest-individual` 7/7 PASS, targeted ctest
  6/6 (new tests + gates), `--ui-strings` 77/77 en+ja; its individual-FF4-`.spc` screenshot is
  byte-identical (sha256 `C4023352...`) to the packaged build's, so both binaries carry the same
  feature.
- **The packaged binary the user launches** (`dist\8Cetra\8Cetra.exe`, promoted from the clean-worktree
  package at commit `87ca9f9`, zip `8Cetra-87ca9f9-win64.zip`, sha256 `AE977F54…3B6D`):
  `--selftest-individual` 7/7 PASS (exit 0), `--ui-strings` 77/77 in `en` and `ja`, and the
  individual-FF4-`.spc` screenshot was looked at with the notice on the status bar. What the checks
  would do if the change were absent: the FF4 case fails (the old `openSpc` refused a lone FF4
  snapshot), the crafted missing-lib PSF fails at `chain: LibMissing`, and `status.enclosedSamples`
  would be an unresolved key that `--ui-strings` reports as such.
- **`--selftest-individual`** transcript (7 cases):
  ```
  PASS individual ff4spc: driver=ff4 tracks=8 notes=873 bankRows=6 notice=shown
  PASS individual ff5spc: driver=ff5 tracks=8 notes=1600 bankRows=18 notice=shown
  PASS individual ctspc: driver=ff6 tracks=8 notes=223 bankRows=16 notice=shown
  PASS individual ff9psf: driver=ff9 tracks=8 notes=776 bankRows=24 notice=shown selfContained=yes
  PASS individual psf-missing-lib: driver=ff9 notes=776 bankRows=24 notice=shown selfContained=yes
  PASS individual psf-overlay-refused: loaded=no error="... a .psf whose _lib did not resolve cannot
       be converted; this file names ct.psflib as its library, which is not beside it, so only the
       samples it encloses could be used"
  PASS individual ff7psf-with-lib: driver=ff7 notice=hidden selfContained=no
  individual: PASS
  ```
- **`--ui-strings`**: `77 of 77 resolved PASS` in `en` and in `ja` (was 73; the four new keys are
  `open.file`, `open.file.desc`, `io.filter.individual`, `status.enclosedSamples`). The notice resolves
  to the user's sentence in both languages.
- **`--selftest-ui`**: `ui self-test: PASS`.
- **Screenshots looked at** (not merely captured):
  `docs/images/individual-file-open-card.png` — the Open modal with the fourth `FILE` card;
  `docs/images/enclosed-samples-notice-ff4-spc.png` — an individual FF4 `.spc` playing (8 tracks,
  873 notes, ARAM SNES/SFC 27K/64K) with the notice on the status bar;
  `docs/images/enclosed-samples-notice-ja.png` — the same file and notice in Japanese;
  and the negative shot (`scratch/shots/lead/108-ff7-minipsf-with-lib-v2.png`, gitignored): a
  MiniPSF + `Final Fantasy 7.psflib` load with **no** notice, which is the honesty check for the
  rule table in §6.
- **Build warnings**: the only compiler warnings in the clean build are two pre-existing ones outside
  `ui/` (`akao_track_consolidate.cpp` C4804, `nes_ff3_diag.cpp` C4456); `ui/` is warning-free by
  `/WX`, so a new UI warning would have failed the build rather than being reported.
- **Packaging**: the canonical `build-ui` link was blocked for a while by a running `akseq-qt.exe`
  holding `ui\akseq-qt.exe` (`LNK1104`; AGENTS.md §7: report, never kill). While it was blocked, the
  suite ran in a clean worktree at the feature commit (the docs/89 procedure) and the verified package
  was built there. When the holding process exited, `build-ui` relinked and the canonical binary was
  re-verified as above; the promoted package is the clean-worktree one at `87ca9f9`, which is the
  commit this round delivers. The worktree was removed after promotion so the tree is left with one
  build tree.

## 8. Limits, named

- **An overlay whose library carried its driver and samples cannot play alone, and does not pretend
  to.** The refusal names the `.psflib` and says the enclosed data was all that could be used.
- **FF4 snapshot banks are the per-song loaded subset**, not the cartridge's 22 instruments: an SPC
  contains the samples the driver had uploaded, which is the right set for the song and a smaller set
  than the cartridge. Records past the song's manifest (stale cache entries) are mapped to their own
  slots; programs the song uses are covered.
- **FF4 snapshot rows are untuned and unnamed** beyond `Sample NN`: the per-sample tuning byte and the
  sample names live in the cartridge tables, not in a snapshot. Melodic intervals are right; the
  absolute pitch of a row can be corrected with the mapping modal's transpose column.
- **PSF2 / SSF / DSF remain out of scope** (docs/01, docs/02): PSF1 has no separate sample section, so
  "enclosed samples" always means the flattened PS-X EXE image's own bytes.
- **ISO import is not implemented** (the user's own "we don't support importing ISOs yet but we will
  soon"); the notice names it as a future full-library source.
