# 185 — The driver kit: writing an input or output driver (for people, and for LLMs)

Date: 2026-11-12. Status: **spec of record.** This file and `library/drivers/` supersede
[docs/84](../../docs/84-writing-a-driver.md), which is kept for history (it predates the catalogue row, the locale keys,
the platform-name/groups laws and the neutral-hub adapter rule; it enumerates 3 of today's 5 `InputKind`s and
4 of 7 `OutputForm`s). The contract of record is the header, not this prose: on any disagreement
**`core/include/akseq/driver/driver.h`, `registry.h`, `config/driver.h` and
`collection/song_catalog.h` win, and this file is a defect.**

> **Read this file end to end once.** It is written so a single hand-off works: a person who wants a new
> music system can give an LLM this file, `library/drivers/standards.md`, the fact-sheet template and their
> own game files, and get a driver that behaves like a built-in instead of a decoder that happens to run.
> Nothing here is a suggestion. Items marked MUST are gates.

---

## 185.0 How to use the kit

**If you are a person.** The kit is five documents and a receipt:

| file | what it is | when you need it |
|---|---|---|
| `library/drivers/README.md` (this file) | orientation, the pipeline, the integration checklist, the known gaps | always |
| [`standards.md`](standards.md) | the normative rules, `S-xx` / `S-IN-xx` / `S-OUT-xx`, each with the incident that taught it | before writing code, and again before calling it done |
| [`fact-sheet.md`](fact-sheet.md) | the pre-code questionnaire — copy it, fill it, keep it in `docs/` | before writing code |
| [`research.md`](research.md) | the measure-before-you-code protocol | when the format has no measured facts in `docs/` yet |
| [`receipt.md`](receipt.md) | the conformance receipt you fill in at the end | when you claim the driver is done |
| [`instruments.md`](instruments.md) | the instrument-library catalogue format: how a bank's names, GM patches, drum flags and sample metadata are stored and linked to the cached library | when the family has an instrument/sample bank (S-IN-04, S-IN-17) |

**If you are an LLM/agent.** This file is your instruction. Read in this order:

1. §185.1–§185.2 (where your code runs, and which driver you are writing).
2. `standards.md` Part A, then Part B (input) and/or Part C (output), then Part D (the if-the-source-has-it
   matrix). Part F is the anti-pattern list; read it before you write, not after.
3. `fact-sheet.md` — **you may not write a line of driver code before this is filled in**. Every cell is
   either filled with evidence or `[?]`; a `[?]` in a Current-blocking row means the driver lands `Future`
   (see S-13).
4. `research.md` if the fact sheet has any `[?]` in a format-fact row. In that case your first deliverable is
   the research document, not code (S-13).
5. §185.5 (nearest existing driver, integration checklist), §185.6 (build and verify), then write.
6. `receipt.md` at the end. `PASS` means "I ran this command". `UNRUN` and `SKIP` are honest values (S-14).

**What this kit is not.** It contains no format facts. Format facts live in the family documents indexed in
[`docs/README.md`](../../docs/README.md) — docs/02, docs/10, docs/24, docs/44, docs/49, docs/61–73, docs/118,
docs/121–123, docs/132–142, docs/165–170 and the rest. Duplicating them here would be a second copy that rots;
the kit instead tells you which document your driver must point at and what evidence it must carry.

**Where the truth is, in order:** the headers (contract) → `docs/STATE.md` (what is current) → a
measurement's own document (what was measured) → a round record (history) → this kit (guidance).

---

> **HUB-FIRST RULE (2026-11-14).** Since docs/189 the input stage's DESTINATION is the hub, not the AKAO-shaped
> bank. A new input driver delivers `hub::HubScore` material (through `attachHubProjection`): events in source
> ticks, the instrument map, and the source's samples **in their own encoding** (`HubSample::encoding`, e.g.
> `"gc_adpcm4"`). `ImportedSong`'s `codec::akao::Sequence` / `play::AkaoBank` fields are the legacy carrier for
> families that have not migrated yet; do not treat "make an Akao bank" as the input driver's job, and do not
> down-convert samples at import time. The output target bakes what its engine cannot sound (docs/189
> D189-2/D189-4/D189-6). A driver written against the old description is a defect in this kit.

