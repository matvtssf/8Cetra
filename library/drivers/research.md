# The driver research protocol (measure before you code)

**Part of the driver kit.** Use this when the format has no measured facts in `docs/` yet — or when the fact
sheet's evidence ledger has `[?]` in a row you need. Its output is a **research document**, not code:
`docs/<next-number>-<family>-driver.md`, indexed in `docs/README.md`. Implementation starts only when the
facts that the driver's claims depend on are measured (S-13).

> The most expensive failure this project has paid for is a decoder built on plausible assumptions. Twelve
> "harmless" slur bytes rewrote a song (docs/10 §10.5.3); an unmeant assumption about which blob a set image
> names made 22 songs play the neighbour's soundfont (docs/176). A census is cheaper than either.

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
3. The fact sheet (`fact-sheet.md`) can be filled with no guessed cells; remaining `[?]` items are exactly
   the ones the driver will refuse or name as not projected.
4. The corpus is named by file, and the census's pass criterion is met.
5. **No product code has been written yet** except probes/tools. The driver increment starts at
   `library/drivers/README.md` §185.5 step 3 with the facts already in hand.

If you cannot meet 1–4, say so plainly and stop: a driver built on `[C]` claims alone is the failure mode
this protocol exists to prevent. A smaller honest driver (fewer commands, named refusals, `Future` status)
is a real deliverable; a broad guessed one is not.
