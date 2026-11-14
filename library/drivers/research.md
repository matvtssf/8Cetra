# The driver research protocol (measure before you code)

**Part of the driver kit.** Use this when the format has no measured facts in `docs/` yet — or when the fact
sheet's evidence ledger has `[?]` in a row you need. Its output is a **research document**, not code:
`docs/<next-number>-<family>-driver.md`, indexed in `docs/README.md`. Implementation starts only when the
facts that the driver's claims depend on are measured (S-13).

> The most expensive failure this project has paid for is a decoder built on plausible assumptions. Twelve
> "harmless" slur bytes rewrote a song (docs/10 §10.5.3); an unmeant assumption about which blob a set image
> names made 22 songs play the neighbour's soundfont (docs/176). A census is cheaper than either.

## R0.0 — The pipeline the research feeds: input -> Hub -> Output (docs/189)

A driver's output is not its own private model any more. Since [docs/189](../../docs/189-central-format-playback-design-2026-11-13.md)
the build has ONE central format and a three-stage pipeline, and the research document must measure the
source for all three stages, not just for its bytecode decoder:

```
  source bytes  --[ INPUT DRIVER ]-->  ImportedSong  --[ adoptHubProjection ]-->  hub::HubScore  --[ OUTPUT DRIVER / its playback engine ]-->  sound or file
```

1. **Input (the facts you are censusing).** The container, the driver's bytecode/field tables and laws
   (§R2–R4) are what the input driver turns into the **hub's material**: notes/tempo/loop/effect lanes, the
   instrument map, and the source's SAMPLES KEPT IN THEIR OWN ENCODING (docs/189 D189-4 — "material keeps its
   source encoding until an engine needs it"). A target converts only what it cannot sound; that conversion is
   the OUTPUT side, never the input driver's job. The current carrier envelope is `ImportedSong`
   (`core/include/akseq/driver/driver.h`), which the adoption funnel projects into `hub::HubScore`
   (`attachHubProjection`); its `codec::akao::Sequence` / `play::AkaoBank` fields are the **legacy
   AKAO-shaped projection** for families that have not migrated yet, and a new family must fill the hub
   carrier from its own material rather than treat the Akao bank as the destination. `InputBytes`,
   `ImportOptions` and `InputDriver::canRead/read/list` are what the research must be able to fill honestly.
2. **Hub (the neutral projection).** The adoption funnel `driver::attachHubProjection`
   (`core/include/akseq/driver/import_hub.h`) projects the imported song into `hub::HubScore` — the one
   neutral model every output stage reads (`docs/120`, `docs/158`, `docs/189` D189-1/D189-2). Research must
   name what the projection will carry and what it will refuse: loop point, tempo/timebase, per-track
   events, instrument/name rows, sample encodings (`HubSample::encoding`: `psx_adpcm`, `pcm_s16`, `brr`,
   `it_sample`, …), and every fact the source has that the hub cannot represent. A `[?]` law becomes a
   named "not projected" line in the import report — never a silent default.