## 185.1 The pipeline — where a driver's code runs, and does not

```
 container bytes
      │
      ├─ driver::detectInputDriver()   asks each input driver in registration order:
      │        InputDriver::canRead()  cheap, structural, never decodes  (S-03)
      │
      ├─ InputDriver::read()           pure function: bytes + ImportOptions
      │        └─► ImportedSong  { codec::akao::Sequence, play::AkaoBank, bankLabel,
      │                            report, instrumentModel, velocities, versionText,
      │                            songName, sourceDriverId }
      │
      ├─ neutral hub projection         the editor's document for the song (docs/158):
      │        hub/project_hub.*, hub/source_byte_projection.*, hub/*_projection.*
      │        (a family needs its own projection adapter for full editing, see §185.5 step 7)
      │
      ├─ Player                        playback: voice allocation from the OUTPUT driver's
      │                                allocation(), reverb gate from its hardware law
      │
      └─ editor edits → target projection/planner (docs/158) ─► OutputDriver::encode()
               └─► OutputResult { form, bytes, libraryName, OutputReport }
                        └─► the caller wraps the container (psf writer, .spc header, plain write)
```

Rules that fall out of the diagram:

* **The driver is a pure function.** No window, device, filesystem, network, threads, globals or `path`
  branching; `bytes` + `ImportOptions` go in, model + report come out (S-02). Container files, compression,
  tags and file writes belong to the caller (`core/include/akseq/psf/psf_file.h`,
  `core/src/driver/psf_writer.cpp`, the shell).
* **Detection order is data.** Input drivers are asked in `builtinInputDrivers()` order; the most specific
  structural predicate registers first, and the general FF7 predicate registers last
  (`core/src/driver/builtin_inputs.cpp`). A predicate that claims everything shadows the product.
* **Editing does not read source bytes — DECISION, and this is where the shipped state is not yet the decision.**
  The neutral hub is the editor's document (docs/158 D158-1/D158-2); a source's native bytes are the
  provenance/anchor. The destination therefore gives an input driver **two** jobs when its family must be fully
  editable: decode into `ImportedSong` (the contract), and project into `HubScore` (the editor). **SHIPPED TODAY
  (2026-11-14):** the second job exists as a *projection* — `hub::projectDocument` (one dispatch) covers the PSX/PS2
  families, the AKAO SNES readers (ff4/ff5/ff6/ct/rd), the N-SPC and Suzuki S-DSP families and the NES walk; families
  with no adapter are refused by name (Lufia, docs/179). **`ImportedSong` NOW CARRIES THE HUB** (`hubScore`,
  `hubReport`, `hubProjectionAttempted`) and `driver::attachHubProjection` (`core/include/akseq/driver/import_hub.h`)
  is the one filler; the N64 adoption funnel calls it today and `--selftest-n64` FAILS if the carrier is not filled
  (measured: SM64 12 tracks / 76 notes, OoT 23 / 407). The **editor itself still edits the AKAO-shaped model** for
  most views, and the shell-routed PSF/SPC/NES/IT opens do **not** call the filler yet, so those routes still carry
  the native model only — `docs/158` §158.8 remains the interim state. A new driver may fill the carrier through the
  helper when its family is in the shipped set; it must not assume every route does so yet. The migration order and
  the measured gap are in `docs/189` (P1/P2/P3) and `docs/158` §158.9.
* **Targets decide tabs and effects.** The selected output target's capability table decides what the effect
  tabs show (D158-5); the driver reports what the song uses (S-IN-11).

---

## 185.2 Which driver are you writing?

