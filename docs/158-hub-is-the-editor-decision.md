# 158 — The hub is the editor: one editable model for every input, target-driven effects

> **2026-12-20 capability audit:** this is an earlier round's record. Statements about a driver having no output writer (FF8/FF9, FF4-6/SNES, N64, GC, IT, FFX, ...) describe that round, not today: 22 output writers are registered (19 writable, 3 read-only). The current state is `docs/247-effects-destination-capability-audit.md`.

Date: 2026-11-07. Status: **DECISION RECORD (docs/120 Phase 0 of the edit-model migration).** The Phase 1
adapters start in the same round this doc lands; later phases are scheduled in §158.4. No product behaviour
changed by the doc alone.

The owner's directive, 2026-11-06 (verbatim):

> "we shouldn't be treating the sequence based on its input driver. Everything in the editor should be
> editable... it should be based on its targeted output driver... I wanted all input drivers and output drivers
> to convert from their original inputs, to one central all-effects-supported driver that then converts to the
> target driver so we only have to worry about inputs converting to one format, and that format converting to
> output. Not only that but this is a sequencer, not a viewer. all effects should be editable, and should
> represent their output driver. If I import a song and want to shut the reverb or panning lane off / delete
> their effects, and want the output driver to have those changes, then the current architecture will not work
> out for us."

This is not a new architecture: it is the hub plan the owner ordered on 2026-10-21 (docs/120 §120.0), whose
own §120.2 already says *"Hub score — the editable, target-independent representation. Cross-target conversion
and project editing operate on this."* The current tree has the planning half of that plan and not the editing
half.

## 158.1 The decision

**D158-1 — The neutral hub is the editor's document model for every opened song.** What the piano roll, the
effect rack, the score view and the undo stack edit is a `hub::HubScore`. The decoded native sequence is kept
beside it as the **native anchor**: provenance, byte-exact same-driver export, and the source of the initial
projection — never the surface the edit tools modify.

**D158-2 — An input driver exists only as an adapter into the hub.** Opening a document runs
source → hub adapter, once. No edit gesture may read `Sequence::driver` to decide what it can do; the
driver-aware branches that exist inside the read paths (effect lanes, tempo, song info) stay as adapter reads
and are not an editing policy.

**D158-3 — Output drivers bake from the hub through the planner.** The planner (docs/156 increment 6) decides
per effect family what the target can carry — native / translated / baked / approximated / dropped — and the
fidelity ledger names every difference. Writers consume the target projection, not the source model. Swapping
the output target re-presents the effect tabs and re-plans the bake; it does not invalidate the hub edits.

**D158-4 — Effects are hub state, and the bake reflects their state.** Enabling, disabling, adding or deleting
an effect edits hub state (a control lane, a typed effect lane, or the song-level echo/reverb state). Deleting
the reverb tab removes the hub's reverb-send events (and the echo enable where the source owned it); the target
bake then writes the target's own commands for the resulting state. "The tab is gone" and "the output has no
reverb" must be the same fact, not two.

**D158-5 — The target output driver is the presentation authority.** The tabs, their names, their units and
their limits follow `config::targetEffectCapabilities(output target)`; a family the target cannot carry is
shown with the ledger's own sentence instead of a fabricated tab. The same-id target (docs/132's rule) stays
the **default** for an imported source, not a lock: an imported N-SPC/Suzuki/NES song may be re-targeted to any
registered writer, with losses named.

**D158-6 — This supersedes the older reading of docs/132 for editing/export.** docs/132's "an N-SPC import is
NOT mapped to FF7" was a decision about the *native* path: do not pretend an N-SPC snapshot is an AKAO file and
do not silently rewrite its bytes in AKAO's vocabulary. It was never a ban on projecting an imported song into
a target-independent model and baking it for a chosen target; the hub is target-neutral, and the N-SPC bridge
and its own writer remain the byte-exact native path. Where docs/132 and this document differ on editing,
editing and target conversion, this document governs.

## 158.2 What already exists, and the exact gap

Landed and green (docs/120 H0–H4; docs/154 schema v0; docs/156 increments 1–12): the `HubScore` schema and its
deterministic JSON reader/writer; the PS1 (FF7/8/9) and SNES-AKAO (FF4/5/6/CT/RD) adapters; the MIDI and IT
adapters; the capability table; the planner with `auditFidelityLedger`; PSX envelope seconds; sample-library
budgets; structure projection; and the optional `.8CT` `HUB0` chunk (regenerated on save through
`hub/project_hub.cpp`).

