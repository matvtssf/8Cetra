# Audit 04 — Tests, tools, and build-system defects

Scope: `CMakeLists.txt`, `tests/**` (89 files, 86 `.cpp`), `tools/**` (172 files), `run-cetra.ps1`,
`run-cetra.cmd`, `.gitignore`, `.gitattributes`, packaging and MCP helper scripts.

Method: static inspection only. Nothing was built, launched, patched, deleted, or committed. The working
tree contains another session's in-flight edits and was audited as-is. All line numbers are from the tree
at audit time (2026-10-17).

Severity counts: **CRITICAL 1, HIGH 15, MEDIUM 21, LOW 17, plus 1 informational**. 55 numbered findings
(16 test-quality, 13 build, 14 tooling, 6 git, 6 repository-hazard).

---

## Summary table

| ID | Sev | Location | Defect (one line) | Conf |
|---|---|---|---|---|
| B-01 | CRITICAL | CMakeLists.txt:57 | Default fixture dir `testdata/` does not exist, so 8 fixture gates silently SKIP and `ctest` is green having verified nothing | CONFIRMED |
| T-02 | HIGH | tests/ff5_slot_map.cpp:112-115 | Prints SKIP, then returns 0 — a pass on a tree with no fixtures | CONFIRMED |
| T-03 | HIGH | tests/akao_bank_collections.cpp:812,1240 | Prints "DID NOT RUN", returns 0, and is registered without `SKIP_RETURN_CODE` | CONFIRMED |
| T-04 | HIGH | tests/nes_volume_audit.cpp:end; tests/CMakeLists.txt:727 | Registered ctest test that asserts nothing and unconditionally `return 0` | CONFIRMED |
| T-05 | HIGH | tools/signal_audit.py:96-103; tests/signal_audit.cmake:116 | `gate_signal_audit` cannot fail; exit code is always 0 | CONFIRMED |
| T-07 | HIGH | ui/main.cpp:662-684 | `--ui-strings` checks one locale per run and exits 0 on a stray `en`/`ja` argument | CONFIRMED |
| T-15 | HIGH | tests/CMakeLists.txt | 23 of 24 `ui/` panels have no ctest-reachable test; UI verification lives in a manual `.ps1` | CONFIRMED |
| B-02 | HIGH | core/CMakeLists.txt:100 | `PUBLIC /utf-8` unconditional — non-MSVC configure fails | CONFIRMED |
| B-03 | HIGH | CMakeLists.txt:173 | `windeployqt --release` on every POST_BUILD, including Debug builds | CONFIRMED |
| B-04 | HIGH | tools/verify_both.ps1:63 | Debug/Release verification trees are configured without a Qt prefix, so the shell and MCP gate are absent; smoke still runs `build-ui` | CONFIRMED |
| S-01 | HIGH | run-cetra.cmd:32 | Forbidden `.cmd` launcher pinned to Qt 6.9.3 while the project builds 6.12.0 | CONFIRMED |
| S-02 | HIGH | scratch/patch_audit_a5.py:3-4,93 | 73 `patch_*.py` rewrite source/tests in place via relative paths; re-running corrupts files | CONFIRMED |
| S-03 | HIGH | tools/gui_stress.ps1:134 | Kills *every* `akseq-qt`, not only the instance it started | CONFIRMED |
| H-01 | HIGH | repository root | 303 `.obj` files, 111.5 MB, never cleaned | CONFIRMED |
| H-02 | HIGH | scratch/ | 3.08 GB including a 151 MB JSONL; recursive grep takes minutes | CONFIRMED |
| H-05 | HIGH | tests/CMakeLists.txt:614,723 | CMake references `tests/nes_notes.cpp` and `tests/nes_volume_audit.cpp`, which are untracked | CONFIRMED |
| T-01 | MEDIUM | tests/CMakeLists.txt:31,433 | `psf_robustness` registered twice under two names; `unit_checks` aliased | CONFIRMED |
| T-06 | MEDIUM | ui/shell.cpp:5862-5864 | `--selftest-transport` prints "nothing to test" and exits 0; the verification script runs it bare | CONFIRMED |
| T-08 | MEDIUM | tests/ff5_convert.cpp:109,236,474,819 | Per-fixture skips inside a test that still exits 0 | CONFIRMED |
| T-09 | MEDIUM | tests/gate_mcp_transport.cpp:238,252,300 | Fixed 50/300 ms sleeps in a gate | CONFIRMED |
| T-13 | MEDIUM | tests/vibrato_rate.cpp:10-11 | File states it does not catch the call-site regression it appears to guard | CONFIRMED |
| B-05 | MEDIUM | core/CMakeLists.txt:89-95 | Build writes the tracked `loc_catalog_generated.h` into the source tree | CONFIRMED |
| B-06 | MEDIUM | ui/CMakeLists.txt, tests/CMakeLists.txt | No `/WX` or `-Werror`; the "zero warnings in ui/" bar is unenforced | CONFIRMED |
| B-07 | MEDIUM | CMakeLists.txt (whole) | No `install()`/CPack; packaging is a 630-line script | CONFIRMED |
| B-08 | MEDIUM | core/include/akseq/codec/snes/*_generated.h | 8 generated headers tracked (1.85 MB one) and never rebuilt by CMake | CONFIRMED |
| B-09 | MEDIUM | CMakeLists.txt:233 | No `BUILD_TESTING`; every package build compiles 81 test binaries | CONFIRMED |
| T-10 | MEDIUM | tests/CMakeLists.txt (all) | No `TIMEOUT` on any of the 81 tests | CONFIRMED |
| S-04 | MEDIUM | tools/smoke_app.ps1:103-104 | Deletes the user's `%APPDATA%` settings on every run | CONFIRMED |
| S-05 | MEDIUM | tools/package_dist.ps1:56 vs 88 | `Fail` called before it is defined; debug prints left in | CONFIRMED |
| S-06 | MEDIUM | tools/package_dist.ps1:231 | Deletes `dist\8Cetra` before verifying the replacement | CONFIRMED |
| S-07 | MEDIUM | tools/verify_both.ps1:95,147 | Drives builds through `cmd /c vcvars64`, smokes a different tree, then claims both configs passed | CONFIRMED |
| S-08 | MEDIUM | 8 scripts | Hardcoded `C:\Qt\6.12.0`, `C:\Program Files\...\18\Community` | CONFIRMED |
| S-09 | MEDIUM | tools/install_qt_6120.py | Network download extracted into `C:\Qt` outside the repo | CONFIRMED |
| G-01 | MEDIUM | test.mid | Tracked, unused by any source; `.mid` is not ignored | CONFIRMED |
| G-06 | MEDIUM | dist/ | 130+ versioned zips, 1.95 GB, never pruned | CONFIRMED |
| H-03 | MEDIUM | build-* | Four trees, 613 MB; three configured against Qt 6.9.3 while `build-ui` uses 6.12.0 | CONFIRMED |
| H-04 | MEDIUM | repository root | 150+ tracked/untracked loose files | CONFIRMED |
| T-11 | LOW | tests/gui_probe.cpp, diag_mml_cost.cpp, diag_mml_edit_cost.cpp | Orphan test sources with no CMake target | CONFIRMED |
| T-12 | LOW | tests/ff5_bank.cpp:213; nes_ff3.cpp:340; driver_registry.cpp:379 | `check(true, ...)` summary assertions; empty loop passes | SUSPECTED |
| T-14 | LOW | tests/CMakeLists.txt | 11 tests run with CWD = source tree | CONFIRMED |
| T-16 | LOW | tests/nes_notes.cpp:44; nes_volume.cpp:47; snes_auto_bank.cpp:38 | Relative fixture fallbacks resolve against CWD | CONFIRMED |
| B-10 | LOW | tests/CMakeLists.txt:43,49 | Duplicate `target_link_libraries(edit_undo ...)` | CONFIRMED |
| B-11 | LOW | tests/CMakeLists.txt (≈15 targets) | `core/src/chip` private include dir exported to tests | CONFIRMED |
| B-12 | LOW | CMakeLists.txt:225 | `if(WIN32 AND NOT AKSEQ_NO_CHIP)` removes the shell and MCP gate entirely off Windows | CONFIRMED |
| B-13 | LOW | CMakeLists.txt:1 | `cmake_minimum_required(3.20)` with no policy range | SUSPECTED |
| S-10 | LOW | tools/repro_death.ps1:88,178 | Kills all `akseq-qt` | CONFIRMED |
| S-11 | LOW | tools/akseq_mcp_probe.ps1:69 | Hardcoded Qt kit name that does not exist on this machine | CONFIRMED |
| S-12 | LOW | tools/build_voice.ps1:89; verify_checks.ps1:27 | Recursive deletes of build trees / artifacts | CONFIRMED |
| S-13 | LOW | tools/devshell.ps1; tools/make-fixture-manifest.ps1 | No `$ErrorActionPreference`/`Set-StrictMode` | CONFIRMED |
| S-14 | LOW | tools/akseq_mcp_probe.py:72-76 | `terminate()` then `kill()` on the app it launched | CONFIRMED |
| G-02 | LOW | shots/, docs/images/ | 35 PNGs tracked, including ad-hoc test screenshots | CONFIRMED |
| G-03 | LOW | .gitignore:130-131 | `akseq-settings.txt` ignored twice | CONFIRMED |
| G-04 | LOW | core/include/akseq/loc/loc_catalog_generated.h | Tracked file mutated by a build | CONFIRMED |
| G-05 | LOW | .gitignore | Global `*.bin`, `*.lib`, `*.exe` are broader than needed | CONFIRMED |
| H-06 | INFO | git status | 23 entries in flight; `docs/audits/` newly created by this report | CONFIRMED |

---

## 1. Test quality

### T-01 (MEDIUM) One binary registered as two tests
`tests/CMakeLists.txt:31` registers `gate_psf_robustness` with `COMMAND psf_robustness`; `:433` registers the
same binary again as `robustness_psf_container`. `:434` similarly aliases `unit_checks` as
`unit_known_answers`. The suite reports one more test than it has, and the duplicate doubles the runtime of
the same work. Impact: count-based reporting is inflated and a failure appears twice. Confidence CONFIRMED.
Direction: keep one name per binary; make the second an alias only if a script depends on the old name.

### T-02 (HIGH) `ff5_slot_map` skips and passes
`tests/ff5_slot_map.cpp:112-115`:

```
std::printf("\nSKIP: %zu .spc fixtures at %s, and the slot map is keyed by ordinal\n", ...);
...
return g_failures == 0 ? 0 : 1;
```

`tests/CMakeLists.txt:23` sets `SKIP_RETURN_CODE 3`, so the intended behaviour was available and was not
used. On a tree without `FF5SNES/*.spc` and the ROM the test runs two cheap index-space checks, prints SKIP,
and exits 0. Impact: the slot-map/ROM checks are counted green while unrun. Confidence CONFIRMED.
Direction: `return 3` at both skip sites (lines 115 and 123).

### T-03 (HIGH) `akao_bank_collections` skips and passes
Same pattern, worse: the file prints `*** SKIP: NO FF4 ROM FOUND - the FF4 bank checks DID NOT RUN ***`
(`:812`), `*** SKIP: NO FF4 SPC FOUND ***` (`:1060`), `*** SKIP: ... dbass ... ***` (`:1174`) and
`*** SKIP: ... replacement checks DID NOT RUN ***` (`:1240`), then continues to the end and returns 0. It is
registered at `tests/CMakeLists.txt:198` with no `SKIP_RETURN_CODE`, and the file's own comment at `:119-120`
says it deliberately does not exit 3 because the property is missing. Impact: a whole FF4 section of the
suite is green on a machine with no ROM. Confidence CONFIRMED.
Direction: add `SKIP_RETURN_CODE 3` and return 3 from each skip branch.

### T-04 (HIGH) A ctest test that asserts nothing
`tests/nes_volume_audit.cpp` is a measurement tool; its own header in `tests/CMakeLists.txt:695` says
"It asserts nothing". It ends `return 0;` unconditionally, yet `tests/CMakeLists.txt:727` registers
`add_test(NAME nes_volume_audit COMMAND nes_volume_audit --scale)`. Impact: the test count includes a test that
cannot fail for any product state; a reader of `ctest` output cannot tell it from a real assertion.
Confidence CONFIRMED. Direction: build it as a diagnostic target (like `nes_export_diag`) rather than a test.

### T-05 (HIGH) The signal-audit gate cannot fail
`tools/signal_audit.py` has no `sys.exit()` on the success path; the file ends after printing
`=== UNCONNECTED (n) ===`. `tests/signal_audit.cmake:116` registers it, and its own comment at `:20-24`
states "The tool has no `sys.exit()` at all, so it exits 0 whatever it finds: this gate CANNOT fail on an
unconnected signal". `tests/CMakeLists.txt:446` repeats that. Impact: a documented manual check was converted
into a green gate that proves only that Python ran. Confidence CONFIRMED.
Direction: exit non-zero when `len(unconnected) > 0`, with the allow-list carrying the exemptions.

### T-06 (MEDIUM) Transport self-test passes on nothing
`ui/shell.cpp:5862-5864`:

```
if (!hasSong() || !playback_.hasPlayer()) {
    out.push_back("transport: no song loaded, nothing to test");
    return out;
}
```

`ui/main.cpp:650-659` scans those lines for `"FAIL"`, finds none, and exits 0. `tools/selftests_all.ps1:63`
runs this case with no fixture (`@{ flag = "selftest-transport"; args = @(); needs = "nothing" }`), so the
verification table records a pass for a flag that exercised nothing. Confidence CONFIRMED.
Direction: make the no-song path exit non-zero or emit `SKIP` that the runner counts as skipped.

### T-07 (HIGH) `--ui-strings` checks one locale and forgives misuse
`ui/main.cpp:662-684`: the report is generated for the *current* locale only, and
`if (!parser.positionalArguments().isEmpty())` prints a warning and still `quitCleanly(ok ? 0 : 1)`.
The comment at `:666` admits "the flag still exits 0". `AGENTS.md:166` says "`--ui-strings` resolves in both
`en` and `ja`"; a single invocation cannot show that, and `--ui-strings en` — the form an earlier round used —
is a passing no-op warning. `tools/selftests_all.ps1` does not run `--ui-strings` at all, so the bar's item
has no automated support. Confidence CONFIRMED. Direction: accept `--ui-strings both`, or fail on a positional
argument, and add the two invocations to the self-test runner.

### T-08 (MEDIUM) Partial skips inside passing tests
`tests/ff5_convert.cpp:109,236,474,819,1257,1373` and `tests/ff5_adsr_conversion.cpp:101` print
"(skipping: <song> is not present)" and continue. The file-level fixture check returns 3 only when the whole
`FF5SNES` directory is absent, so a partially populated fixture set produces a green run over fewer songs.
Impact: coverage silently varies by machine. Confidence CONFIRMED.
Direction: fail (or exit 3) when an expected fixture named in the test is missing.

### T-09 (MEDIUM) Timing in the MCP gate
`tests/gate_mcp_transport.cpp:238` (`QThread::msleep(50)` inside a deadline loop, acceptable),
`:252` (`QThread::msleep(300)` then assert the paused tick did not move), `:300` (another 50 ms loop). The
play/pause assertions mostly poll state with an 8 s deadline, which is the right shape, but the pause check
is a fixed sleep: on a loaded machine the pause may not have been applied, and if the transport never started
the tick is unchanged and the check still passes. The earlier `PLAY MOVED THE TRANSPORT` check reduces that
risk but does not remove it. Confidence SUSPECTED. Direction: poll until `paused` is reported, then assert
the tick over a bounded wall-clock window.

### T-10 (MEDIUM) No per-test timeout
No `TIMEOUT` property exists anywhere (`Select-String TIMEOUT` over all CMake files returns nothing except
`ZLIB_BUILD_TESTING`). Several tests decode 77 FF6 songs, render audio, or run the MCP seam with 8 s internal
deadlines; `ctest`'s default is 1500 s per test. A hang costs 25 minutes per test with no attribution.
Confidence CONFIRMED. Direction: set `TIMEOUT` (60–300 s) on registration, and pass `--timeout` in the
verification script.

### T-11 (LOW) Orphan test sources
`tests/gui_probe.cpp`, `tests/diag_mml_cost.cpp`, `tests/diag_mml_edit_cost.cpp` appear in no
`add_executable`. They contain no assertions and `gui_probe.cpp` sleeps (`Sleep(250)`, `:33`). They are dead
weight that looks like coverage. Confidence CONFIRMED. Direction: delete or register as diagnostics.

### T-12 (LOW) Tautological summary checks
`tests/ff5_bank.cpp:213` `check(true, "program == slot for every program 0..41")`,
`tests/nes_ff3.cpp:340` `check(true, "every envelope's attack run is a plain 0..15 level list")`,
`tests/driver_registry.cpp:379` `Check(true, "every driver title is a catalogue key (checked above...)")`,
`tests/mml_roundtrip.cpp:81` `check(true, ...)`. Each follows a loop that `check(false)`s on the first
violation, so they are progress markers rather than assertions. If the loop's input is empty they pass and
claim coverage of "every" element. Confidence SUSPECTED (deliberate house style). Direction: assert the
count that was iterated is non-zero.

### T-13 (MEDIUM) A test that documents what it does not catch
`tests/vibrato_rate.cpp:10-11`: "Reverting the call site in `player.cpp` to `static_cast<double>(cue.a)`
does NOT fail this file". The conversion function is correct and the wiring is untested by it. This is an
honest note, and still a coverage hole: nothing in `ctest` catches that regression. Confidence CONFIRMED.
Direction: add a render-level check on the real Player, or a seam test that asserts the call site.

### T-14 (LOW) Tests run with the source tree as CWD
11 registrations use `WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"` (for example `tests/CMakeLists.txt:330`,
`:389`). `tests/psf_robustness.cpp:297` creates its scratch directory relative to CWD and
`tests/settings.cpp:186` writes `akseq-settings-test` relative to CWD; under the source-tree CWD those land
beside the sources. A read-only checkout makes the write fail, and a developer checkout accumulates dirt.
Confidence CONFIRMED. Direction: keep CWD in the build tree and pass fixture paths as arguments.

### T-15 (HIGH) The UI has no ctest coverage
`gate_mcp_transport` is the only ctest target that links the shell. Its checks are transport-level; the 23
remaining `ui/*.cpp` panels have no test that references them (`aram_pane`, `arrangement_view`,
`effect_lanes_view`, `effect_rack_view`, `envelope_pane`, `io_dialogs`, `piano_roll_view`,
`instrument_panel`, `song_panel`, `song_list_pane`, and the rest). Their only verification is
`--selftest-ui`, which lives in `shell.cpp` and is run by `tools/selftests_all.ps1` or
`tools/package_dist.ps1`, never by `ctest`. Impact: `AGENTS.md` section 7's "42/42 passing with clipped
widgets" failure mode remains structurally possible. Confidence CONFIRMED. Direction: add a `gate_ui`
ctest that runs the binary with `--selftest-ui --exit-after`, as `package_dist.ps1` already does.

### T-16 (LOW) Relative fixture fallbacks
`tests/nes_notes.cpp:44-45`, `tests/nes_volume.cpp:47-48`, `tests/nes_volume_audit.cpp:46-47`,
`tests/snes_auto_bank.cpp:38-45` and `tests/loc_catalog.cpp:22-23` fall back to a relative path when the
CMake definition is absent. Any build not driven by this CMake (or a stale target) resolves against CWD and
skips. Confidence CONFIRMED. Direction: `#error` when the definition is missing.

---

## 2. Test-coverage gaps

Cross-check: 54 `core/src/**/*.cpp` and 24 `ui/*.cpp` against every `tests/*.cpp` and
`core/src/chip/test_*.cpp`.

| Core/UI file | What it owns | Test reference | Risk |
|---|---|---|---|
| `core/src/emu/mips.cpp` | PS1 MIPS interpreter | none (0 references to `mips`) | HIGH — untested interpreter |
| `core/src/emu/machine.cpp` | emulated machine state | 22 indirect references | MEDIUM — no dedicated test |
| `core/src/chip/psx_reverb.cpp` | PSX reverb DSP | none (`spu_reverb.cpp` tests the preset table, not this file) | HIGH — audio path untested |
| `core/src/codec/snes/ff6_sample_names.cpp` | FF6 name manifest reader | none | MEDIUM — user-visible names |
| `core/src/loc/loc.cpp` | runtime localization | none by name (`loc_catalog` tests the generated table) | MEDIUM |
| `core/src/codec/snes/akao_snes_v5_bank.cpp` | generic V4 bank | 2 indirect | MEDIUM |
| `core/src/midi/midi_io.cpp` | MIDI import/export | 1 (`test_midi_sf2`) | LOW |
| `core/src/sf2/sf2_export.cpp` | SF2 export | 1 (`test_midi_sf2`) | LOW |
| `core/src/play/player.cpp` | playback | heavy | covered |
| `core/src/edit/undo.cpp` | undo history | 49 references | covered |
| `core/src/codec/akao/akao_seq.cpp` | parser | heavy + negative tests in `akao_encode` | covered |
| 23 of 24 `ui/*.cpp` | the product UI | none via ctest | HIGH |

Critical paths with weak or missing negative tests:

| Path | Negative coverage | Note |
|---|---|---|
| Undo | baseline guards only (`edit_undo.cpp:62-66`) | no capacity/overflow test, no "redo invalidated by a new commit" test |
| Loop regions | `loop_regions` positive cases | no malformed/overlapping region rejection test |
| PSF container | strong (`psf_robustness`, 27 checks) | reference example for the rest |
| AKAO encoder/parser | strong (`akao_encode` `[rejection]`, `[decoder]`) | rejects unknown opcodes, overlays, size lies |
| Settings | strong (`settings` parse diagnostics) | user-authored string hazards covered |
| Playback/seek | `pause_resume`, `gate_mcp_transport` | no seek past end, no seek while stopped negative |
| MML | `mml_roundtrip` refuses deletion and structural edits | good |

---

## 3. CMake / build

### B-01 (CRITICAL) The default configure makes the gates skip
`CMakeLists.txt:57`:

```
set(AKSEQ_FIXTURE_DIR "${CMAKE_SOURCE_DIR}/testdata" ...)
```

`testdata/` does not exist in this tree and is ignored by `.gitignore` (`/testdata/`). A plain
`cmake -S . -B build` therefore compiles that path into `akao_encode`, `mml_roundtrip`, `spu_loop_flags`,
`ff6_slur_windows`, `ff5_*`, `gate_mcp_transport` and the three root gates (`gate_g1_psf_container`,
`gate_m2_akao_decode`, `gate_m2_golden_digest`, `gate_decoder_coverage`), every one of which returns 3, and
`ctest` reports them SKIPPED — exit status 0. Only `run-cetra.ps1` and `package_dist.ps1` pass
`-DAKSEQ_FIXTURE_DIR=FF7PSF`. Impact: the documented "every gate is green" bar is satisfiable by a tree that
ran none of the fixture gates; the repository's own doctrine ("a skip is not a pass") is not enforced by
CMake. Confidence CONFIRMED. Direction: fail configuration when the fixture directory is absent, or add a
`gate_fixtures_present` test that fails rather than skips.

### B-02 (HIGH) Unconditional `/utf-8`
`core/CMakeLists.txt:100`: `target_compile_options(akseq_core PUBLIC /utf-8)`. On GCC/Clang `/utf-8` is not
an option; the project's own non-MSVC branches elsewhere (`-Wall -Wextra -Wpedantic`) show that portability
was intended. `.gitattributes` says the repository is "meant to be usable (and buildable) anywhere". Impact:
a Linux/macOS configure fails at the first core file. Confidence CONFIRMED.
Direction: wrap in `if(MSVC)`.

### B-03 (HIGH) Release Qt deployed into Debug builds
`CMakeLists.txt:173`:

```
COMMAND Qt6::windeployqt --release --no-compiler-runtime ...
```

`akseq_deploy_qt_runtime` is called unconditionally (`CMakeLists.txt:196` and `ui/CMakeLists.txt`), so a
Debug `akseq-qt` and the Debug `gate_mcp_transport` get release-built Qt DLLs beside them. Mixed
`_ITERATOR_DEBUG_LEVEL` between the app and Qt is a textbook crash source. Confidence CONFIRMED.
Direction: `$<$<CONFIG:Debug>:--debug>` or select the flag from `$<CONFIG>`.

### B-04 (HIGH) The two-configuration verification does not build the shell
`tools/verify_both.ps1:63` configures with
`-DCMAKE_BUILD_TYPE=$config -DAKSEQ_NO_AUDIO=OFF -DAKSEQ_NO_CHIP=OFF -DAKSEQ_FIXTURE_DIR=...` and no
`CMAKE_PREFIX_PATH`/`QTDIR`. `ui/CMakeLists.txt` returns quietly when Qt is not found, and
`tests/CMakeLists.txt:471` skips `gate_mcp_transport`, so both `build-verify-*` trees contain no Qt shell and
no MCP gate. The GUI smoke then runs `build-ui\ui\akseq-qt.exe` (`:147`), a tree that was neither deleted nor
rebuilt in this run, and the script ends with "PASS: Release and Debug both built and passed" (`:180`). This
is exactly the class of overclaim the file's own header was written to prevent. Confidence CONFIRMED.
Direction: pass the resolved Qt prefix, assert `akseq-qt` exists after configure, and smoke the freshly built
binary.

### B-05 (MEDIUM) A build mutates a tracked source file
`core/CMakeLists.txt:89-95`:

```
OUTPUT "${AKSEQ_LOC_CATALOG}"          # core/include/akseq/loc/loc_catalog_generated.h
...
add_dependencies(akseq_core akseq_loc_catalog)
```

The generated catalog is written into the *source* tree at build time and is tracked by git (67 KB). Two
concurrent builds race on the same file; a locale edit makes `git status` dirty without any source edit;
`git checkout` can put the file back under a compiler mid-build. Confidence CONFIRMED.
Direction: generate into `${CMAKE_CURRENT_BINARY_DIR}` and include from there.

### B-06 (MEDIUM) The zero-warning bar is not enforced
`ui/CMakeLists.txt:60-64` sets `/W4 /permissive- /utf-8` with no `/WX`; `tests/CMakeLists.txt` uses `/W4`
on 72 targets with no `/WX`; only `akseq_core` promotes one warning (`/we4062`, `core/CMakeLists.txt:113`).
`tools/package_dist.ps1:142` greps the build log for `ui\...: warning` and fails — but only when packaging,
and the regex depends on MSVC's relative-path output. Impact: `AGENTS.md` section 7's "zero warnings in
`ui/`" is a human promise, not a build rule. Confidence CONFIRMED. Direction: `/WX` on `ui/`, or a dedicated
warning-count gate.

### B-07 (MEDIUM) No install or packaging rules
`CMakeLists.txt` has no `install()`; `cmake --install` does nothing. Distribution depends entirely on
`tools/package_dist.ps1` (630 lines, hardcoded Qt kit search). Confidence CONFIRMED.
Direction: `install(TARGETS ...)` plus `CPack` would make the package reproducible and the script thin.

### B-08 (MEDIUM) Tracked generated headers that CMake never rebuilds
Tracked, with sizes:

| Header | Bytes |
|---|---|
| `ff5_rom_songs_generated.h` | 1,852,893 |
| `ff6_slot_map_generated.h` | 72,872 |
| `loc_catalog_generated.h` | 67,471 |
| `ff5_slot_map_generated.h` | 13,443 |
| `ff6_rom_songs_generated.h` | 10,306 |
| `ff6_sample_library_generated.h` | 7,211 |
| `ff5_sample_library_generated.h` | 6,312 |
| `ff6_tuning_generated.h` | 3,254 |
| `ff5_rom_verified_generated.h` | 1,689 |

Only `loc_catalog_generated.h` has a CMake rule. The other eight are produced by `tools/make_*.py` with
absolute paths (for example `tools/make_ff5_rom_songs.py:24-25`:
`D = r'C:\AI_Work\Akao_Sequencer\FF5SNES'`, `OUT = r'C:\AI_Work\...\ff5_rom_songs_generated.h'`) and are
then committed. Commit is defensible under D9 (the ROM is not committed and the table is a fact), but nothing
detects staleness, which is the trap `core/CMakeLists.txt:70-76` explicitly warns about for the locale table.
Confidence CONFIRMED. Direction: a gate that regenerates into the build dir and diffs, or a provenance hash
recorded beside each header.

### B-09 (MEDIUM) Tests are always built
`enable_testing()` is called at `CMakeLists.txt:41`, but `include(CTest)`/`BUILD_TESTING` is never used and
`add_subdirectory(tests)` at `CMakeLists.txt:233` is unconditional: 81 test executables, including four FF6
corpus sweeps and the Qt-linking MCP gate, are compiled for every packaging build. Confidence CONFIRMED.
Direction: `include(CTest)` and guard `add_subdirectory(tests)` with `BUILD_TESTING`.

### B-10 (LOW) Duplicate link line
`tests/CMakeLists.txt:43` and `:49` both call `target_link_libraries(edit_undo PRIVATE akseq_core)`; the
second sits under the `song_layout` comment block. Harmless, but it is the kind of copy-paste that hides a
missing target. Confidence CONFIRMED.

### B-11 (LOW) Private include-path export
About 15 test targets add `${CMAKE_SOURCE_DIR}/core/src/chip` to reach `test_harness.h` and private headers
(`tests/CMakeLists.txt:162,188,199,258,283,294,...`). Any test can now include chip internals. Confidence
CONFIRMED. Direction: an INTERFACE `akseq_chip_test_support` target exposing exactly the harness.

### B-12 (LOW) Non-Windows loses the product and the gate
`CMakeLists.txt:225` adds `ui/` only `if(WIN32 AND NOT AKSEQ_NO_CHIP)`, while `tests/CMakeLists.txt:471`
builds `gate_mcp_transport` whenever Qt is found. On a non-Windows CI with Qt, the gate compiles but the
application it claims to drive is not part of the build. Confidence CONFIRMED.
Direction: one predicate for both.

### B-13 (LOW) CMake minimum vs Qt policy range
`cmake_minimum_required(VERSION 3.20)`; the installed Qt 6.12 `Qt6Config.cmake` declares
`cmake_minimum_required(VERSION 3.16...3.21)`. 3.20 satisfies it today; a newer Qt will move the ceiling and
emit a compatibility warning. The project pins no policy range. Confidence SUSPECTED. Direction: `3.20...3.31`.

---

## 4. Tooling and scripts

### S-01 (HIGH) The forbidden `.cmd` launcher is stale
`run-cetra.cmd:32`: `set QTBIN=C:\Qt\6.9.3\msvc2022_64\bin`, `:35` hardcodes VS 18 Community. The project
now builds Qt 6.12.0 (`run-cetra.ps1:48`, `package_dist.ps1:51`), and `run-cetra.ps1` explicitly replaced
this file ("WHY THIS IS A .ps1 AND NOT THE .cmd IT REPLACED"). `AGENTS.md` section 7: "Never launch anything
through a `.cmd` file" and "do not add new `.cmd` launchers". The stale file is still tracked and an agent
that follows its name gets either "cannot find Qt" or a binary linked against a kit the rest of the tree no
longer uses. Impact: wrong-binary verification, the project's most expensive known failure mode.
Confidence CONFIRMED. Direction: delete `run-cetra.cmd` (or make it a one-line deprecation that fails).

### S-02 (HIGH) Patch scripts that rewrite sources
73 `scratch/patch_*.py` files. Example `scratch/patch_audit_a5.py:3-4,93`:

```
p = 'tests/nes_volume_audit.cpp'
s = open(p, encoding='utf-8').read()
...
open(p, 'w', encoding='utf-8', newline='').write(s)
```

Every one is a one-shot anchor-and-splice: CWD-relative target, read-modify-write, no backup, no idempotence
check. Re-running one after its change has landed duplicates the insertion or corrupts the anchor. Several
write into `tests/` and `ui/` (the exact class of edit `AGENTS.md` records destroying `io_dialogs.cpp`).
They are under gitignored `scratch/`, so they are invisible to review and to a fresh clone. Impact: an agent
that runs "the patch script that mentions the bug" can silently double a block. Confidence CONFIRMED.
Direction: do not run them; quarantine to a read-only archive, or convert each to a checked-in edit.

### S-03 (HIGH) Stress harness kills every instance
`tools/gui_stress.ps1:134`:

```
Get-Process akseq-qt -ErrorAction SilentlyContinue | Stop-Process -Force
```

The same file's header (`:50`) says it "REFUSE[S] TO RUN ALONGSIDE ANOTHER INSTANCE, do not kill one", and
`AGENTS.md` forbids killing a running `akseq-qt` because a kill is indistinguishable from a crash. The
cleanup path is not PID-scoped. Impact: a stress run started while another session's app is open (a race
between the guard and the cleanup) reports the other session's app as killed, or voids its experiment.
Confidence CONFIRMED. Direction: stop only `$script:launched.Id`, as `smoke_app.ps1` already does.

### S-04 (MEDIUM) Smoke test deletes user state
`tools/smoke_app.ps1:103-104`:

```
Remove-Item (Join-Path $env:APPDATA "Cetra\settings.txt") -Force ...
Remove-Item (Join-Path $env:APPDATA "AkaoSequencer\settings.txt") -Force ...
```

This is outside the repository: it removes the user's window geometry, last song and zoom. A verification run
silently resets the product's remembered state. Confidence CONFIRMED. Direction: back up and restore, or run
the app with a redirected profile directory.

### S-05 (MEDIUM) `package_dist.ps1` calls `Fail` before defining it
`tools/package_dist.ps1:56` calls `Fail 'Qt 6.12.0 kit not found...'`; the function is defined at `:88`.
PowerShell resolves functions at execution time in file order, so on the exact path the message exists for,
the script dies with "The term 'Fail' is not recognized" instead of the diagnostic. Also `:52`
(`Write-Host "DEBUG_QT ..."`) and `:238` (`Write-Host "DEBUG_QT2 qtBin= exists="`) are debug leftovers that
print a path but not its existence. Confidence CONFIRMED. Direction: move the helper block above first use,
delete the debug lines.

### S-06 (MEDIUM) Packaging destroys the previous artifact first
`tools/package_dist.ps1:231`:

```
if (Test-Path -LiteralPath $pkg) { Remove-Item -LiteralPath $pkg -Recurse -Force }
```

The new package is staged in place and verified afterwards (section 8). Any later failure (windeployqt,
missing DLL, screenshot, `--selftest-edit`, the zip entry count) leaves `dist\8Cetra` partially written and
the last known-good package gone. Confidence CONFIRMED. Direction: stage to a temporary directory and rename
on success.

### S-07 (MEDIUM) `verify_both.ps1` contradicts its own doctrine
It drives every step through `cmd /c "\"$vcvars\" && $command"` (`:41`), i.e. a `.bat` in a `cmd` shell,
while `run-cetra.ps1:70` deliberately uses `Microsoft.VisualStudio.DevShell.dll` to avoid exactly that.
`ctest` runs without `--output-on-failure` (`:95`), so a failing test prints only a summary. The GUI smoke
tests `build-ui` (`:147`), not `build-verify-release`. And the final line (`:180`) claims both configurations
built and passed even though the shell was absent from both. Confidence CONFIRMED.
Direction: dot-source `devshell.ps1`, add `--output-on-failure`, smoke the tree just built, and name the
configuration coverage honestly.

### S-08 (MEDIUM) Hardcoded machine paths
`tools/package_dist.ps1:51,69,287,484`, `tools/run-cetra.ps1:48`, `tools/selftests_all.ps1:41`,
`tools/akseq_mcp_probe.ps1:69`, `tools/check_ff5_open.py:40` (`C:\Qt\6.9.3`),
`tools/make_ff5_rom_songs.py:24`, `tools/make_ff5_sample_library.py:58-61,550-551`,
`tools/make_ff6_sample_library.py:51`, `tools/make_ff5_slot_map.py:40`, `tools/measure_ff4_gain_envelopes.py:19,57,244`,
`tools/psf_trace.ps1:111` (`C:\AI_Work\PSF-SPU-Player`), `tools/psf_mcp_client.py:41`. Only some are
guarded by `Test-Path` with a fallback (`package_dist` tries two kit spellings and `$env:QTDIR`); the Python
generators have no fallback at all and cannot run on another checkout. Impact: generators and probes are
machine-local, and three scripts disagree about which Qt kit exists (`win64_msvc2022_64` vs `msvc2022_64` vs
`6.9.3`). Confidence CONFIRMED. Direction: resolve from `$env:QTDIR`/`CMAKE_PREFIX_PATH`/`git rev-parse
--show-toplevel`, and fail with a named environment variable.

### S-09 (MEDIUM) Qt installer writes outside the repository
`tools/install_qt_6120.py` fetches `download.qt.io` package metadata and archives over the network and
extracts them with py7zr into `C:\Qt` (default). No hash verification is visible in the file's archive
handling (sizes are used to report download progress). Impact: an unattended network install mutates a
system-wide location and trusts vendor archives. Confidence CONFIRMED (behaviour), SUSPECTED (absence of a
digest check). Direction: install under the workspace or a user-scoped prefix, and record/verify a digest.

### S-10 (LOW) Repro scripts kill all instances
`tools/repro_death.ps1:88,156,175,178`, `tools/repro_songchurn.ps1:76,92,158,161`. These exist to reproduce
crashes and deliberately end with `Get-Process akseq-qt | Stop-Process -Force`. Running either unattended can
end another session's run. Confidence CONFIRMED. Direction: PID-scope the cleanup.

### S-11 (LOW) MCP probe hardcodes a kit that does not exist here
`tools/akseq_mcp_probe.ps1:69`: `$qtBin = 'C:\Qt\6.12.0\msvc2022_64\bin'`, guarded by `Test-Path` and
silently skipped. This machine has `win64_msvc2022_64`. The build tree now deploys Qt beside the exe, so the
probe still works, but the line is misleading and fails silently. Confidence CONFIRMED.

### S-12 (LOW) Recursive deletes in build helpers
`tools/build_voice.ps1:89` removes `build-voice` entirely with `-Reconfigure`;
`tools/verify_checks.ps1:27` removes a candidate output; `verify_both.ps1:80-83` deletes every test exe and
the app exe in its tree. All are scoped to build directories, so the risk is lost build time rather than
data. Confidence CONFIRMED.

### S-13 (LOW) Two PowerShell scripts have no error policy
`tools/devshell.ps1` and `tools/make-fixture-manifest.ps1` do not set `$ErrorActionPreference` or
`Set-StrictMode`; the other 21 do. `devshell.ps1` is dot-sourced by `run-cetra.ps1` and
`package_dist.ps1`, so its failures propagate as non-terminating errors into a `Stop` caller in some cases
and not others. Confidence CONFIRMED.

### S-14 (LOW) Python probes terminate the app
`tools/akseq_mcp_probe.py:72-76` `terminate()` then `kill()`; `tools/psf_mcp_client.py:135-146` the same.
These launch their own process and clean it up; the risk is a hard kill masking a graceful-shutdown defect.
Confidence CONFIRMED.

Positive note: `tools/mesen_launch.ps1` is the one launcher that does this project's rules correctly — it
runs headless (`--testRunner`), refuses a `Zone.Identifier` stream (`:94-96`), never kills a process it did
not start, and bounds its waits. It is the model the other launchers should follow.

---

## 5. `.gitignore`, tracked artifacts, generated headers

### G-01 (MEDIUM) `test.mid` is tracked and unused
`git ls-files` reports `test.mid` (1,454 bytes) at the repository root. No source, test, tool or CMake file
references it (`test.mid`, `awakening_flute_whatitssupposedtobe.mid` and `fierce_example_repeat.mid` appear
only in two test comments as "the user's reference"). `.gitignore` covers `*.wav`, `*.pkf`, `*.psf` but not
`*.mid`, so the other two sit as untracked dirt while `test.mid` is permanent. Confidence CONFIRMED.
Direction: ignore `*.mid` and untrack `test.mid`, keeping the two reference files as documented local fixtures.

### G-02 (LOW) 35 tracked PNGs
`git ls-files` lists 35 `.png`/`.jpg` under `docs/images/`, `docs/shots/` and `shots/`. `docs/images/` is
legitimate documentation; `shots/` is ad-hoc verification output (`shots/songinfo/before_nosong.png`,
`shots/ff5map/map_after_io_dialogs_trace.png`) that grows without bound. Confidence CONFIRMED.
Direction: decide one policy: keep `docs/images/`, ignore `shots/`.

### G-03 (LOW) Duplicate ignore rules
`.gitignore:130-131` has both `/akseq-settings.txt` and `akseq-settings.txt`; `/scratch/` appears twice
(`:19` and `:124`). Harmless; it signals accumulated edits. Confidence CONFIRMED.

### G-04 (LOW) A tracked file is a build output
`core/include/akseq/loc/loc_catalog_generated.h` is tracked and rewritten by `locgen` during the build
(see B-05). Confidence CONFIRMED.

### G-05 (LOW) Ignore rules both too broad and too narrow
Global `*.bin`, `*.lib`, `*.exe`, `*.obj` (`:24-30`, `:65`) will hide any legitimately checked-in small binary
data file; `*.bin` was added for a 710 MB disc image, so the intent was narrow. Conversely `*.mid` (above),
`*.sf2` (written by `test_midi_sf2` into its CWD) and `*.json` debug dumps have no rule. `.gitattributes`
marks `*.psf`, `*.wav`, `*.spc` binary but not `*.mid`, which a `text=auto eol=lf` checkout could in
principle normalize — MIDI contains NUL bytes so git will normally detect binary. Confidence CONFIRMED
(rules), SUSPECTED (mid normalization). Direction: scope the binary rules to the fixture directories, add
`*.mid binary`.

### G-06 (MEDIUM) `dist/` is an unbounded artifact graveyard
`dist/` is correctly ignored (`:8`) but contains 1.95 GB: 130+ `8Cetra-<sha>-win64.zip` files plus
`8Cetra/`, `dist/shots/` and a `VERIFICATION-REPORT.md`. `tools/package_dist.ps1:615` names each zip by
`$gitShort`, so every packaging run adds a new 14–15 MB file and nothing prunes. `dist/8Cetra/8Cetra.exe`
(02:31) was older than `build-ui/ui/akseq-qt.exe` (02:34) at audit time. Confidence CONFIRMED.
Direction: keep only the newest zip (or write to a dated artifacts directory with a retention count).

---

## 6. Repository hazards for automated agents

### H-01 (HIGH) 303 `.obj` files at the root
`Get-ChildItem -File -Filter *.obj` → 303 files, 111.5 MB, all at the repository root, gitignored but never
removed. Every root-level `ls`/glob/ripgrep pays for them, and `Get-ChildItem -Recurse` at the root walks
them first. They are also host-architecture objects from scratch compiles that nothing references.
Confidence CONFIRMED. Direction: delete them (they are regenerable and ignored) or move scratch objects
under `scratch/`.

### H-02 (HIGH) `scratch/` is 3.08 GB
Largest files: `scratch/lead/ff5_voice_pitch.jsonl` 151 MB, `scratch/ff8/traces/*.jsonl` 69–72 MB each. A
recursive content search over the workspace (`rg` default, an agent's `Select-String -Recurse`) reads
gigabytes of JSONL and multi-minute emulator traces. `dist/` adds another 1.95 GB of zips. Confidence
CONFIRMED. Direction: keep scratch and dist out of search roots; add a note to `AGENTS.md`.

### H-03 (MEDIUM) Four build trees, two Qt versions
| Tree | Size | Build type | Qt in cache |
|---|---|---|---|
| `build-ui` | 264 MB | Release | 6.12.0 `win64_msvc2022_64` |
| `build-mcp` | 132 MB | Release | **6.9.3** |
| `build-release` | 59 MB | Release | **6.9.3** |
| `build-nes` | 158 MB | Release | **6.9.3** |

`package_dist.ps1` defaults to `-BuildDir build-release` (`:26`), resolves Qt 6.12.0, and runs the 6.12.0
`windeployqt` over an exe linked against 6.9.3. A Qt minor-version mismatch in the deployed DLLs is a start
failure or a subtle ABI mismatch. Confidence CONFIRMED.
Direction: delete the three non-canonical trees, or reconfigure them against 6.12.0; make `-BuildDir`
mandatory for packaging.

### H-04 (MEDIUM) Root clutter
At the root: 303 `.obj`, 14 `.wav`, 5 `.pkf`, 3 `.mid`, 4 `.md`, `theme.qss`, `akseq-settings.txt`, plus
three large untracked directories. An agent listing the root sees ~340 entries before it sees source.
Confidence CONFIRMED. Direction: the same cleanup as H-01.

### H-05 (HIGH) CMake references untracked test sources
`tests/CMakeLists.txt:614` (`add_executable(nes_notes nes_notes.cpp)`) and `:723`
(`add_executable(nes_volume_audit nes_volume_audit.cpp)`) point at files that `git ls-files` does not know:
`?? tests/nes_notes.cpp`, `?? tests/nes_volume_audit.cpp`. A clean clone of the current commit cannot
configure or build the test suite, and another agent that copies or reverts the tree gets a hard error that
looks like a CMake defect. Confidence CONFIRMED (in flight; this is the working tree as instructed).
Direction: commit the two sources with the CMake edit, or guard the registration with `if(EXISTS ...)`.

### H-06 (INFO) In-flight working tree
`git status --porcelain` reports 23 entries: modified `akao_snes_v3.*`, `akao_seq.cpp`, `nes_hub.cpp`,
`nes_to_akao.cpp`, `player.cpp`, `tests/CMakeLists.txt`, five FF5 tests, `vibrato_note_delay.cpp`; untracked
`FF8PSF/`, two `.mid`, two docs, `docs/audits/`, `tests/nes_notes.cpp`, `tests/nes_volume_audit.cpp`. This
audit did not touch any of them (the only write is this file). Any conclusion above about buildability is
against this state, not against `HEAD`.

---

## 7. Verification-contract drift (AGENTS.md section 7 vs the build)

| Contract item | What CMake/ctest actually supports | Verdict |
|---|---|---|
| "zero warnings in `ui/`" | `/W4` only, no `/WX`; `package_dist.ps1` greps the log during packaging | Not enforced by the build |
| "every test listed by `ctest -N` passes, and every `gate_` is green" | 81 registered tests, 8 of them `gate_` (not 64/6 as `AGENTS.md:161` records); a SKIP exits 0, so a green run can contain skipped gates | Count stale, skip-as-green not blocked |
| "every `--selftest-*` flag exits 0" | 7 flags exist in `ui/main.cpp:132-202`; 7 cases in `tools/selftests_all.ps1`; none in ctest; `selftest-transport` runs bare and tests nothing (T-06) | Partially supported, one pass is vacuous |
| "`--ui-strings` resolves in both `en` and `ja`" | one locale per invocation; stray `en`/`ja` is warned and ignored with exit 0; only `package_dist.ps1` step 8 check 4 loops both | Not supported as written |
| "one build tree, one `akseq-qt.exe`" | four build trees, three on Qt 6.9.3; 1.95 GB of dist zips | Not true at audit time |
| "`ctest` in Release and Debug" | `verify_both.ps1` exists but its trees have no Qt shell (B-04) | Not actually covered |

Also: the Release-only default (`CMakeLists.txt:9`) is the same configuration in which the documented
out-of-bounds read passed for eight rounds (`tools/verify_both.ps1:1-12`). Nothing in the default configure
or the canonical `build-ui` runs the suite in Debug.

---

## 8. Priority recommendations (one line each, not implemented)

1. Make an absent fixture directory a configure-time failure, and make every gate return 3 rather than 0 on
   a skip (B-01, T-02, T-03).
2. Remove the two ctest tests that cannot fail (`nes_volume_audit`, `gate_signal_audit`) or give them
   assertions (T-04, T-05).
3. Delete `run-cetra.cmd`; quarantine `scratch/patch_*.py`; PID-scope every `Stop-Process` (S-01, S-02,
   S-03).
4. Pass the Qt prefix into `verify_both.ps1` and smoke the tree it just built (B-04, S-07).
5. Add `if(MSVC)` around `/utf-8`, `--debug` for Debug deploys, and `TIMEOUT` on every test (B-02, B-03,
   T-10).
6. Add a `gate_ui` ctest that runs `--selftest-ui --exit-after` and add `--ui-strings` (two locales) to the
   self-test runner (T-15, T-07).
7. Generate `loc_catalog_generated.h` into the build directory, and add a staleness gate for the eight
   committed generated headers (B-05, B-08).
8. Clean the root objects, prune `dist/` to one artifact, and delete the non-`build-ui` trees or reconfigure
   them on 6.12.0 (H-01, G-06, H-03).
9. Commit `tests/nes_notes.cpp` and `tests/nes_volume_audit.cpp` with their CMake registration (H-05).
10. Ignore `*.mid`, untrack `test.mid`, and stop deleting `%APPDATA%` settings in the smoke test (G-01,
    S-04).
