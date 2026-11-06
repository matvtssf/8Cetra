# 11 — Note-editor edit tools and effect-rack tabs audit (2026-11-06)

**Status: the four owner-reported defects are fixed, verified, and packaged; four further shell handlers in
the same family are recorded as open below.** Commits `49edb38` (one AKAO vocabulary for the rack + narrowed
note-move guard) and `00445bc` (shell wiring, multi-select drag, honest self-tests). Verified on
`build-ui` Release: full build exit 0 with **zero warnings**, `ctest` **213/213**, `tools/selftests_all.ps1`
**17/17 flags exit 0**, `--ui-strings` resolved in **en and ja**.

**The deployed binary was rebuilt and re-verified.** Because another agent's active `AGENT_CHECKIN.md` row
held an uncommitted in-flight edit in the shared tree (§5), the package was built from the committed HEAD
(`f6462ae`) in a clean temporary `git worktree`, which was removed afterwards. `dist\8Cetra\8Cetra.exe` now
reports `Commit f6462ae`; the archive is `dist\8Cetra-f6462ae-win64.zip`, SHA256
`E995762F3472C39C3A735CDD5F310ACFEF8C4A76CB639303041572D6B9A26201`. Running the **deployed** exe repeats
every new check: `effect rack add/delete` PASS, single-note drag PASS (one note changed, delta stream
consistent), group drag PASS, `edit self-test: PASS`.

## 1. Scope and method

The subject is everything the owner listed: **all edit tools for notes and all editor tabs.**

- note tools: Pencil (create, drag-to-length), Select (single, Shift-add, marquee), Move (time/pitch,
  Shift-lock, Ctrl-duplicate), Delete (click, right-click, multi-selection), resizes (start/end), split,
  undo/redo through the one `applyModelChange` funnel;
- tabs: the effect rack's Main / Tempo / Markers and one page per inserted effect, the Add Effect dialog,
  the tab delete path, the per-effect switch/continuous page insert gestures, and node edits.

Method: read the shipped path first (not only the core primitives); make the failure testable before fixing
it; then verify the **user-visible** path in the real shell (`--selftest-ui` on a real FF7 song), not just
the primitive. The core checks are in `tests/effect_edit.cpp` and `tests/timeline_expand.cpp`; the shell
checks are lines printed by `--selftest-ui` (the same lines `tools/package_dist.ps1` inspects).

## 2. The four reported defects

### 2.1 "when I delete an effects tab, it doesn't actually go away."

**Cause.** `MainWindow::deleteEffectFromTrack` carried its own opcode match table instead of asking the
model which events make the tab. Six of the sixteen kinds were matched with the wrong opcode family:
Slur matched `0xC2/0xC3` (which are **ReverbOn/Off**) instead of `0xCC/0xCD`; Legato matched `0xC4/0xC5`
(**NoiseOn/Off**) instead of `0xD0/0xD1`; Sustaining matched `0xBE/0xBF` (**PanLfoOff/AdsrReleaseMode**)
instead of `0xF8/0xF9`; the ADSR tab looked for `0xDD–0xE0` and `0xEB–0xEE` (the fade opcodes) instead of
`0xAD–0xB3/0xB7/0xBB/0xBF`; Reverb missed the `0xC2/0xC3` switch; Noise missed `0xC4/0xC5`. So the events
that made `effectRack().inUse` true survived the delete — and because the match sets were wrong, deleting a
Slur tab could remove reverb commands. On top of that, each removal's result was discarded (`(void)r;`), so
a refusal produced no message and no visible change.

**Fix.** `akseq::edit::effectEventOffsets()` (core, `effect_lanes.cpp`) mirrors `effectRack`'s `inUse` rules
exactly and is now the only table the delete uses. The shell reports a refusal, refuses N-SPC documents
(whose bytes are the snapshot driver's own language, where AKAO opcode numbers collide — deleting there used
to corrupt), and a Velocity tab delete clears the side table (`NoteVelocities::clearTrack`).

### 2.2 "when I move notes, it breaks other notes later in the sequence."

**Cause, in two layers.**

1. The shell's `noteMoved` handler wrote `trk.events[i].tick` and re-sorted. In AKAO a note byte **is** its
   timing (`opcode = pitchClass*11 + deltaIndex`, every tick is the running sum of deltas), so the note's
   `deltaTime` and its delta-index byte were left stale: the model no longer described what the encoder
   writes, and notes after the edit were retimed by whatever the encoder made of the mismatch.
