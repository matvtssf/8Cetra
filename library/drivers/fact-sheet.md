# The driver fact sheet (fill-in template)

**Part of the driver kit** — read `library/drivers/README.md` first, and `library/drivers/standards.md`
before you fill this in. Copy this file to `docs/<next-number>-<family>-driver-facts.md`, fill every row, and
keep it beside the driver. It is the design of record for the catalogue row, the report lines and the tests.

**Filling rules (this is the gate, not paperwork):**

* Every factual cell carries an evidence tag: `[V]` verified against a primary source, `[C]` community
  claim, `[?]` open (legend: `docs/README.md`). A cell with no tag and no source is not filled.
* A `[?]` in a **Current-blocking** row (marked CB) means: implement it as a **named refusal or a report
  line**, land the catalogue row as `Future`, and list it under "Open facts" in §10. It never becomes a
  default value (S-13).
* If any format-fact row is `[?]`, you are not ready to code: your next deliverable is the research
  document (`library/drivers/research.md`), not an adapter.
* Names in the "write scope" table are the files you may edit. Anything else needs a shared-file
  agreement (AGENTS.md §11).

---

## 0. Header

| field | value |
|---|---|
| Family / music system | |
| Driver id(s) | |
| Direction | input / output / both |
| Date and author | |
| Kit version | Driver Kit v1 (2026-11-12) |
| Proposed catalogue status | `Future` / `Current` (Current requires the receipt, S-05/S-OUT-11) |
| Research document | `docs/<number>-<family>-driver.md` |
| This fact sheet | `docs/<number>-<family>-driver-facts.md` |

## 1. Identity and hardware (fills the catalogue row)

| field | value | evidence |
|---|---|---|
| Stable id(s) — persisted forever, never translated | | |
| Game/system name (for `driverSystemName`, e.g. "PSX", "SFC/SNES", "NES", "N64", "PC") | | |
| Release date (for the release-ordered registry) | | |
| `AkaoVersion` enumerator (new value? which range/family: Ps1 / Snes / Nes / None) | | |
| Channel allocation policy: `OneToOne` / `OneToOneWithReleaseAlternation` / `LowestPriority` | | CB |
| Hardware voices (`budget.channels`) | | CB |
| Hardware sample RAM bytes (`budget.aramBytes`; 0 only if not established and status Future) | | CB |
| Track ceiling (`budget.maxTracks`; 0 = no architectural limit) | | CB |
| Reverb/echo unit present on this hardware? (`MusicSystemDriver::reverbHardware`) | | CB |
| Other tracked laws: legato mode? multisample instruments? (only if the format really has them — `static_assert` checked) | | CB |
| Chip/VRAM label the panes should show (`driverChipLabel` derivation) | | CB |

## 2. Container, detection and input shape

| field | value | evidence |
|---|---|---|
| `InputKind` (PsfImage / SpcSnapshot / RomImage / ModuleFile / SetImage) | | |
| `canRead` predicate — the exact cheap structural test (magic, size, offset), no decode | | CB |
| Detection order relative to the other drivers (why this position) | | CB |
| Load address / VMA (`InputBytes::loadVma`) | | |
| Companion/overlay needs (`overlay`+`overlayVma`, `_lib`, psflib, set image) | | |
| What "one document" means for this container (single file? one row of a catalogue? `sourceSlot`?) | | CB |
| What happens when the container is truncated / a reference is unresolved (the named error) | | CB |

## 3. The evidence ledger (format facts)

One row per fact the driver depends on. This is the section that stops an LLM from inventing a format.

| # | fact | tag | source / offset / command that reproduces it |
|---|---|---|---|
| 1 | sequence header layout | | |
| 2 | opcode table (all opcodes with operand widths) | | |
| 3 | note encoding (pitch/duration fields; where `duration` and `key` come from) | | |
| 4 | tempo law (base BPM, field semantics, units) | | |
| 5 | note sounding length / gate law (ties, slurs, legato) | | |
| 6 | loop encoding (one loop point? multiple? how it is represented) | | |
| 7 | envelope/ADSR encoding and the law converting it to seconds/levels | | |
| 8 | pan/volume/expression encoding and units | | |
| 9 | vibrato/tremolo/modulation encoding and units (or `[?]` → not projected) | | |
| 10 | voice allocation / channel assignment rule | | |
| 11 | instrument/sample bank layout, tuning, drum/percussion rules | | |
| 12 | sound-effect bank/table layout (if any) | | |
| 13 | the game's own names tables (songs, SFX, instruments) | | |

## 4. Model mapping (what the editor will see)