3. **Output (the engine that will sound it).** Playback is an output-driver capability, and an engine that
   is not built yet is a NAMED fallback, never a silent relabel (docs/189 D189-6: "declared: N64 audio
   engine; running: PS1 SPU fallback"). So the research must answer: which engine will own this source's
   sound (the source's own hardware, or a fallback), and what does the source have to carry for the
   fallback to sound it (the samples in the source encoding, converted by the fallback's bake — e.g. the
   GameCube family keeps GC ADPCM4 in the hub and the PS1 fallback bakes it to PSX ADPCM, docs/189 D189-4).
   An output *writer* for the family is a separate decision: a family that has its own writer registers it
   and the same-id rule prefers it; otherwise the hub routes to the user's chosen output driver, whose
   default is the writer the session came from when one exists, else the standing default target.

**Where an oracle exists, it is still the evidence for the laws** (R4 below). Where it does not — and the
GameCube/Wii JAudio engine is the current example, docs/194 §194.9 — the research document must say so
plainly and state what replaces it (structure-before-semantics + corpus alignment), rather than promote a
community claim to `[V]`.

---

## R0 — Scope and sources

1. **Name the exact corpus.** Which user files/directories, how many documents, which versions/regions.
   List them by name, not "the ROM". You cannot census an unnamed set.
2. **Find every existing source of knowledge**, and tag it:
   * the game's own code/maps (a disassembly, a RAM map, a PSF `_lib`), `[V]` when you read the bytes;
   * external references already collected in `docs/` (see the family row in `docs/README.md`, and
     docs/66/73/105/106/113/169 for the reference-gathering precedent);
   * community documentation, `[C]`; forums/wiki claims stay `[C]` until a fixture proves them;
   * the reference implementations the project already tracks (`tools/vgmref/`, docs/02, docs/61–64).
3. **Write the research document skeleton now** with the section headings from `fact-sheet.md` §3. An empty
   evidence ledger is the to-do list; a prose description is not.

## R1 — Locate the driver in the data

* Find the driver code (or the format specification) and say where it lives in the container: offset/table
  address/entry point, how it is found (pointer from a fixed table? search for an opcode-dispatch pattern?).
  Record the command that finds it (a `tools/*.py` probe or a documented search) — a location nobody can
  re-find is a guess with a number.
* Map the **structure before the semantics**: header, track/pointer table, sequence sizes, bank/sample
  directory, effect tables. Draw it as an address table in the research doc.
* Every structural claim gets `[V]` + the exact offsets/bytes that show it.

## R2 — The opcode/field table

* One row per opcode/field: value, name, operand bytes, width, meaning, what happens when it is malformed.
* Note **widths** explicitly: a wrong operand width is how a decoder slips one byte and turns music into
  noise (docs/165/166's opcode-width tables are the precedent to copy).
* Note commands that change driver state (transpose, slur, legato, priority, tuning, loop point) and where
  that state persists.
* If an opcode is unobserved in the corpus, write `[C]`/`[?]` and have the decoder refuse or report it — never
  decode it as "probably fine". `docs/02`'s "unknown meaning, but harmless" is exactly the assumption
  docs/10 §10.5.3 falsified.

## R3 — The census

* Write the probe under `tools/` (named tool, documented what it measures; never a `scratch/` one-off that
  rewrites sources — AGENTS.md §6b).
* Decode **every** document in the corpus and print:
  * per-document pass/fail with the failure name and the first offending offset;
  * an opcode histogram (value → count) so an unobserved branch is visible;
  * track counts, event counts, loop presence, bank/sample usage;
  * resource ranges (song region used/available, ARAM used/available) so budgets are measured, not estimated.
* Store the census output in the research document as summary tables (counts + per-failure lists). Counts
  alone are not a census: a total hides which document failed.
* The pass criterion is **every document imports, or fails by name** — S-IN-14.

## R4 — The laws

Measure the laws the model consumes; each one gets a section with method, data and the command:

| law | what to establish |
|---|---|
| tempo | base BPM, field semantics, fractional handling, tempo changes |
| note length / gate | what a note byte's duration means, ties, rests, slur/legato/staccato effects |
| loop | where the loop point lives, one or several, repeat count, whether the driver's tick zero is the loop start |
| envelopes | ADSR/gain encoding and the conversion to seconds/levels the model uses (repeat the existing measured law for the hardware, docs/45/46) |
| pan/volume/expression | field units, curves, relative vs absolute |
| modulation | vibrato/tremolo LFO shape, rate/depth units, composition order |
| voice allocation | 1:1, lowest-priority-with-steal, release alternation — measure, do not assume |
| samples | bank layout, tuning/unity keys, loop flags, drum/percussion rules, noise |
| sound effects | the SFX bank/table layout and how one SFX is referenced |

**Where a hardware/console oracle exists, use it**, because a law read from code is still a claim:
the SNES SPC700 + S-DSP oracle recipe is docs/48 (`tools/mesen_launch.ps1` — never launch a Mark-of-the-Web
binary; AGENTS.md §7), the N64 USF oracle is docs/169 (headless MCP, `usf-oracle`), the PSX/PS2 oracles are
docs/169's neighbours. An A/B of the real render vs the model's render is the evidence that the law is right
(docs/152 is the model of a whole-set audio oracle round).

**Tag each law:** `[V]` measured, `[C]` claimed, `[?]` open. `[?]` laws are named "not projected" in the
import report and are never defaulted (docs/158 §5.3 precedent).

## R5 — Names, instruments and sound effects

* **Names:** find the game's own name tables first (song names, SFX names, instrument names). If none exist,
  use the project's evidence-based naming rule (docs/41) and say how a name was derived; a row with no name
  gets a structural label, not a file name. Never let a path become a title (S-IN-02, docs/176).
* **Instruments:** the bank's programs/drums/key splits/sample identities, and where the names come from —
  docs/81 is the instrument standard, `config::InstrumentModel` the type.
* **Sound effects:** the SFX bank/table, how a row is decoded, and the catalogue's `SongKind::SoundEffect`
  rows (S-IN-03). If the game has no SFX bank, say so and let the tab be empty with a reported reason.
* Every table gets its provenance: offset, table id, count, and the command that reads it.

## R6 — Deliverables and exit criteria

The research round is done when:

1. `docs/<number>-<family>-driver.md` has the structure, the full opcode/field table, the census summary and
   every law section, each claim tagged; the row is in `docs/README.md`.
2. Every generator tool used lives under `tools/`, is named, and says what it measures (AGENTS.md §6b).
2b. The **pipeline rows** are filled (R0.0): which facts land in the canonical model, what
   `attachHubProjection` will carry and refuse (named "not projected"), and which output engine/target will
   sound the source (declared engine vs running fallback, docs/189 D189-6). A driver whose research never
   says which engine sounds it is not ready to code.
3. The fact sheet (`fact-sheet.md`) can be filled with no guessed cells; remaining `[?]` items are exactly
   the ones the driver will refuse or name as not projected.
4. The corpus is named by file, and the census's pass criterion is met.
5. **No product code has been written yet** except probes/tools. The driver increment starts at
   `library/drivers/README.md` §185.5 step 3 with the facts already in hand.

If you cannot meet 1–4, say so plainly and stop: a driver built on `[C]` claims alone is the failure mode
this protocol exists to prevent. A smaller honest driver (fewer commands, named refusals, `Future` status)
is a real deliverable; a broad guessed one is not.
