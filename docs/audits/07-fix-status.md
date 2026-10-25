# 07 — Bug-squash fix status (2026-10-17 snapshot)
> **HISTORICAL SNAPSHOT (2026-10-17, commit da4ded4; verified 2026-10-25): this tracker stopped at that snapshot. The tree now registers 173 tests (2026-10-25, static count, not run) and the workspace cleanups it calls complete were redone twice (docs/audits/08 and 09). Counts and hashes here are historical.**


**This file is the running answer to "which audit findings are actually fixed?"** It is updated as batches
land. Every fix below was built with `build-ui` (Release/Ninja, `AKSEQ_FIXTURE_DIR=FF7PSF`), covered by a
test where the bug had none, and committed with evidence in the message.

Snapshot: last commit while writing this round **`da4ded4`** on `origin/main`. Another session is also
committing UI work (`9358c94`); hashes move, so use `git log --oneline` for the final state.

## Scorecard

| Report | Fixed | Open / deferred |
|---|---:|---:|
| `02-core-bugs.md` | **20 / 20** | — |
| `03-ui-app-bugs.md` | **27 / 27** | — |
| `04-tests-tools-build-bugs.md` | **51 / 55** | S-09's automatic per-archive digest (vendor metadata lacks one), G-05's broad-glob rescope, H-04 local files, H-06 info |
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
| CORE-11 | the 960 KB generated FF5 table is now owned by one data `.cpp` and exposed through spans under the old names; the public header carries only record types and small constants, and the generator applies the split so regeneration cannot revert it | `bd7a7fd` |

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
| T-15 | ctest now runs the shell's own `--selftest-ui` as `gate_ui` (60 s timeout); it passes in 1.56 s | `7c107d5` |
| T-10 | long tests carry `TIMEOUT 300`, `gate_ui` 60, instead of ctest's 1500 s default | `7c107d5` |
| UI-17 | removed the contradictory "8.9% fast / not wired in" paragraph from the resampler path | `7c107d5` |
| B-04 / S-07 | `verify_both.ps1` rewritten: devshell (no cmd), Qt prefix, asserts the shell exists in each tree, `--output-on-failure`, test counts, smokes the Release binary it built, refuses while another instance runs | `32982bb` |
| S-06 | `package_dist.ps1` stages to `8Cetra.staging` and promotes over the previous package only after every check passes | `32982bb` |
| CORE-19 | removed the derived articulation id that was written and never read | `32982bb` |
| UI-15 | `renderFaulted_` is now actually set: a throwing RenderFn is caught, counted, and stops the stream instead of being retried forever | `32982bb` |
| UI-04 | complete: `stopAudition` launches the key-off re-render with `std::async` and `mixAudition` adopts the finished buffer on the device thread (live-cursor rewind, slot kept active while a render is in flight, stale renders discarded on a new audition). `--selftest-ui` with a song now starts a reverb audition, stops it, pumps the mixer and asserts launch + adoption + tail still sounding | `f48db1c` |
| UI-26 | retired 9,413-line Win32 shell moved from `app/` (next to the live audio backend) to `legacy/win32-shell/`, with legacy/README.md and docs/README.md marking it reference-only; the opt-in build still works | `886dc3c` |
| UI-25 | all 60 QSS `font-size: Npx` literals across seven UI files are now ten Theme tokens (`AKSEQ_QSS_PX_*`, documented as CSS px vs QFont points); one runtime `%6px` value stays an argument | `61b8e9d` |
| UI-22 | the 38 CLI option declarations moved out of `main()` into `ui/command_line.h/.cpp` (`CommandLineOptions` + `registerOptions`); main.cpp 973 → 712 lines. Runtime-verified in a separate build tree (ui-strings en+ja, selftest-ui, smoke all exit 0) because a running instance held the canonical link | `48c4f0d` |
| H-03 | `package_dist.ps1` now defaults to `build-ui` and REFUSES a tree whose `CMAKE_PREFIX_PATH` is not the Qt kit it would deploy. Verified on build-mcp: exact mismatch message, exit 1, nothing written | `f73b0c9` |
| H-02 | AGENTS.md section 6a states the search rule (scratch ~3 GB, dist ~2 GB, build*/), and a root `.ignore` lists them plus `legacy/` and `*.obj` | `f73b0c9` |
| H-05 | re-checked: `tests/nes_notes.cpp` and `tests/nes_volume_audit.cpp` are both tracked now, so a clean clone configures (closed by the tree's own commits) | tree |
| S-02 | the scratch patch/probe scripts that rewrite sources are recorded as non-product tools in AGENTS.md 6b ("never add them to tools/, never run them in a build") | `0d87107` |
| S-04 | `smoke_app.ps1` now backs up and restores the user's settings in a `finally` instead of deleting them; verified absent→absent and byte-identical for existing files | `e3a3a82` |
| S-10 | `repro_death.ps1` / `repro_songchurn.ps1` stop only the PID they started, not every `akseq-qt` | `e3a3a82` |
| S-11 | `akseq_mcp_probe.ps1` resolves `$QTDIR`, then both kit spellings, instead of naming a nonexistent kit | `e3a3a82` |
| S-13 | `devshell.ps1` and `make-fixture-manifest.ps1` now set `$ErrorActionPreference='Stop'` | `e3a3a82` |
| B-06 | `ui/` compiles with `/WX`: the zero-warning bar is now a build rule, and the tree passes it | `e3a3a82` |
| B-10 | removed the duplicate `target_link_libraries(edit_undo)` link line | `e3a3a82` |
| B-09 | `include(CTest)` + `if(BUILD_TESTING)` around the tests and gate registrations; a `-DBUILD_TESTING=OFF` tree builds `akseq-qt` with no `tests/` directory, and the normal tree still has 91/91 | `95ff41b` |
| B-11 | one `akseq_chip_test_support` INTERFACE target carries the chip test-harness include path; ~15 test targets link it instead of each reaching into `core/src/chip` | `95ff41b` |
| B-12 | `gate_mcp_transport` now requires `TARGET akseq-qt`, so it cannot claim to drive an application that is not in the build | `95ff41b` |
| B-13 | `cmake_minimum_required(VERSION 3.20...3.31)` — a policy range, matching Qt 6.12's own | `95ff41b` |
| B-05 | the locale catalog is generated into `${CMAKE_CURRENT_BINARY_DIR}/include`, exported publicly by `akseq_core`; the checked-in copy is deleted and its source path gitignored, so a build can no longer mutate a tracked file | `60fc942` |
| S-08 | 53 tool scripts no longer hardcode this checkout: probe/generator paths derive from `__file__` (with `AKSEQ_FF5_DIR`, `AKSEQ_MESEN_EXE/DOTNET` overrides), and the Qt-kit scripts resolve `$QTDIR` then both installer spellings | `dd6d733` |
| S-09 (partial) | the Qt installer's default destination is `AKSEQ_QT_INSTALL_DIR` or `%USERPROFILE%\Qt`; it accepts `--expect-sha1 ARCHIVE=SHA1` and refuses on mismatch, documents that the vendor metadata has no per-archive digest, and relies on py7zr's CRC validation for corruption. Automatic per-archive authenticity remains impossible from that source | `32911f6` |
| B-07 | install rules for the shell (root), `akseq_core` (lib/) and core headers (include/) plus CPack ZIP metadata; the Qt/MSVC deploy stays in `package_dist.ps1` and says so. Vendored zlib's absolute install rules are removed with `SKIP_INSTALL_ALL`. Verified with a repo-local prefix: install exits 0 with the exe at the root | `b20e68d` |
| S-12 | `build_voice.ps1`'s `-Reconfigure` delete now asserts the resolved path is a `build-*` tree under the repo before removing it | `b20e68d` |
| S-04 (extension) | `verify_checks.ps1` had the same user-state deletion as smoke_app: it now backs up and restores both settings paths in a `finally`. Verified by a real battery run: 7/7 checks pass and both paths are unchanged | `b20e68d` |
| B-08 | eight tracked generated headers carry a `GENERATED-PROVENANCE` digest of their generator source(s); the new `generated_provenance` ctest gate fails when a generator changed without regenerating. Proven by touching a generator (exit 1) and restoring it (0); fixture-free | `923c56e` |
| S-14 | probes no longer call `subprocess.terminate()` and call it polite: `tools/win_close.py` posts WM_CLOSE to the child's windows and waits, used by the MCP client/probe and the PSF client before the force fallback. Measured: a spawned app closed this way exits 0 | `32911f6` |
| T-13 | `vibrato_rate.cpp` now exercises the CALL SITE: it renders a real 0xB4 (rate 3, shape 6) through Player and asserts `vibratoRateHzOf(0)` is 2.0833 Hz, not the raw operand. Proven by mutation: the reverted cast reports 3.000000 Hz and fails two checks | `40042ea` |
| G-01 | `test.mid` untracked and ignored; the two reference MIDIs remain documented local fixtures under `scratch/reference-midi/` | `33e4610` |
| G-02 | the 30 tracked ad-hoc screenshots in `shots/` are untracked (files kept on disk) and `/shots/` is ignored; `docs/images`/`docs/shots` remain documented | `33e4610` |
| G-03 | duplicate ignore rules removed (`/scratch/`, `akseq-settings.txt`) | `33e4610` |
| G-04 | the tracked build output is gone, via B-05 | `60fc942` |
| G-06 | `package_dist.ps1` prunes every older `8Cetra-*-win64.zip` and its `.sha256` after the new package verifies, so the dist graveyard cannot regrow | `33e4610` |
| T-09 | MCP pause check polls `paused` (2 s deadline) before measuring the 300 ms tick hold, so it cannot pass on a transport that never started | `cd6db79` |
| T-11 | deleted `tests/gui_probe.cpp`, `diag_mml_cost.cpp`, `diag_mml_edit_cost.cpp` — no CMake target, no assertions | `cd6db79` |
| T-12 | three `check(true, ...)` "every ..." summaries now assert the iterated set is non-empty/complete | `cd6db79` |
| T-08 | `ff5_convert` and `ff5_adsr_conversion` return 3 when any named FF5 fixture is absent, so a partial fixture set is SKIP, not PASS | `ad7a957` |
| T-14 | nine tests no longer rely on the source tree as CWD: seven FF6 tests use `AKSEQ_FF6_DIR`, `ff5_walkable_export` uses `AKSEQ_FF5_DIR`, and `snes_auto_bank`/`ff8_import` (already absolute) lost their `WORKING_DIRECTORY`. `snes_import_driver` keeps it deliberately — its driver reads relative fixture names, matching the shipped application | `e6ede36` |
| H-01 | deleted 314 root `*.obj` (115 MB) and completed the approved rotation: 146 dist zips removed (newest kept), stale build trees removed (incl. 2.6 GB `build-verify-debug`), LOOPAUDITION/test.cwz removed; ~5.6 GB reclaimed | `f805a10` |
| H-04 (partial) | root audio/screenshots/Cakewalk autosave quarantined under `scratch/_cleanup_quarantine/`, reference MIDIs moved to `scratch/reference-midi/`, `test.mid` and `FF7PSF/instruments.txt` untracked. Remaining root files are the local settings file, theme.qss, test.mid (ignored) and docs | `f805a10` / `0ffffa1` |

## Cleanup executed (approved 2026-10-17)

Measured, then rotated with a keep-newest policy; every delete was resolved and checked to be inside the
repository. **Deletions reclaimed ~5,623 MB**, plus 115 MB of root objects.

| Target | Action |
|---|---|
| `dist/` | 147 zips → newest only (`8Cetra-bd585d7`), its `.sha256`, and the current `dist/8Cetra` folder |
| Build trees | kept `build-ui`; deleted `build-check`, `build-mcp`, `build-nes`, `build-release`, `build-verify-release`, `build-verify-debug` (2,631 MB alone) |
| Root `*.obj` | all 314 deleted (regenerable host objects) |
| `LOOPAUDITION/`, `test/test.cwz`, `PSF/single_note_test.minipsf` | deleted |
| Root WAVs/PKFs, screenshots, Cakewalk autosave | moved to `scratch/_cleanup_quarantine/` (not destroyed) |
| Reference MIDIs | moved to `scratch/reference-midi/` |
| `test.mid`, `FF7PSF/instruments.txt` | untracked; files remain locally and are ignored |
| Docs | 16 historical docs archived to `docs/archive/`, 23 links repaired (0 unresolved), `docs/STATE.md` added, Start-here index, TOCs on the three largest reference docs |

Scratch itself stays: its largest files (`ff5_voice_pitch.jsonl`, the FF8 traces) are cited by docs
01/44/62/63, so deleting them would break the evidence trail. H-02's search cost is fixed by `.ignore`/
AGENTS.md 6a instead. The cleanup programme is now complete except for local-only root files.

## Verification at this snapshot

- `build-ui` Release/Ninja: **ctest 92/92 passed, 0 failed** — the 90 previous tests plus `gate_ui` and the
  new `generated_provenance` gate.
- **`verify_both.ps1` clean run (measured, not claimed):** Release **91/91 passed**, Debug **91/91 passed**,
  `ui/akseq-qt.exe` produced in both trees, test counts printed by the script. Its GUI-smoke step correctly
  REFUSED to run because an `akseq-qt` (pid 52828) was already running — the script forbids killing it, so the
  final line is FAIL on that one item only. That is the B-04/S-07 behaviour working: it now fails with a
  precise reason instead of printing a false PASS.
- The first rewritten run exposed a real PowerShell trap: unquoted `-DCMAKE_BUILD_TYPE=$config` passed the
  literal string `$config`, generating `rule ..._$config` in `rules.ninja` (ninja: "expected newline"). The
  arguments are quoted and the script now asserts `CMAKE_BUILD_TYPE` in the cache after configure.
- **Final pass (2026-10-17 14:04–14:09, app closed):** clean rebuild of `build-ui` (350 files) relinked
  `ui/akseq-qt.exe` at **14:04:13**; **zero warnings in `ui/`** (one warning total, the known
  `tests/nes_ff3_diag.cpp` C4456); ctest **91/91**; `selftests_all` **9/9** (incl. transport, en+ja strings);
  screenshot exit 0, 3840×2064 PNG, notation self-check `CONSISTENT`/`ALIGNED`; no stray processes.
- **Packaged and smoke-tested the thing the user runs:** `tools/package_dist.ps1 -BuildDir build-ui` rebuilt,
  verified and promoted `dist/8Cetra` (24 files, 34.7 MB) and wrote
  `dist/8Cetra-a13214d-win64.zip` (SHA256 `0963E756…2290`). The packaged `8Cetra.exe` passes
  `--ui-strings` and `--selftest-ui`. `dist` was then rotated to that single newest zip + folder.
- One root file, `FF6_flute_CARTRIDGE_looped.wav`, remains at the root because another process holds it open;
  every other root stray was quarantined under `scratch/_cleanup_quarantine/`.

## Still open

- H-04 remainder: local-only root files (`akseq-settings.txt`, `test.mid`, `theme.qss`) stay on disk by design,
  and one locked `FF6_flute_CARTRIDGE_looped.wav` awaits its holder.
- The rest of report 04's list is either impossible from its source or a policy decision: S-09's per-archive
  digest (the vendor publishes only a package-level SHA1), G-05's broad `*.bin`/`*.lib`/… globs (rescoping
  needs a per-directory audit of what legitimately ships), H-04's local-only root files and H-06 (historical
  in-flight note).
- Observed while validating S-04, NOT caused by it: `smoke_app.ps1`'s window lookup returns client 0x0
  ("the window never laid out") against the current Qt shell. The script's settings backup/restore was
  verified independently; the window-lookup failure predates this batch and needs its own fix.

The final relink/verification pass is done. The package in `dist/8Cetra` was rebuilt from the closing tree and
its own smoke checks pass (`--ui-strings` 65/65, `--selftest-ui` including the new key-off checks):

- `dist/8Cetra-90b876c-win64.zip`, SHA256 `82C4CA59…B9E9`, 24 files / 34.8 MB — and the G-06 pruning was
  exercised for real: the previous package was removed by the script itself, leaving one zip.
- Closing state: **ctest 92/92 passed**, `selftests_all` **9/9**, no stray processes.
