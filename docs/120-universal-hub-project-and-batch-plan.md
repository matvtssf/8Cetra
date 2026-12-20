# 120 — The universal hub, project files, and batch conversion: the plan

> **2026-12-20 capability audit:** this is an earlier round's record. Statements about a driver having no output writer (FF8/FF9, FF4-6/SNES, N64, GC, IT, FFX, ...) describe that round, not today: 22 output writers are registered (19 writable, 3 read-only). The current state is `docs/247-effects-destination-capability-audit.md`.

**Status: PLAN ONLY.** No product code changes accompany this document. It records the user's request
(2026-10-21), the current state, and the phase plan we will work through in future rounds. The first concrete
step (H0) is small and can be scheduled independently of the active interface/fidelity work.

## 120.0 The request

The user, 2026-10-21:

> "we will eventually need to design a main target internal format that can support everything and then output to
> whatever format anyone wants (even going from DS or PS1 to SNES, with limitations of course) but right now I'm
> not sure if we have it set up that way. We'll eventually need to create a file format where we can open and save
> projects. Maybe even bulk convert entire song lists, etc.. put those into a plan and we'll work through it in the
> future"

Three pillars:

1. **A universal hub model** — one internal format that can represent everything the input drivers decode and
   everything any output driver can carry, so a song can go from any source to any target (with named limits).
2. **A project file format** — open/save the working session, not just export a target file.
3. **Batch conversion** — whole folders/song lists converted in one operation, with a report.

**Verdict on "are we set up that way today": no, not yet — but we are close in principle.** The canonical model is
already the hub by decision (docs/40 §3: "the master format is GROWN, not built"), and the document-model parts
exist (docs/03 §3.3). What is missing is that the hub is still **AKAO/FF7-shaped**: every input translator maps
into a PSX-AKAO vocabulary, each output writer bakes from it with target-specific code, there is no machine-readable
capability layer or conversion planner, and nothing persists a working session. Projects and batch conversion do not
exist at all.

That verdict is the 2026-10-21 state and is kept as written; the neutral hub it asks for has since landed
(docs/154, docs/158 §158.9, and docs/189 for the playback side), so read "still" in the paragraph above as "then".

The plan below grows the existing hub rather than replacing it, and it keeps the native byte-exact path untouched
(the round-trip gates must never regress).

### 120.0.1 Decisions resolved by the user (2026-10-21)

These six answers are now requirements, not questions. Everything below is written to them.

* **D1 — name/extension: `.8CT`.** The project file is the 8CT project; canonical spelling `.8CT` (Windows
  filesystems are case-insensitive, so lower-case may appear on disk; the app writes `.8CT`).
