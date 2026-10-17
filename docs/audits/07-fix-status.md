# 07 — Bug-squash fix status (live tracker)

**This file is the running answer to "which audit findings are actually fixed?"** It is updated as batches
land. Every fix below was built with `build-ui` (Release/Ninja, `AKSEQ_FIXTURE_DIR=FF7PSF`), covered by a
test where the bug had none, and committed with evidence in the message.

Snapshot: last commit while writing this round **`da4ded4`** on `origin/main`. Another session is also
committing UI work (`9358c94`); hashes move, so use `git log --oneline` for the final state.

## Scorecard

| Report | Fixed | Open / deferred |
|---|---:|---:|
| `02-core-bugs.md` | **18 / 20** | CORE-11 (generated table in public header), CORE-19 (derived id) — deliberate deferrals |
| `03-ui-app-bugs.md` | **19 / 27** | UI-04, UI-15/17/22/25/26 (five LOW/maintainability items) |
| `04-tests-tools-build-bugs.md` | **13 / 55** | T-08..T-12, B-04, S-02/S-06/S-07, H-01..H-05 and the remaining MEDIUM/LOW |
| `06-lead-crosschecks.md` | **7 / 8** | only the informational L-08 modelling note |

## Closed, with commits

### Core (report 02)

| ID | Fix | Commit |
|---|---|---|
| CORE-01 (CRITICAL) | emulator 16/32-bit accesses at the RAM boundary rejected, not written past `ram_`; `emu_bounds` test fails on old code | `ca75f8f` |
| CORE-02/03/04 | loop-region opcode encoding; `shiftFrom` validates size before mutating; track loop byte offsets shift | `96c83db` |
| CORE-05 | one-call loop wrap keeps its overshoot (no uint64 underflow / repeated wrap); `loop_render` test | `95749ee` |
| CORE-06/10/13/14 | `flatten()` bounds before allocation; `_lib` traversal refused; `_libN` gaps kept; duplicate tag removed | `8ad61f6` |
| CORE-07/09/12/17/18/20 | coverage read bound; trace seqlock re-check; dead `loopTick()` removed; direct-articulation validated; atomic voice pitches; WAV size guard | `95749ee` |
| CORE-08/15/16 | BRR scan bounded + no re-walk of accepted payloads; impossible 0xE4-0xE7 cases removed; dead transpose bookkeeping removed | `5f042af` |
| CORE-19/11 | open — CORE-11 is a compile-time refactor, CORE-19's derivation is unused but correct | — |

### UI/app (report 03)

| ID | Fix | Commit |
|---|---|---|
| UI-01 | MCP job queue retires its own jobs; the 65th call no longer fails forever | `7660a51` |
| UI-02 | oracle/gate tools wait through a pumped event loop with bounded timeouts and matching job deadlines (no 5-min GUI freeze) | `7660a51` |
| UI-03 | `Player::render` is single-owner: UI request paths only drain when no device callback runs | `7660a51` |
| UI-05 | already fixed in the tree (undo/redo keep the bank override) — verified, no change needed | — |
| UI-06 | `saveRequested` and five other dead signals removed; comments no longer claim a connection | `fcc1f02` |
| UI-07 | reverb bypass/solo re-pushed after every Player rebuild (commitEdit + undo/redo) | `bda15d0` |
| UI-08 | 20 Song-tab/shell/effect-rack strings catalogued in en+ja (641 keys) | `e504700` |
| UI-09 | PSF save dialog uses the catalog title/filter and the shared save helper | `1a9b52c` |
| UI-10 | `Theme::textOnAccent`; no `#rrggbb` literal left outside `theme.cpp` | `1a9b52c` |
| UI-11 | `keyboard.nodevice` / `driver.change.hint` added to both catalogs | `1a9b52c` |
| UI-12 | language setting writes the same `activeSettingsPath()` as every other setting | `bda15d0` |
| UI-13 | `sandboxPeak_`, `savedMuteMask_` atomic across the render thread | `bda15d0` |
| UI-14 | one `makeModalCloseButton` helper for all 11 call sites: tooltip + accessible name | `e7dfe94` |

### Tests / tools / build (report 04)