| you have… | you need… | contract type | see |
|---|---|---|---|
| a flattened program image inside a PSF/PSF-container (PS-X EXE text, 2SF overlay) | **input driver**, `InputKind::PsfImage` | `InputDriver` | `builtin_inputs.cpp` FF7/8/9, PSX, NDS, FFX |
| a `.spc` SPC700 snapshot | **input driver**, `InputKind::SpcSnapshot` | `InputDriver` | SNES families in `builtin_inputs.cpp` |
| a cartridge ROM | **input driver**, `InputKind::RomImage` | `InputDriver` | NES/SNES ROM routes |
| a standalone module file (`.it`, `.mid`-like) | **input driver**, `InputKind::ModuleFile` | `InputDriver` | `it_drivers.cpp` |
| a loader-built multi-blob set image (N64 `N64S`) | **input driver**, `InputKind::SetImage` | `InputDriver` | N64 adapter in `builtin_inputs.cpp` |
| a target whose export patches the caller's host image | **output driver**, `OutputForm::SequenceBlock` | `OutputDriver` | FF7 |
| a per-song overlay for a container with a `_lib` | **output driver**, `OutputForm::Overlay` | `OutputDriver` | FF8 |
| a self-contained text/container image | **output driver**, `OutputForm::TextImage` / `Psf2Container` | `OutputDriver` | FF9, FFX |
| a complete snapshot/complete file | **output driver**, `OutputForm::SpcSnapshot` / `ModuleFile` / `SequenceFile` | `OutputDriver` | FF4/5/6/CT/RD/N-SPC/Suzuki, IT, N64 |
| a system with both directions | **both**, usually in one adapter file so id/version cannot disagree | both | IT, N64, FF7/8/9 |

A system can be a source only (no writer of its own): it then needs a `kSourceOutputTargets` row saying
which writer its songs target (docs/104 §6.3: the source-only PlayStation systems default to FF9; N-SPC and
Suzuki default to their own ids; the same-id rule answers first — `registry.h`
`outputTargetForSource`). A system that has a writer under the same id gets it automatically.

---

## 185.3 The ten non-negotiables (short form of the standards)

1. **Absence is reported, never substituted** (S-01).
2. **Pure function; same bytes → same model and same report, twice** (S-02, S-10).
3. **`canRead` is cheap, structural, never over-claims** (S-03).
4. **Refuse by name; no half-built model; no fallback to a neighbour** (S-04, S-01).
5. **Capabilities are declared, not sniffed; the catalogue row is a promise** (S-05).
6. **Report discipline: every loss named, deterministically** (S-06).
7. **The driver supplies data, the shell owns behaviour; opening is view-state neutral** (S-07, S-IN-09).
8. **No hardcoded driver-id chains — a fact about your driver is catalogue data** (S-08, S-12).
9. **Never embed a game's driver; fixtures are the user's files and are never committed** (S-09).
10. **Docs, keys, status and tests travel with the code; one change** (S-11).

The user's own examples all land here: **try the source's own names first** (S-IN-02), **offer sound effects
when the source has them** (S-IN-03), **never automatically open tabs** (S-IN-09), **behave exactly like every
other current input driver** (S-IN-01, S-IN-06, S-IN-10, S-IN-12 — one open path, one document per open,
correct hardware identity, only the extensions the format has).

---

## 185.4 The standards

`library/drivers/standards.md` is normative. It is organised as Part A (common laws, S-01…S-14), Part B
(inputs, S-IN-01…S-IN-16), Part C (outputs, S-OUT-01…S-OUT-12), Part D (the conditional capability
obligations — *if the source carries X, then the driver must…*), Part E (what is machine-enforced today) and
Part F (anti-patterns, each with its incident). Every rule names the `docs/` case that produced it; read the
incident when a rule seems arbitrary — those are the expensive rules.

**Severity language.** MUST = a gate; a MUST violation blocks `Current` (inside the driver) or the change
(shared code). SHOULD = follow unless the fact sheet records why not. MAY = optional.

