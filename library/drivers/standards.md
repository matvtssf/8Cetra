# The driver standards

**Part of the driver kit** — read `library/drivers/README.md` first if you have not. This file is the
normative half of the kit: what a driver must do to be a driver in this product, as opposed to code that
happens to decode bytes. `library/drivers/README.md` explains how to build one; this file says what "finished" means.

**How to read it.** Every standard has an id (`S-xx`, `S-IN-xx`, `S-OUT-xx`), a severity
(**MUST** / **SHOULD** / **MAY**), and an enforcement class:

| class | meaning |
|---|---|
| `[GATE]` | a machine check can fail the build, a test or a self-test. You can prove it yourself. |
| `[RECEIPT]` | not machine-checked today; your receipt states how you verified it, with the command and the result. An unrun check is `UNRUN`, never `PASS`. |
| `[REVIEW]` | a human (or a reviewing agent) must see it in the diff, a screenshot or the research document. |

The incident beside each rule (`docs/…`) is not decoration: it is the case that taught the project the rule.
If a rule reads as arbitrary, open the incident. The rules that look arbitrary are the expensive ones.

**The one law the rest of this file explains:**

> **Absence is reported, never substituted.**

A driver that cannot find a name does not invent one, does not borrow the neighbouring song's, and does not
fall back to a file path. A driver that cannot reach a loop point reports no loop. A driver that cannot fit
a song in the target region refuses by name. A driver that cannot carry an effect counts it as dropped. Every
one of those is the same discipline: the absence is a fact the user is told, not a hole the code fills with
a guess.

---

## Part A — common laws (every driver, both directions)

