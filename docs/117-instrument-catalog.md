# 117 — The instrument catalogue: one `instruments/` folder, keyed by the detected game

> **2026-11-13 folder correction (the user's request: fewer top-level folders).** The catalogue folder moved
> from the top-level `instruments/` into the portable library repository as `library/banks/`: the resolver
> now finds `library/banks/<game>.<kind>.json` first, the package ships it inside `library/`, and the old
> top-level `instruments/` folder is gone (still tried as a legacy fallback for old checkouts). Every
> `instruments/<game>.<kind>.json` path below describes the pre-move layout; the measurements and the design
> in this document are unchanged.

**Status: implementation round, 2026-10-21.** The per-game instrument definitions (names, General MIDI
numbers, drum flags, sample libraries) moved out of the game folders into one tracked `instruments/`
directory, and the portable package now ships them. This is the fix for the defect this document opens
with: on a published build, every instrument in the FF7 bank read `Program 0` … `Program 127`.

## 117.1 The defect, measured

The definitions used to be seven hard-coded relative paths into the working directory: `FF7PSF/instruments.json`,
`FF7PSF/names.json`, `FF4SNES/instruments.json`, `FF4SNES/names.json`, `FF5SNES/instruments.json`,
`FF5SNES/names.json`, `FF5SNES/sample_library.json`, `FF6SNES/sample_library.json`, `CTSNES/sample_library.json`.
They were read by eight different readers, each with its own path list and its own parent-directory
fallbacks. None of them was in the package, because the package deliberately carries no game directories
(dossier D9): `tools/package_dist.ps1` copies the exe and the Qt/MSVC runtime, and a packaged folder was
measured at **0 JSON files**.

Measured with the packaged exe, copied outside the repository, opening `101 The Prelude.minipsf` from a
separate songs folder with an empty `APPDATA` and `AKSEQ_INSTRUMENT_LIST_DUMP=1`:

```
instrument list: 128 row(s), names from the FF7 catalogue
  [ 0] 000  Program 0
  [ 1] 001  Program 1
  ...
```

The same run with `FF7PSF/instruments.json` and `FF7PSF/names.json` placed beside the exe read
`[0] 000 Sine Wave Mid`, `[1] 001 Bsine`, … — so the data was correct and merely absent from the build.
That is the exact question the user asked ("would the instrument definitions show on other people's
computers?"): in a source checkout yes, in the portable build no.

## 117.2 The layout

One tracked folder at the repository root. Every file is `<game>.<kind>.json`, where `game` is a driver
id this build emits from its **content** detectors and `kind` is what the file carries.

| File | Kind | Read by |
|---|---|---|
| `ff7.instruments.json` | `instruments` | mapping target catalogue, instrument pane (program names, GM patch/bank, drum flag) |
| `ff7.names.json` | `names` | FF7 articulation names (the bank's samples) |
| `ff4.instruments.json` | `instruments` | FF4 program rows (GM patch, drum flag) |
| `ff4.names.json` | `names` | FF4 sample-id names |
| `ff5.instruments.json` | `instruments` | FF5 library names + GM numbers (the user-maintained file) |
| `ff5.names.json` | `names` | FF5 audition-index names |
| `ff5.sample_library.json` | `sample_library` | FF5 library metadata (generated) |
| `ff6.sample_library.json` | `sample_library` | FF6 library names + metadata (generated) |
| `ct.sample_library.json` | `sample_library` | Chrono Trigger sample names, SHA-256 keyed (generated) |
| `ctpsx.sample_names.json` | `sample_names` | CT PSX sample names, SHA-256 keyed |
| `ff6psx.sample_names.json` | `sample_names` | FF6 PSX sample names, SHA-256 keyed |

The game ids are the registry's own (`config/driver.h`): `ff1/ff2/ff3` (NES), `ff4/ff5/ff6/ct` (SNES),
`ff7/ff8/ff9` (PS1 AKAO), `ff5psx/ff1psx/ff6psx/ctpsx` (PSX non-AKAO). Only the games with curated data
have a file today; FF8/FF9 instrument lists are read from the image itself, and the NES names are built
into the synthesized bank.

## 117.3 Selection: the user's file name never decides

Every input route already identified its game from content before this round, and that is what makes the
single folder safe when someone supplies a ROM/SPC/PSF from another site under another name:

| Input | Detection |
|---|---|
| NES ROM | ROM table signature — the header's own text is explicitly not the test |
| SNES ROM | driver image: FF4 = VCmdExec fingerprint + resolvable song catalogue; FF5 = the V3 driver image byte-for-byte; FF6 = note ladder + V4 headers, with the rearranged V4-CT variant |
| SPC | the snapshot's own header facts (FF4's eight in-range pointers vs FF5's V3 fingerprint) |
| PSF, AKAO | structural predicates, most specific first: FF8, FF9, then the general V1 decode for FF7 |
| PSF, PSX | pack structure plus a game predicate (Sony SEQ+VAB descriptor vs complete VAB; TOSE SNTp overlay address) |

The detector stamps the game id and every reader asks `config::instrumentCatalogPath(game, kind)` — so
the catalogue follows the detected game, not the file's name or extension. The data itself is keyed by
the game's internal numbering (FF7 by program number 0..127, FF4 by sample id, FF5/FF6 by library index),
which is a property of the game's own bank, so a re-dump or a different site's copy of the same game maps
correctly; the PSX manifests go further and join by SHA-256 of the sample bodies.

**A miss is empty, never another game's list.** That rule predates this document (FF6 names already
refused to name a foreign V4 image: "the honest answer there is NO NAME at all … rather than a wrong
name") and the resolver keeps it: an unknown game id resolves to no path and every caller falls back to
its placeholder.

## 117.4 The resolver (`config/instrument_catalog.h`)

`instrumentCatalogPath(game, kind)` returns the first existing file in this order:

1. `$AKSEQ_INSTRUMENT_DIR` — a semicolon-separated list, for checks and user overrides.
2. Directories registered by the caller. The Qt shell registers `<exe dir>/instruments` and its parents
   **before** the window is constructed, so a portable copy finds the folder beside `8Cetra.exe` whatever
   the current directory is.
3. `<working directory>/instruments` and the same under each parent (development runs, `ctest` whose
   working directory is the build tree, and the command-line tools).
4. The pre-migration location for the same pair, resolved against the working directory, so an older
   checkout keeps working and the fallback can be named in a report.

`readInstrumentCatalog(game, kind)` returns the bytes or an empty string. The directory list is set once at
startup, before any song is opened; no locking is provided or needed for that contract.

## 117.5 What changed

* **Moved** (git mv, history kept): the eleven files above, out of `FF7PSF/`, `FF4SNES/`, `FF5SNES/`,
  `FF6SNES/`, `CTSNES/`, `CTPSX/`, `FFAPSX/FF6/`.
* **New core module** `core/include/akseq/config/instrument_catalog.h`,
  `core/src/config/instrument_catalog.cpp`.
* **Readers rewired**: the FF4/FF5 driver name joins, FF6 sample-library names (two readers), the CT
  SHA-256 name manifest, the shell's FF4/FF5 name and patch reads, the FF7 target catalogue, and the
  startup names load (song-folder `names.json` still wins when the user has one; the bundled
  `ff7.names.json` supplies the default).
* **Package**: `tools/package_dist.ps1` copies `library/banks/` with the library repository into the package
  (step 3d since the 2026-11-13 move), includes `library/` in
  the source fingerprint, names it in `README-FIRST.txt`, and adds check [5]: the packaged app, run with a
  song from outside the package, must list the FF7 bank with a name from the catalogue. Check [5] fails on
  `Program 0` or on a missing `Sine Wave Mid`, so it is non-vacuous.
* **Tools**: every generator/namer writes and reads the new paths (`make_*_sample_library.py`,
  `make_*_slot_map.py`, `make_*_tuning.py`, `make_snes_sample_names.py`, `name_*`, `fill_*_gm.py`,
  `sample_namer.py`, `snes_sample_extract.py`).
* **Tests**: new `tests/instrument_catalog.cpp`, registered as **`gate_instrument_catalog`** — fixture
  free, because the catalogue is committed data: it asserts every migrated pair resolves and is non-empty,
  that the path is `library/banks/<game>.<kind>.json`, that a registered directory wins over the walk, that
  an unknown game resolves to nothing, and that the legacy table still names the pre-migration paths. The
  fixture-dependent tests that read these files now look for the new location and keep the old one as a
  fallback candidate.

## 117.6 Verification

**Measured 2026-10-21 in `build-catalog` (a session tree deleted on 2026-10-25); re-run in `build-ui`:**
`cmake --build build-ui --parallel`, `ctest --test-dir build-ui -R gate_instrument_catalog`, and
`tools/package_dist.ps1 -BuildDir build-ui`. The record below is the round's own measurement.

* `build-catalog` configured against Qt 6.12.0; full build zero warnings in `ui/`.
* `ctest --test-dir build-catalog` — every test, including `gate_instrument_catalog`.
* The packaged build: `tools/package_dist.ps1 -BuildDir build-catalog` (the canonical `build-ui` link was
  held by a running `akseq-qt` at packaging time), with its own checks [0]-[5].
* The machine-like probe above, repeated against the packaged copy from a neutral working directory and a
  throwaway `APPDATA`: the packaged exe lists the FF7 bank by name with no repository directory present.

## 117.7 Limits and open items

* **No bank fingerprint yet.** A list is selected by the detected game id. The detectors are content-based,
  but two families share a driver: the FF7 predicate is the general AKAO V1 decode, and FF4's ROM probe
  identifies the V1 driver plus a song catalogue rather than the cartridge title. A *different* game
  carrying that driver would therefore be offered FF7's (or FF4's) names. The next step is a bank
  fingerprint in each catalogue header (the PSX `sample_names.json` files already carry `game` and a
  SHA-256 join), applied only on a match with placeholders on a mismatch.
* **The app's Export Manifest still writes beside the song**, not into `library/banks/`; that is deliberate
  (it is the user's edit file for that song) and the reader looks for `ff7.manifest` beside the migrated
  catalogue as well as `instruments.manifest` beside an old one.
* **FF8/FF9 need no catalogue** — their instrument lists are decoded from the image and shown as the
  song's own instruments.
* The untracked PSX research lists (`CTPSX/psx_instruments.json`, `FFAPSX/FF6/psx_instruments.json`) are
  not part of this move: their importer wiring is still proposed work (docs/111 §7).
* The historical docs in this folder still name the old paths in prose, because they record the rounds
  that used them; this document is the current map.