**Enforcement classes.** `[GATE]` = a machine check can prove it (test, static_assert, self-test); `[RECEIPT]`
= you state the command and the result in the receipt; `[REVIEW]` = a human or reviewing agent sees it in the
diff, the screenshot or the research document.

---

## 185.5 The integration checklist

A driver in this build is not "the class". It is a set of files that must agree. Work in this order; each step
is reviewable on its own, and the order front-loads the facts so the code cannot invent them.

**Step 0 — pick the nearest existing driver and copy its shape.** This is the highest-leverage step for a
person or an LLM: the contract has already been exercised in six shapes, and each shape's real example is a
better template than any skeleton.

| shape | read these first |
|---|---|
| PSF image in, model out | `core/src/driver/builtin_inputs.cpp` (FF8/FF9 classes), `core/include/akseq/codec/akao/akao_ff8_import.h`, `akao_ff9_import.h` |
| SPC snapshot / cart ROM in, model out | `core/src/driver/builtin_inputs.cpp` SNES classes; `core/include/akseq/codec/snes/ninspc_spc.h`, `suzuki_spc.h`, `ninspc_rom.h`, `snescart_rom.h` |
| SET/ROM in, model out, with song + SFX catalogue | `core/include/akseq/codec/n64/n64_set.h`, `n64_import.h`, `n64_sfx.h`; the N64 adapter in `builtin_inputs.cpp` |
| standalone module in and out | `core/src/driver/it_drivers.cpp`; `core/include/akseq/codec/it/it_module.h`, `it_import.h`, `it_write.h` |
| writer with the user's `.spc` as base | `core/src/driver/builtin_outputs.cpp`; `core/include/akseq/codec/snes/snes_spc.h`, `ninspc_spc_encode.h`, `ff6_spc_encode.h`, `rd_spc_encode.h`, `sd2_suzuki_spc_encode.h`; `snes_export_base.h` |
| writer that composes a PSF around a base | `core/include/akseq/codec/akao/akao_ff8_import.h` + `akao_encode.h`; `core/src/driver/psf_writer.cpp` |
| writer that emits a complete file | `core/include/akseq/codec/it/it_write.h` (module), `n64_seq_write.h` (sequence file), `ps2/square_ps2_export.h` (PSF2) |

**Step 1 — the research document.** `docs/<next-number>-<family>-driver.md`: the container, the driver code
location, every opcode/field with its width and meaning, the census commands, the measured laws — each claim
tagged `[V]`/`[C]`/`[?]` (the legend is in `docs/README.md`). Add its row to `docs/README.md` in the same
change (`docs/README.md` rule: an index that lags is worse than no index). Use `research.md` for the protocol.

**Step 2 — the fact sheet.** Copy `fact-sheet.md` to
`docs/<next-number>-<family>-driver-facts.md` and fill it. Keep it with the driver: it is the design of record
for the catalogue row, the report lines and the tests. A `[?]` in a Current-blocking row is an open item, not
an invitation to default.

**Step 3 — the codec.** `core/src/codec/<family>/…` + `core/include/akseq/codec/<family>/…`: the format
knowledge as pure functions with their own headers (S-IN-13). Add the sources to `core/CMakeLists.txt` in the
codec block; the project builds `/W4 /permissive-` and warnings are defects.

**Step 4 — the catalogue row and its laws.** `core/include/akseq/config/driver.h`:

* a new `AkaoVersion` enumerator if the system is new (give it its own range/value; the family predicate
  `akaoVersionFamily` must state honestly whether it is AoS1/SNES/NES/None);
* one `kDrivers` row **in release order inside its platform group** (NES → SFC/SNES → PSX → PS2 → NDS → PC);
  the row carries `id`, `title` (a catalogue key, never English), `akaoVersion`, `status`, `allocation`,
  `budget{channels, aramBytes, maxTracks}`, and the capability flags;