| model field | how it is filled | confidence |
|---|---|---|
| `Sequence` events: opcode + raw operands per tick | | |
| `duration` and `key` for every note/rest/tie event (the Player and every view read them) | | |
| tracks and their identities | | |
| hub material: `HubSample` list in SOURCE encoding + instrument map (the `bank`/`AkaoBank` row is the legacy carrier and is not the destination, docs/189 D189-4) | | |
| `bankLabel` (what the transport shows) | | |
| loop (from the source's loop point; else none + report) | | |
| tempo points | | |
| effect lanes the driver-aware reader will derive (volume/pan/reverb-send/modulation/…) | | |
| hub projection plan (`attachHubProjection` / `hub/*_projection`, docs/158/189) — which lanes project, which samples keep the source encoding, which facts are "not projected" | | |
| model extensions: `instrumentModel` (own instruments?) / `velocities` (per-note velocity?) | | |

## 5. The capability obligations (Part D of the standards, answered for this family)

| IF the source carries… | does it? | what the driver will do | standard |
|---|---|---|---|
| a name/tag table | | | S-IN-02 |
| a list of songs (ROM/disc/set) | | | S-IN-05/06 |
| a sound-effect bank/collection | | | S-IN-03 |
| instruments/samples with their own identity | | | S-IN-04 |
| a loop point | | | S-IN-07 |
| measured timing/effect laws | | | S-IN-08 |
| per-note velocity state | | | S-IN-12 |
| effects in use (report families; target decides tabs) | | | S-IN-11 |
| hardware identity | | | S-IN-10 |
| a companion/library reference | | | S-01/S-IN-13 |

## 6. Output side (only if this is a writer)

| field | value | evidence |
|---|---|---|
| `OutputForm` (SequenceBlock / Overlay / TextImage / SpcSnapshot / Psf2Container / ModuleFile / SequenceFile) | | CB |
| What the caller must supply (`hostImage`, `driverBase`, sample image, programMap, …) and what happens without it | | CB |
| `wantsDriverBase()` | | CB |
| Region/ARAM/sample budget and the refusal sentence when a song does not fit (never truncate, S-OUT-03) | | CB |
| Sample policy: target library / transplant source BRR / transcode source ADPCM | | CB |
| Program-map policy (`programMap` when the model's numbers do not already address the target's slots) | | CB |
| Report counts planned (identity/relocated/converted/approximated/dropped) and every dropped class | | CB |
| Same-driver round trip: encode → decode → model equality (what is compared) | | CB |
| Self-containment statement for the export dialog (self-contained vs needs the game's bank/set) | | CB |

## 7. Target policy (what a session defaults to)

| question | answer |
|---|---|
| Does a writer exist under the same id? (same-id rule answers first) | |
| If not: which output target should a song default to (`kSourceOutputTargets` row) | |
| What is lost when the song is re-targeted to each other writer family (one line per family, from docs/77) | |
| Which parts of the song are source-native only (cannot be expressed in the canonical model) — and how the report names them | |

## 8. Fixtures and tests plan

| item | plan |
|---|---|
| User's corpus (never committed; which directory/extension; expected count) | |
| Synthetic fixture (runs in CI with no game data) | |
| Refusal fixtures (wrong container, truncated, unresolved reference, out-of-range slot) | |
| Determinism check (read/encode twice, compare) | |
| Catalogue test (rows decode or are caveated; titles from the ladder; SFX only if the bank exists) | |
| Corpus census command and the pass criterion (per-failure names, not totals) | |
| Adapter-equivalence test (only if a direct non-plugin path exists) | |
| New ctest target name; `/W4 /permissive-`; `SKIP_RETURN_CODE` for fixture-gated tests | |

## 9. Status decision

| question | answer |
|---|---|
| Why `Current` (or why `Future`) — one paragraph, with the census numbers | |
| Which standards are `[GATE]` and green, which are `[RECEIPT]`, which are `[REVIEW]` | |
| Receipt: `docs/<number>-<family>-driver-receipt.md` filled? | |

## 10. Open facts (`[?]`) and open work

| # | open item | blocks `Current`? | plan |
|---|---|---|---|
| 1 | | | |
| 2 | | | |

## 11. Write scope (the files this driver may touch)

| path | why |
|---|---|
| `core/include/akseq/codec/<family>/…`, `core/src/codec/<family>/…` | codec |
| `core/include/akseq/config/driver.h` | catalogue row + laws (one row, in release order) |
| `core/src/driver/…`, `core/src/driver/builtin_inputs.cpp` / `builtin_outputs.cpp` | adapter + registration |
| `locales/en.txt`, `locales/ja.txt` | title key + sentences |
| `core/CMakeLists.txt`, `tests/CMakeLists.txt` | registration |
| `tests/<family>_*.cpp` | the tests above |
| `docs/<number>-<family>-driver*.md`, `docs/README.md`, `docs/driver-status.md`, `docs/STATE.md` | documentation and status |

*Every path outside this table is another owner's or another agent's. Coordinate before touching it
(AGENTS.md §11).*