The gap, measured in the tree:

1. **Three input families have no neutral-hub adapter at all**: N-SPC (`SourceDriver::NinSnes`: Super Mario
   World, ActRaiser 1/2), Suzuki (`SourceDriver::SuzukiSnes`: Seiken Densetsu 3, Super Mario RPG) and NES
   (`SourceDriver::Nes`: FF1/2/3). Their landed model is the source-byte `Sequence` that every consumer reads,
   and `hub/project_hub.cpp` explicitly refuses such sources ("with no adapter yet"). (The NES `codec::nes::
   nes_hub.*` module is docs/40's landing into the `Sequence` model, NOT a neutral-hub adapter - the two
   names must not be confused.)
2. **No product path edits a hub score.** `ui/shell.cpp` includes `hub/project_hub.h` only for Save Project;
   the editor still edits the decoded `Sequence` directly.
3. **The writers consume the native `Sequence`,** so "hub → target" currently stops at the planner's decision
   layer: it removes lanes the target cannot carry and writes the ledger, but it does not synthesize target
   operands, notes or instruments (planner.h says this explicitly). That realization is Phase 2/4 work.
4. **The source-byte documents are view-only for notes and effects, and since 2026-11-06 the note/effect edit
   entry points refuse with `status.edit.sourceonly`** rather than corrupting the source driver's bytes. That
   guard is a stop-gap; this decision is the path that replaces it.

## 158.3 Sources of truth this migration must not break

- **Native byte-exactness** (docs/120 §120.4.3, docs/154 D-hub-5): a same-driver export with no hub edit must
  stay byte-identical; every existing codec/export/gate test is the contract.
- **The source's own laws** (docs/132 for N-SPC, docs/134 for Suzuki, docs/36-38 for NES): tempo, note
  sounding length, effect units and the bridge's conversions are read from those documents, not re-guessed.
- **Records are provenance** (docs/154 D-hub-1..D-hub-4): source ticks, namespaced ids, `null` for absent,
  planner-written fidelity map.

## 158.4 Phases and acceptance criteria

**Phase 1 — the missing adapters (started in this round).**
`hub/source_byte_projection.{h,cpp}` projects N-SPC and Suzuki documents (`Sequence` + the family's
`play::AkaoBank`) into `HubScore`: timing (source ticks, family tempo law), notes with the driver's sounding
length and ties, track identities, the S-DSP echo state the snapshot captured, the bank identities, and the
effect commands the driver-aware lane reader already derives (volume/pan as breakpoints, per-track reverb-send
from the echo routing). Everything without a measured hub home is a report line, never a zero. A loop is only
projected when the caller supplies the source playlist's ticks; the landed model unrolls its passes and does not
carry it.
*Acceptance:* fixture-free ctest per family; note/track counts equal the model's; tempo point equals the
family law; control breakpoints equal the lane reader's values; echo fields equal the captured registers; the
schema round-trips; `planHubScore` + `auditFidelityLedger` complete for a real target and for an unknown one;
every existing native/gate test unchanged. NES lands as the third adapter once these two are green.

*Status 2026-11-07 (same round):* **Phase 1 landed.** `hub/source_byte_projection` covers N-SPC and Suzuki
(ctest `source_byte_projection`, 50 checks) and NES (`projectNesSequence`, same ctest: FF2/FF3 `TempoBpm` as
BPM, the widest `LoopStart`/`LoopUntil`/`LoopForever` edge pair as the hub loop with the other pairs named,
key-less percussion notes counted not invented, the 2A03 level/duty lanes named as unprojected). `.8CT` `HUB0`
regeneration dispatches those families too (ctest `hub_chunk`, 38 checks: N-SPC/Suzuki/NES payloads,
deterministic regeneration, no invented loop). NES per-engine gaps are named in its report (FF1
`TempoTable`, the level/envelope lane, pitch slides).

**Phase 2 — the hub is the live document (one family, end to end, first).**
Load source → project → the session's edit document is the `HubScore`; the piano roll and the effect rack edit
hub state; the native anchor is retained for same-driver export; the first bake output is hub → that family's
native writer. One clean seam per increment; the editor must never be left between two models: each increment
builds and passes the full suite, and the already-editable AKAO families keep working.
*Acceptance:* an N-SPC document opens, plays, edits a note and an effect in the hub, and exports; the
same-driver export of an unedited document is byte-identical to today's; an edit the target cannot carry is
shown as a ledger sentence.