* a `driverSystemName()` case — `allSystemsAreNamed()` makes a missing one a **build error**;
* `akaoVersionName()` and `akaoVersionDisplayName()` cases;
* `isSdspHardwareVersion()` if the hardware is the SPC700 + S-DSP;
* `kSourceOutputTargets` row if the system is source-only or its same-id target must be explicit;
* capability flags only where the measured law allows: `legatoMode`/`multisample` are `static_assert`-checked
  against the format generation, and `reverbHardware` / `writesSpcSnapshot` are catalogue data — never add a
  new `id == …` chain in a shared path (S-08).

Then build the registry/tests target: most row mistakes are build errors (unique ids, title keys, budgets,
grouping, platform names, legato/multisample honesty, known preferred targets).

**Step 5 — the locale keys.** `locales/en.txt` and `locales/ja.txt`: the `driver.title.<id>` key and every
user-visible sentence the driver adds (status sentences live in `docs/driver-status.md`, not here). A missing
key fails the build (docs/07 L-1) and `--locale en --ui-strings` / `--locale ja --ui-strings` must resolve.

**Step 6 — the adapter.** `core/src/driver/<family>_drivers.{h,cpp}` (both directions in one file when it is
one system) or the matching class in `builtin_inputs.cpp` / `builtin_outputs.cpp`. Implement the interface,
fill every `ImportedSong`/`OutputResult` field the standards require, register in `builtinInputDrivers()` at
the correct detection position (S-03) / `builtinOutputDrivers()` in catalogue order. A duplicate id is refused
and reported by `registryDiagnostics()`; the first registration wins.

**Step 7 — optional capabilities the standards require.** If the source is catalogue-shaped (a ROM/disc/set
container), implement the **driver-owned catalogue**: override `hasCatalogue()` and
`list(const InputBytes&)`, return `collection::SongCatalog` music + sound-effect rows with the family's own
`sourceIndex` handles, and accept those handles back in `read()` through `ImportOptions::sourceSlot`
(plus `ImportOptions::sourceSlotKind` for the two lists — see the contract header and S-IN-03/S-IN-05). The
row model, the "never invent a row" rule and the pending-stub rule are in `collection/song_catalog.h`; the
worked example is the N64 driver in `core/src/driver/builtin_inputs.cpp`, tested without fixtures in
`tests/plugin_registry.cpp`. If it has instruments/samples: `ImportedSong::instrumentModel`, the bank and
`bankLabel` (S-IN-04), and store the catalogue in the library-linked format `instruments.md` defines
(S-IN-17). If it has per-note velocity: `velocities` (S-IN-12). If the family must be fully editable: a hub
projection adapter (`hub/*_projection.*`, `hub/project_hub.*` dispatch; docs/158). **Decision vs shipped:** the
projection adapters are shipped for the families `hub::projectDocument` covers (PSX/PS2, the AKAO SNES readers, N-SPC,
Suzuki, NES); `ImportedSong` NOW HAS the hub carrier (`hubScore`/`hubReport`/`hubProjectionAttempted`) with
`driver::attachHubProjection` as the one filler, called by the N64 adoption funnel today (docs/189 item A, 2026-11-14);
the other shell-routed open paths still carry the native model only, so the adapter remains an extra step for them.
If it is a
writer: `OutputReport` counts and named drops (S-OUT-01), `canEncode` refusals (S-OUT-02), the sample/program
obligations (S-OUT-09).

**Step 8 — CMake.** `core/CMakeLists.txt`: codec sources, adapter sources. `tests/CMakeLists.txt`: one test
target per family test file, `/W4 /permissive-`, fixture-gated tests run through CTest so
`SKIP_RETURN_CODE` works.

**Step 9 — the tests every driver needs** (docs/84 §6, made concrete):

1. **Synthetic round trip** — CI, no game data: build a small model, encode, decode, compare field by field.
2. **Refusals** — wrong container, truncated input, unresolved `_lib`, out-of-range slot: named error, no
   half-built model (S-04). For every reference the driver resolves, add the test that removes it (S-01).