* **D2 — the project embeds the FULL sample library** of the source container, not only the samples the song's
  programs happen to use, content-hash deduplicated. The container must also be **prepared for future song
  collections and sound-effect creation** (the user's long-term goal is a full edit suite), so the layout is
  per-song scores plus container-level assets, not a single-score file.
* **D3 — the native anchor is always kept, and samples are stable.** Editing an FF4 song must not swap the
  existing samples out; only newly added samples are added. On save the app must **warn that the source container
  the samples came from (the originating music file) must still exist** — it is the provenance and the
  re-extraction / native round-trip anchor. H4 decides whether that is a warning or a blocking notice, but it
  must be surfaced every time a project with a native stream is saved.
* **D4 — "batch convert" is replaced by bulk open → bulk export.** The user bulk-opens a song list into a
  session/library, and bulk export is offered over the opened set; there is no blind "convert this folder"
  operation that writes files without the songs having been opened and inspected.
* **D5 — targets are the existing output writers only:** `ff4`, `ff5`, `ff6`, `ct` (Chrono Trigger's V4-CT SNES
  target) and `ff7`, `ff8`, `ff9`. No DS/Nitro or SMD/WDS output writers are in scope. Sources with no native
  target default to **`ff9`**.
  **AMENDED by the user, 2026-10-21 (docs/122 §122.0 decision block):** an **`ffx` output driver exporting PSF2
  joins the target set** (eighth writer; data-only — container + BGM + WD, driver binary user-supplied), and an
  FFX/PS2 import defaults to **`ffx`**, not `ff9`. The other non-targets above stand.
* **D6 — project UI state is optional and non-authoritative** (pane layout, tabs, zoom, selections may be stored
  for convenience; loading must not depend on it).

## 120.1 What already exists (do not rebuild it)

| Layer | State on 2026-10-21 | Where |
|---|---|---|
| Document model | Canonical score + source blob + format id + **fidelity map**; two export strategies (surgical patch vs regeneration); decompressed-stream round-trip guarantee | docs/03 §3.3 |
| Hub decision | Master format grown on demand; NES forced eight fields: voice kinds, procedural articulations, per-track tempo, loop edges, period-linear modulator depth, source envelope programs, tick-domain timing, noise/pitch-mod flag events | docs/40 §3 |
| Neutral units | 17-field cross-system modulator schema in physical units (rate Hz, depth cents/dB/pan, delay s, shape, polarity, scope, cadence, enable, inverse law) with [M]/[C]/[D]/[U] evidence rules | docs/32 |
| Effect storage per driver | Storage/native table per effect and context (melodic vs drum) for every driver | docs/81 |
| Driver contract | Versioned capability description on the output side, plugin boundary | docs/83, docs/84 |
| Capability bits | `config::MusicSystemDriver`, `AkaoVersion`, multisample flag, allocation policy, FF9 base capability table | `core/include/akseq/config/driver.h`, `core/src/codec/akao/akao_v3_capabilities.*` |
| Input families | SNES AKAO v1/v3/v4, NES 2A03 ×3, PSX AKAO V1.0/V3.1/V3.2, Sony SEQ+VAB, TOSE SNTp, Square SMD/WDS, NDS/Nitro (in flight) | docs/23–119 |
| Outputs | FF7 V1.0 writer, FF8 V3.1 writer, FF9 V3.2 writer, SNES FF4/FF5/FF6 target bakes, PSF container writer | `core/src/codec/akao/`, `core/src/driver/` |
| Playback | The Player (PSX-shaped: 24 voices, PSX ADPCM) with the S-DSP echo path; other sources transcoded into it — playback is now the **selected output driver's own engine** (docs/189) | docs/08, docs/77 |
| Persistence | Settings only. Sessions are ephemeral; export writes a target file. **No project format.** | — |
| Batch | None. | — |

## 120.2 What "support everything" can and cannot mean

A hub is a **semantic superset**, not a byte format. Two representations must coexist:

* **Native stream** — the source bytes plus recorded edit operations. This is the only way to keep byte-exact
  round-trips (G1) and the surgical-patch strategy. It is also the fallback for anything the hub does not model.
* **Hub score** — the editable, target-independent representation. Cross-target conversion and project editing
  operate on this.

The document envelope (docs/03 §3.3) already names both; the plan adds the hub score as a first-class, versioned
artefact and a **capability/loss layer** that says, before an export, exactly what will be encoded, approximated,
or dropped.

Limitations are the *feature*, not the failure: "PS1 → SNES" means 24→8 voices, PSX ADPCM→BRR, reverb→echo
(EDL/FIR mapping), LFO grid quantisation, key-split flattening, and a loss ledger that states each of those. The
engine's job is to make the loss explicit and deterministic, never silent.

## 120.3 Pillar A — the hub score (semantic model v2)

The hub is defined in a new `hub/` namespace (working name) and is a peer of the existing FF7-shaped model during
the transition; the FF7-shaped `codec::akao::Sequence` becomes the native projection for the AKAO-PSX family rather
than the universal centre.

### 120.3.1 Structure

* **Song metadata** — title, source format/game, authoring credits, provenance (source path/hash), edited flags.
* **Timing** — canonical tick grid (choose PPQN, e.g. 480, and store the conversion from the source's own
  resolution), a tempo map (tick → BPM), and a time-signature/measure map. Per-source native timing units are kept
  in provenance so native re-encoding stays exact. Both tick-domain and second-domain views must be derivable;
  docs/40's tick-domain requirement is the anchor.
* **Tracks/parts** — stable ids, names, logical role, voice-class hints (`sample`, `psg`, `noise`, `procedural`),
  priority/allocation hints, monophonic/phonophonic shape, root key/transpose/tuning. The hub does **not** fix a
  voice count; allocation is a target decision.
* **Notes** — pitch (semitones + cents where a source carries fine tuning), gate length, velocity (source range +
  normalised), tie/slur/legato flags, per-note articulation/sample override where a source has it, and links to
  any per-note expression/LFO instances.
* **Instruments** — a bank of typed instruments:
  * **sample** (canonical PCM16 mono at source rate, loop metadata, optional origin codec bytes; dedupe by hash),
  * **PSG tone/noise/triangle** (duty/noise period or a reference to a synthesised wave program),
  * **procedural** (macro/envelope program such as NES envelope tables or a driver's software level program),
  * **drum kit** (key/range → articulation map),
  * **key-split/multisample** zones,
  * per-instrument base note/tuning, volume/pan/reverb-send defaults, and envelope representation
    (canonical ADSR fields plus source-specific envelope programs where they exist).
* **Banks/programs** — program→instrument map, bank switching for multi-bank sources (DS SDAT, Sony VAB, SMD/WDS),
  and content-hash dedupe.
* **Effects** as typed event instances with canonical units (docs/32 is the authority for modulators; docs/81 for
  per-driver storage):
  * volume/expression (with fades), pan and per-track send,
  * pitch (bend, slide, portamento, tuning, transpose),
  * LFOs: vibrato, tremolo, pan LFO — rate Hz, depth in cents/dB/pan, delay s, shape, polarity, scope, cadence,
  * envelopes: ADSR overrides, envelope programs, depth/rate slides where a source has them,
  * reverb/echo: send on/off, depth, and a target-mapped character (PSX preset/depth vs SNES EDL/FIR/EFB),
  * drum mode, noise, pitch modulation flags,
  * loops: start/end/count/break with nesting; control flow: repeated sections/calls (expanded at import where the
    source's flow is deterministic).
* **Fidelity map** — per event/field: captured from where (source offset), dropped (with reason), inferred
  (with rule). This is the machine-readable half of the loss ledger and it is what makes projects debuggable.

### 120.3.2 Rules for growing the hub

* A field is added only when a real source forces it — the docs/40 "grown, not built" decision stands.
* Canonical units never use a target opcode's unit. Conversion to operand units happens in the target planner.
* Every hub field carries [M]/[C]/[D]/[U] evidence in its defining doc; no field is "obvious".
* The existing FF7-shaped model stays as the native projection for AKAO-PSX; its gates (byte-exact round-trip,
  corpus digests) remain the contract for that family.

## 120.4 Pillar B — output to any target: capability layer and conversion planner

### 120.4.1 Target capability descriptors

**The target set is fixed (D5, as amended 2026-10-21):** the seven existing writers — `ff4`, `ff5`, `ff6`, `ct` (SNES AKAO V1/V3/V4/CT)
and `ff7`, `ff8`, `ff9` (PSX AKAO V1.0/V3.1/V3.2) — **plus `ffx` (PSF2 output, user decision in docs/122)**. Every source without a native writer among those defaults to
**`ff9`** (FFX/PS2 sources default to their native `ffx`); the descriptor layer exists so cross-target conversion can state its limits, not to add new output
formats on speculation (no DS/Nitro or SMD/WDS output is planned).

Every output driver publishes a versioned descriptor (data, not scattered booleans):

* identity/version, max tracks/voices, allocation policy, native sample rate and codec (and loop-quantisation
  grid), max sample bytes/bank budget;
* note encoding: pitch range, duration grid/limits, tie/rest forms, per-note velocity (yes/no), velocity route;
* instruments: key-split/multisample support, drum kits, PSG/noise support, envelope carrier (hardware ADSR vs
  GAIN vs envelope programs);
* effect families with operand ranges/quantisation: volume/expression/fades, pan/fades/LFO, pitch slide/portamento,
  vibrato, tremolo, ADSR overrides, reverb/echo, loop/control-flow forms, tempo/time-signature encoding;
* conversion-relevant constraints (e.g. FF7 single bank; SNES 8 voices; PSX loop block quantisation).

The descriptor is compile-time-asserted against docs/81's storage table and docs/32's modulator rows, the same way
the existing capability table is asserted today.

### 120.4.2 The planner

For a hub score × target descriptor the planner produces a deterministic **plan** and a **loss ledger**:

* **encode** — representable as-is (possibly quantised onto the target's grid with a stated error);
* **approximate** — named rule + law + measured error bound (e.g. vibrato rate grid, EDL quantisation, reverb
  preset by nearest delay path, 24→8 voice reduction, velocity baked into expression, tempo slide as stepped
  events or a fade);
* **drop** — no representative; reason recorded (e.g. per-note pan on a target without pan, depth slides with no
  carrier).

The plan is shown before export (UI) and stored in the project; the export runs from the plan, so "what you see" and
"what is written" cannot diverge.

Cross-family examples the matrix must cover when each writer exists:

| Source → target | Main losses |
|---|---|
| PS1 → SNES | 24→8 voices, PSX ADPCM→BRR, reverb→echo (preset/tail mapping), LFO grid, key splits flattened |
| DS → SNES | 16→8 voices, IMA-ADPCM→BRR, dry reverb→echo choice, PSG/noise synthesis, velocity bake |
| SNES → PS1 | 8→24 voices is free; echo→reverb preset, BRR→ADPCM, EON per-track send approximated by C2/C3 |
| NES → PS1 | Already implemented (docs/39/40) and the first proof that the hub idea works |
| PS1 → PSX native | Must stay byte-exact through the surgical path |
| any → same family | Prefer native short-circuit when the hub score is unmodified |

### 120.4.3 Native anchor

The native stream must never be degraded by the hub. The rule:

* target == source driver and the source supports surgical patching → **native path**, byte-exact gates unchanged;
* hub edits that the native encoding cannot express mark the native stream stale and force regeneration, with the
  UI saying so;
* cross-target conversion always regenerates from the hub and attaches its ledger.

## 120.5 Pillar C — the project file format

### 120.5.1 Goals

Self-contained, deterministic, versioned, crash-safe, portable, deduplicating, and inspectable enough to debug
without the app. A project is the four §3.3 parts (native stream, hub score, format id, fidelity map) plus target
selection, container-level assets and UI state. Per D2 it embeds the **full source sample library** and its layout
must already accommodate a **song collection** (several scores sharing container assets) and, later, a
**sound-effect creation** section; per D3 the source container's provenance is retained and the save path warns
that the originating music file must still exist.

### 120.5.2 Container (`.8CT`)

A zip-style container (deflate now; zstd later if size demands) with a versioned manifest — inspectable with any
zip tool, partially extractable, no new binary parser risk:

```
project.8CT
  manifest.json        formatVersion, appVersion, created/modified, source provenance (path + hash),
                       target selection, per-song ids, sample-library summary, hashes
  songs/<songId>/      one directory per song so a collection shares the container (v1 ships one,
                       but the manifest is a list from day one)
    hub.bin            canonical hub score (versioned binary; debug builds may also write hub.json)
    native/            optional native stream: source blob, format id, edit ops, fidelity map
    reports/last.json  last conversion ledger for this song (human/machine readable)
  banks/               the FULL embedded sample library: chunks by sha256 + bank descriptors, dedupe
                       across songs/targets (D2 - not only the samples the song's programs use)
  sfx/                 RESERVED for the future sound-effect creation section (no reader in v1)
  targets/<id>.bin     optional baked target + loss ledger cache (derived; invalidated by hub digest;
                       absent by default)
  ui/state.bin         optional view/selection/pane/effect-tab state (D6: non-authoritative)
```

The extension is **`.8CT`** (D1). On save with a native stream the app surfaces the D3 warning that the source
container of the samples must still exist; H4 decides whether the save is blocked or only warned, but the notice is
mandatory.

### 120.5.3 Modes

* **Native project** — source blob + hub mirror + edit ops. Export to the source target uses the surgical path;
  byte-exact gates continue to apply.
* **Converted project** — hub + chosen target + ledger. Export regenerates for that target.
* **Hybrid** (recommended default when a source exists) — both; the hub is authoritative for editing and
  cross-target export, the native stream is the anchor for the source target.

### 120.5.4 Semantics and robustness

* Atomic save (write temp + rename), autosave to a sibling recovery file, dirty detection, "recover unsaved
  project" on launch.
* Undo/redo: session in-memory by default. Optional checkpoint snapshots; do not serialize the full undo stack in
  v1.
* Versioning: integer `formatVersion`, in-place migrations, older app refuses newer with a clear message; test
  fixtures for each older version (synthetic, small).
* Security/robustness: bounds-checked readers, no embedded code, fuzz tests for truncated/corrupt archives.
* Size: samples dominate (a DS SDAT library can be ~20 MB); dedupe by hash, stream on load, and keep target caches
  out of the file by default (derived, not authoritative).
* Interop: export/import a "bundle" (project + assets folder) for sharing; self-contained is the default.

## 120.6 Pillar D — bulk open and bulk export

Per D4 there is no blind folder-conversion operation. The workflow has two stages:

1. **Bulk open** — the user selects a folder / `.m3u` / song list and opens every file into a session/library
   (each song becomes a document; the project container may hold the collection).
2. **Bulk export** — over the opened set, the user chooses a target and exports/converts; the operation reports
   per-song fidelity and can be re-run on a subset.

### 120.6.1 Engine

A headless engine in core, used by both the CLI and the UI (one implementation, two front-ends). Work units:

* `BulkOpen { input list, open options }` → an opened set, with per-file status and failure isolation.
* `BulkExport { opened set, target, target options, output kind (project | target file), output dir, naming
  pattern, report path }`.
* Isolation: each song runs through the same single-song open → hub → planner → export path; no second code path.
* Determinism: same inputs + options → same outputs (timestamps confined to the manifest; digests tested).
* Worker pool: N workers, each with its own context (no globals); per-worker memory budget; large banks streamed.
* Resilience: continue-on-error, retry, resume from the report/manifest (skip completed outputs whose hashes match),
  nonzero exit only for failed jobs.
* Reporting: JSON + CSV per song (status, source, target, duration, bytes, counts by loss class, warnings) plus
  aggregate totals; the report is the triage tool.

### 120.6.2 Front-ends

* CLI: `8cetra --open-list <dir|m3u|list.txt>` (bulk open; prints per-file status) and
  `8cetra --export-list <loaded-set.json> --target <driver> --out <dir> --report <path> [--jobs N]
  [--continue-on-error] [--kind project|target]`; progress to stdout; stable exit codes. The two flags can be
  chained in one invocation for unattended runs, but the session is always opened (and reported) before export.
* UI: Song List multi-select → "Open selected" (or open a folder/`.m3u`), then "Export selected…"/"Convert
  selected…" (target, output kind, folder, options) with a progress queue, cancel, retry-failed, and a link to
  the report. The same engine backs both.

### 120.6.3 Naming and collision

Name pattern tokens (`{source}`, `{title}`, `{index}`, `{target}`), sanitised per filesystem; collisions are an
error by default, with explicit `--overwrite`/`--suffix` opt-ins.

## 120.7 Phases and milestones

Relative sizing, no calendar promises (docs/05 §5.4). Each phase is independently shippable and must not block the
active driver/UI rounds.

| Phase | Name | Size | Depends on | Exit criteria |
|---|---|---|---|---|
| **H0** | Capability matrix + loss ledger v0 | S | — | One document table: driver family × effect family × target family with encode/approx/drop and the existing evidence; gaps named. Generated from docs/77/81/32 and the driver capability code, not hand-waved |
| **H1** | Hub score schema v0 + spike | M | H0 | `docs/` schema draft; a `scratch/` spike converts one DS→SNES and one PS1→SNES song through a hand-built intermediate, listing losses; no product code |
| **H2** | Input adapters emit the hub | L | H1 | Every existing input family imports through the hub with the same note/track counts as today; existing corpus gates unchanged; FF7-shaped model becomes a projection |
| **H3** | Output descriptors + conversion planner | L | H2 | Descriptors for the existing writers; planner produces encode/approximate/drop + ledger; native short-circuit preserved (byte-exact gates green); cross-target matrix tests |
| **H4** | Project file format | M | H1, H2 | Save/load digest equality; migration + corruption tests; autosave/recovery; native project exports byte-exact; UI open/save/recent |
| **H5** | Bulk open + bulk export | M | H3, H4 | Bulk open a folder/`.m3u` into a session; bulk export over the opened set; corpus reports; deterministic outputs; resume/collision semantics tested |
| **H6** | Hardening and freeze | M | H3–H5 | Perf (200-song sets), fuzz, plugin docs, capability schema versioned; docs/STATE updated; no regressions in existing gates |

Dependencies are real but the phases are ordered so that H0/H1 (small) can start at any time without touching the
active product work.

## 120.8 Risks and open decisions

Items carrying a RESOLVED tag were answered by the user on 2026-10-21 (120.0.1); the reasoning is kept because it
explains the decision.

1. **Hub vs native duplication.** Keep both; native is an anchor, hub is authoritative for editing/cross-target.
   Conflict rule: native edits regenerate the hub; hub edits stale the native stream; the export target decides the
   path. **RESOLVED (D3):** the native anchor is always kept and existing samples are never replaced by an edit.
   The remaining technical choice is whether the hub mirrors native data or records deltas (H2 decision).
2. **"Support everything" scope.** **RESOLVED (D5, amended 2026-10-21):** targets are the seven existing writers plus the **`ffx` PSF2 writer** — `ff4`, `ff5`,
   `ff6`, `ct` (SNES) and `ff7`, `ff8`, `ff9` (PSX); every other source defaults to `ff9` (FFX defaults to `ffx`). The hub still grows on
   demand and never speculatively — `ffx` exists because the user asked for it by name (docs/122).
3. **Effect unit authority.** docs/32's schema is the canonical units; every conversion needs a measured law and an
   error bound. No generic "close enough".
4. **Control flow / variables.** SMD/WDS and SSEQ carry variable/random/conditional commands. Policy: expand
   deterministic flow at import; keep the native stream for native export; drop variable-driven behaviour with a
   named diagnostic. No VM in the hub.
5. **Timing domains.** Canonical ticks + tempo map; store native timing units per source for exact re-export.
   Open: canonical PPQN (480 recommended) and rounding rules — decide in H1.
6. **Sample canonicalisation.** Decode to PCM16 + loop metadata, keep origin bytes; transcode per target; report
   loop-grid losses (PSX block quantisation is already documented, docs/26).
7. **Voice allocation.** Hub tracks are logical; allocation is a target decision. Cross-target reduction policy
   (priority, merge non-overlapping, drop) must be deterministic and counted.
8. **Project size/assets.** **RESOLVED (D2):** the full source sample library is embedded (content-hash deduped),
   not only the samples a song uses. The global content-addressed cache stays a later optimisation; the full
   library makes project files larger (a DS library is 11-20 MB compressed) and H4 must measure the result.
9. **Migration.** There are no legacy projects to migrate; versioning starts at the first release. Older app
   refusing newer is acceptable and explicit.
10. **Fixtures.** Projects with real samples are user data; tests use synthetic tiny banks; fixtures are never
    committed.
11. **Performance.** Hub projection must not slow single-song open/play; target caches keyed by hub digest.
12. **What first?** H0 then the H1 spike. These decide the schema with evidence before any refactor.
13. **D3 warning semantics.** On save of a project with a native stream the app warns that the source container
    must still exist; H4 decides whether that is a warning dialog or a blocking check, and whether the check is
    path-existence only or a hash verification. (Must be surfaced either way.)
14. **Collection and SFX container growth.** D2 asks the container to be prepared for song collections and a
    future sound-effect section. v1 ships one song, but the manifest lists songs and `sfx/` is reserved now, so
    adding them later is additive, not a format break.

## 120.9 Non-goals

* No real-time cross-platform conversion during playback; conversion is an offline bake.
* No claim of bit-exact audio on non-native targets; the ledger is the honesty mechanism.
* No DS/XG output writers (confirmed 2026-10-21, D5); inputs can exist without outputs.
* The native byte-exact paths are never replaced by the hub; surgical patching stays for native targets.
* No full DAW features (no audio tracks, mixing desk, plugins); this is a sequence/music project format. The
  song-collection and sound-effect creation sections are container growth, not a DAW.

## 120.10 First steps when this is scheduled

1. **H0** — write the capability/loss matrix doc (small; uses the tables we already maintain). This defines the
   vocabulary the rest depends on and will expose any silent coupling immediately.
2. **H1** — schema draft + scratch spike: one DS→SNES and one PS1→SNES conversion through a hand-written
   intermediate, with every loss counted. If those two are clean, the schema is real.
3. Then create the goal and work H2→H6 in order, each phase verified and committed separately.

## 120.11 References

docs/03 (architecture, document model), docs/05 (roadmap conventions), docs/32 (modulator schema), docs/40 (the hub
decision and NES-grown fields), docs/77 (per-driver effect matrix), docs/81 (instrument/effect storage and
capability table), docs/83–84 (driver contract/plugins), docs/107 (input-driver implementation pattern),
docs/109–119 (the recent input rounds whose corpus reports the matrix will reuse), docs/STATE.md.