**Phase 3 — target-driven effect presentation and edit semantics.**
The rack resolves its tabs from `config::target_effects` for the selected output target and hub state; add/
enable/disable/delete edit hub state; a field the target cannot carry surfaces the ledger's sentence; the
`status.edit.sourceonly` guards are removed for a family only when its hub path is live and verified.

**Phase 4 — every remaining path.** All note tools, effect-rack edits, undo/redo, `.8CT` save/load (HUB0
regeneration from hub, not native), cross-target bakes for every writer family, bulk export.

## 158.5 Named gaps and open decisions (recorded now so they are not silently papered over)

1. **Per-note drum identity** has no hub home in schema v0: a mixed melodic/percussion track projects its
   percussion hits as notes at the driver's drum keys, and the report says so. A `voiceKind`-per-note or a
   drum lane is a schema-v1 candidate (docs/120 §120.3.1 already lists drum mode).
2. **Markers** have no hub lane (docs/156 structure projection records this in every check); a marker lane is
   a schema-v1 candidate.
3. **N-SPC/Suzuki vibrato/tremolo rate and depth laws are not measured** (their lane carries the arm
   command's depth operand; the unit conversion to Hz/cents does not exist yet). Until measured, those lanes
   are named as not projected, never fabricated.
4. **Tempo fades and relative tempo** (N-SPC `TempoFade`/Suzuki `TempoRel`) are not projected in Phase 1;
   they are counted and named.
5. **Loops in unrolled source models** must come from the caller (the shell route owns the snapshot playlist).
   Absent, the hub loop is `None` with a report line; deriving it from repeated byte offsets would be a guess.
6. **Hub → target writers** is the largest remaining piece: the planner decides, the writers still need a
   hub → native projection per target family (H3c/H3d in docs/156 terms).
7. **Undo across two representations** needs one rule before Phase 2 lands: hub edits are the undo unit, and
   the native anchor is regenerated (or marked stale) from the hub, per docs/120 §120.4.3.
8. **Fidelity-map ownership** stays the planner's (docs/154 D-hub-3); adapters emit report lines, not
   target-shaped fidelity entries.

## 158.6 RESUME (for the next round)

Written 2026-11-07 ~05:10 by `deepseek-flash:lead` while the 03:30 scheduled work session was running.
**Updated after Phase 1 landed:** all three source-byte adapters and the HUB0 dispatch are in (this round's
commits; ctest `source_byte_projection` 50 checks, `hub_chunk` 38 checks, full suite green, 17/17 selftests,
ui-strings en+ja).

- Phase 1 files: `core/include/akseq/hub/source_byte_projection.h`,
  `core/src/hub/source_byte_projection.cpp`, `core/src/hub/project_hub.cpp` (dispatch),
  `tests/source_byte_projection.cpp`, `tests/hub_chunk.cpp`, wired into `core/CMakeLists.txt` and
  `tests/CMakeLists.txt`.
- **Next: Phase 2, first seam (the hub is the live document for one family).** Written design first, then the
  smallest end-to-end change: an N-SPC document loads -> projects -> the piano roll/effect rack edit hub state
  (note move/time edit and one effect toggle through the shell handlers), with the native anchor retained and
  a hub -> same-target bake path (or, until that bake exists, the documented fallback from docs/120 §120.4.3:
  the native stream is marked stale and the hub is authoritative for the session; the export path must not
  claim byte-exactness it does not have). The `status.edit.sourceonly` guards are removed only when that seam
  is verified.
- Phase 2's hard part is the hub -> native target bake (docs/156 H3c/H3d): the planner decides, the writer
  steps do not exist yet. Do not fake them; land the seam with the bake named as the next increment.
- Keep the native-path rule for every increment: full ctest (all `gate_`), `--selftest-*` 17/17,
  `--ui-strings` en+ja, zero `ui/` warnings, screenshots for visuals; commit and push with the evidence in the
  message body.

## 158.7 References

docs/120 (the hub plan and its phases), docs/154 (hub schema v0), docs/155 (`.8CT`), docs/156 (H2+ schedule
and the landed increments), docs/132 (N-SPC laws and the old native-path ruling), docs/134 (Suzuki laws),
docs/36-38 (NES engines), docs/STATE.md, `core/include/akseq/hub/*`, `docs/handoff-deepseek-song-info.md`.
## 158.8 2026-11-07 correction: nothing is read-only because of its source

The owner, after moving notes on an imported Super Mario World song: *"This should not show for ANYTHING because
imported music is ALWAYS editable as the output music. editing the music is NOT changing the source, and nothing
in this editor SHOULD EVER be considered read-only from source."*

That is now the rule, and the previous stop-gap is retired. Between 2026-11-06 and 2026-11-07 the note tools
refused source-byte documents with `status.edit.sourceonly` because the AKAO edit primitives would have rewritten
the source driver's bytes. **The refusal was the wrong answer**: the decoded model is the editable output
document; the original image is the native anchor/provenance, exactly as D158-1 already said. The refusal is gone
from the note tools (and the sentence was deleted from both locale catalogs).

What replaced it is `core/include/akseq/edit/source_notes.h`: model-field note operations for the source-byte
families - move (duration kept, the note and its ties travel, neighbours bounded, achieved distance reported),
key (the note byte shifts by the same semitone delta, preserving the stream's transpose state), duration (ties
re-anchored, clamped to the room), delete (a silent gap the writer pads), insert/split/duplicate (insert grows the
timeline through the same rule the AKAO insert path uses, and branch targets are remapped through event
identities), and transpose. The same-driver writers re-encode from these model fields (the N-SPC writer's
flattened stream timing comes from the model's ticks and explicit duration bytes), so an edit reaches the output
without pretending the source bytes are AKAO ones.

ONE MORE BINDING: the player timeline is the bridge's RE-TIMED conversion, so its ticks/indices are not the
model's. The N-SPC bridge now stamps each converted note's unused `target` field with the source model event's
index (1-based), and `resolveModelEventIndex` maps through it. Verified headlessly on the real songs: an
ActRaiser later loop pass (address 4660) binds to its own model note 366, a Super Mario World pass (address 7671)
to note 28; dragging each through the view moved that note by the requested 48 ticks, exactly one model note
changed, and the duration was preserved (`--selftest-ui` on both ROMs, note-drag lines PASS).

The effect rack's own source-only messages (`effect.add.sourceOnly` / `effect.delete.sourceOnly`) are retired in
the same round: `core/include/akseq/edit/source_effects.h` deletes a tab by removing the dialect commands that
created it (clearing the EON route and rewriting the stream's EchoOn operand for the reverb tab) and adds one in
the dialect's own vocabulary - documented opcodes for volume/pan/echo, a CLONE of the song's own measured command
for vibrato/tremolo/pitch (a family the song never used is refused by name rather than fabricated). Both locales'
sentences are deleted with it. Verified by ctest `source_effects` (17 checks).
**Packaged 2026-11-07 10:40 (commit b04299c).** `dist\8Cetra\8Cetra.exe` is the first package whose note tools and
effect rack work on imported source-byte songs. Package verification inside the isolated folder: import audit
clean, launch screenshot, `--selftest-edit` PASS, `--selftest-ui` PASS, `--ui-strings` 331/331 resolved in en and
ja. Against the DEPLOYED binary: ActRaiser (USA) song 3 and Super Mario World (USA) song 0 both import and their
note-drag checks PASS (address 4660 -> model note 366, 7671 -> 28; the dragged note moves the requested 48 ticks,
exactly one model note changes). Zip `dist\8Cetra-b04299c-win64.zip` with its `.sha256`; the previous package is
kept under `dist\8Cetra-previous-f950622-20261107-*<stamp>*` by the owner-checkout backup, not by the pruning script.
**Update 2026-11-07 (group drag + every input driver).** The owner's next report: box-select several notes and drag
one, and nothing drags; and the behaviour must hold for EVERY input driver, not only one. Fixed and measured:

- The group path on a source-byte document now identifies a note by (track, source address, tick, duration)
  rather than the address alone (an unrolled pass repeats addresses, and the first-pass entry was being
  re-found), and it visits the notes in the order that cannot clamp a later note against an already-moved
  neighbour (highest ticks first for a later move, lowest first for an earlier one). Verified: ActRaiser song 3
  and Super Mario World song 0 both move BOTH selected notes the requested 48 ticks (removed=2 added=2).
- The Suzuki bridge (`suzuki_to_akao`) and the NES bridge (`nes_to_akao`) now stamp the same source binding
  their landed model event needs, so the player timeline maps to the model for those drivers too. Measured on
  Super Mario RPG "101 Happy Adventure..." (driver 3): a later loop pass binds to its own model note and the
  group moves both notes 48 ticks.
- The AKAO drag check's "no other note moved" measurement is a MULTISET of (track, byte offset, tick), not a
  per-offset lookup: a converted import reuses offsets, so the old check counted 191 changes on an FF1 song
  while exactly one note had moved. FF7's note and group drag still PASS unchanged.
- **Named residual: NES imports.** An imported FF1/2/3 song loads as the AKAO-converted model
  (`--nes-rom`), and that model is tick-authoritative: the pre-drag check reports it already violates the AKAO
  rule "tick = running sum of deltas" (track 1 byte 9: tick 4 vs sum 16). The AKAO move primitive re-derives
  ticks from deltas, so on such a model a single drag retimes a large block (measured: 191 notes). The fix is
  the tick-authoritative edit/bake path for converted imports, which is the next increment; until it lands, NES
  songs are the one input family whose drag is not yet correct, and the check says so by name.
**Packaged 2026-11-07 11:21 (commit 8dbf096).** `dist\8Cetra\8Cetra.exe` carries the multi-selection group drag
on imported songs and the Suzuki/NES note bindings. Isolated package verification: import audit clean, launch
screenshot, `--selftest-edit` PASS, `--selftest-ui` PASS, `--ui-strings` 331/331 en+ja. Against the DEPLOYED
binary: ActRaiser song 3 and Super Mario World song 0 both PASS single (moved 48, removed=1 added=1) and GROUP
(both notes moved 48, removed=2 added=2); Super Mario RPG "101 Happy Adventure..." (Suzuki .spc) PASSes both the
same way (binding 8295 -> model 21). Zip `dist\8Cetra-8dbf096-win64.zip`, SHA256
2994ECE338CB69EAB3B478D3B2B5247107EC107A96CCC1B129D48540FD2A5A2E; the b04299c package is kept under
`dist\8Cetra-previous-b04299c-*`. One honest caveat: the SMRPG `--selftest-ui` run intermittently crashes after
its note-order check (2 of 3 runs, a paint/playback check later in the harness; normal SMRPG/SD3 loads are 4/4
stable and a completed retry verified the drags). The flake is in the self-test path; it is not a normal-load
crash and is being investigated.
**Update 2026-11-07 12:28 (box-selection group drag, commit f71a816).** The owner's second report - "I still
can't select multiple notes in the piano roll and move them all after highlighting them" - was correct, and the
headless checks had passed because they picked notes the old rule admitted. On a real imported track (monophonic
and contiguous) the old move rule (keep the DURATION, bounded by the next note) could not move any interior note:
every later target was refused or clamped to the current tick, so the dry run aborted the gesture. TWO FIXES:
(1) `moveSourceNote` now holds the note's END fixed and moves its START - the AKAO move's articulation rule - with
the written span and the sounding length both absorbing the change (late start shortens, early start lengthens and
shortens the previous timed event it runs into), so a contiguous monophonic note can move at all; (2) the group
selection de-duplicates by MODEL EVENT, because the player timeline repeats the loop region and a box selection can
contain several display copies of one model event (per-copy application made the dry run look for a target it had
already moved and refuse the whole gesture). The drag checks now measure identity by (track, byte offset, tick)
and end-held by the written span, since a source note's `duration` is its sounding length.

Measured on the DEPLOYED package (`dist\8Cetra`, commit f71a816): FF7 single+group PASS unchanged; ActRaiser 3,
Super Mario World 0 and Super Mario RPG 101 each PASS single (end held) and GROUP (both notes moved, removed=2
added=2). What a long drag does on these tracks: the start moves as far as the note's own written span allows
(the start cannot pass the note's end), so dragging a short note far to the right moves it less than the drop
distance - a monophonic source track cannot let a note overlap the next one without moving it. If the owner wants
a drag to land exactly and push/ripple the following notes instead, that is a policy choice recorded as the next
option, not a silent default.

Package: `dist\8Cetra-f71a816-win64.zip`, SHA256
C1685329C7780DF34020F5DC2D4CC3648FDFB0FC6604BA4BFAC4E01D8A86F6EC; isolated verification PASS (import audit,
screenshot, --selftest-edit, --selftest-ui, ui-strings 331/331 en+ja); previous 8dbf096 package kept under
dist\8Cetra-previous-8dbf096-*.
**Update 2026-11-07 18:15 (the real box-drag defect, commits 1a4a324/a4f721e/896323e).** The owner's second report
on group drag was finally reproduced by a NEW real-gesture check: actual Qt mouse events on the piano-roll
viewport (press empty grid, marquee, release, press a selected note, drag, release) through the shipped signal
wiring. Three defects, in order of causality:

1. **The press destroyed the selection.** After correctly deciding "this is a group drag", the handler called
   `setSelectedEvent`, the SINGLE-NOTE setter, which clears `selectedNotes_` and inserts only the pressed pair. The
   commit then emitted the group signal with a selection of ONE and exactly one note moved. That is the owner's
   report surviving every earlier fix: gesture, signal, shell edit and core primitive all worked; the selection
   was erased one statement after it was read. A group press now moves the current-event cursor without touching
   the selection.
2. **The pane's unrolled sequence was not indexed by model track.** It kept the Player timeline's own order, so
   whenever `sourceTrack` differed from the timeline index, selecting a track drew another track's notes (or an
   empty piano roll) and a box selection's view indices resolved to only a fraction of the model events. It is now
   built indexed by model track, so selection, arrangement and edit share one track number.
3. **A group move is partial when the format says so.** The AKAO delta writer could not write a tie or rest
   predecessor (it computed every opcode as a note byte; ties are 0x84..0x8E, rests 0x8F..0x99) and the final
   guard rejected a rest predecessor for having no positive sounding duration. Fixed. A note that truly has no
   other position in the delta table is skipped and counted; the rest move in one undo step, and a successful
   move in the OPPOSITE direction of the drag is skipped rather than counted.

Measured with the real gesture on the DEPLOYED package (896323e): ActRaiser 3 - marquee selected 14 notes, all 14
moved by the drag (removed=14 added=14 movedForward=14); Super Mario World 0 - 3 selected, 3 moved; FF7 "The
Prelude" - 8 selected, 4 moved by the full drag, 2 more retimed by the documented delta redistribution, 2 refused
by the delta table with the status line naming the counts. Package `dist\8Cetra-896323e-win64.zip`, SHA256
2CC3799AF29607F19BBFB27C46B555C88C82D63261D0DA0AADED447C72D5F416. Full bar: build 0 warnings, ctest 222/222,
selftests 17/17, ui-strings en+ja.

**Effect tabs.** The owner also reported that deleting a Slur tab does not disappear and that an added effect does
not stay. Both were exercised on the REAL GUI (not a headless call) on FF7 "The Prelude" track 1: the Add Effect
dialog added a Tremolo tab and it stayed (tab strip now Volume/Pan/Vibrato/Tremolo/Reverb/Slur); right-click ->
Delete Reverb -> confirm removed the Reverb tab; right-click -> Delete Slur -> confirm removed the Slur tab. No
defect reproduced on that document. The remaining known gap is by design and named: on an IMPORTED source-byte
song, `addSourceEffect` refuses an effect family the song never uses (it clones the song's own measured command),
which would read as "add an effect and it does not stay"; and the NES effect vocabulary is not wired. The exact
owner file for the effect report is still needed to reproduce it.
**Update 2026-11-07 18:40 (effect-tab persistence and the last group-drag gaps; commit 651c137).** The owner's
report "I still can't delete a slur tab and have it actually disappear (nor add an effect and have it stay)" and a
re-check of the box drag produced two new regression checks and three fixes:

- **A real check for the tab edit.** The context menu and the confirmation dialog only choose a tab; the edit is the
  `effectDeleteRequested`/`effectAddRequested` signal the shell has connected. `effectTabSelfTest` now finds an
  in-use tab (Slur preferred), emits the delete through a new seam that emits exactly what the confirmed menu
  emits, and requires the tab count to drop, the effect to leave `inUse` and the tab to disappear; then it emits the
  add path (what the accepted Add dialog emits) and requires the command and the tab to return. PASS on FF7
  "The Prelude" (Slur, 8->7->8), Super Mario World (Pan), ActRaiser (Volume), SMRPG (Volume), NES (Volume) and
  Radical Dreamers (Slur).
- **The Volume tab could not always be deleted.** The source lane's in-use family is
  {Volume, VolumeFade, MasterVolume, MasterVolumeFade} but the delete family listed {Volume, VolumeFade, VolumeRel}:
  a track whose volume came from master-volume commands kept its tab forever. One family now, pinned by
  `tests/source_effects.cpp` (20 checks).
- **NES imports are a CONVERTED AKAO model, not a byte stream.** Their `offset` fields are not addresses the
  offset-based AKAO delete can splice, so deleting a tab failed with "deleteControlEvent: size underflow" and the
  tab stayed; adding inserted bytes that could not land either. Converted NES documents now delete by category plus
  the shared `effectOpcodeMatches` predicate (also used by the in-use derivation) and add by model-field insertion
  at tick 0. NES Volume tab: 6->5->6, PASS.

The real-gesture check is also stricter now: it requires the shell to have received the WHOLE selection
(`lastGroupMoveTargets_` equals the view selection for AKAO, all targets for source songs), and pairs changed notes
uniquely so a shared byte offset cannot be misread as a backward move. Fixture results on the deployed package
(commit 651c137): ActRaiser 14/14 moved; SMW 3/3; FF7 8/8 targeted with 6 moved and 2 refused by the delta table
(status line names the counts); NES 30/30 targeted with 28 moved; SMRPG 68/68; Radical Dreamers reports a
LIMITATION (no two notes visible) rather than a false failure. Both model-editing checks run last in
`--selftest-ui`, after every read-only check.

Package: `dist\8Cetra-651c137-win64.zip`, SHA256
7E48BFA82B966295E7F3DE5AC0D88BB2271946059C8010580F735CDFD745531C. Full bar: build exit 0 (only pre-existing
test-source C4267/C4996 warnings in tests/ffx_export.cpp and tests/sd2_suzuki_export.cpp; ui/ clean), ctest
222/222, selftests 17 run 0 failed 0 skipped, ui-strings en+ja.

## 158.9 2026-11-12/13: the owner reaffirms the hub as the ONE central format — §158.8 is a stop-gap, and docs/189 carries the design

The owner's decision, given after reading the driver architecture:

> "the scope of this project is so large that any additions will make it too hard to migrate to. We need that one
> central format and it can't be FF7's..."

and, on the playback half of the same architecture (2026-11-12):

> "everything outputting through a playstation layer is bad. because it should be using a central format and then
> relaying to the output drivers which are not all playstation, this causes multiple conversions which confuses
> things."

This closes the ambiguity §158.8 left in the record (and that the driver kit repeated as if it were current state):

* **D158-1 stands and is the destination.** `hub::HubScore` is the one central model; `codec::akao::Sequence` is
  the AKAO-PSX projection of the hub (docs/120 §120.3), never the universal centre. A new input or output family
  is an adapter into or out of the hub, not another translator into the FF7-shaped model.
* **§158.8 is an interim rule, scoped to the shipped editor.** Its sentence "the decoded model is the editable
  output document" describes what the editor does *today* (source-byte and AKAO documents edited through
  `edit/source_notes.h` / `edit/source_effects.h`), not the design; it retires family by family as the hub-live
  path lands, and it does not override D158-1, D158-3 or D158-5.
* **The measured gap (2026-11-12), so the record does not flatter the tree.** `InputDriver::read()` still returns
  `ImportedSong{codec::akao::Sequence, play::AkaoBank}`; `ui/shell.cpp`'s only hub use is the project-save HUB0
  regeneration; `hub/editor.h`'s edit primitives have no product caller; no output driver consumes a `HubScore`
  (the only hub→native path is the effects-only `source_byte_effect_bake`); and the HUB0 regeneration dispatch
  refuses every family without an adapter (`core/src/hub/project_hub.cpp`; the N64 refusal is pinned by
  `tests/n64_playback.cpp`). On the playback side, docs/188 records the PSX coupling: non-PSX samples transcoded
  to PSX ADPCM into SPU ARAM, the PS1 voice model for every source, a source-selected reverb branch, and one
  `MusicSystemDriver::budget` serving both source capacity and playback ceiling.
* **The design of record for the whole rework is [docs/189](189-central-format-playback-design-2026-11-13.md)**
  (2026-11-13): decisions D189-1…D189-8, the target architecture, the per-output-driver coverage matrix, phases
  P0–P6 with falsifiable acceptance, and a running execution log. The playback half is the answer to docs/188:
  playback is the OUTPUT driver's engine, not the source's, and an engine that is not built yet is a NAMED PSX
  fallback — never a silent relabel.
* **Documents that move with the code:** the kit's new home `library/drivers/README.md` §185.1 and
  `library/drivers/standards.md` (their hub bullets were reconciled on 2026-11-14 to separate the DECISION from the
  SHIPPED state — `python tools/check_driver_kit.py` passes), `docs/159` phase status, `docs/README.md`'s hub lines
  and `docs/STATE.md`. The migration's status lives in docs/189 §189.7 and is updated in the same commit as the code.

**Status 2026-11-15 (the authoritative per-item table is docs/189 §189.9):** the migration's core is shipped and
verified. The hub IS the central model: every input family projects into it (the Lufia adapter landed — the old
"refused by name" row is gone), `HUB0` is authoritative in `.8CT`, `SPC0` persists the S-DSP material, and a project's
stored hub that diverges from its document drives BOTH engines. Playback relays the target-neutral plan through
`play::Renderer` to the selected output driver's own engine: the six S-DSP families render natively, the PS1 Player is
handed the hub's realization (ff7/ff8/ff9 plan-equivalence proven), and the **NES 2A03 renderer is live** — an NES-source
session declares and runs `NES 2A03 APU` with `declared == running` and no PS1 fallback (measured on a real NES ROM).
The WRITER half consumes the hub too: the PS1 writers bake `hub::realizePsxSequence` (with every approximation named), and
the **SD2, Suzuki (sd3/smrpg) and Lufia (lufia1/lufia2) re-encoders are live** for EDITED songs — all measured, all
re-decoded in tests, while every UNEDITED same-driver export keeps the byte-exact native snapshot (verbatim-first).
The editor's hub carrier is filled by the common open/edit funnel (gate-asserted per family), the planner's fidelity
ledger is computed for every open session, and the `hub` row on Song Info names every gap. **What is NOT done, named:**
the N64 RSP renderer IS LIVE (docs/189 189.18: native VADPCM-decoded material, 16-voice pool, AL aux bus; gate-proven on a
real SM64 import with declared == running), the native SPU2 renderer is LIVE (docs/189 189.20: bank material + the measured SPU2 reverb with the song's own
preset; a real FFX import runs it with declared == running), while the SOFTWARE MIXER IS LIVE for IT/NDS targets (docs/189 189.17) and the SNES
native-S-DSP pitch defect found by the user on 2026-11-15 is FIXED (docs/189 189.19: the projection declared 44.1 kHz
PSX-ADPCM for rows the engine sounds as source-rate BRR, making every SNES note ~5.7 semitones sharp; the fix plus a
per-family engine-vs-preview timeline audit now pin it);
the Lufia adapter's `$F6` detune and Lufia II vibrato LFO are now PROJECTED from measured laws
(detune folded into note pitches; vibrato rate = operand/8 Hz, depth = master*depth/20.9 cents p-p from four spcplay
probes), leaving only tremolo LFO, L1's buggy ADSR commands and GAIN-mode envelopes named for that family; **the Song List preview now runs the SAME engine
as the sequencer** (docs/189 189.23, the user's 2026-11-16 direction): .spc rows build the sequencer's own hub plan and
SdspRenderer (Lufia/N-SPC/Suzuki/SNES-AKAO, unbridged family models with their header facts), and N64/NES/IT/FFX rows use
the same plan+renderer factory for their own engines; the Player remains only for PS1/NDS sessions (whose declared engine IS
the Player); the FFX preview and the N-SPC sound-effect preview were then closed too (docs/189 189.24: the FFX wrapper now
copies the bank and runs the measured SPU2 engine; the fixed SFX period rides on the model as `headTempoPeriod` and the
source-byte projection treats it as authoritative, so an effect previews at the measured 157.043 BPM); SNES ROM-mode
previews match their session, which has no SPC snapshot material and therefore also plays the Player;
and not every
editor gesture is hub-first yet. This paragraph exists so a reader of §158.9 cannot mistake the
destination for the shipped state — and cannot mistake the shipped state for more than it is.