2. The correct primitive, `edit::moveNoteStart`, refused **every** track carrying any `0xC8/0xC9/0xF0/0xEF`
   marker — which is every FF7 track — because the old `reorderable()` guard banned markers anywhere in the
   track. The UI bypassed it with the write-only tick path above.

**Fix.** (a) The guard is now `controlFlowMarkerBetween`: the edit never moves a byte (it swaps two delta
**values**, so every offset and byte-addressed target stays valid); what it changes is the tick of the
events *between the predecessor and the note*, so only a loop/branch marker inside that span refuses.
(b) The shell handler converts the view's request into a **distance** and applies it in model space
(the pane draws the unrolled/played timeline, whose absolute tick is not the model's tick), driving
`moveNoteStart` for time and `setNoteKeyAcrossOctaves` for pitch. The dead `noteStartMoved` signal and its
direct-tick handler are gone.

**Evidence.** `tests/timeline_expand.cpp` (360 checks) pins both halves: a marker inside the re-timed span
refuses; loop markers outside it allow the move and every byte offset is unchanged. `--selftest-ui` prints:
`note drag: asked -96 ticks; model tick 3264 -> 3168, commits=1, changed notes=1`, then *exactly the dragged
note changed*, then *the delta stream is still consistent* (every tick equals the running delta sum).

### 2.3 "if I select multiple notes with the select tool and move notes around, nothing actually moves when I select and drag a note."

**Cause.** There was no group-move edit anywhere: a press on a note always cleared `selectedNotes_` and
started a single-note drag. The marquee/Shift selection could be created and drawn but no gesture consumed it.

**Fix.** A press on a note that is part of a selection of two or more keeps the selection and starts a group
drag (an edge press is treated as a move, not a group resize); release emits
`noteSelectionMoveRequested(deltaKey, deltaTicks)`, and the new `MainWindow::moveSelectedNotes` dry-runs on
a copy, then applies every selected note (descending indices, because octave crossings insert events; each
note snaps to what the format can express) as **one undo step**. A refusal leaves the model untouched and is
reported. The check drives the real selection and the real shell function:
`note drag group: two notes asked -48 ticks: 3360 -> 3264 and 4032 -> 3936` + both moved + delta stream
still consistent.

### 2.4 "if I create a tab or a reverb effect is turned on, it sometimes doesn't actually apply the effect to that channel."

**Cause.** `MainWindow::addEffectToTrack` was a third private opcode table, and it did not speak AKAO
VERSION_1_0: `0xE0` for Volume (a byte the decoder maps to *unimplemented*, so the exported stream desyncs),
`0xC2` for Slur (= **ReverbOn**), `0xC4` for Legato (= **NoiseOn**), `0xBE` for Sustaining (= **PanLfoOff**),
`0xDD` for the ADSR attack rate (= **VibratoDepthFade**), `0xCA` for PitchWheel (= **LoopAgain**), `0xFB`
for Sustain (the model's own pedal, not an AKAO byte), and `0xEA` ReverbDepth with **one** operand where the
format has **two**. The per-effect page's insert gesture had yet another copy, and its Reverb switch wrote the
depth event instead of `0xC2/0xC3`. A tab could therefore appear (or not) while the effect it names was never
switched on — "sometimes" is exactly which kinds the owner happened to pick.

**Fix.** One core table does all of it: `effectInsertEvents` (the events that make an effect exist),
`effectValueEvent` (the one value-bearing event a continuous lane writes) and `effectOnEvents`/`effectOffEvents`
(the switch pages' on/off commands), all beside the existing lane/rack definitions. The shell add path and the
page insert gesture both drive it; the add is a dry run plus one undo step; effects whose events include a
byte the decoder does not know (the model-only sustain pedal) are refused with a catalog sentence rather than
written. Reverb's add now writes `0xC2` **and** `0xEA{0,0x20}`; a switch page writes the switch itself. The
Add Effect list no longer offers Adsr (no single command) or Sustain (not an AKAO byte); the tabs still appear
when the song carries their commands. The page's SNES-family source opcodes (`0xC6` pan, `0xD4` echo,
`0xD6/$C8` slide) are gone from this AKAO-vocabulary path.

**Evidence.** `tests/effect_edit.cpp` (159 checks): for every insertable kind, every inserted event must be
an `opcodeInfo().known` opcode **with the table's operand width**, the add must make `effectRack().inUse`
true, and `effectEventOffsets` must be exactly those events; deleting them must make `inUse` false again.
The shell round trip prints
`effect rack add: Tremolo inUse=1 tabs 8 -> 9` + PASS and
`effect rack delete: Tremolo inUse=0 tabs 8 -> 8` + PASS.

## 3. Other defects found and fixed in the same class

- **`noteStartMoved` was dead.** It was declared, connected in the shell, and emitted **nowhere**; the live
  commit is `noteMoved`, and the shell handler for it did the direct tick write. Declared-but-unemitted is the
  same class docs/29 records. Removed with its handler.
- **The self-test that should have caught 2.2 was vacuous.** `noteDragCheck` counted `noteStartMoved`, so it
  always measured 0 commits and `noteDragSelfTest` called that a PASS. It now counts `noteMoved`, returns a
  failure code for zero commits, and the shell drives the check from a note the **model** can move (the view's
  own probe used expanded-timeline indices as model indices).
- **Delete ignored refusals.** Covered in 2.1.
- **N-SPC effect tabs were deletable through AKAO opcode matching.** Covered in 2.1 (refused now).
- **SNES-family page insert wrote source-dialect opcodes into the AKAO model.** Covered in 2.4.
- **Add Effect offered non-insertable effects.** Covered in 2.4.

## 4. Defects found, located, and NOT fixed in this round

These are the same defect class as 2.2 (a handler edits model fields directly instead of using the core's
timeline-preserving primitives) but they are *other gestures*, not the four the owner reported. They are in
`ui/shell.cpp` and need the same treatment in a follow-up round; naming them is deliberate so the audit is
not mistaken for "the editor is clean".

| # | Handler | What it does today |
|---|---|---|
| O-1 | `noteDuplicateRequested` | After `insertNote`, writes the new event's `tick`/`duration`/`deltaTime` directly and re-sorts; the duration write does not update the note byte's delta index. Ctrl-drag duplication can retime later notes the same way the old move did. |
| O-2 | `noteStartResized` | Assigns the note's `tick` directly (no delta hand-off to the predecessor), so a start-tick resize is not timeline-preserving. |
| O-3 | `noteCreateRequested` | Pushes the new event, sorts, then recomputes **every** event's `deltaTime` from tick gaps without rewriting the note bytes' delta indices. Creating one note can silently change later notes' durations. |
| O-4 | `noteSplitRequested` | After `insertNote`, inserts the `SlurOff`/`SlurOn` events with a raw `events.insert`, not `insertControlEventBytes`: offsets, sequence size, encoder layout and undo shifts are not updated. |

Also recorded, not defects: the tab delete is reachable only by right-clicking a tab (no keyboard path);
`PitchWheel`'s "add" writes `0xDA` portamento (the canonical on-event) rather than a `0xA4` slide — a product
choice, stated here so the difference is not rediscovered as a bug.

## 5. Packaging: how the deployed binary was produced, and the coordination behind it

`AGENT_CHECKIN.md` showed an active row (`glm-5.3-flash:fix`, FF7 export oracle work) for the whole round. It
declares `ui/shell.cpp`, and during the round it wrote an **uncommitted** edit in
`core/src/edit/song_edit.cpp` (`exportSong` host-song-id stamping) which stayed uncommitted and unchanged for
the rest of the round. A package run against the shared tree would have baked that in-flight edit into
`dist\8Cetra\8Cetra.exe`, which AGENTS.md §9/§11 forbid (never ship/sweep another agent's unfinished work).

**What was done instead.** A temporary `git worktree` at the committed HEAD (`f6462ae`) was created outside
the repository, the two FF7 fixture files needed for the verification checks were copied in (copies, never
links), and `tools/package_dist.ps1 -BuildDir build-ui` was run **there**. The package therefore contains only
committed work, and the shared tree was never touched beyond reading. The worktree was removed afterwards
(after proving it contained zero reparse points); the main tree is left with exactly the other agent's
uncommitted change.

Package verification (all inside the script, on the staged copy with Qt/VS stripped from PATH):

```
[0] import audit        every non-system DLL imported by anything shipped is present
[1] launch + screenshot exit 0; screenshot 151,554 bytes (not blank) - LOOKED AT: no-song empty state,
                        rail/menu/transport/VU strip/background art all draw
[2] --selftest-edit     exit 0, "edit self-test: PASS" on a real FF7 minipsf
[3] --selftest-ui       exit 0, "ui self-test: PASS"
[4] --ui-strings        en 331/331 resolved, ja 331/331 resolved
[5] catalogue           11 instrument files ship; catalogue loads from the package
```

Artifacts now in `dist/`:

- `dist\8Cetra\` — the deployed portable folder (`8Cetra.exe` + Qt/MSVC runtime + instruments + sound +
  `driver-status.md` + notices). `README-FIRST.txt` records **Commit f6462ae**, built 2026-11-06 08:39.
- `dist\8Cetra-f6462ae-win64.zip` (19.4 MB, 42 entries) and its `.sha256`; SHA256
  `E995762F3472C39C3A735CDD5F310ACFEF8C4A76CB639303041572D6B9A26201`.
- The previous package was **quarantined, not deleted**: `dist\8Cetra-previous-4d510cd-20261106-084038\`;
  its zip `8Cetra-4d510cd-win64.zip` is also kept.

Then the **deployed** exe (not the build tree's) was re-run against the repository fixture:
`--selftest-ui` exit 0 with every new line PASS and `--selftest-edit` exit 0 PASS — so "the thing the user
runs" has been measured, not just the development build (AGENTS.md §5).

Coordination notes: no build was started while another agent's build was running (checked before every
build); the only long-lived build tree is the shared `build-ui`. The `ui/shell.cpp` edits were made after
recording in `AGENT_CHECKIN.md` that the GLM row had shown no file activity for hours and that `shell.cpp`
was clean at HEAD; each edit re-read the file first. No GLM work was reverted or swept.

## 6. Verification record

```
ninja -C build-ui (full)                     exit 0, 0 warnings, 0 errors
ctest --test-dir build-ui                    213/213 passed
tools/selftests_all.ps1                      17 run, 0 failed, 0 skipped
  ui-strings-en / ui-strings-ja              resolved / resolved
  selftest-ui / selftest-edit / transport / project / dividers / snes-modal /
  reverb-bank / nes-import / songlist-preview / psx / individual / convert /
  song-tabs / hex                            all exit 0, verdict PASS

--selftest-ui "FF7PSF/101 The Prelude.minipsf":
  effect rack add: Tremolo inUse=1 tabs 8 -> 9
  effect rack add: PASS: adding an effect writes commands its own page can see and a tab for them
  effect rack delete: Tremolo inUse=0 tabs 8 -> 8
  effect rack delete: PASS: deleting the tab removes exactly the events that created it
  note drag: asked -96 ticks; model tick 3264 -> 3168, commits=1, changed notes=1
  note drag: PASS: the drag reached the shell and the model note moved
  note drag: PASS: exactly the dragged note changed - every other note kept its tick
  note drag: PASS: the delta stream is still consistent
  note drag group: two notes asked -48 ticks: 3360 -> 3264 and 4032 -> 3936
  note drag group: PASS: both selected notes moved in the dragged direction
  ui self-test: PASS   (exit 0)

ON THE DEPLOYED BINARY (dist\8Cetra\8Cetra.exe, README-FIRST.txt: Commit f6462ae):
  --selftest-ui  exit 0 with the same PASS lines (effect add/delete, single drag, group drag)
  --selftest-edit exit 0, "edit self-test: PASS"
  package_dist.ps1 (clean worktree at f6462ae) exit 0; import audit, screenshot, both locales,
  catalogue all PASS; zip 8Cetra-f6462ae-win64.zip SHA256 E995762F...B9A26201

effect_edit     159/159 checks
timeline_expand 360/360 checks
```

What the checks would do without the fixes, stated so "it passes" is not the only claim: the old add wrote
an opcode the decoder does not know, so the round-trip's `effectRack().inUse` read would be 0 (FAIL); the old
move handler leaves `tick != running sum of deltas`, so the changed-notes and delta-consistency lines FAIL;
the old `noteDragCheck` passed with **zero** commits.
