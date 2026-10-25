# FF6 → FF7 implementation round — handoff prompt
> **HISTORICAL (verified 2026-10-25): the FF6 import this prompt commissioned shipped (docs/49/50). Its LFO law was later measured and corrected - see docs/50 §3.1 / docs/82-lfo-oracle §3.1.**


**How to use this.** Paste this entire file into a NEW chat as the first message. It is written to be
self-contained: the research is finished and committed, and everything below is either a measured fact, a
hard constraint from the user, or a decision the new round has to make.

---

## 0. The job

Implement **Final Fantasy VI (SNES, AKAO V4) import into 8Cetra**, converting to the **FF7 (PSX AKAO)**
driver, modelled on what the FF4 (V1) and FF5 (V3) paths already do. The research is done; this round
builds.

The completed research is in the tree — **read these three first, before writing code**:

| document | why |
|---|---|
| [docs/49-ff6-snes-akao-reference.md](docs/49-ff6-snes-akao-reference.md) | The verified FF6 driver reference: ROM/ARAM mapping, song table, command set, tables, slur/echo/envelope mechanics |
| [docs/50-ff6-effects-specification.md](docs/50-ff6-effects-specification.md) | Every effect with its arithmetic and units, the echo templates, the per-song census, and the conversion rules |
| [docs/44-ff5-snes-akao-reference.md](docs/44-ff5-snes-akao-reference.md) | The V3 reference — FF6 is the version *after* this, so the FF5 code path is the closest model to copy |

Evidence from the research round is under `scratch/ff6/` (six reports: layout, VGMTrans semantics, driver
disassembly, Mesen measurements, song census, adversarial verification). `scratch/ff6/lead/handlers_final.txt`
is the cross-checked disassembly of all 60 command handlers. **That directory is gitignored — if you need
it permanently, copy it into `docs/` as a summary, do not commit the traces.**

---

## 1. Hard constraints from the user

1. **NO `.spc` files for import.** The FF6 `.spc` snapshots in `FF6SNES/` are **musical reference and
   oracle only**. Import reads the **ROM**. Reason, in the user's words: the whole sample library must be
   supported for the eventual output library, and "SPC support comes later".
2. **Do NOT name or number anything.** No sample names, no GM program numbers, no bank numbers, no drum
   numbers. The user will name every sample themselves tonight. Use **neutral placeholders** and make the
   manifest easy to fill in (see §4).
3. **The sample library must be uncorrupted.** Extract by **walking BRR blocks to their real end flag**.
   The FF6 directory holds `(start, loop)` pairs and **gives no length** — docs/49 §10A and task-1 both
   record this explicitly, and chaining entries by "next start" is known to be wrong. Verification is
   mandatory: every sample must round-trip, and the count reported must be the count actually walked.
4. **Multiple loop points must at least be documented, ideally supported.** The user, verbatim:
   *"FF6 has very interesting bits, where there are songs with multiple loop points. Dancing Mad is a song
   where if you defeat certain levels of a boss, the song plays and loops but there's more song data after
   the loop. When a certain boss goes to the next phase, that first loop is ignored and then the song
   continues then has another loop setting. We must support this, but I do not know how we can. It must at
   the very least be documented if no other music Driver supports it."* See §6.
5. **One conversion target.** Everything converts to FF7 today. Do not add a second target.
6. **The two modal buttons mean different things** (the user's expectation, verbatim):
   * **Convert** — "translates over the music from the FF6 music system into the current driver's
     (**including LFO**)". The FF6 vibrato/tremolo/LFO settings are **carried across**, converted per
     docs/50 §13.
   * **Arrange** — "keeps the **default FF7 vibrato**, and re-maps the entire song to FF7's samples (as if
     you were listening to the song in FF7 itself, it would take on FF7's stylistic choices and it would
     be arranged)". The FF6 LFO is **deliberately discarded** in favour of FF7's default, and the mapping
     goes to FF7's own samples rather than mirrored ones.
   **Arrange does not exist yet** — the mapping modal has one accept path today. See §5.
