# 159 — Phase 2 plan: the hub becomes the live document (first seam)

**STATUS 2026-11-14 (read this before the 2026-11-07 plan below).** This document is still a PLAN: the editor does
NOT yet edit hub state as its document. What changed since it was written is the PLAYBACK half of the same migration,
which is shipped and verified per [docs/189](189-central-format-playback-design-2026-11-13.md) §189.9: the
target-neutral plan (`hub::HubScore` → `scheduleFromHub`) is what the runtime sounds through the selected output
driver's own engine (all six S-DSP families; the PS1 native anchors are proven note-for-note equal), behind the
`play::Renderer` boundary, with the packaged build verified on the shipped exe. The Phase 2 effect seam described
below is unchanged in status: `hub_editor` and `source_byte_effect_bake` exist and pass, the shell wiring (increment
3) has NOT landed, notes remain native, and the source-byte edit entry points still refuse as a stop-gap. The per-item
A–I table in docs/189 §189.9 is authoritative for what is and is not migrated.

Date: 2026-11-07. Status: **PLAN + foundation** (see the dated status block below — the playback half of the
migration has since shipped, this Phase 2 editor seam has not). This document is the Phase 2 deliverable of
[docs/158](158-hub-is-the-editor-decision.md) §158.4. The `hub/editor` foundation **and** the same-driver
effect bake land with it (increments 1–2 below; ctest `hub_editor` 41 checks, `source_byte_effect_bake` 19
checks). The shell wiring (increment 3) is the next change and is the first editor-facing one; nothing
user-visible changes in this round.

## 159.1 Where Phase 1 left the tree

Phase 1 is landed (docs/158 §158.4 "Status"): N-SPC, Suzuki and NES documents project into `hub::HubScore`
(`hub/source_byte_projection`, ctest 50 checks), `.8CT` HUB0 regeneration dispatches them
(`hub/project_hub`, ctest `hub_chunk` 38 checks), and the source-byte note/effect edit entry points still
**refuse** with `status.edit.sourceonly` — they are a stop-gap, not the destination. The editor still edits
`codec::akao::Sequence`; the hub is a projection used by Save Project only.

## 159.2 The first seam: effects, not notes

The seizable first user-visible slice is **effect editing on an imported N-SPC/Suzuki document**:

- The hub already carries the effect state Phase 1 projected: volume/pan/reverb-send control breakpoints,
  the typed vibrato/pitch/envelope lanes (empty for N-SPC today, named), and the song-level S-DSP echo.
- The user's own example is this slice: *"If I import a song and want to shut the reverb or panning lane off /
  delete their effects, and want the output driver to have those changes."*
- Notes and instruments would need a full hub → source-byte encoder (notes, durations, program changes,
  loop edges) before they could be hub-authoritative; that is a later Phase 2/4 increment. Keeping them
  native for now is called out as a **hybrid state**, not hidden.

The seam in one sentence: **the rack's delete / enable / disable on such a document edits hub state, and a
same-driver bake regenerates the native source-byte effect commands from that state, so the export/playback
model contains exactly the effect state the hub says.**

## 159.3 Components and contracts

### 159.3.1 `hub/editor` (this round)

The hub edit primitives the rack and later the piano roll will call, kept target-independent:

- `moveNote`, `setNotePitch`, `setNoteDuration`, `setNoteVelocity` — bounds-checked, keep the note list in
  start-tick order, return `{ok, reason}` rather than silently clamping.
- `setControl`, `removeControlAt`, `removeControlFamily` — hub level breakpoints (volume/expression/pan/
  reverb-send) in their documented ranges; `fadeTicks` follows the edited point.
- `removeVibratoLane`, `removeSlideLane`, `removeEnvelopeLane` — removing a typed effect tab's state.
- `setEchoEnabled`, `clearEcho` — the song-level S-DSP echo (a track's reverb-send lane and the song's echo
  enable are two different facts; both are modeled).
- `validateHubScore` — the structural contract used by tests and by the bake: non-negative ticks/durations,
  pitch in 0..127, level ranges per parameter, sorted note/control order.
- `HubDocumentState` — score + native-anchor identity + the staleness rule of docs/120 §120.4.3:
  `markEdited()` makes the native stream stale when an anchor exists; `canExportNativeByteExact()` is true
  only with an anchor and no hub edit. This is the one rule that keeps "the native stream must never be
  degraded by the hub" honest while the editor migrates.

### 159.3.2 `hub/source_byte_effect_bake` (this round)

`bakeSourceByteEffects(codec::akao::Sequence& sequence, const hub::HubScore& score, std::string* detail)`:
the same-driver target bake for the effect commands only.