| ID | Fix | Commit |
|---|---|---|
| B-01 (CRITICAL) | fixture default is `FF7PSF` (not nonexistent `testdata`); missing dir warns at configure | `479f429` |
| B-02 | `/utf-8` only under MSVC | `479f429` |
| B-03 | `windeployqt` config-aware (`--debug`/`--release`) | `479f429` |
| T-02 | `ff5_slot_map` returns 3 on skip instead of 0 | `479f429` |
| T-04 | no-assertion `nes_volume_audit` removed from ctest | `479f429` |
| T-05 | `signal_audit.py` exits 1 on unconnected signals; the list is now actually empty | `fcc1f02` |
| T-07 | `selftests_all.ps1` runs `--ui-strings` en+ja, requires both resolve and differ | `479f429` |
| T-03 | bank test exits 3 on fixture skips + `SKIP_RETURN_CODE 3` | `da4ded4` |
| T-06 | transport selftest runs with a song (real seek/stop checks) instead of "nothing to test" | `da4ded4` |
| T-01 | duplicate `psf_robustness` registration removed (ctest 92 → 90: also T-04's removal) | `da4ded4` |
| S-01 | stale Qt 6.9.3 path in `run-cetra.cmd` updated to 6.12.0 | `479f429` |
| package | `Fail` defined before its first call in `package_dist.ps1` | `479f429` |
| typo | four `akako` comments corrected to `akao`; no file/target ever had the misspelling | `da4ded4` |
| 06 L-01/02/03 | settings stat errors reported; mode key detected by parsing; temp file removed on write failure | `adae529` |
| 06 L-06 | `LoopAgain` without `LoopStart` is a structured error (the stricter LoopUntil/depth guards were reverted because real sequences rely on them) | `adae529` |
| 06 L-07 | MCP refuses `Origin` requests and no longer sends wildcard CORS | `7660a51` |
| UI-16 | View > "Ribbon rail" toggle removed: it contradicted the always-visible-rail convention and was silently undone on every load | `3960c67` |
| UI-18 | `akseq_run_gate` locates ctest in any Visual Studio edition / on PATH instead of one hardcoded path | `3960c67` |
| UI-20 | MCP Dispatcher is deleted on every failed start (no QObject leak, no half-attached dispatcher) | `3960c67` |
| UI-21 | Timed-out jobs are marked cancelled; the delayed customEvent retires them instead of mutating the song | `3960c67` |
| UI-24 | the never-shown EffectLanesView is no longer fed a playhead tick every 16 ms unless visible | `3960c67` |
| UI-27 | `Resampler::compact()` keeps two frames, so `pos_ = 1.0` still has a right neighbour (no OOB read) | `3960c67` |
| S-03 | `gui_stress.ps1` cleanup kills only the instance it started, not every akseq-qt | `3960c67` |

## Verification at this snapshot

- Canonical binary: `build-ui/ui/akseq-qt.exe` **relinked 2026-10-17 12:44:03** from the current tree.
- `build-ui` Release/Ninja: **ctest 90/90 passed, 0 failed**, all 8 `gate_` green.
- `tools/selftests_all.ps1` on the relinked binary: **9/9**, including `ui-strings-en/ja` and a real
  `selftest-transport` PASS.
- Screenshot smoke on the relinked binary: `--screenshot ... --exit-after 6000` on `101 The Prelude.minipsf`
  exits 0 and writes a 2800x2000 PNG; the notation self-diagnostic reports `CONSISTENT` ordering and
  `ALIGNED` rows. No stray `akseq-qt` processes remain.
- `signal_audit.py`: **0 unconnected**. `loc_catalog`: 4368 checks, 0 failures; catalogs 641 keys each.
- Caveat: the relink includes another session's uncommitted `ui/song_list_pane.*` edits (tree was not fully
  quiet); the audit's own commits are separate and pushed.

## Still open

- UI-04 (audition tail render on the GUI thread) — needs an off-thread render design.
- UI-15 (unreachable render-fault flag), UI-17 (stale resampler paragraph; dead resampler file), UI-22
  (giant `main()`), UI-25 (hardcoded fonts/sizes), UI-26 (retired Win32 shell under `app/`).
- 04 T-08..T-12 (partial skips, MCP timing, per-test timeouts, orphan sources, tautological checks), B-04
  (`verify_both.ps1` overclaims), S-02/S-06/S-07 (dangerous script paths/order), H-01..H-05 (repo hazards).
- CORE-11 (generated table in a public header) / CORE-19 (unused derived id).
- The cleanup programme from report 01 (dist rotation, scratch archive, stale build trees, root `.obj`,
  LOOPAUDITION, `test.cwz`, docs de-bloat, untracking) — queued and waiting for the user's go-ahead;
  nothing has been deleted.
