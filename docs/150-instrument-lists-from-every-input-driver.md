# 150. Real instruments and drum kits from every input driver (the "instrument 0" report)

**Written 2026-10-26.** The user's report, verbatim:

> *"all input drivers (mostly SPC) need to be evaluated to see if there's instruments. Right now there's
> instrument 0 because none of the samples in ActRaiser (N-SPC) or some other drivers are not creating
> single sample instruments, or drum kits like it should be. FF4/5/6 are definitely an example of what
> should be done, and CT is an example of what the drumkits should look like."*

Read literally: after importing from these drivers the Instruments/Samples tabs (and the track rows the
Player names) must show the bank's REAL instruments - one single-sample instrument per sample where the
driver has no curated program->instrument map - and drum rows where the source has percussion. FF4/FF5/FF6
are the reference for the single-sample shape; Chrono Trigger is the reference for the kit shape.

---

## 150.1 What was measured, on the binary the user runs

`AKSEQ_INSTRUMENT_LIST_DUMP=1` prints the Instruments list the panel actually built. Run on the packaged
`dist\8Cetra\8Cetra.exe` BEFORE the change (it is byte-identical to the `build-ui` link at the time):

| Input (shipping load path) | instrument rows BEFORE |
|---|---|
| `--spc ActRaiser1and2\1\01 Opening.spc` | **0** |
| `--rom ActRaiser1and2\1\ActRaiser (USA).sfc --snes-song 0` | **0** |
| `--spc SMW\004 Title.spc` (Super Mario World) | **0** |
| `--spc SD3SNES\201 Left-Handed Wolf.spc` | **0** |
| `--spc SMRPGSNES\101 Happy Adventure, Delightful Adventure.spc` | **0** |

Zero rows is the "instrument 0": the pane showed no instrument at all, so the only number anywhere was the
program/row number the track happened to carry. The Samples tab was never empty - the samples decoded - which
is why this reads as "none of the samples ... are not creating single sample instruments" rather than as a
sample-import failure.

---

## 150.2 The cause, in code

`InstrumentPanel::rebuildList` (ui/instrument_panel.cpp) decides whose list it is, in this order
(`listedPrograms`):

1. the bank declares `instrumentLayout` -> one row per layout entry;
2. else the bank carries articulation names AND `programMapIsPerSong` -> one row per articulation (FF6);
3. else the bank carries articulation names -> **walk `programMap`** and list the programs it names;
4. else -> the model's 128 programs (FF7 catalogue).

The N-SPC and Suzuki builders fill `articulationNames` (they must - the track rows name the game's own
samples from them) but deliberately leave `AkaoBank::programMap` EMPTY. That is not an omission: their
bridge emits the bank's ROW INDEX in the `0xA1` program operand (`ninspc_to_akao.cpp`,
`suzuki_to_akao.cpp` build the operand from `maps.programMap[songProgram]`), because AKAO's one-byte
program operand has to survive the driver's own BGM base. The TRUE maps live in `NinSpcBankMaps` /
`SuzukiBankMaps` - structs beside the bank, consumed by the bridge and by the Player - so
`AkaoBank::programMap` is empty on purpose and `articulationForProgram` falls back to the FF7 modulo, which
is the identity for a row index and therefore correct for playback.

The panel, however, took branch 3 and walked the empty map: **0 rows, for every N-SPC and Suzuki import.**
Nothing else was wrong with those banks - 34 articulations were decoded for ActRaiser 1 "Opening", with names
and drum rows, and they were simply never listed.

Why not branch 4 (128 FF7 programs)? Because the bank DOES carry names; branch 3 is entered first, and it is
the right branch for FF4/FF5 (their `programMap` is the bank's own property). The missing piece was that an
N-SPC/Suzuki bank never declared what its instruments are, which is exactly what `instrumentLayout` exists
for (config/instrument_layout.h, docs/144).

---

## 150.3 The fix

### 150.3.1 `AkaoBank::instrumentLayout` for the two snapshot builders (core/src/play/snes_auto_bank.cpp)

`appendSingleSampleInstrument(bank, name, drum, pan)` appends one layout entry as each articulation row is
appended, in both `buildNinSpcBankForImport` and `buildSuzukiSpcBankForImport`:

* name = the row's own name ("Instrument N" / "Drum N" - the same string `articulationNames` carries, so the
  list cannot disagree with the track rows);