7. **Mesen 2 MCP, PSF SPU MCP and the app's own MCP are all to be used for accuracy** (§7).

---

## 2. What was measured, in one screen — trust these, they are committed

**The mapping.** For the driver's image, `ROM offset = ARAM + 0x050510`. Proved from a table whose content
is independently known (VGMTrans' `FF6_VCMD_LEN_TABLE`, occurring **exactly once** in the 3 MiB ROM at
`0x051E09`) and cross-checked window-by-window against 20 snapshots. Driver image **ARAM `$0200`–`$19B6` =
ROM `0x050710`**, 5,888/5,888 bytes. Confirmed independently by a second agent as a *sharp maximum*.

**The ROM.** 3,145,728 B, no copier header, HiROM+FastROM, title `FINAL FANTASY 6` at `0xFFC0`, SHA-1
`1c6a6dd90d3463f4532202199885a2c0e9a485f6`. **File offset == ROM offset.**

**Songs are NOT in the driver's window.** Each song's header sits in a separate window at `0x080000` or
`0x090000`; the header is at `W + D − 0x24`, where `D` is the **track region** address (not the header).
**84 candidates found, 77 confirmed against the oracle.** Details, predicate and traps: docs/49 §11.
Machine-readable: `scratch/ff6/rom_song_table.json` (per-song offsets, track counts, full command
histogram, and per-site tick offsets for `$C8/$C9/$CB/$CD/$D2/$E4/$E6`).

**The command set.** 60 commands `$C4`–`$FF`, operand widths from the driver's own length table at ARAM
`$18F9`, handler addresses from the 60 × `u16` at ARAM `$1881`. **Every row verified by disassembling its
handler.** Notes `$00`–`$C3` with **divisor 14**; tie = index 12 (`$A8`–`$B5`), rest = index 13 (`$B6`+).
Ladder at ARAM `$17D1` = `C0 60 40 48 30 20 24 18 10 0C 08 06 04 03`, and it is **not monotone**.

**Tempo.** SPC700 timer 0, target `$27` → `8000/217 = 36.8664 Hz`. **FF4/FF5 use `$24`.** Getting this
wrong makes every duration wrong by 1.4 %.

**Pitch.** Table at ARAM `$178F` (byte-identical to FF5's), three multiplicative inputs (per-program
tuning `$F740`, per-note tuning `$F760`, the table), 16.16 fixed point, octave as a shift.

**Envelope.** ADSR only. **GAIN is never used** — the driver names it once at boot, writes `$A0` to all
eight voices and never again, and ADSR1 bit 7 is set on every voice, so the hardware ignores GAIN.
Measured over 356,616 voice-frames. **Do not emit a GAIN envelope for FF6.**

**Slur/legato** (`$E4`/`$E5`, `$E6`/`$E7`): the slur's **primary** effect is suppressing the **key-off**
(the held latch `$0059` is re-set by every note byte while the flag is on; the gate at `$034C` skips the
key-off), and its secondary effect is suppressing the key-on after a one-shot gate. **Only a REST clears
the flag.** `$E5`/`$E7` are 4-byte `ret` stubs. 9,415 occurrences in 45 of 77 songs.

**Effects and their laws** (full arithmetic in docs/50): vibrato `$C9` and tremolo `$CB`, both
`(delay, rate, depth)` and both using the same two routines; rate law `increment = (rate+1) × 256` at
`depth = 255`, so **`f = 0.144 × (rate + 1)` Hz** — 0.144 Hz to 9.25 Hz, **a larger rate is faster**;
pan slide `$CD`/`$CE` (not a pan LFO); portamento `$C8` (1,853 sites in 15 songs); pitch modulation `$D2`
(69 sites in 10 songs); noise `$CF`–`$D1`; echo `$D4`/`$D5` + `$F2`/`$F7`/`$F8` + master `$F4`.

