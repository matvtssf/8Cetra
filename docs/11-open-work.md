# 11. Open work — requested, in progress, and known incomplete

Nothing here is a claim that something works. This file exists so that a request made in conversation
cannot be lost between rounds, and so that a half-finished diagnosis is written down as half-finished.

**TRIMMED 2026-11-07.** This was a ~6,300-line dated running record (most of it last touched 2026-10-11/12,
§0 and §43 on 2026-10-25). Everything from the Contents list through §44.17 moved verbatim — not one line
deleted — to `docs/archive/11-open-work-completed-2026-11-07.md`. The section numbers below point into that
archive file, so every detail is still findable. The record's historical note still applies there: the
`app/main.cpp` and `build\app` references are the Win32 shell the Qt migration retired
(docs/archive/17-qt-migration-plan.md); they are kept as written because they are the evidence for what was
tried and what it cost.

Still current and living in the archive file rather than here:

- **§45 THE VERIFICATION BAR** — the invocation each `--selftest-*` check needs (including which ones want a
  song or ROM, and the 0xC0000135 signature a Qt-less build tree gives). Still the working recipe.

Current-round open work is tracked in `docs/STATE.md` (current sections), in
`docs/handoff-deepseek-song-info.md` (the Song Info round's remaining item: the sequence-side reverb
conversion), and in the audit trackers `docs/STATE.md` names. **The PLAYBACK architecture rework** — the
user's 2026-11-12 direction to replace the PlayStation-centred playback layer with a central format relayed
to the output drivers — is designed in `docs/189-central-format-playback-design-2026-11-13.md` (mechanism
confirmation in `docs/188`) and has landed: the neutral hub is the central model, and playback follows the
selected output driver's own engine. Its remaining named approximations are in `docs/189` and `STATE.md`.

`docs/188-playback-psx-coupling-2026-11-12.md` describes the coupling it was written to remove; it is a
historical confirmation, not the current architecture.

**Known open defect with a user hypothesis, 2026-11-12:** some Zelda sample loops are still broken (the N64
bank's loop work in docs/167 §167.5.5 placed 94 looped uses, with 6 snapped to the block grid and a worst
4-cent loop residual; docs/187 §187.5 keeps the reverb/`reverbidx` items open). The user's words: *"the psx
sample encoding is a royal pain in the butt especially since its sample loops are so dumbly calculated. I
wouldn't be surprised if that's why some of the Zelda sample loops are still broken."* Not diagnosed — the
hypothesis points at the VADPCM → PSX-ADPCM loop-point conversion (docs/188 M1), and the next session owning
the loop defect should measure the loop points at both ends instead of assuming either side.

## 0. CURRENT OPEN WORK (updated 2026-11-07; originally written 2026-10-25)

**Feature rounds are closed (owner, 2026-10-25) — bug squashing only** (the owner's 2026-11-03 orders for
the MIDI import 2.0, `.8CT` and hub rounds superseded it for those rounds).

1. **Fixtures:** `FF123NES/` (the three NES ROMs) was absent at the 2026-10-25 snapshot, so `nes_volume`,
   `nes_notes` and `selftest-nes-import` SKIP; the user must re-supply the ROMs. The dated record (archive
   §20, §44) used those ROMs earlier in October, so their presence has changed at least once — **unverified**
   whether they are present now. A skip is not a pass.
2. **Workspace-cleanup follow-ups:** `docs/audits/09-workspace-cleanup-audit-2026-10-25.md` §14 lists the
   uncertainties; `.mimocode/node_modules` and the band-D INVESTIGATE scratch items are owner decisions.
3. **07-fix-status "Still open" remainder** (2026-10-17 round): S-09 per-archive digest, G-05 glob rescope,
   H-06. H-04 is closed — the locked WAV is gone (audit 09 §12). `docs/STATE.md` "Where the audit stands"
   agrees the remaining items are LOW/hygiene or deletion-only.
4. Archive/handover docs annotated historical where their rounds completed — executed 2026-11-07 (this trim,
   and the STATE.md round log now in `docs/archive/STATE-round-log-through-2026-11-07.md`).

## The dated record's genuinely open items

Each item keeps its original section pointer; the section text lives verbatim in
`docs/archive/11-open-work-completed-2026-11-07.md`. Items marked **unverified** could not be confirmed
against `docs/STATE.md`'s current sections or `git log` — they are kept open rather than dropped, and should
be re-checked before being worked.

### Needs the user (an ear, a fixture, or an observation)

1. **Vibrato depth: is 3.9 cents what the songs mean?** — archive §11.60, §12.3, §12.14.3. The published
   rule is applied exactly and measured (0.61% peak-to-peak against a predicted 0.55%, tremolo control at
   exactly zero), but a musical vibrato is normally twenty to fifty cents. A taste question with a specific
   number, for the user's ear; not a bug.