3. **Determinism** — read/encode twice, identical model/report/bytes (S-02, S-10).
4. **Adapter equivalence** (built-ins with a direct path): `tests/plugin_registry.cpp` pattern (S-IN-15).
5. **Corpus census** (fixtures present): every document imports or fails by name (S-IN-14).
6. **Catalogue** (catalogue-shaped sources): every row decodes or is caveated; titles follow the ladder;
   SFX rows only when the bank exists (S-IN-02/03/05).

**Step 10 — the registry pins.** `tests/driver_registry.cpp` pins the catalogue's expected id order and the
laws keyed off the table; a new row is a test edit in the same change. `tests/driver_fit.cpp` and
`tests/driver_repository.cpp` cover the instrument-fit and library-repository laws — run them if your driver
participates.

**Step 11 — the user-facing surfaces.** `docs/driver-status.md`: one bilingual entry (`### Name — 名前`,
`en:`/`ja:` sentences) — this is the editable data behind Help ▸ Driver Status. `docs/STATE.md`: the line
that says what is now supported, with its evidence. `docs/README.md`: the research doc's row.

**Step 12 — the receipt and the commit.** Fill `library/drivers/receipt.md`, commit explicit paths (never
`git add -A`), and put the evidence in the commit message body: which binary/tree, which check, and what the
check would do if the change were absent (AGENTS.md §5/§9). Push.

---

## 185.6 Build and verify

The tree is shared with other agents (AGENTS.md §11): **never run `cmake --build` directly** — use the
serialised wrapper, which holds a cross-process lock and propagates the real exit code:

```powershell
# build one target and run the tests that match
pwsh -File tools\devbuild.ps1 -Target driver_registry -Test "driver_registry"
# tests only, no build
pwsh -File tools\devbuild.ps1 -Test "myfamily" -TestOnly
```

Do not build/link `akseq-qt` while the user's `akseq-qt.exe` is running (Windows holds the exe → `LNK1104`);
test and tool targets are safe. Never launch anything through a `.cmd`; never kill another agent's process
(AGENTS.md §7/§11e).

**The bar** (AGENTS.md §7), with the honest baseline:

| check | command / flag |
|---|---|
| zero warnings in `ui/` (and in your new code) | the build above: warnings are defects, `/W4 /permissive-` |
| the registered tests | `ctest --test-dir build-ui -N` (the list) then `ctest --test-dir build-ui --output-on-failure` |
| every `gate_` test green | same suite; compare against the baseline you recorded **before** your first edit |
| every `--selftest-*` exits 0 | `pwsh -File tools\selftests_all.ps1` (fixtures; `SKIP` is not `PASS`) |
| the headless shell battery | `pwsh -File tools\verify_checks.ps1` |
| catalog resolves in both languages | `akseq-qt.exe --locale en --ui-strings`, then `--locale ja --ui-strings` (the flag takes **no** language argument) |
| the kit is still true | `python tools/check_driver_kit.py` (paths, symbols, enumerators, pure virtuals, the index; G-6) |
| visual changes | `--screenshot <path> --exit-after <ms>`; `--report`/`--rail` **hang** without `--exit-after` |
| import/export corpus | the family test, then the import audit the round's document names |

**Known red baseline at the time of writing:** `driver_fit` is the one known-red gate (FF4 export fallback
drum naming, pre-existing since `e71107bb`; docs/STATE.md and docs/175 item 5). Record the baseline before you
edit; a pre-existing red is not yours, a new red is. If the baseline has changed by the time you read this,
`docs/STATE.md` is the authority.

---

## 185.7 Known gaps, and the work each one blocks

The kit describes the product as it is **and** as it should be. These are the differences, named so nobody
builds a user-facing promise on a gap.