* one region, `articulation` = the row index: key range **0..127 for a melodic row** (these drivers pitch a
  melodic instrument by note across the whole keyboard - the "one instrument, one sample, whole keyboard"
  description FF4/FF5/FF6 already present) and the kit piece's **own single key for a percussion row** (the
  driver reaches a kit piece from ONE note byte: N-SPC's decoded percussion note is
  `percussionKeyBase + slot` = the same `naturalKey` the bank builds the row for, and Suzuki's bridge emits
  `60 + noteIndex`, so the region states the note the piece answers rather than claiming the keyboard);
* `drum = true` for a percussion row: N-SPC passes `naturalKey >= 0`, which only the drum passes set;
  Suzuki passes `percussionIndex >= 0`, its kit-row marker; the region pan is Suzuki's own kit-entry pan
  (`entry.pan < 0x80`), 64 where the source states none.

### 150.3.2 `BankInstrumentLayout::drum` and the model (core/include/akseq/config/instrument_layout.h,
core/src/config/instrument_model.cpp)

The flat model had no way to say "this instrument is a kit piece": its only evidence is the NAME, and
`config::inferInstrumentKindFromName` reads a game's sample-library words (`snare`, `kick`, `maracas`, ...),
not the word "Drum" (no such family key exists - checked). An N-SPC/Suzuki snapshot carries no library, so
its percussion rows could never be classified. The bank that DECLARES the grouping already knows which rows
the driver reaches through its percussion path, so it says so: `BankInstrumentLayout::drum`, and
`modelFromBank` marks such an instrument `InstrumentKind::Drum` with `drumNote = kDrumNoteAny` ("percussion,
unspecified" - the source states no GM note and no name to derive one from). The default is `false`, so
every existing layout (FFX's WD bank) and every empty-layout path is untouched.

### 150.3.3 What was NOT changed

* `programMap` stays empty for both families - setting it would double-map the bridge's row indices in
  `Player::resolveProgram`.
* No UI code changed. The panel already renders a declared grouping (it is what FFX uses); the defect was
  purely that two banks had nothing to declare.
* The Players' / bakes' drum detection by name is unchanged: `target_bake.cpp`'s `percussionRows` still
  classifies by the sample library's words, which is right for FF4/FF5/FF6 and has nothing to claim for an
  N-SPC snapshot. The kit is visible in the model and the pane; a bake that wants a kit from an N-SPC song
  needs a mapping decision the user has not made (open item 150.6).

---

## 150.4 The per-driver table

Every "after" number below is from `build-ui\ui\akseq-verify.exe` (the same objects, linked under another
name because the user's `akseq-qt.exe` was running - `tools/build_verify_exe.ps1`) with
`AKSEQ_INSTRUMENT_LIST_DUMP=1`; the "before" numbers are from `dist\8Cetra\8Cetra.exe`, which predates this
change.

| Driver / input | Bank builder | `instrumentLayout` before -> after | list rows before -> after | kit rows | verdict |
|---|---|---|---|---|---|
| N-SPC `.spc`, ActRaiser 1 "01 Opening" | `buildNinSpcBankForImport` | 0 -> 34 | **0 -> 34** | 2 (`Drum 0`, `Drum 1`) | fixed |
| N-SPC ROM, ActRaiser 1 song 0 | same (synthesized snapshot) | 0 -> 54 | **0 -> 54** | (in the 54) | fixed |
| N-SPC ROM, Super Mario World song 0 | same (cartridge route) | 0 -> 28 | **0 -> 28** | (in the 28) | fixed |
| N-SPC ROM, Super Mario All-Stars song 0 | same (cartridge route) | 0 -> 26 | **0 -> 26** | (in the 26) | fixed |
| N-SPC `.spc`, ActRaiser 2 "08 Stage Clear" | same | 0 -> 14 | **0 -> 14** | 2 (`Drum 0`, `Drum 1`) | fixed |
| N-SPC `.spc`, Super Mario World "04 Title" | same (Earlier dialect) | 0 -> 27 | **0 -> 27** | 0 for this song | fixed |
| Suzuki `.spc`, SD3 "101 Not Awaken" | `buildSuzukiSpcBankForImport` | 0 -> 9 | **0 -> 9** | 0 for this song | fixed |
| Suzuki `.spc`, SD3 "201 Left-Handed Wolf" | same | 0 -> 17 | **0 -> 17** | 2 (`Drum 2`, `Drum 9`) | fixed |
| Suzuki `.spc`, SMRPG "101 Happy Adventure" | same | 0 -> 38 | **0 -> 38** | 12 | fixed |
| Suzuki ROM, SD3 song 0 | same (cartridge route) | 0 -> 9 | **0 -> 9** | (in the 9) | fixed |
| Suzuki ROM, SMRPG song 0 | same (cartridge route) | 0 -> 36 | **0 -> 36** | (in the 36) | fixed |
| Generic / foreign auto bank, RDSNES "01 Summer Day" | `buildSnesAutoBankForImport` / `...SpcSlot...` | 0 | 10 -> 10 | 0 | already correct (fills `programMap`) |
| Chrono Trigger `.spc` "102 Chrono Trigger" | `buildSnesSpcSlotBankForImport` | 0 | 30 -> 30 | 12 (`Drum 0: ...`) | already correct - the reference shape |
| Chrono Trigger ROM song 0 | `buildSnesRomSlotBankForImport` | 0 | 62 -> 62 | (in the 62) | already correct |
| FF4 `.spc` (V1 snapshot) | `buildFf4SpcBankForImport` | 0 | 6 -> 6 | by name (`kick`...) | already correct - the reference |
| FF4 ROM (mapped, the headless default) | `buildFf4BankForImport` | 0 | 128 (FF7 catalogue) -> 128 | - | unchanged |
| FF5 `.spc` / FF5 ROM song 0 | `buildFf5BankForImport` | 0 | 18 -> 18 / 15 -> 15 | by name | already correct |
| FF6 `.spc` / FF6 ROM song 0 | `buildFf6BankForImport` | 0 | 15 -> 15 / 71 -> 71 | by name | already correct |
| FF7 PSF (`101 The Prelude.minipsf`) | `AkaoBank::find` | 0 | 128 (FF7 catalogue) -> 128 | - | not applicable: no articulation names, so the catalogue branch is the list |
| NES FF1 ROM | `buildNesBank` | 0 | 128 -> 128 | by name | not applicable: bank fills `programMap` + names |
| `.it` module | `buildItBank` | 0 | source model (`importedInstrumentModel_`) | - | not applicable: `setSourceModel` replaces the list wholesale, so the panel never walks a bank map |
| MIDI | `importMidi` (into the OPEN document) | 0 | 128 (FF7 catalogue) -> 128 | - | not applicable: the import writes into the sequence and the existing model, it creates no bank that carries names |
| NDS 2SF (CT/FF3/FF4 DS) | `importNds` | 0 | source instrument set (`setSourceModel`) | - | not applicable (same reason) |
| PSX AKAO FF7/8/9 | PSF bank | 0 | 128 catalogue / source-instrument set | - | not applicable |

The defect class is therefore exactly: **a bank that carries articulation names but no `programMap` and no
declared grouping.** Two builders had it; every other family either fills the map (FF4/FF5/FF6/auto/CT/NES)
or hands the pane an explicit `InstrumentModel` (FF8/FF9/NDS/.it), so the empty-map branch is never
reached.

---

## 150.5 Evidence

* Build: `cmake --build build-ui --parallel` - zero warnings (the bar is zero-warning in `ui/`; core and
  tests build under `/W4 /permissive-`). The `akseq-qt.exe` link was refused with LNK1104 for part of the
  round because the user's own `akseq-qt.exe` (window title "8Cetra - [ActRaiser (USA)] 01 Opening") held the
  image; per AGENTS.md it was never killed, and verification used
  `pwsh -NoProfile -File tools\build_verify_exe.ps1` (same objects, `akseq-verify.exe`).
* `ctest --test-dir build-ui -R "instrument_model|ninspc_spc|suzuki_spc"` - all pass, including the new
  checks (below).
* **Falsification** (the same run with the fix disabled): an early `return` inserted at the top of
  `appendSingleSampleInstrument` made `ninspc_spc` fail 97 checks and `suzuki_spc` fail with
  `FAIL SD3 declares one instrument per row (0 of 9)`; the probe was then removed and the source restored
  and rebuilt, and both pass. A check that passed without the change would have been worthless.
* Screenshots LOOKED AT (taken from `akseq-verify.exe`, the windowed platform, because the offscreen
  platform renders every glyph as a box on this machine):
  * `shots/150-actraiser-instruments-after.png` - **INSTRUMENTS (34)**, `000 Instrument 0` ... with KEY MAP
    REGIONS `R1 SAMPLE 0 KEYS 0-127`;
  * `shots/150-actraiser2-kit.png` - **INSTRUMENTS (14)** ending in `012 Drum 0`, `013 Drum 1`;
  * `shots/150-sd3-kit.png` - Suzuki **INSTRUMENTS (17)** ending in `015 Drum 2`, `016 Drum 9`;
  * `shots/150-ct-reference.png` - Chrono Trigger's list, the shape the user pointed at.
* The user's own scenario was re-run both ways: the ROM route
  (`--rom ActRaiser (USA).sfc --snes-song 0`) reports `snes import: bank in use: N-SPC sample bank
  (54 articulations, from this snapshot)` and the Instruments tab lists 54 rows.
* **THE PACKAGED BINARY THE USER RUNS was then verified directly** (the running window was closed by then,
  so the canonical link and `tools\package_dist.ps1 -BuildDir build-ui` both succeeded; the package is
  `dist\8Cetra-ad50abb-win64.zip`, tree at `dist\8Cetra`). `dist\8Cetra\8Cetra.exe`, the same commands:
  ActRaiser 1 "01 Opening" lists **34** rows (`... Instrument 120`, `Instrument 122`, `Drum 0`, `Drum 1`),
  SD3 "201 Left-Handed Wolf" lists **17** (`Drum 2`, `Drum 9`; track 1's row reads `Drum 2`),
  CT "102 Chrono Trigger" still lists **30**, and `--selftest-convert --spc CTSNES\102 Chrono Trigger.spc`
  prints `convert self-test: PASS` and exits 0. Screenshot looked at:
  `shots/150-dist-actraiser-instruments.png` - `INSTRUMENTS (34)` with `KEY MAP ... R1 SAMPLE 0 KEYS 0-127`.

---

## 150.6 What is now pinned by tests (and what is deliberately not)

* `tests/ninspc_spc.cpp` (phase `bank`, fixture-gated on `ActRaiser1and2/`): every articulation has exactly
  one layout entry; each entry is ONE single-sample region naming its own index (0..127 for a melodic row, a
  single key for a kit piece); each carries its row's name; `drum` is true for exactly
  `i >= percussionFirstRow`; `percussionRows > 0`; and `modelFromBank(count, names, 128, layout)` lists one
  instrument per row, each owning exactly its own sample, with exactly `percussionRows` marked Drum.
* `tests/suzuki_spc.cpp` (the SD3 + SMRPG bridge block, fixture-gated): the same assertions per song
  (kit-piece regions keyed 60..127 - the bridge's `60 + noteIndex` law), including `drums == percussionRows`.
* `tests/instrument_model.cpp` (`testLayoutPerSampleInstrumentsAndDrumMark`, fixture-free): a declared
  `drum` row builds `InstrumentKind::Drum` with `kDrumNoteAny` while a melodic row builds `Melodic` with
  `kDrumNoteUnassigned`, and each per-sample instrument owns exactly its own sample. The FFX grouped path and
  the empty-layout 1:1 path are asserted beside it and are unchanged.

Not claimed:

* **The names are the bank's own evidence and no more.** An N-SPC or Suzuki snapshot carries no sample
  library, so a melodic row is named "Instrument N" (its logical program / row number) and a kit row
  "Drum N". CT's `Drum 0: maracas` is better only because `instruments/ct.sample_library.json` exists.
  A curated ActRaiser/SMW/SD3/SMRPG name table (the FF4 `names.json` equivalent) would improve this and is
  the obvious next data task; nothing in this round invents names.
* **The kit is rows, not one grouped kit instrument.** That is CT's shape, which is what the user asked to
  match (`instrumentLayout` per single-sample instrument + separate Drum rows). Grouping the percussion rows
  into ONE instrument with `Instrument::drumRecords` is the FF7/FF8 shape and would change what the KEY MAP
  section edits; it is not needed to satisfy the report and was not done.
* **A target bake still finds drums by SAMPLE-LIBRARY NAME** (`target_bake.cpp::percussionRows`), so an
  N-SPC/Suzuki kit row named "Drum 0" is not picked up by the FF4/FF6 drum bake. Fixing that means teaching
  the bake the model's `kind == Drum` (which the model now carries) - a separate change in the bake, not a
  bank-shape question. Recorded here rather than half-done.
* **MIDI/.it/NDS have no fixture for this check in this tree**; their path is `InstrumentPanel::setSourceModel`
  (the pane takes the importer's `InstrumentModel` directly), so the empty-`programMap` branch cannot run
  for them. That is a code fact, not a measurement.