2. **The choir** — archive §16.10, §17.1, §18.4. The choir collection the reference hard-codes
   (`0x158000/0x196000`) is ALL ZEROS in this `_lib`: the data is not in the fixture at all, and One-Winged
   Angel's 22 program changes never select articulation 44. Two observations would end it, both the user's:
   where the choir samples live (a different psflib or the PC soundfont's `achoir`..`echoir`), and the
   mute-tracks-one-at-a-time test at 1:10 to name the instrument that is actually singing.
3. **The "full strings" report** — archive §16.11, §16.12. Four hypotheses were refuted by measurement
   (the loop latcher, `0xF8` as a cause, the second collection, "start at the loop point"); the sample's
   loop point is correct and the attack is real. **Unverified / unreproduced**: the next step is rendering
   the strings track alone and listening, or a reference-player comparison of one chord.
4. **`102a`'s twenty-second fade-in: does the original fade too?** — archive §17. The player is correct per
   the disassembly (expression 0 climbing by 5 every 192 ticks); whether a reference PSF player also takes
   twenty seconds decides faithful-vs-defect. Needs an independent rendering (the `scratch/listen/` WAVs
   exist for exactly this).

### Deferred by decision, not by omission (check before scheduling)

5. **MML generation** — archive §12.2 item 5, §12.5.1. The MML tab exists as an honest placeholder; AKAO
   VERSION_1_0 is binary, so MML means GENERATING it, and the dialect question was with BRR890.
   **Unverified** whether that was ever answered.
6. **The effect layer's deliberate non-goals** — archive §13.9: a velocity SCALE operation, an editable
   panbrello depth, inserting control events outside the rack's known set, and the
   quantise / rubber-band / copy-paste milestone (refused by design in `song_edit.h` — the note byte carries
   its own duration). **Unverified** whether later rounds took any of them.
7. **The modulator reference in Song Info** — archive §19 (the entry following §19.1). The LFO images are
   generated (`tools/make_modulator_reference.py`) from `lfo_forms.h`, and the schema is docs/32; NOT
   IMPLEMENTED by the user's own instruction ("we're not going to implement that just yet"). Recorded so the
   material is not re-derived.
8. **NEW MANDATE items 1-3** — archive §19: a persisted free-text SOURCE field and a numeric GM PATCH field
   on the instrument view, an assigned-samples section for the multi-sample instruments FF8/FF9 need, and a
   separate Samples tab (today's instrument names become sample names; instruments get their own). Item 4
   (drums) is ANSWERED in §19.1: FF7 uses drum instruments, per track, and the drum-octave bug is fixed.
   **Unverified** whether any of items 1-3 shipped in the Qt shell.

### Defects measured but never closed

9. **The loop-region count badge click was never verified** — archive §11.42-§11.47. The model
   (`edit::setLoopCount`, 24 checks, stale-region refusal) is done; the control was wired three times and
   reverted three times because every verification was invalid (an animated whole-window hash, an
   out-of-bounds crop, a hard-coded region on a resized window), and §11.47 leaves the badge click itself
   unverified. Win32-shell era; **unverified** whether the Qt shell carries the control and verified
   behaviour.
10. **The repeat address: block flags vs the record's `spuLoop`** — archive §14.2. `applyLoopFlags` latches
    only on a flag set in ZERO of 30,201 blocks, so the repeat address comes from `spuLoop` — an
    approximation the hardware does not make (the driver never writes a repeat address; the loop can only
    come from the block flags). The flip-and-listen experiment on `416 One-Winged Angel` was never run.
    **Unverified.**
11. **The exported self-contained PSF may be named `.minipsf`** — archive §43 item (3). A miniPSF by
    convention REQUIRES a `_lib`; the self-contained container is correct, the extension is not. The
    original STATUS (2026-10-25) was UNVERIFIED whether the extension rule shipped — re-measure before
    keeping this open.
12. **FF123 export: `0xA8` Expression, and the per-note `0xA3` stamping** — archive §44.8, §44.9, §44.12,
    §44.14. The driver's own files use A8 Expression on most tracks and set volume once per track; the
    export's A8 conversion was reverted once for breaking three pinned test expectations (§44.9), §44.12
    still says "land the A8 change WITH its three updated expectations", and §44.14 claims all three
    differences were addressed. The two accounts disagree, so: **unverified** whether A8 landed and whether
    volume is still stamped per note. ReverbDepth DID land and is verified (`f2d886b`). The hardware half of
    the two-oracle desync comparison is permanently blocked (archive §44.14: `set_input` has no effect in
    this build, three rounds against the same obstruction); the encoder-fidelity half is PROVEN faithful
    (archive §44.10, §44.12, §44.16).
13. **The instrument indirection** — archive §15.8, §16.9. The reference's chain is
    program -> instrument -> REGION chosen by KEY -> that region's `artNum` -> sample, loop and envelope,
    with the region's rate fields over the articulation's ADSR; ours was
    `program % articulationCount()`. The chain and sample selection are documented and certain; the
    envelope-override half carries VGMTrans' own "TODO ... simply a guess" and must be verified separately.
    **Unverified** whether the key-range region path was implemented — it is load-bearing for item 3 above.
14. **§14.4's still-queued UI items** — archive §14.4: centring the position indicator while playing
    (suspend follow during a drag), persisting every changeable APP setting, the instrument view as ONE
    column (list in the sidebar, waveform fitted by default, loop and start-offset indicators, an envelope
    graph beside A/D/S/R), effect lanes separated by TABS rather than stacked, and asking the user to supply
    the full (non-reduced) sample bank — the last of which folds into item 2 above. **Unverified** item by
    item.
15. **The smoke test covers none of the post-2026-10-11 features** — archive §11.50.3, §11.59.1. The tempo
    steps were removed as asked (45 steps), but loop blocks, slurs, the ring-out and the instrument panel
    have no smoke coverage recorded. **Unverified** whether later rounds added steps.

### Caveats recorded inside otherwise-done work

16. **Divider persistence: a real mouse drag unverified** — archive §22.2. The stored-percentage writer is
    fixed and verified through three launch modes (`25/12` survives all of them); a drag cannot be driven
    headlessly, so the user dragging a handle and restarting is what closes it.
17. **FF2 Chicobo instrument names: the name-path check was never falsified** — archive §21.1. The behaviour
    was verified five ways on the shipped binaries (including reproducing the ORDER with
    `--selftest-nes-import`), but the check was not deliberately broken to watch it fail; "the check would
    catch it" was argued from construction, not measured.