**G-1 · The catalogue capability is in the contract, but the shell still owns the tabs (partly closed
2026-11-13).** `InputDriver::hasCatalogue()` + `list()` with a named default refusal now exist, the row
handles travel as `ImportOptions::sourceSlot` + `sourceSlotKind`, `SongCatalog::report` carries the honest
"why empty" line, and the N64 driver implements it end to end (music rows from the set's Sequence blobs, SFX
rows from its enumeration, SFX decode through `read()`), tested without fixtures in
`tests/plugin_registry.cpp`. **What remains:** the shell still builds the Songs/SFX tabs through its own
per-family routes (for example `ui/shell.cpp` calls `codec::n64::catalogueFromN64SoundEffects` directly), so
a user-written driver's `list()` is not yet what the app calls — the shell migration is the next increment,
one family at a time behind the existing fallback. Until then S-IN-03/S-IN-05 are met by built-ins, and a
user driver's catalogue is tested by the conformance harness rather than shown in the Song list.

**G-2 · Some laws are still id-keyed, and one name collides.** `config::isSnesWriterDriverId` now reads
catalogue data (`MusicSystemDriver::writesSpcSnapshot`) and `driver::driverSupportsReverb` reads
`::reverbHardware` (2026-11-12); `tests/driver_registry.cpp` pins that each row and its accessor agree.
Still id-keyed:
`driver::driverRequirementDescription` in `core/src/driver/driver_repository.cpp` (per-id base-requirement
sentences; move to row data when that text is localised — until then a driver with an unusual base gets a
generic sentence, a cosmetic second-class treatment, not a behaviour fork);
`core/src/driver/builtin_outputs.cpp`'s local `isSnesDriverId` (the five AKAO SNES writers — derivable from
`akaoVersionFamily(...) == Snes`, but not from `isSdspHardwareVersion`, because N-SPC/Suzuki are S-DSP
hardware without being AKAO: the naming decision is the fix); and
`core/src/play/target_bake.cpp`'s `detail::isSnesWriterDriverId`, which **collides with the catalogue
predicate's name but asks a different question** — "does this target take the AKAO-SNES bake rules"
(`ff4/ff5/ff6/rd`; deliberately not `ct`, and not the N-SPC/Suzuki writers). Do not "align" it with the
catalogue predicate: that would change CT/N-SPC/Suzuki bake behaviour. The fix is a rename
(`takesAkaoSnesBakeRules`) in the change that touches that file; the name collision is a hazard, not drift.

**G-3 · v1 has no dynamic loading.** A driver is compiled into the build (`registry.h`: static registration
only). "Users can make their own" therefore means *an LLM writes it and the user builds it*, not a DLL drop-in.
A DLL loader needs an ABI version gate and a threat model first; do not fake it.

**G-4 · `Current` is not yet "conforming", and the harness is partial (started 2026-11-13).** The catalog
row's status promises the driver plays/exports (`config/driver.h`), and the standards are reviewed, not
enforced end to end. `tests/plugin_registry.cpp` now runs a fixture-free conformance sweep over every
registered driver (catalogue-row existence and version/allocation agreement, `canRead` negatives for all
five input kinds, named deterministic refusals, `wantsDriverBase` refusals, the catalogue capability) — but
it cannot yet prove a successful read/encode without a machine-readable fixture table, so the receipt's
census checks are still manual. The target state stays `Current` = a merged receipt from `receipt.md` plus
the automated checks it cites.

**G-5 · docs/84 is superseded.** Kept for history; do not maintain it. (This kit replaces it because it had
already drifted: 3 of 5 input kinds, 4 of 7 output forms, no catalogue row/locale/status-document steps, no
hub adapter rule.)

**G-6 · The kit's tripwire is a script, not yet a CTest.** `tools/check_driver_kit.py` checks every
backticked path, every `Class::member`, every `InputKind`/`OutputForm` enumerator and every pure virtual of
`InputDriver`/`OutputDriver` named in this file and in `standards.md` against the tree, and that
`docs/README.md` still indexes the kit. It passes as of 2026-11-12 (`python tools/check_driver_kit.py`). It is
**not** wired into CTest yet — that needs one line in `tests/CMakeLists.txt`, which was held by another
agent's active row when the kit landed — so today it runs when someone remembers. Wire it before the next
contract change, and run it before claiming a docs-only change is done (S-14): until then a header change
that invalidates the kit is caught by review, not by a failing build.