### S-01 · Absence is reported, never substituted. **[MUST]** `[RECEIPT]`
No fallback to a neighbouring document, font, song, bank, catalogue or default value. A missing reference
becomes an error with a code and a detail string, or a report line — never a silent success built from a
nearby object. *Incident:* docs/176 (a set image with no blob names made the N64 route read the neighbouring
sequence's soundfont; 22 songs got the wrong samples), docs/124 §124.1 (a fabricated `0x0` address),
docs/158 §5.5 (a loop inferred from repeated byte offsets), docs/84 §3 (never truncate a song to fit).

### S-02 · A driver is a pure function of bytes plus an options struct. **[MUST]** `[GATE]` for determinism; `[REVIEW]` for the rest
No window, no audio device, no filesystem, no network, no threads, no globals, no clock, no locale, no
`path` branching. Same bytes produce the same model **and the same report** on the second call. The contract
header states this; a driver that needs I/O is a shell feature request, not a driver. *Incident:*
`driver.h` design rule 1.

### S-03 · Detection is cheap, structural and honest. **[MUST]** `[GATE]`
`canRead()` must not decode, must not allocate the world, and must not claim bytes from another family. It is
asked in registration order (`builtinInputDrivers()`), and the first `true` wins, so a permissive predicate
shadows every later driver. A false claim is a wrong import, not a slow one. *Incident:* `driver.h`
`canRead` contract; `builtin_inputs.cpp` detection-order comment.

### S-04 · Refuse by name. **[MUST]** `[GATE]`
Wrong container, truncated file, unresolved `_lib`, missing companion, out-of-range song slot: return
`base::Result<T>` with `base::Error{code, detail}`. Never a half-built model, never an empty-but-successful
result, never a silent fallback to member 0. *Incident:* docs/84 §6.2 (a refusal test is one of the two tests
every driver needs), docs/167 (`sourceSlot` refuses out of range by name).

### S-05 · Capabilities are declared, not sniffed. **[MUST]** `[GATE]`
`id()`, `version()`, `kind()`, `allocation()`, `wantsDriverBase()`, `canEncode()` must agree with the catalogue
row and with what the code actually does. The row is a promise the UI shows; a row that overclaims is a
defect even when nothing crashes. `Current` means "plays/exports and carries a receipt", not "compiled".
*Incident:* `config/driver.h` FF4/FF5 status note (a wrong `Future` made the Song Info pane report the
PlayStation while the import worked).

### S-06 · Report discipline. **[MUST]** `[GATE]` where a test can see the report; `[REVIEW]` otherwise
Every drop, merge, clamp, approximation and conversion is counted and named, in deterministic order. An
output report counts `identity`/`relocated`/`converted`/`approximated`/`dropped` and names every dropped
class. An input report names every dropped effect, merged track, clamped span and unresolved reference. A
silent loss is a defect even when the file plays. *Incident:* docs/84 §3, docs/77 (the effect matrix every
cell of which this rule exists to keep honest).

### S-07 · The driver supplies data; the shell owns behaviour. **[MUST]** `[RECEIPT]`
A driver has no opinion about the workspace: it cannot open a tab, focus a pane, change a zoom, raise a
modal or touch the transport. Opening a document is view-state neutral (S-IN-09). If the model needs a field
for the shell to behave correctly, that is a contract field — not a UI hint smuggled through a report string.

### S-08 · No hardcoded driver-id chains. **[MUST]** `[GATE]` for the laws already converted
If a shared path needs to know a fact about your driver (does it have reverb hardware? does it write an SPC
snapshot? does it need a driver base?), the fact belongs on the catalogue row as data and the shared path
asks the row. `if (id == "mine") …` anywhere outside the catalogue is the mechanism by which user-written
drivers become second-class citizens. *Incident:* docs/177 (`isSnesWriterDriverId` had drifted behind the
catalogue, so six writers wrote no file), docs/181 (a badge branch knew two families and mislabelled the
third). Laws already data-driven: `MusicSystemDriver::reverbHardware`, `::writesSpcSnapshot`,
`::legatoMode`, `::multisample` (the first two converted 2026-11-12 and pinned by
`tests/driver_registry.cpp`). Open (kit gap G-2): the per-id requirement text in
`core/src/driver/driver_repository.cpp`, the local `isSnesDriverId` in
`core/src/driver/builtin_outputs.cpp`, and the **same-named but different** predicate in
`core/src/play/target_bake.cpp` (Akao-SNES bake rules: `ff4/ff5/ff6/rd`) — a name collision to rename, not
a list to merge.

### S-09 · Legal and fixture discipline. **[MUST]** `[GATE]` for fixtures; `[REVIEW]` for embedding
Never embed or redistribute a game's driver code, sample bank or sequence data. An output driver that needs
the real driver at run time takes the user's own container as `driverBase` and refuses encoding without it.
Test fixtures are the user's own files: never committed (`AGENTS.md` §9 lists the ignored extensions), tests
exit `SKIP_RETURN_CODE` when they are absent, and every driver needs a synthetic check that runs without
them. *Incident:* docs/84 §3; AGENTS.md §9 (a SNES ROM was one `git add -A` away from permanent history).

### S-10 · Determinism is part of the output. **[MUST]** `[GATE]`
No unordered-container iteration in a model or report, no time or random in bytes, no "first one found wins"
in a set with more than one. Encoding the same request twice must produce byte-identical output. *Incident:*
the project's hashes and round-trip tests assume it.

### S-11 · Docs, keys, status and tests travel together. **[MUST]** `[REVIEW]`
One change contains: the research document (format facts), the `docs/README.md` row, the catalogue row,
`locales/en.txt` + `locales/ja.txt` keys, the adapter, the CMake registration, the tests,
`docs/driver-status.md` (en + ja status sentences) and the `docs/STATE.md` line with its evidence. A driver
whose status is only in a commit message does not exist as far as the product is concerned. *Incident:*
docs/84 §5 (status honesty), docs/164 (the release-order pickers), `AGENTS.md` §9.

### S-12 · One law, one place. **[MUST]** `[REVIEW]`
When you need a new predicate, put it in the header that owns the fact and key it off data. Do not copy a
list into a second file. Two copies drift, and the drift is silent until a user reports it. *Incident:*
docs/177 (the duplicate family predicate), docs/181 (the duplicate hardware badge branch).

### S-13 · Measure before you claim. **[MUST]** `[RECEIPT]`
Every factual statement about a format ("the tempo byte is a divisor", "note length is delta − 2", "the
loop is one pass") carries an evidence tag — `[V]` verified against a primary source, `[C]` community claim,
`[?]` open — and the command or file offset that reproduces it. A `[?]` may not become a default in code; it
becomes a named refusal or a report line, and it blocks `Current` for the affected feature. *Incident:*
docs/README verification legend; docs/10 §10.5.3 (twelve "harmless" slur bytes rewrote the music).

### S-14 · Never claim a check you did not run. **[MUST]** `[RECEIPT]`
`PASS` means "I ran exactly this command and it exited 0 with this output". A check that needs a fixture
that is absent is `SKIP`, not `PASS`. A review that was not done is `UNRUN`. *Incident:* AGENTS.md §5 (three
"fixed" claims that were wrong: wrong binary, check could not detect the bug, mechanism not wired).

---

## Part B — input-driver standards

An input driver turns container bytes into hub material carried by `ImportedSong` (the FF7-shaped model plus the optional bank are the LEGACY carrier; new families supply the hub projection with source-encoded samples — docs/189 D189-4 —
labels, instruments, velocities and report). The app then projects that song into the editor's document, plays
it, and lists it. These standards are about behaving like every existing input driver when it does.

### S-IN-01 · One open path, one result. **[MUST]** `[RECEIPT]`
The same bytes must import identically whichever route supplied them: File ▸ Open, Open ▸ Folder, the Song
List, drag-and-drop, a CLI flag, a test. The driver may not branch on `InputBytes::path` (diagnostics only)
and may not depend on which dialog opened it. *Incident:* `driver.h` `InputBytes::path` comment.

### S-IN-02 · The name ladder. **[MUST]** `[GATE]` where a catalogue test exists; `[RECEIPT]` otherwise
Title a song and list its rows from the best available source, in this order:

1. **The source's own metadata** — an SPC's ID666 tags, the cartridge's own song-name table, the container's
   title tag, the game's sequence-title table (docs/41 precedent).
2. **A verified research table shipped with the build** — the `*_generated.h` corpus tables, each with its
   provenance tool under `tools/` (docs/39/41, docs/167's census).
3. **A structural, honest label** — `Sequence 0x1A80`, `Sound Effect 03`. Never an empty row, never a
   fabricated name.

The file name or path is **never** the title when the source names itself. *Incident:* docs/176 (ROM-route
rows were titled by the USF rip path with the sequence name demoted to secondary text).

### S-IN-03 · Sound effects are part of the offer. **[MUST]** when the source has an SFX bank; `[GATE]` for the catalogue half
If the container carries sound effects (a resident SFX bank, an SFX table, an SFX collection), the catalogue
must carry `SongKind::SoundEffect` rows and a path to decode one. If it does not, the SFX tab is empty and the
import report says why — no fabricated rows, no borrowing another game's bank. For a multi-song source the
catalogue is the driver's own optional capability: override `hasCatalogue()` and `list()`, tag the rows
`SongKind::SoundEffect`, and accept a row's `sourceIndex` back in `read()` through
`ImportOptions::sourceSlot` + `sourceSlotKind` (contract header; worked example: the N64 driver, tested in
`tests/plugin_registry.cpp`). *Incident:* docs/124 (the second list on every ROM/ISO source),
docs/126/127/130/152 (the NES, SNES, CT and SFX-oracle rounds).

### S-IN-04 · Instruments come from the source, never from a foreign catalogue. **[MUST]** `[GATE]`
When the format has instruments or samples with their own names/regions, fill `ImportedSong::instrumentModel`
(and the bank, and `bankLabel`). An empty model means "this driver has no instrument list of its own" — the
shell must not then show another driver's catalogue over it. The catalogue itself is library-linked metadata:
store it in the format `instruments.md` defines and apply it only to the cached library it names
(`library.id` + `contentSha256`), never to a same-game library with different bytes (S-IN-17). *Incident:*
docs/176 (the Instruments tab showed the FF7 catalogue over N64 songs), docs/150 (instrument lists from every
input driver).

### S-IN-05 · Catalogue rows are honest. **[MUST]** `[GATE]`
Every row either decodes to a real document or says why not (`CatalogSong::verified = false`, caveat shown —
the FF5/FF6 rule: "a song that opens with a stated caveat is more useful than one that is withheld"). Address
and length are either the family's real values or `0 / 0` (row hidden, the info column shows nothing);
never a fabricated `0x0`. A catalogue that mixes families stamps `CatalogSong::sourceDriverId` per row so the
driver column and suggested output target resolve through the row, not through the file. The driver-owned
catalogue (`hasCatalogue()`/`list()`) returns the same rows, and its `SongCatalog::report` carries the
"why this list is empty/partial" line instead of a fabricated row. *Incident:* docs/124 §124.1,
`collection/song_catalog.h`.

### S-IN-06 · One open, one document. **[MUST]** `[GATE]` where a route test exists
A single-file source opens exactly one song. A multi-song container (ROM, disc, set, folder of modules sets)
offers a catalogue and opens the member the caller named (`ImportOptions::sourceSlot`); it must never grab
the whole folder or silently pick a different member than the one asked for. *Incident:* docs/171 (a folder
of miniUSFs is one source), docs/176 (one `.miniusf` opened the whole folder).

### S-IN-07 · Loops come from the loop point. **[MUST]** `[GATE]` where a fixture exists
Take the loop from the source's own loop field/command. Absent it, the model has no loop and the report says
so. Never infer a loop from repeated byte patterns, repeated offsets or "it sounds right". *Incident:*
docs/158 §5.5.

### S-IN-08 · Timing laws are measured, not guessed. **[MUST]** `[GATE]` where a corpus test exists
Tempo base, note sounding length, ties/slurs, velocity-to-volume laws, envelope laws and effect units come
from the family's measured reference document. A lane whose law is not measured is named "not projected" in
the report — never filled with a plausible default. *Incident:* docs/132/134/36–38 (the family laws),
docs/158 §5.3 (unmeasured vibrato/tremolo rate and depth are named, not invented).

### S-IN-09 · Opening a document is view-state neutral. **[MUST]** `[RECEIPT]`, proposed `[GATE]` (kit gap G-6)
Loading changes only: the loaded document, the empty/loaded surface state (the rail appears with a song,
`AGENTS.md` §8), and the status line. It does not switch the active tab, change the zoom, move the focus,
open a modal, start playback, or reset an effect tab the user had selected. A driver cannot cause any of
these; if it seems to need to, that is S-07's "contract field, not UI hint" decision.

### S-IN-10 · The hardware identity must be the source's. **[MUST]** `[GATE]` for the version; `[REVIEW]` for the panes
`version()` plus the catalogue row are what the Song Info badge, the ARAM/VU panes and the capability table
read. Returning the wrong generation makes the app print the wrong chip over the right song, and a driver
whose hardware has no reverb unit must play dry. *Incident:* docs/181 (an N64 session badged "PS1 SPU"),
`config/driver.h`'s FF5/FF6 status note (an FF5 ROM import reported the PlayStation), the
`driverSupportsReverb` header comment (the hardware law).

### S-IN-11 · Effects are reported, tabs are the target's. **[MUST]** `[REVIEW]`
Report which effect families the song actually uses (the driver-aware lane derivation). Do not decide which
tabs exist — the selected output target's capability table does (docs/158 D158-5). Never fabricate a tab for
a family the song never used. *Incident:* docs/114–117 (effect-tab coverage), docs/158 §158.1.

### S-IN-12 · Optional model extensions only where the format has them. **[MUST]** `[GATE]`
`velocities` and `instrumentModel` are side tables only an IT-style source fills; empty means "no such state"
and the corresponding UI must not claim it. `versionText`, `songName`, `bankLabel` and `sourceDriverId` are
provenance rows: fill them with the source's real values, leave them empty when there are none. *Incident:*
docs/138 (the IT round: velocity "for IT only for now"), docs/176 (provenance rows).

### S-IN-13 · Adapter, not decoder. **[MUST]** `[REVIEW]`
Format knowledge lives in `core/src/codec/<family>/` as pure functions with their own headers; the driver in
`core/src/driver/` is the thin translation into `ImportedSong`. A driver that grows a 3,000-line decoder in
the driver file cannot be tested without the registry and cannot be reused by a writer. *Incident:* every
built-in adapter is 20–120 lines over a codec (docs/84 §2, `builtin_inputs.cpp` header).

### S-IN-14 · Corpus census before `Current`. **[MUST]** `[RECEIPT]`
Run the driver over the user's whole corpus, not one file. Report per-failure names, not totals. Add negative
fixtures that remove the reference and assert the named refusal (S-01). A row goes `Current` only when the
census is clean or every residual is named. *Incident:* docs/84 §6.4, docs/103 (the corpus census),
docs/176 (the census that found 126/147 → 147/147).

### S-IN-15 · The adapter-equivalence check, when a direct path exists. **[SHOULD]** `[GATE]`
For a built-in family that also has a direct (non-plugin) implementation, a test asserts the plugin result
equals the direct call (`tests/plugin_registry.cpp`). For a new family the adapter *is* the path; the
equivalent test is the synthetic round trip and the census. *Incident:* `docs/84` §6.3.

### S-IN-16 · Loop, tempo and effect report determinism survive the projection. **[SHOULD]** `[GATE]` where a projection test exists
The hub projection (docs/158) must consume what the driver reports, not re-derive it from source bytes
differently. If a lane is projected, the projection test pins the value against the driver's own report.
*Incident:* docs/158 §5.6 (the hub is the editor's document for every opened song).

### S-IN-17 · Instrument catalogues are library-linked. **[MUST]** `[RECEIPT]` until the loader migration lands
A catalogue that names a library's instruments, GM patches, drum flags or sample metadata must prove which
bytes it describes: `library.id` matches the cache folder, and `library.contentSha256` matches the cached
payload. A catalogue that cannot prove it (a hash mismatch, a name with no identity such as the old
`instruments.json`, or a legacy `library/banks/<game>.<kind>.json`) is reported as stale/legacy and is **never
silently applied** — not even for names. The format, the naming (`<libraryId>.instruments.v1.json` beside the
cached `bank.bin`), the lookup order and the migration are specified in `instruments.md`. *Incident:* the
user's 2026-11-12 report that instrument catalogues "aren't exactly in a modular format... they need to link
to whatever sound library is cached"; `core/include/akseq/config/instrument_catalog.h` currently keys them by
detected game id only.

---

## Part C — output-driver standards

### S-OUT-01 · The report is part of the contract. **[MUST]** `[GATE]`
Fill `OutputReport` per written event class and name every dropped class in `diagnostics`. "The file plays"
is not the bar; the user's requirement is that every imported effect maps to its equivalent or is named as
lost. *Incident:* docs/84 §3, docs/77.

### S-OUT-02 · `canEncode` before `encode`. **[MUST]** `[GATE]`
A refusal is a message in the export dialog before the user picks a filename ("needs your ff8.psflib"), not
a failure after the write began. *Incident:* `driver.h` `canEncode` comment.

### S-OUT-03 · Never truncate to fit. **[MUST]** `[GATE]` where a budget test exists
When a song does not fit the target's song region / ARAM / sample slots, refuse by name and report
`regionBytesUsed` / `regionBytesAvailable`. Never silently shorten, drop or re-point a song to fit the
container. *Incident:* docs/87 (SPC region budget), docs/84 §3 (the user's memory constraint).

### S-OUT-04 · Never embed or redistribute a game's driver. **[MUST]** `[REVIEW]`
An output driver composes around the user's own container (`OutputRequest::driverBase`), it does not carry
Square's/anyone's driver binary. `wantsDriverBase()` says whether the base is required. *Incident:* docs/84
§3, docs/122 §122.2.8.

### S-OUT-05 · `OutputForm` is exact. **[MUST]** `[GATE]`
The bytes must be exactly what the declared form says (`SequenceBlock`, `Overlay`, `TextImage`,
`SpcSnapshot`, `Psf2Container`, `ModuleFile`, `SequenceFile`). Container headers/compression/tags belong to
the caller except for the "complete file" forms. A form that promises self-containment must be
self-contained; one that needs the game's bank/set must say so (the N64 `SequenceFile` rule). *Incident:*
`driver.h` `OutputForm` table, docs/167 §167.10.

### S-OUT-06 · Allocation policy is a driver property. **[MUST]** `[GATE]`
`allocation()` is what the Player reads to decide voice allocation; it is not a UI flag and not a per-song
option. *Incident:* docs/78/82/96 (the measured allocators), `config/driver.h` FF4 `LowestPriority` correction.

### S-OUT-07 · Same-driver round trip. **[MUST]** `[GATE]`
Encode → decode on a synthetic model yields the model field by field (notes, programs, tempo, bank payload
where relevant); with fixtures, on the corpus as well. This is the test that runs in CI without game data.
*Incident:* docs/84 §6.1.

### S-OUT-08 · Cross-target losses are named, and a foreign model is baked first. **[MUST]** `[REVIEW]`
A writer does not execute another driver's command set untranslated: the model is baked for the target first
(`bakeForTargetDriver`, `OutputRequest::sourceDriverId`), and every approximation/loss is in the report.
*Incident:* docs/84 §3, docs/88 (fidelity and export fixes).

### S-OUT-09 · Conditional sample obligations. **[MUST]** `[GATE]` where a sample test exists
If the target's export keeps the target's own library, the model's program numbers must address the slots the
writer actually wrote (`programMap`); if the user's rule for the source family is "keep the source's samples"
(cross-SNES, PS1→SNES), the writer transcodes/transplants the used samples and re-points the directory, or
fails with its reason. No silent fallback to the target library. *Incident:* `OutputRequest` comments,
docs/90 (the sample manifest), docs/178 (the measured rate/dedupe laws).

### S-OUT-10 · Deterministic bytes. **[MUST]** `[GATE]`
Same `OutputRequest` → identical bytes. *Incident:* S-10.

### S-OUT-11 · Status, keys, docs and tests travel together. **[MUST]** `[REVIEW]`
Same as S-11, plus: a writer is not "done" until its base requirement, refusal sentence, export-form sentence
and round-trip test exist. *Incident:* docs/84 §5.

### S-OUT-12 · The receipt. **[MUST]** `[RECEIPT]`
Every output driver change ends with `library/drivers/receipt.md` filled: the standards that apply, the
command that proves each one, and the falsifier ("what would this check do if the feature were absent").
*Incident:* AGENTS.md §5 (three "fixed" claims that were wrong).

---

## Part D — capability obligations (the "if the source has it" matrix)

These are the answers to *"should a driver try to…"*: yes, whenever the source actually carries the thing.
Each row is a MUST whose antecedent is a fact about the container. Determine the antecedent in the research
document (S-13), not by guessing in the adapter.

| IF the source carries… | THEN the driver MUST… | IF it does not | standard |
|---|---|---|---|
| a name/tag table (ID666, sequence titles, container tags) | title songs and rows from it | use the structural label; never the file name | S-IN-02 |
| a list of songs (ROM/disc/set) | offer a catalogue row per song; every row decodes or says why not | open exactly one document | S-IN-05, S-IN-06 |
| a sound-effect bank/collection | SFX rows + a decode path | empty SFX tab + the report says why | S-IN-03 |
| instruments/samples with their own identity | `instrumentModel` + bank + `bankLabel`; never a foreign catalogue | empty model, empty list | S-IN-04 |
| a cached sound library (either direction) | store/read the catalogue in the library-linked format (`instruments.md`); hash mismatch is stale, never applied | no catalogue = no names, reported | S-IN-17 |
| a loop point | loop from it | no loop + report line | S-IN-07 |
| measured timing/effect laws | use the family's law for every projected lane | name the lane "not projected" | S-IN-08 |
| per-note velocity state | fill `velocities`; the Velocity tab is enabled for it | empty; no Velocity tab | S-IN-12 |
| effects in use | report the families (target decides tabs) | no tabs beyond the song's own state | S-IN-11 |
| hardware identity (chip/voices/RAM/tracks) | correct `version()` + catalogue row | do not claim `Current` | S-IN-10 |
| a companion/library reference | resolve it or refuse by name; never substitute a neighbour | (single-file source) | S-01, S-IN-13 |
| a writer for the same id | register it; same-id target policy resolves to it | `kSourceOutputTargets` row (source-only) or the lowest target | S-05, S-OUT-06 |
| several possible songs per open | `ImportOptions::sourceSlot` selects the named member | open the only document | S-IN-06 |

**What "or says why not" means:** a sentence in the import report or a catalogue caveat, in English (drivers
emit English diagnostic text; the UI localises its own sentences). It does not mean a silent empty list.

---

## Part E — what is enforced today

| mechanism | enforces |
|---|---|
| `core/include/akseq/config/driver.h` `static_assert`s | unique ids, title keys, sane budgets, platform naming/grouping, legato/multisample honesty, known preferred targets |
| `tests/driver_registry.cpp` | the registry table's expected order and the laws keyed off it |
| `tests/plugin_registry.cpp` | registration, duplicate refusal, adapter equivalence for built-ins, and the fixture-free conformance sweep (catalogue-row/version/allocation agreement, `canRead` negatives, named deterministic refusals, `wantsDriverBase` refusals, the catalogue capability) |
| `tests/driver_repository.cpp`, `tests/driver_fit.cpp` | the library repository and the instrument-fit laws |
| `tests/<family>_*.cpp` | per-family decode/encode laws, round trips, refusals, census summaries |
| `ctest --test-dir build-ui` | the whole suite; new tests must be registered in `tests/CMakeLists.txt` with `/W4 /permissive-` |
| `pwsh -File tools/verify_checks.ps1`, `tools/selftests_all.ps1` | the headless shell battery; `SKIP` for missing fixtures is not a pass |
| `--locale en --ui-strings`, `--locale ja --ui-strings` | catalogue keys resolve in both languages |
| `python tools/check_driver_kit.py` (manual until G-6 wires it into CTest) | the kit's paths, `Class::member` names, enumerators and interface pure virtuals still match the tree, and `docs/README.md` indexes the kit |
| the receipt (`library/drivers/receipt.md`) | S-01/07/09/13/14 and the review-only items |

**Not automated yet (kit gaps G-1 … G-6 in `library/drivers/README.md` §185.7):** the shell adoption of the
driver-owned catalogue (the contract + N64 implementation landed 2026-11-13; the shell still calls its own
per-family routes — G-1), the fixture table the conformance sweep needs before it can prove a successful
read/encode (G-4), an open-must-not-disturb-view-state gate, the id-chain duplicates in
`play/target_bake.cpp` and `driver_repository.cpp`, and the tripwire's CTest wiring (G-6). The
instrument-catalogue loader migration (S-IN-17 / `instruments.md`) is specified, not shipped. Until those
land, the affected items are `[RECEIPT]`/`[REVIEW]` and an unverified claim is a failed standard, not a
bonus.

---

## Part F — anti-patterns, by incident

| looks like | is | instead |
|---|---|---|
| "the set had no blob names, so it used the font next door" | S-01 | refuse by name; the census says which songs lost their font |
| "the address was unknown, so the info column shows `0x0`" | S-IN-05 | `0 / 0` hides the field |
| "the loop wasn't in the file, so it loops at the repeated bytes" | S-IN-07 | no loop + report line |
| "the song didn't fit, so it was shortened" | S-OUT-03 | refuse by name; report the region budget |
| "the Instruments tab had no N64 list, so it showed FF7's" | S-IN-04 | empty list, never a foreign catalogue |
| "the row title was the file name" | S-IN-02 | the source's own name, else a structural label |
| "opening the song opened the Effects tab too" | S-IN-09 | view-state neutral open |
| "the family check was a list of ids, and it drifted" | S-08/S-12 | catalogue-row data, asked once |
| "the check passed before and after the fix" | S-14 | say what a deliberately broken build would do to the check |
| "all checks pass" (with the fixture absent) | S-14 | `SKIP`, named |

---

*Driver Kit v1 — 2026-11-12, moved into the `library/drivers/` folder of the portable library repository on 2026-11-13. The contract of record
is `core/include/akseq/driver/driver.h`, `registry.h`, `config/driver.h` and `collection/song_catalog.h`; on
any disagreement the header wins and this file is a defect. Entry file: `library/drivers/README.md`.*