**Echo is per-voice and moves during a song** — EON changed 4× inside `216 uh` (`$03` → `$07`, voices
being added to the echo return mid-song). **FIR is animated in every song sampled: 105–325 distinct tap
vectors, rewritten every 60–192 frames.** A decoder that sets FIR once will not match. Measured templates
in docs/50 §9.3.

**Percussion: there is none to model.** No drum table, no `KEY_BIAS` — VGMTrans' drum model does not apply.
`$DC ProgramChange n` writes the program number **straight into SRCN**, so **program `n` IS sample `n`**.
Only **eight** samples are resident (directory at `$1B00`, `DIR = $1B`), and songs use SRCN 32+.

**Two answers the user asked for, already settled:** FF6 **has** slur support (and legato), and **GAIN is
never used**. Also: the user's memory that *216 uh* has bass slides was **right** — the first measurement
said otherwise because a 2-frame sampling stride aliased a ~2-frame modulation to a constant (0 vs 1133
mid-note pitch changes). **Any future pitch-shape claim must come from a 1.000-rows-per-frame capture.**

---

## 3. What exists in the tree to model on

**FF5's path is the template.** Its files, and the FF6 counterparts they imply:

| FF5 | what it does | FF6 counterpart to write |
|---|---|---|
| `core/include/akseq/codec/snes/akao_snes_v3.h` + `core/src/codec/snes/akao_snes_v3.cpp` | decodes a snapshot into FF5's own note/event model | `akao_snes_v4.h/.cpp` — **but from the ROM, not a snapshot** |
| `akao_snes_v3_rom.h/.cpp` | loads songs **from the ROM** (`buildFf5SpcFromRom`, `decodeFf5RomSongToFf7`) | the FF6 ROM path — **this pattern, minus the `.spc` synthesis** |
| `akao_snes_v3_convert.h/.cpp` | `Ff5Song` → `akseq::codec::akao::Sequence` (the FF7 model) | `akao_snes_v4_convert` |
| `akao_snes_v5_bank.h/.cpp` + `ff5_sample_library_generated.h` + `ff5_slot_map_generated.h` | the bank: one articulation per unique sample, sourced from the ROM by a generator tool | FF6 bank + generator |
| `ff5_rom_songs_generated.h`, `ff5_rom_verified_generated.h` | the song table and which ROM songs provably decode | FF6 equivalents from `scratch/ff6/rom_song_table.json` |
| `akao_snes_import_driver.h/.cpp` | **the driver abstraction** — `ff4ImportDriver()` / `ff5ImportDriver()`; answers "what hardware, how many voices, what ARM budget, what names" | add `ff6ImportDriver()` — **read this file's header first; it exists because FF4 and FF5 diverged and it cost real defects** |
| `core/include/akseq/config/driver.h` | the driver registry; FF5's status was flipped to `Current` | add/flip FF6 |
| `core/include/akseq/play/akao_bank.h` | `buildFf5BankForImport(...)` | `buildFf6BankForImport(...)` |
| `tools/make_ff5_sample_library.py`, `make_ff5_table.py`, `make_ff5_slot_map.py`, `make_ff5_verified.py` | the generator tools | FF6 equivalents |
| `ui/io_dialogs.cpp` / `.h` | the mapping modal: input column (source BRR), output column (target chip), per-row preview buttons, transpose | the FF6 source side + the **Arrange** path |
| `core/include/akseq/edit/loop_regions.h` | counted loop regions **per track**, nesting 4 deep | see §6 |

Other relevant: `core/include/akseq/play/lfo_forms.h` (the modulator model), `core/include/akseq/edit/modulation.h`,
`core/include/akseq/config/instrument_names.h`, `docs/32-master-modulation-table.md` (the 17-field modulator
schema every LFO conversion must be expressed in).

---

## 4. The sample library, and the naming policy

**Deliverable:** the **complete, uncorrupted** FF6 sample library from the ROM, plus a manifest the user can
name in one sitting.