---

## 185.8 Rules for the LLM, specifically

You will be tempted to be helpful by being plausible. Do not.

* **Do not invent format facts.** Every byte, width, law and opcode needs an evidence tag from the research
  document (S-13). If it is not there, write the research document first.
* **Do not invent identifiers.** Every symbol and path you write must be found by reading the file. The kit
  names the real ones; if you cannot find one, you are in the wrong file and should say so.
* **Do not claim a check you did not run.** Record the command and its exit code. `UNRUN`/`SKIP` are honest;
  a fabricated `PASS` is the defect AGENTS.md §5 exists to prevent.
* **One increment at a time, verified.** Edit, build the target, run the test, then continue (AGENTS.md §6).
* **Stay in your write scope.** This tree is shared (AGENTS.md §11): check in on `AGENT_CHECKIN.md`, edit only
  your claimed files, check out when done. Never run another agent's build, never kill their process.
* **Never delete the user's data.** Fixtures are read-only (AGENTS.md §12); never commit them (AGENTS.md §9).
* **Do not edit a file another active row claims.** Shrink your scope or wait; report the collision.
* **Tell the user what your change does and does not do**, including every `[?]` you left open. The receipt's
  last section exists for exactly this.

---

## 185.9 Keeping this kit true

**Driver Kit v1 — 2026-11-12, moved into the `library/drivers/` folder of the portable library repository on 2026-11-13.** Contract symbols at
the time of writing: the five `InputKind`s, the seven `OutputForm`s, `ImportedSong`'s fields,
`OutputRequest`/`OutputResult`/`OutputReport`, the optional `InputDriver::hasCatalogue()`/`list()` capability,
`ImportOptions::sourceSlotKind`, `SongCatalog::report`, the catalogue-row laws (`reverbHardware`,
`writesSpcSnapshot`), and the registry API in `registry.h`. The instrument-catalogue format is
`library/drivers/instruments.md` (S-IN-17).

**Maintenance rule.** When a header changes, this kit and `standards.md` change in the same commit, and
`python tools/check_driver_kit.py` must pass (it checks the names this kit uses against the tree; G-6 says
why it is not a CTest yet). If you are reading this and a symbol below does not exist, trust the header, fix
the kit, and say in the commit that the kit was stale.

**Versioning the contract.** A driver built against this kit should record the kit version and the contract
symbols it used in its receipt. If the contract ever grows an ABI version gate (G-3), that number becomes the
compatibility statement; until then the kit version is provenance only.

---

## 185.10 References

* **The contract:** `core/include/akseq/driver/driver.h`, `core/include/akseq/driver/registry.h`,
  `core/include/akseq/config/driver.h`, `core/include/akseq/collection/song_catalog.h`,
  `core/include/akseq/driver/driver_repository.h`, `core/include/akseq/hub/*`.
* **Why it looks this way:** docs/83 (output drivers and the plugin contract), docs/84 (superseded guide),
  docs/77 (the cross-driver effect matrix), docs/81 (the instrument standard), docs/87 (the FF4–6 `.spc`
  output design), docs/158/159 (the hub-as-editor decision and plan), docs/120 (the hub plan), docs/155
  (`.8CT` project file).
* **Format families:** the index in `docs/README.md` — every driver has a document there or is a defect.
* **Verification doctrine:** AGENTS.md §5–§7, docs/04 (verification and testing), docs/08 (playback fidelity).
* **The incidents named by the standards:** docs/103, docs/124, docs/132, docs/134, docs/150, docs/158,
  docs/167, docs/171, docs/176, docs/177, docs/181.