- Delete: a family whose hub lane disappeared loses the native commands that created it. The command sets
  come from the decoders' own mnemonics (`ninspc_spc.cpp` / `suzuki_spc.cpp` push them), so the bake is a
  mnemonic-set removal per dialect, not a guess over opcode bytes.
- Enable/update: the command is inserted/rewritten with the dialect's opcode and operand from the same
  tables the lane reader uses (N-SPC Standard `$F5/$F6` echo, `$E1` pan, `$ED` volume; Earlier `$EF/$F0`,
  `$DB`, `$E7`; Suzuki `$FA/$FB`, `$E7`, `$E2`). A state the dialect cannot express is REFUSED with a
  sentence, never approximated silently.
- **Unedited byte-exactness:** a bake that changes nothing must leave the sequence's events identical (the
  native path and the existing codec tests stay untouched); the test pins this.
- The N-SPC/Suzuki writer re-encode path (`ninspc_spc_encode`) must accept inserted events; if a dialect's
  writer refuses them, the increment ships deletion first and names the insertion gap.

### 159.3.3 Shell wiring (after the bake is green)

`MainWindow::deleteEffectFromTrack` / `addEffectToTrack` gain a source-byte branch for `NinSnes`/
`SuzukiSnes`: project the session (Phase 1 adapter) if no hub state is cached, call the editor op, call the
bake, mark the document's native projection stale, `applyModelChange`, refresh the rack. The
`status.edit.sourceonly` guard is narrowed to **notes only** for those documents; the rack's delete/enable
becomes real. A `--selftest-*` headless check imports an N-SPC fixture, deletes the Reverb tab, asserts the
hub lane and the native echo command both changed, and exports to confirm the writer output lost the route.

## 159.4 Order and acceptance

| # | Increment | Acceptance |
|---|---|---|
| 1 | `hub/editor` + `tests/hub_editor` (this round) | edit ops and bounds, lane/lane-family removal, echo ops, staleness rule, JSON round-trip; ctest green; full suite untouched — **landed: ctest `hub_editor` 41 checks** |
| 2 | `hub/source_byte_effect_bake` + ctest | delete/insert per dialect on fixture-free models; unedited model events identical; the lane reader sees the edited state; refusals named — **landed: deletion of volume/pan lanes, EON routing and echo enable, ctest `source_byte_effect_bake` 19 checks; insertion and in-lane value sync are the named remainder** |
| 3 | shell wiring + selftest | Reverb/Pan/Volume tab delete on an imported N-SPC fixture changes hub state, native commands and the writer output; screenshot inspected; `status.edit.sourceonly` narrowed to notes |
| 4 | notes/automation + undo | hub-authoritative note edits against a source-byte document; undo restores hub state and re-bakes; `HubDocumentState` persisted in `.8CT` |

## 159.5 Risks / open questions

1. **Writer acceptance of inserted commands.** The same-driver writers were built for re-encoding a decoded
   model; a hand-inserted event must use the dialect's exact opcode/operand width and sit at a legal stream
   position. The bake's test must round-trip through the writer, not just inspect the model.
2. **Undo.** The native model is what `undo_` snapshots; hub state is derived. Until the hub is persisted,
   an undo must re-project the hub (dropping the edited state). The first seam must therefore either freeze
   hub editing while a project has unsaved hub state or re-project on undo and say so.
3. **HUB0 regeneration direction.** HUB0 is regenerated from the native model on save; after the bake, the
   regenerated hub reflects the edit because the native commands changed. If a later increment makes the hub
   authoritative, the save direction flips and needs a schema/serialization decision.
4. **Effect families with no hub lane yet** (N-SPC vibrato/tremolo depth, pitch lane) cannot be deleted
   through this seam until their laws are measured or the typed lanes are populated; their tabs keep
   refusing and say why. This is the same named-gap list as docs/158 §158.5.
5. **Hybrid state must be visible.** While notes are native and effects are hub, the session should say so
   (status line / report), because the project file's native anchor is no longer a complete description of
   the document.

## 159.6 RESUME

- This round lands `core/include/akseq/hub/editor.h`, `core/src/hub/editor.cpp`, `tests/hub_editor.cpp`.
- Next: `hub/source_byte_effect_bake` + ctest (increment 2), then the shell wiring/selftest (increment 3).
- Rules: every increment builds (zero `ui/` warnings), full ctest incl. every `gate_`, `--selftest-*` 17/17,
  `--ui-strings` en+ja, screenshots for visuals; commit+push with evidence; never fake a bake a writer
  cannot encode.