*  **Extract by BRR block walk.** FF6's directory entries are `(start, loop)` and carry **no length**; the
   end of a sample is the block whose end-flag is set. A walker is required, and the FF5 bank code already
   has an equivalent (`ff5WalkBrr`, `ff5LoopIsRealLoopPoint`) to model on.
* **Neutral identifiers only.** No names, no GM numbers, no bank numbers, no drum numbers. Suggest a stable,
  obviously-placeholder key derived from the data, e.g. `snes_srcn_NN` plus `sha1`, `byteLength`,
  `blockCount`, `hasLoop`, `loopBlock`. The user fills in names later.
* **Emit the manifest in a form the naming pass can consume without re-running extraction** — a JSON with
  the placeholder key, the facts, and empty name/tags fields, plus the raw `.brr` per sample for audition.
* **Verify.** Report the number of samples **walked**, not assumed. Cross-check the walked set against the
  directory and against a live Mesen trace's `SRCN` values so nothing is missed and nothing spurious is
  included. State explicitly which samples are resident (directory 0–7) versus per-song.
* **No copyrighted sample data in the repository** (D9). Generator scripts and the manifest are committed;
  the `.brr`/`.wav` dumps go to `scratch/` and stay there.

---

## 5. The mapping modal's two buttons

The modal exists with an input column, an output column and per-row audition. What is new:

* **Convert** — carry the FF6 LFO across, converted. That means: read the FF6 `$C9`/`$CB` delay/rate/depth,
  convert through the physical law in docs/50 §2 (`f = 0.144 × (rate + 1)` Hz), re-quantise into FF7's
  integer rate grid, and report the quantisation error rather than clamping silently. Use the docs/32
  17-field schema so the conversion is comparable with the FF4→FF7 and NES rows.
* **Arrange** — **discard** the FF6 LFO and use FF7's default vibrato, and map the song onto FF7's own
  samples rather than a mirrored bank.
* The FF5 convert path is the model; read `akao_snes_v3_convert.h`'s header comments in full before
  starting — they record the length-split rule, the tempo derivation and the volume halving, each of which
  was a defect once.

**docs/50 §13 already contains the conversion rules and their losses** (V-1 rate, V-2 the depth/rate
coupling, S-1 slur, E-1 per-voice echo, E-2 the FIR vector, A-1 no GAIN, P-1 portamento). Implement from
those, and **do not implement Rule E-2 blindly** — the FIR preset table's address is still unfound
(docs/50 §14 item 4), so FF6's filter indices cannot yet be named.

---

## 6. The multi-loop-point problem (the user's own ask)

**What the driver actually does.** AKAO V4 has `$E2 LoopStart count` / `$E3 LoopEnd`, nesting **4 deep**
per track, plus `$F5 LoopBreak` (a volta), `$F6 Goto` and the FF6-specific `$FC CpuControlledJump`. VGMTrans
models the loop state per track as `loopStart[]`, `loopDecCount[]`, `loopIncCount[]` and `loopLevel`, and the
FF6 tail adds `$F9`/`$FA` (increment / zero a CPU-shared counter) precisely so the **game CPU** can change
how a track loops mid-song.

**So "multiple loop points" is not a format feature — it is a CPU-driven state change**, and that is why it
is hard: the loop a track takes depends on a counter the *game* maintains (boss phase), not on anything in
the sequence. That is the honest finding, and it should be documented as such if it cannot be supported.

**What the app assumes today — and this is a *known, documented* limitation, not a new one.**
`core/include/akseq/edit/loop_regions.h` produces **one region per LoopStart/LoopUntil pair, per track**,
nesting 4 deep. But the **player** flattens all of it to **one song-level window**: it takes
`min(loopPoint)` to the end of the sequence and wraps the whole render there (`player.cpp:457-511`; the
render wraps a single frame range at `player.cpp:2445-2447`). docs/11 already records the consequence in the
user's own words for a different song — *"a problem with the sequence looping in track 2 and 3"* — and
docs/11 records **the fix as per-track loop windows in the player**, explicitly deferred as its own round
because "the timeline/cue model is built for one loop". docs/17 §17.9.52 adds that FF4's own steady state is
*one loop per track* and **no single song loop reproduces all of them**.

