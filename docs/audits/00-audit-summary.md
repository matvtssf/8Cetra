# 00 — Audit summary: content inventory, bugs, and token cost

**Report only. Nothing was deleted, moved, fixed, built, launched, or committed by this audit.** The tree
was read; the six reports under `docs/audits/` are the deliverable. Decisions are for the morning.

*(Post-squash update, 2026-10-17 10:46: the build, ctest suite, selftests, locale strings and a headless
smoke run were executed as a health check — see §7. No source or asset was edited by this audit.)*

- **Date:** 2026-10-17, 02:30–03:00 America/Vancouver.
- **Scope:** the whole working tree — every top-level folder, all 70 docs, all audio/MIDI assets, `core/`,
  `ui/`, `app/`, `tests/`, `tools/`, CMake, build trees and `dist/`.
- **Snapshot caveat:** another session was **actively working in this same tree** during the audit. HEAD
  moved `093c759 → 5a9bcf0` (an NES fix), `build-ui` was rebuilt, a `dist` zip was produced, and 15 tracked
  files are modified. Findings are timestamped against the tree as it stood; one finding in report 04
  (untracked `tests/nes_notes.cpp` / `nes_volume_audit.cpp`) is already stale because that session
  committed them mid-audit.
- **Method:** static reading only. No build, no ctest, no GUI, no emulator, no audio file opened. Token
  figures are `bytes / 4` estimates.

---

## 1. Headline numbers

| Measure | Value |
|---|---:|
| Working-tree size excluding `.git` | **6,588.95 MB** |
| Tracked files / tracked size | **576 / 17.82 MB (0.27%)** |
| Ignored + untracked size | **6,571.13 MB (99.73%)** |
| Git history (pack) | 19.39 MB |
| Root directory entries an `ls` shows | **360** (303 are `.obj`) |
| Docs | **70 top-level `.md` (3.93 MB, ~983 k tokens) + 5 images + 6 audit reports = 4.50 MB, ~1.1 M tokens** |
| Source (`core`+`ui`+`app`+`tests`) | 9.3 MB, **~2.45 M tokens** |
| Orientation set (`AGENTS.md`+`README.md`+`docs/README.md`) | 106 KB, **~27 k tokens** |
| Findings recorded | **~110** across reports 02–04, plus 8 lead cross-checks |

---

## 2. Part 1 — Folder-by-folder: needed vs scratch vs scrap

Full detail and every file: **`01-content-inventory.md`**. Condensed verdicts:

| Folder | Size | Verdict |
|---|---:|---|
| `core/`, `ui/`, `app/`, `tests/`, `tools/`, `locales/` | 12.4 MB | **SOURCE — keep** (`app/` is the retired Win32 shell, opt-in, 10.5 k lines) |
| `docs/` | 4.50 MB | **MIXED:** 49 current references, 4 running logs, 16 historical, 1 duplicate/overlap. Index defects: duplicate numbers (two 21, two 26, two 27), `33` heading says "32", `58` has a corrupted H1 and is unindexed, and three source files cite a nonexistent `docs/16` |
| `FF7PSF/` | 711.3 MB | **FIXTURE-NEEDED — keep** (90 minipsf + psflib + user's 710 MB disc image) |
| `FF8PSF/` | 24.7 MB | **FIXTURE-NEEDED** for the active FF8 round (untracked) |
| `FF4SNES/`, `FF5SNES/`, `FF6SNES/`, `FF123NES/` | 40.1 MB | **MIXED:** ignored ROM/SPC fixtures needed by tests + 12 small tracked JSON/TSV data files + regenerable audition WAVs |
| `shots/` | 1.84 MB | **DOCS-CURRENT** — committed UI evidence linked from docs 34/49/53/59 |
| `PSF/` | 319 B | **SCRAP** (one unreferenced minipsf) |
| `LOOPAUDITION/` | 13.3 MB | **BUILD-OUTPUT/SCRATCH** — 79 generated one-second renders |
| `scratch/` | **3,083.8 MB / 9,421 files** | **SCRATCH**, with named evidence islands (ff8, ff5, ff6, lead, verify, nes) that 41 docs cite |
| `dist/` | **1,950.0 MB** | **BUILD-OUTPUT** — 133 historical zips (1,913.7 MB) + current portable app (34.8 MB) |
| `build-ui/` | 264.0 MB | **BUILD-OUTPUT, current canonical tree** |
| `build-release/`, `build-nes/`, `build-mcp/` | 348.6 MB | **BUILD-OUTPUT, stale** (Oct 9 / Oct 16 / Oct 12) |
| `test/` | 10.5 MB | **SCRAP** — `test/test.cwz`, no reader anywhere |

### The WAV/MIDI hypothesis, tested

> "99% of all wav and midi files may be scrap."

**Directionally right for WAVs, wrong for MIDI, and not quite 99%.**

- **No WAV/MIDI/PKF is consumed at runtime** by CMake, ctest, `core/`, `ui/` or `app/`. Every reference is a
  comment-level provenance citation.
- **1,589 of 1,672 WAVs (95.0%)** are plainly generated: 1,509 in `scratch/`, 79 in `LOOPAUDITION/`, 1 in a
  build tree. Safe to delete/regenerate.
- **69 more WAVs** are regenerable audition output produced by tracked Python tools and indexed by tracked
  manifests (`FF4SNES/audition`, `FF5SNES/audition`). Regenerate or archive — not random dirt.
- **14 root WAVs:** 3 are cited provenance (`kick.wav`, `tifavibrato.wav`, `cello_comparison_vibrato.wav`,
  7.1 MB) and 11 have zero references (4.6 MB, e.g. `barrethorn`, `makobell`, the `FF6_flute_*` and
  `LOOPCHECK_*` renders). Those 11 are true scrap.
- **MIDI: only 1 of 4 is scrap.** `test.mid` is tracked and unreferenced (needs an untracking commit).
  `awakening_flute_whatitssupposedtobe.mid` and `fierce_example_repeat.mid` are **the user's own reference
  files**, cited in shipped headers/tests as the evidence for measured behaviour. Do not delete them.
- **PKF:** 5 files, 0.26 MB, all ignored sidecars; two named in comments, three unreferenced.

**Bottom line: ~95% of WAV bytes are disposable, but three WAVs and two MIDIs are provenance for shipped
constants. The 99% figure is close, not exact.**

### Biggest reclaimable items (no action taken)

| Candidate | Reclaim | Risk |
|---|---:|---|
| 132 old `dist/*.zip` + checksums (keep newest + folder) | **1,898.8 MB** | none |
| `scratch/**` (archive; promote cited probes first) | up to **3,084 MB** | medium — docs cite paths |
| 3 stale build trees | **348.6 MB** | none; also removes wrong-binary hazard |
| 303 root `*.obj` | **111.5 MB** | none |
| `LOOPAUDITION/`, `test/test.cwz`, 11 root scrap WAVs | **28.9 MB** | none |

**Never delete:** `FF7PSF/` (711 MB), `FF8PSF/`, the FF4/5/6/NES fixtures and the 12 small tracked JSON/TSV
files, `shots/`, `theme.qss` (loaded at runtime by `ui/shell.cpp:3143`), and the 49 current-reference docs.

---

## 3. Part 2 — Bug hunt

Full findings: **`02-core-bugs.md`**, **`03-ui-app-bugs.md`**, **`04-tests-tools-build-bugs.md`**,
**`06-lead-crosschecks.md`**. Counts: 20 core, 27 UI/app, 55 tests/tools/build, 8 lead — **1 CRITICAL,
~21 HIGH, ~39 MEDIUM, ~36 LOW/INFO**.

### CRITICAL — verified by re-reading the code

**CORE-01 — emulator writes 3 bytes past the 2 MB RAM vector** (`core/src/emu/machine.cpp:157-188`).
`read16/read32/write16/write32` mask the address to `kRamSize-1` but never check width, so a guest
`sw` at `0x001FFFFF` writes `ram_[0x200000..0x200002]`. Reachable through `psfinfo --emu` with a crafted
PS-X EXE. The only direct memory-corruption path found.

### HIGH — user-visible / process risk (verified or read)

| ID | Where | What |
|---|---|---|
| CORE-02 | `edit/loop_regions.cpp:210` | Dragging a loop region changes the model (`deltaTime`/`duration`) but not the note-family **opcode**, which is what encodes length. Export re-emits the old byte; the drag is model-only. |
| CORE-03 | `edit/song_edit.cpp:951,1303` | `shiftFrom` mutates every offset, *then* rejects `size > 0xFFFF`. The pre-check allows `0xFFFE + 4`, so a refused insert leaves the model shifted and inconsistent. |
| CORE-04 | `edit/song_edit.cpp:951` | `shiftFrom` never shifts `Track::loopPoint`/`loopEnd`, so any insert/delete before a `0xC8` makes playback resolve the loop start one event early. |
| CORE-05 | `play/player.cpp:2897` | In a single render call spanning the loop end, `framesRendered_` is not advanced by `done`; after the wrap `framesRendered_ + done` is still past the loop end, so the API can wrap repeatedly (underflow at minimum). **Nuance:** `renderPcm` is the only whole-song caller and **no product path calls it** (WAV export uses its own chunked renderer); tests call it only with synthetic sequences. Latent but real. |
| CORE-06 | `psf/psf_file.cpp:528` | `flatten()` allocates the image from unvalidated PS-X EXE `textVma` *before* validating sections; a crafted `_lib` chain can make it allocate ~4 GiB and throw through a `Result` API. |
| UI-01 | `mcp/akseq_mcp.cpp:891-900` | Every MCP job is pushed onto `g_queue`; only `stop()` ever pops. The 65th tool call in a session fails forever with "queue is full (64 pending)". |
| UI-02 | `shell.cpp:13576,13641` | Two MCP tools run `waitForFinished(180 s / 300 s)` on the GUI thread while the client deadline is 5–60 s: the app freezes and the client has already timed out. |
| UI-03 | `playback.cpp:970,1006,1025` | `stop/stopAt/holdAtTick` call `player_->render(nullptr,0)` on the UI thread while the device callback is inside `render`. `Player::render` is not thread-safe; the class's own comments call a seek a "request the render thread applies". |
| UI-04 | `playback.cpp:522-579` | `stopAudition()` builds a Player and renders the 8 s slot (~1.5 MB) on the GUI thread while holding the mutex the audio thread try-locks: UI freeze and skipped audio on key release. |
| UI-05 | `shell.cpp:5053,5085` | Undo/redo rebuild the Player without the bank override. A replaced FF4/FF5/FF6/NES bank silently reverts to FF7 after one Ctrl+Z (`applyModelChange` has the guard; these two copies missed it). |
| B-01 | `CMakeLists.txt:57` | Default `AKSEQ_FIXTURE_DIR` is `<src>/testdata`, which **does not exist** and is gitignored. A plain configure compiles that into 8 gate tests, all return 3 (skip), and **ctest reports success having verified nothing**. The user's `FF7PSF/` set (90 songs) is right there but nothing points the default at it. |
| T-02/T-03 | `tests/ff5_slot_map.cpp:112`, `tests/akao_bank_collections.cpp:812` | Tests print `SKIP` / "DID NOT RUN" and then **return 0** (a pass). One has `SKIP_RETURN_CODE 3` configured and ignores it; the other has none. |
| T-04 | `tests/nes_volume_audit.cpp` | Registered ctest that asserts nothing and unconditionally returns 0 — it cannot fail. |
| T-07 | `ui/main.cpp:662-684` | `--ui-strings` checks one language per run; a stray `en`/`ja` only warns, exit 0. Nothing in `selftests_all.ps1` runs both locales, so the AGENTS.md "resolves in both `en` and `ja`" bar is not automated. |
| B-02 | `core/CMakeLists.txt:100` | `target_compile_options(akseq_core PUBLIC /utf-8)` is outside `if(MSVC)`; it breaks a GCC/Clang configure of `core/`. |
| B-03 | `CMakeLists.txt:173` | `windeployqt --release` on every POST_BUILD, including Debug, so a Debug build gets release Qt DLLs. |

### Notable MEDIUMs

- `CORE-07` `measureCoverage` reads branch operands before checking they fit (2-byte heap OOB read; used by
  the shell and `psfinfo`).
- `CORE-08` BRR record scan is O(offsets × blocks) — pathological ROMs can stall.
- `CORE-09` cue/mod trace rings are seqlock-read without a re-check (torn record).
- `CORE-10` `_lib` is joined unchecked: `..\..\file` escapes the PSF's directory.
- `CORE-11` the 1.8 MB generated FF5 table is included from a **public** header, so 5 non-test TUs
  (including `ui/shell.cpp`) parse it — compile time and context cost.
- `UI-07` reverb bypass/solo state desyncs from audio on the first model change after enabling it.
- `UI-08` **12+ user-visible English strings are in neither locale catalog** (`MODIFIED`, `OVER BUDGET`,
  `LOOPING ENABLED`, `NO LOOP DEFINED`, …). Locale keys otherwise match exactly: 608 en = 608 ja, zero
  missing/extra/placeholder mismatches, no emoji.
- `UI-10` ten `#ffffff` literals outside `theme.cpp/h` (one-Theme rule).
- `UI-14` nine dialogs copy-paste a `✕` close button with no tooltip/accessible name.
- `B-04` `tools/verify_both.ps1` builds trees without a Qt prefix (no shell, no MCP gate), then smoke-tests
  `build-ui` and prints "PASS: Release and Debug both".
- `D-01` **verification-contract drift:** 81 ctest tests / 8 `gate_` now, vs AGENTS.md's measured 64 / 6.
  No CI directory exists.
- Dangerous-to-run unattended: the 73 `scratch/patch_*.py` files rewrite sources in place; `tools/smoke_app.ps1`
  deletes the user's `%APPDATA%` settings; `tools/gui_stress.ps1` can `Stop-Process -Force` every running
  `akseq-qt` in its cleanup path (it refuses to *start* beside another instance, so the risk is narrower
  than report 04's wording); `tools/package_dist.ps1` deletes `dist\8Cetra` before verifying the replacement
  and calls `Fail` 32 lines before defining it; `tools/install_qt_6120.py` downloads into `C:\Qt`.

### Corrections I made to the delegated reports after checking

1. **UI-06 (`saveRequested` never connected) is a design choice, not clearly a defect.** `shell.cpp:2520`
   says manifest export is "performed explicitly via File menu, not triggered on field edits", and
   `onExportManifest` writes the pane's model. Worth deciding, but do not treat it as a lost-edit bug.
2. **Report 04's "CMake references untracked tests" is stale** — the concurrent session committed
   `tests/nes_notes.cpp` and `tests/nes_volume_audit.cpp` during the audit (HEAD `5a9bcf0`).
3. **T-05 (`signal_audit.py` always exits 0)** is deliberate and documented in the script itself; the issue
   is that a "gate" that cannot fail is still called a gate.
4. **`gui_stress.ps1` kill-all** is a cleanup path after its own run, guarded by a start-time refusal; lower
   severity than reported.
5. **CORE-05** is a latent API defect (no product caller), not an audible export bug today.

---

## 4. Part 3 — Token/context cost ("why one prompt eats the window")

Full detail: **`05-token-and-context-efficiency.md`**.

- A fresh agent following the documented path reads **`AGENTS.md` (4.5 k) + `README.md` (2.8 k) +
  `docs/README.md` (20 k) ≈ 27 k tokens** before any work. A 32k model is already full.
- **`docs/` is ~1.14 M tokens**: 12 docs carry 58.5% of the bytes. `docs/44` alone is ~103 k tokens — and
  the index says "read this before touching `core/src/codec/snes/`", which is impossible for a 128k model.
- **One tracked generated file is ~452 k tokens** (`ff5_rom_songs_generated.h`, 18,409 lines / 1.8 MB). It
  also pollutes search: a `git grep '0xF0'` during this audit returned **40 of 40 lines from that file** and
  none from the player.
- `ui/shell.cpp` is 13,031 lines (~188 k tokens); `app/main.cpp` is 9,413 lines (~130 k) and is not even
  built by default.
- `docs/README.md` is an "index" whose 66 rows average 831 bytes (longest 2,765 chars) — ~20 k tokens, and it
  duplicates the docs it points at. It also drifts: `58`, `67` and `handoff-gemini` are unlinked; `docs/16`
  is cited from code but does not exist; `33-shell-round-resume.md`'s heading says "32".
- Running logs (11, 17, 22, 53) are 779 KB (~195 k tokens); historical docs 345 KB (~86 k); 41 docs cite
  gitignored `scratch/` paths that a clean clone does not have.
- Root clutter: 360 entries, 303 of them `.obj`; the 6.5 GB worktree vs 19 MB of git history.

**Recommended target (for discussion):** rules-only `AGENTS.md` (~3 KB) + a real one-line-per-doc
`docs/INDEX.md` (~6 KB) + `docs/STATE.md` (~5 KB) + `docs/archive/` for logs/history + `core/generated/`
marked `linguist-generated` and forbidden to read + § tables of contents in 44/49/61–65. Typical task cost
falls from **45–150 k tokens to 20–40 k**.

---

## 5. What I recommend discussing in the morning (no decisions made)

Ordered by "fix first" vs "clean later" — **all of it is deliberately unactioned**:

1. **Verification honesty (highest process risk):** point the default fixture dir at `FF7PSF` (or fail
   configure when it is absent), make every skip return 3, and give the three non-failing tests assertions.
   Today a green ctest can mean "everything skipped".
2. **Editing correctness:** CORE-02/03/04 — loop-region drags and length-changing inserts can disagree with
   the bytes or leave the model shifted; CORE-04 makes edited songs resolve the wrong loop start.
3. **Recovered-bank regression:** UI-05 (undo reverts a replaced SNES/NES bank to FF7).
4. **Thread-safety:** UI-03/UI-04/UI-01 — UI-thread render calls, audition freeze, MCP 64-call limit.
5. **Emulator bounds:** CORE-01 (critical but only on the `--emu` path).
6. **Robustness:** CORE-06 (crafted PSF → 4 GiB alloc), CORE-07 (2-byte OOB read), `_lib` traversal.
7. **Repo/context cleanup:** archive old `dist` zips, one build tree, root `.obj`, docs index/state split,
   generated-header separation. These recover ~2.3 GB immediately (plus ~3 GB if `scratch` is archived) and
   most of the token cost.
8. **Product polish:** missing locale strings, colour literals outside the Theme, close-button a11y.
9. **Tooling safety:** quarantine the 73 `patch_*.py`, fix `package_dist.ps1`'s fail-before-definition and
   delete-before-verify order, remove or regenerate `run-cetra.cmd` (pinned Qt 6.9.3 vs 6.12.0).

---

## 6. Report map and verification status

| File | Contents |
|---|---|
| `01-content-inventory.md` | Every folder, all 70 docs classified, every WAV/MIDI/PKF verdict, FF fixtures, dist/build trees, ranked cleanup, exceptions |
| `02-core-bugs.md` | 20 findings: emulator OOB, edit-model/byte divergence, loop wrap, PSF flatten, parsers, trace rings, optimizations |
| `03-ui-app-bugs.md` | 27 findings: MCP queue/freeze, render races, bank revert, locale gaps, theme literals, optimizations |
| `04-tests-tools-build-bugs.md` | 55 findings: silent skips, tests that cannot fail, CMake portability/deploy, dangerous scripts, repo hazards |
| `05-token-and-context-efficiency.md` | Measured token costs, root causes, proposed layout and budget table |
| `06-lead-crosschecks.md` | My independent verification: 8 defects/notes, what I found sound, concurrent-session hazard, the grep-pollution observation |

**Confidence:** the CRITICAL, all HIGH items I list above, and the counts were re-read against the source by
me. Items marked SUSPECTED in 03 (UI-03/13/25 symptoms) and UNVERIFIED in 01 (e.g. `x.wav` duplicate) are
labelled in their reports. Findings that did not survive re-reading were dropped by each auditor and recorded
in the reports (02 §"dropped after verification" is the largest such list).

**Not verified by execution at snapshot time:** no build, ctest, GUI, MCP call or emulator run was performed
while the tree was being written by other sessions. That was the one gap in the 02:30 audit and it was
deliberate. It was closed at 10:46, after all four sessions finished — see §7.

---

## 7. Post-squash verification (2026-10-17 10:36–10:46) — "did the bug squashing break the app?"

The four concurrent sessions finished. This is the health check the user asked for, not a re-audit of every
finding in §3; the old findings remain as recorded in reports 02–06 until the next refresh.

**What changed since the snapshot:** `18` commits landed (`093c759 → a085585`), touching FF3 volume/engine
and loop work, FF5 song defects, FF8 import/bank/loop/channel work, NES vibrato and FF1 rests, the Mapping
Modal and Song List sidebar, plus one build fix commit. The tracked working tree is **clean** (no modified
tracked files).

**Verification evidence (all against `build-ui`, Release/Ninja, `AKSEQ_FIXTURE_DIR=FF7PSF`):**

| Check | Result |
|---|---|
| Build | `build-ui` relinked **10:39:23**; compile clean. The only compiler warning in the whole build is `C4456` in `tests/nes_ff3_diag.cpp:212` — test-only, **none in `ui/`, `core/` or `app/`** |
| Build attempt while the app was open | First attempt failed `LNK1104: cannot open ui\akseq-qt.exe` because an `akseq-qt.exe` was running. Not a code defect: the link was retried after the user closed the app and succeeded |
| ctest | **89/89 passed, 0 failed, 0 skipped**, 93.79 s. All **8 `gate_` tests pass**, including `gate_g1_psf_container`, `gate_m2_akao_decode`, `gate_m2_golden_digest`, `gate_g2_akao_roundtrip`, `gate_decoder_coverage`, `gate_psf_robustness`, `gate_signal_audit`, `gate_mcp_transport` |
| `tools/selftests_all.ps1` | **7/7 exit 0**: dividers, ui, transport, edit, snes-modal, reverb-bank, nes-import. Caveat: `selftest-transport` still reports "no song loaded, nothing to test" — it exits 0 without exercising the transport (the known T-06 weakness in report 04) |
| `--ui-strings` | `en` and `ja` both exit 0, **67 resolved lines each, 0 `UNRESOLVED`/`FAIL`**, and the two reports differ (Japanese is real, not a second English run) |
| Screenshot smoke | `--screenshot ... --exit-after 6000` on `101 The Prelude.minipsf` exits 0 and writes a 2560×1600 PNG; the notation self-diagnostic reports `CONSISTENT` note ordering and `ALIGNED` rows |
| Stray processes | `akseq-qt` count = 0 after verification |

Notes for the record: the GUI is a Windows-subsystem binary, so `& akseq-qt.exe --ui-strings` from PowerShell
returns before the output exists; capture it with `Start-Process -Wait -RedirectStandardOutput` (that is how
the two 67-line reports above were obtained). `QT_QPA_PLATFORM=offscreen` must **not** be set on this machine:
the Qt 6.12 kit here has no `qoffscreen.dll`, and forcing it fast-fails the app with `0xC0000409` — exactly
the trap `tools/selftests_all.ps1` documents.

**Verdict:** the merged tree builds, all 89 tests (including every gate) pass with no skips, every selftest
exits 0, both locales resolve, and the app starts, loads a song, draws its notation and screenshots itself.
Nothing found here needs a fix before the commit and push.