**So the groundwork exists and this fix is already scoped.** Dancing Mad needs it, plus one thing no driver
in this project has: a loop *selected by game state*.

**What the round must do, in priority order:**

1. **Document it.** A section in docs/49 (or a new doc) that states the mechanism above, names `Dancing Mad`
   as the case, and answers the user's question directly: **does any other driver in this project support
   it?** The researched answer is **no** — every AKAO driver has per-track counted/nested loops and nothing
   that selects a loop by external state. The nearest thing is FF4/FF5's `$F5 LoopBreak` (a volta: jump out
   once a count is reached), and even that is driven by the sequence, not by the CPU. Give the citations and
   the reason: **the `$FC` jump target is written by the game CPU, so the sequence alone cannot say which
   loop is live.**
2. **Measure it.** Read `Dancing Mad`'s `$E2`/`$E3`/`$F5`/`$FC`/`$F9`/`$FA` sites from the ROM decode
   (`scratch/ff6/rom_song_table.json` has per-song histograms). **`314a` is one of the four songs that could
   not be decoded to a terminator, because all 8 tracks hit `$FC` — that is almost certainly the mechanism.**
   Report the structure: where the first loop closes, where the second begins, and what gates them.
3. **Then decide whether to support it, and say which you chose.** A defensible minimum, in this order:
   (a) **document** it fully; (b) import **all** the music and expose the loops as **selectable regions**
   rather than one implicit song loop — which is the phase change, expressed as a user choice; (c) per-track
   loop windows in the player, which docs/11 already scopes. **Do not silently pick one loop and drop the
   rest**, and do not claim support you have not demonstrated on `Dancing Mad` itself.

---

## 7. Oracles — all three, and what each is for

| oracle | lives | use it for |
|---|---|---|
| **Mesen 2 MCP** | headless, via `tools/mesen_launch.ps1` | the S-DSP and ARAM ground truth. Rules in [docs/48-snes-oracle-trace.md](docs/48-snes-oracle-trace.md): `memory_type 23` = the 128-byte DSP register file, `memory_type 21` = ARAM (decimal addresses only), **one socket**, **never call `load_rom`**, discard the first ~1000 frames. **New from this round:** `step_frame` exists (`pause`/`resume` do not); the memory-read path can die with `{"ok":false,"error":"debugger not available"}` and never recover — a client that reads only `.get("result")` turns that into a silent "0 bytes"; and a trace can contain a **frame-counter seam**, so never read across one. `scratch/ff6/D/verify_report.py` re-derives the round's live numbers in one command — reuse it. |
| **PSF SPU MCP** | `C:\AI_Tools\PSF-SPU-Player-v1.62-win32\`, driven by `tools/psf_trace.ps1` | the **FF7 target** side: verify a converted file is still recognised as AKAO (`akaoDetected=1`) and that voices actually sound. Ordered recipe: docs/20 §20.9. |
| **8Cetra's own MCP** | `akseq-mcp`, `POST /mcp` loopback (docs/47) | the app's own state: what it decoded, what it plays, what the UI shows. Read docs/47 §5 before diagnosing a reported defect. |

**Verification bar (AGENTS.md §7):** zero warnings in `ui/`; **every** test in `ctest -N --test-dir build-ui`
passes and **every `gate_` test is green**; every `--selftest-*` flag exits 0; `--ui-strings` resolves in
`en` and `ja`; one build tree (`build-ui`), one `akseq-qt.exe`, no stray processes. **Screenshots:**
`--screenshot <path> --exit-after <ms>` — and `--report`/`--rail` **hang without `--exit-after`**.

**Workflow rules that are not optional** (AGENTS.md): a list of requests is ONE job, finish it; never stop to
ask permission for what is already specified; commit and push to `origin/main` after each verified increment
with the evidence in the message body; stage explicit paths (**`git add -A` is not safe here** — a ROM was
one `git add -A` from permanent history); never launch a binary with a Mark-of-the-Web stream; never use a
`.cmd` launcher; never launch Mesen windowed.

---

## 8. Suggested order of work

1. **Recon in the tree** (no code): read docs/49, docs/50, the FF5 path above, and `akao_snes_import_driver.h`.
2. **The ROM song loader**: identify the FF6 ROM, list its 77 songs, decode each. Model on
   `akao_snes_v3_rom.cpp` but **do not synthesise a `.spc`** — FF6's driver image is byte-identical to the
   ROM at a known offset, so an ARAM image can be assembled directly and the decoder fed that.
3. **The FF6 decoder** (`akao_snes_v4`): the 60-command set, divisor 14, tie/rest split, the non-monotone
   ladder, per-track state. Evidence for every choice is in docs/49.
4. **The sample library** (§4) — this unblocks the modal and is the user's stated priority.
5. **The converter** to the FF7 `Sequence`, following docs/50 §13, with the length-split rule from FF5
   (FF6's ladder is also not FF7's).
6. **The mapping modal**: FF6 input column, Convert, and the new **Arrange** path.
7. **The multi-loop documentation and decision** (§6) — at minimum documented, ideally selectable.
8. Verify with all three oracles, then commit and push each increment.

**Do not skip step 4's verification.** An uncorrupted library is the one thing the user asked for that a
later round cannot repair cheaply, and the directory deliberately does not give sample lengths.

---

## 9. Open questions the research left, which you may hit

| # | question | impact |
|---|---|---|
| 1 | Is `f = 0.144 × (rate + 1)` right? It is **derived from the instructions but never measured against a live pitch capture.** | every vibrato/tremolo conversion. **A 1.000-rows-per-frame Mesen capture with a known `rate` settles it.** |
| 2 | Why does `216 uh` move pitch when the sequence commands no `$C8`/`$C9`/`$D2`? (209 slide runs, `ENVX` held at 127) | may be a driver-state path not yet found |
| 3 | The cents-per-depth-unit law | depth conversion |
| 4 | **The FIR preset table's address is unfound**, and `$F8`'s filter index cannot yet be named | echo templates |
| 5 | Does the pan slide run to completion or reverse? (one agent reports the slide ALU reverses the step on expiry) | `$CD` conversion |
| 6 | Which of `dp $4C`/`dp $4D` is echo left | echo templates |
| 7 | `dur = len − 2` reads as a **release-timing** rule (the key-off fires when the counter reaches 2); whether the sounding length is also shortened is unconfirmed | the note-length model |

Full ranked list: docs/50 §14. Refuted claims and the checks that looked like proof but were not:
docs/49 §12 — **read that section before trusting any measurement this project inherits**, including the
three bugs the research round found in its *own* disassembler.

---

## 10. One-paragraph summary to keep in mind

FF6 is AKAO SNES **V4**, the version immediately after FF5's V3 and much closer to it than to FF4. Its
driver image is byte-identical to a known ROM region, its songs are in separate ROM windows at
`0x080000`/`0x090000`, it has **60 commands**, a **divisor of 14**, **real slur and legato opcodes**, **no
GAIN envelope**, **per-voice echo whose routing moves during a song and whose FIR is animated in every
song**, and **two LFOs (vibrato, tremolo) whose rate law is `0.144 × (rate + 1)` Hz**. It has **no
percussion table** — program *is* SRCN. The research is committed and verified; the work now is the ROM
loader, the decoder, the sample library, the converter, and the modal's Convert and Arrange paths —
converting to **FF7**, reading the ROM, **never** the `.spc`, and **naming nothing**.
