# A — Main repo internals: build trees, dist, scratch, root, fixtures

**Read-only audit fragment.** Nothing was deleted, moved, renamed, built, run, launched, or committed to make this
report. No executable was started, no git write command was issued. Companion fragment to the Lead's
workspace-wide summary; `.git` object analysis is the Lead's scope, but `.git` is counted here so the repo total
is complete.

- **Repo:** `C:\AI_Work\Akao_Sequencer`. **Date:** 2026-10-19, measurements 18:15–18:30 America/Vancouver.
- **Snapshot:** HEAD `616d44c` (2026-10-19 18:16:46 -0700, 1,157 commits); main worktree has 37 dirty/untracked
  entries and several sessions were writing *during* the audit: `build-ui` relinked 18:12, `build-ps1`/`build-tbl`/
  `build-brr` were configured 17:59–18:04, `tests/`, `ui/`, `core/`, `tools/` and `docs/` have 18:04–18:19 mtimes,
  `scratch/lfo` was still being written at 18:16 and `scratch` changed 26,629 → 26,637 files between two scans.
  Totals drifted 59,484 → ~59,500 files and 13,966.59 → 13,967.19 MB. Counts here are the 18:15–18:20 snapshot,
  accurate to about ±0.05%.
- **Units:** MB = 1,048,576 bytes (MiB); GB = 1,024 MB. Prior-audit figures are from
  `docs/audits/00-audit-summary.md` and `docs/audits/01-content-inventory.md` (2026-10-17); cleanup facts from
  `docs/audits/07-fix-status.md`.
- **Method:** metadata scans (`Get-ChildItem -Recurse -File | Measure-Object Length -Sum`), read-only
  `git ls-files` / `git status` / `git check-ignore` / `git worktree list` / `git log`, `Select-String` only inside
  `docs/` and small CMake files. No content search under `scratch/`, `dist/`, `build*/`, `.git/` or `node_modules/`
  (AGENTS.md 6a). No build, ctest, GUI or emulator run.

---

## 1. Headline numbers and the two-day delta

| Measure | 2026-10-17 (prior audit) | 2026-10-19 (this audit) | Delta |
|---|---:|---:|---:|
| Working tree excluding `.git` | 6,588.95 MB | **13,862.29 MB** (13.54 GiB) | **+7,273.34 MB (+110.4%)** |
| Working-tree files excluding `.git` | 14,235 | **~53,020** | **+38,785 (+272%)** |
| `.git` directory / files | 65.4 MB | **104.33 MB / 6,484** | +38.93 MB (11 linked worktrees) |
| Total incl. `.git` | 6,654.35 MB (implied) | **13,966.59 MB** (13.64 GiB) / 59,484 files | +7,312.24 MB |
| Tracked files / size | 576 / 17.82 MB | **713 / 22.73 MB** | +137 files / +4.91 MB |
| Tracked share of working tree | 0.27% | **0.16%** | — |
| Top-level directories | 24 (incl. `.git`) | **39** (36 non-empty + 3 empty) | +15 |
| Root loose files | 336 (303 `.obj`) | **32** (13 `.obj`) | −304 files |
| CMake build trees | 4 | **27** (22 substantive) | +23 |
| Build trees: files / size | 2,836 / 612.67 MB | **24,299 / 4,241.32 MB** (top level only) | +21,463 / +3,628.65 MB |
| All build output incl. scratch worktrees | not measured | **5,928.36 MB (42.5% of the tree)** | — |
| `scratch/` | 9,421 files / 3,083.78 MB | **26,637 files / 8,706.64 MB** | +17,216 / **+5,622.86 MB** |
| `dist/` | 306 files / 1,950.04 MB (133 zips) | **43 files / 53.59 MB (1 zip)** | −263 / −1,896.45 MB |
| `shots/` | 30 tracked files / 1.84 MB | **442 untracked+ignored files / 32.63 MB** | +412 files / +30.79 MB |
| `docs/` | 81 files / 4.50 MB | **124 files / 6.94 MB** | +43 / +2.44 MB |

The short version: the 2026-10-17 cleanup **did** land — `dist` is down 1.90 GB, root clutter is down 0.12 GB,
`LOOPAUDITION/`, `test/test.cwz` and `PSF/` are gone, and old build trees were removed (07-fix-status reports
~5.6 GB reclaimed). Two days of new work then added **~13.0 GB**, of which `scratch/` alone is +5.62 GB and the
build-tree fleet is +3.63 GB net. That is the whole net +7.27 GB.

---

## 2. Every top-level child of the repo

39 directories + 32 root loose files = 71 top-level entries. `Tracked` is `git ls-files` count. `Last write` is
the newest file mtime under that path. `.git` is included in the size column but excluded from "working tree"
figures elsewhere.

| Entry | Files | Size (MB) | Last write | Tracked | Class |
|---|---:|---:|---|---:|---|
| `scratch/` | 26,637 | 8,706.64 | 2026-10-19 18:19 | 0 | SCRATCH (+ evidence islands) |
| `FF7PSF/` | 98 | 711.36 | 2026-10-18 22:04 | 2 | FIXTURE-NEEDED (must keep) |
| `build-asan/` | 951 | 519.28 | 2026-10-19 01:55 | 0 | BUILD-OUTPUT (ASan diagnostic) |
| `build-ui/` | 2,196 | 389.01 | 2026-10-19 18:19 | 0 | BUILD-OUTPUT (**canonical**) |
| `build-lead/` | 2,166 | 360.68 | 2026-10-19 08:33 | 0 | BUILD-OUTPUT (complete Release, superseded) |
| `build-t7/` | 1,846 | 339.85 | 2026-10-18 21:22 | 0 | BUILD-OUTPUT (one-off test tree) |
| `build-t6/` | 1,811 | 338.24 | 2026-10-18 21:22 | 0 | BUILD-OUTPUT (one-off) |
| `build-t5/` | 1,812 | 337.34 | 2026-10-18 21:22 | 0 | BUILD-OUTPUT (one-off) |
| `build-t8/` | 1,791 | 332.41 | 2026-10-18 20:50 | 0 | BUILD-OUTPUT (one-off) |
| `build-t4/` | 1,797 | 329.29 | 2026-10-18 21:22 | 0 | BUILD-OUTPUT (one-off) |
| `build-ps1/` | 1,557 | 222.16 | 2026-10-19 18:14 | 0 | BUILD-OUTPUT (in progress by a live session) |
| `build-t3/` | 1,475 | 192.36 | 2026-10-18 21:22 | 0 | BUILD-OUTPUT (one-off, tests only) |
| `build-t2/` | 1,455 | 186.30 | 2026-10-18 21:22 | 0 | BUILD-OUTPUT (one-off, tests only) |
| `build-t1/` | 1,442 | 186.11 | 2026-10-18 21:20 | 0 | BUILD-OUTPUT (one-off, tests only) |
| `build-alloc/` | 1,630 | 176.66 | 2026-10-18 14:06 | 0 | BUILD-OUTPUT (one-off, tests only) |
| `build-enc/` | 840 | 124.06 | 2026-10-19 08:32 | 0 | BUILD-OUTPUT (one-off, tests only) |
| `build-tbl/` | 781 | 107.13 | 2026-10-19 18:06 | 0 | BUILD-OUTPUT (in progress by a live session) |
| `build-brr/` | 749 | 100.44 | 2026-10-19 18:05 | 0 | BUILD-OUTPUT (in progress by a live session) |
| `.git/` | 6,484 | 104.33 | 2026-10-19 18:19 | — | VCS (Lead's scope) |
| `dist/` | 43 | 53.59 | 2026-10-19 08:37 | 0 | BUILD-OUTPUT (current package) |
| `shots/` | 442 | 32.63 | 2026-10-19 08:14 | 0 | SCRATCH-EVIDENCE (untracked by design) |
| `FF8PSF/` | 171 | 25.27 | 2026-10-18 15:27 | 0 | FIXTURE-NEEDED (FF8 round) |
| `FF9PSF/` | 108 | 24.52 | 2026-10-17 14:56 | 0 | FIXTURE-NEEDED (FF9 round, new) |
| `FF6SNES/` | 95 | 16.20 | 2026-10-18 23:09 | 1 | FIXTURE-NEEDED (fixtures pruned, see §7) |
| `FF4SNES/` | 118 | 10.93 | 2026-10-19 01:07 | 6 | FIXTURE-NEEDED + tracked data |
| `FF5SNES/` | 77 | 7.32 | 2026-10-18 20:24 | 6 | FIXTURE-NEEDED + tracked data (audition WAVs gone) |
| `docs/` | 124 | 6.94 | 2026-10-19 18:15 | 123 | DOCS-CURRENT (+ `archive/`, `audits/`, `images/`) |
| `core/` | 188 | 6.66 | 2026-10-19 18:04 | 183 | SOURCE |
| `tools/` | 302 | 4.62 | 2026-10-19 18:04 | 169 | SOURCE (incl. `tools/ff5/` diagnostics) |
| `tests/` | 122 | 3.27 | 2026-10-19 18:18 | 119 | SOURCE |
| `FF123NES/` | 12 | 3.17 | 2026-10-17 13:40 | 0 | FIXTURE-NEEDED (NES ROM/NSF) |
| `ui/` | 74 | 2.74 | 2026-10-19 18:18 | 74 | SOURCE |
| `legacy/` | 3 | 0.50 | 2026-10-17 13:28 | 3 | SOURCE (retired Win32 shell) |
| `FFAPSX/` | 57 | 0.43 | 2026-10-18 09:22 | 0 | UNREFERENCED FIXTURE (see §7) |
| `locales/` | 2 | 0.26 | 2026-10-19 07:47 | 2 | SOURCE (data) |
| `app/` | 13 | 0.21 | 2026-10-17 13:28 | 13 | SOURCE (live audio backend) |
| `FFOPSX/` | 0 | 0.00 | 2026-10-18 09:19 | 0 | EMPTY leftover dir |
| `PSF/` | 0 | 0.00 | 2026-10-17 13:45 | 0 | EMPTY leftover dir (contents deleted 10-17) |
| `test/` | 0 | 0.00 | 2026-10-17 13:45 | 0 | EMPTY leftover dir (contents deleted 10-17) |
| root loose files | 32 | 4.28 | 2026-10-19 18:12 | 12 | MIXED (see §6) |
| **Working tree excl. `.git`** | **~53,020** | **13,862.29** | | **713** | |

Two classifications are deliberately different from the prior audit: `shots/` was 30 **tracked** files in the
10-17 audit; commit `33e4610` (G-02) untracked all 30 and added `/shots/` to `.gitignore` (files kept on disk),
so today it is 442 **untracked** files. `legacy/` did not exist on 10-17; the 9,413-line Win32 shell was moved
out of `app/` to `legacy/win32-shell/` by commit `886dc3c` (UI-26).

---

## 3. Build trees — the 4.24 GB fleet at the root, plus 1.69 GB hidden inside scratch

There are **27 directories with a `CMakeCache.txt`** under the repo: 16 top-level `build-*` trees, 7 build dirs
inside linked worktrees under `scratch/` (see §5.5), 3 tiny `scratch/qtprobe/b*` trees (1.24 MB) and
`build-ui/_deps/zlib-subbuild` (0.06 MB). Excluding the four micro trees, **22 substantive build trees hold
5,928.36 MB = 42.5% of the whole working tree.**

### 3.1 The 16 top-level `build-*` trees (4,241.32 MB, 24,299 files)

`Cache` = configure timestamp (`CMakeCache.txt` mtime). Exe dates are local mtime.

| Tree | Files | MB | Cache | `akseq-qt.exe` | `psfinfo.exe` | Status |
|---|---:|---:|---|---|---|---|
| `build-ui` | 2,196 | 389.01 | 10-16 08:44 | **10-19 18:12** | 10-19 18:11 | **CANONICAL** (packaged tree) |
| `build-lead` | 2,166 | 360.68 | 10-18 13:53 | 10-19 08:33 | 10-19 07:49 | Complete Release tree, superseded by `build-ui` 10 h later |
| `build-t7` | 1,846 | 339.85 | 10-18 20:36 | 10-18 21:22 | 10-18 21:15 | One-off test tree |
| `build-t6` | 1,811 | 338.24 | 10-18 20:32 | 10-18 21:11 | 10-18 21:18 | One-off test tree |
| `build-t5` | 1,812 | 337.34 | 10-18 19:04 | 10-18 21:22 | 10-18 20:44 | One-off test tree |
| `build-t8` | 1,791 | 332.41 | 10-18 20:37 | 10-18 20:48 | 10-18 20:48 | One-off test tree |
| `build-t4` | 1,797 | 329.29 | 10-18 19:02 | 10-18 19:27 | 10-18 19:24 | One-off test tree |
| `build-ps1` | 1,557 | 222.16 | **10-19 18:01** | absent | 10-19 18:13 | **Live session** (started 17:59; UI target not built yet) |
| `build-t3` | 1,475 | 192.36 | 10-18 19:08 | absent | 10-18 21:21 | One-off, tests only |
| `build-t2` | 1,455 | 186.30 | 10-18 19:07 | absent | 10-18 19:32 | One-off, tests only |
| `build-t1` | 1,442 | 186.11 | 10-18 18:56 | absent | 10-18 19:38 | One-off, tests only |
| `build-alloc` | 1,630 | 176.66 | 10-18 13:46 | absent | absent | One-off, tests only (103 test exes) |
| `build-enc` | 840 | 124.06 | 10-18 13:47 | absent | absent | One-off, tests only (21 exes) |
| `build-tbl` | 781 | 107.13 | **10-19 18:04** | absent | absent | **Live session** (partial build, 10 exes) |
| `build-brr` | 749 | 100.44 | **10-19 17:59** | absent | absent | **Live session** (partial build, 5 exes) |
| `build-asan` | 951 | 519.28 | 10-18 22:25 | 10-19 01:55 | absent | ASan/RelWithDebInfo diagnostic tree |
| **Total** | **24,299** | **4,241.32** | | 8 trees | 12 trees | 16 trees |

**All 16 caches are the same configuration.** Every tree contains
`CMAKE_GENERATOR=Ninja`, `CMAKE_CXX_COMPILER` = MSVC 14.51.36231,
`AKSEQ_FIXTURE_DIR=C:/AI_Work/Akao_Sequencer/FF7PSF`, `AKSEQ_BUILD_WIN32_SHELL=OFF`, `AKSEQ_NO_AUDIO=OFF`,
`AKSEQ_NO_CHIP=OFF`, `BUILD_TESTING=ON`. The only difference is `build-asan`, which is `RelWithDebInfo` (ASan
diagnostic) instead of `Release`. **The tree names are session/probe labels, not different products** — no
per-purpose CMake flag distinguishes `build-alloc`, `build-enc`, `build-brr`, `build-tbl`, `build-ps1`, `build-lead`
or `build-t1`..`build-t8`.

Hazards worth stating plainly:

- **8 of 16 trees contain a runnable, *different* `akseq-qt.exe`** (`build-ui`, `build-lead`, `build-asan`,
  `build-t4`..`build-t8`) and **12 contain a runnable `psfinfo.exe`**. This is exactly the wrong-binary trap
  AGENTS.md §5 describes; `build-lead`'s exe is 10 h older than `build-ui`'s, and `build-t4`..`build-t8`'s are a
  day older.
- **5 of 16 were written in the last 20 minutes** (`build-ui` 18:12–18:19, `build-ps1` 18:13, `build-tbl` 18:06,
  `build-brr` 18:05) by sessions that are still active. They must not be deleted mid-build.
- `build-ui` grew from 264.0 MB (819 files) on 10-17 to 389.0 MB (2,196 files) today because the test set grew
  (89 → ~92 tests plus tool targets) and every test executable now lives there.

### 3.2 Hidden build dirs

| Location | MB |
|---|---:|
| `scratch/verify-head/build` | 306.77 |
| `scratch/verify-r11/build` | 365.34 |
| `scratch/verify-r10/build` | 170.12 |
| `scratch/verify-wt/build` | 157.65 |
| `scratch/verify-final/build` | 75.53 |
| `scratch/crash/asan-src/build` | 459.98 |
| `scratch/crash/asan-src/build-rel` | 151.65 |
| subtotal | **1,687.04** |
| `scratch/qtprobe/b`, `b2`, `b3` | 1.24 |
| `build-ui/_deps/zlib-subbuild` | 0.06 |
| **All build output in the repo** | **5,928.36** |

Recommendation: keep exactly one top-level tree (`build-ui`), delete the other 15 **after the live sessions
finish** (3,852.36 MB reclaimed, low risk — all rebuildable, and removing them removes the wrong-binary hazard).
Delete the worktree build output with the worktrees (§5.5), not separately.

---

## 4. `dist/` — the zip graveyard is gone; only the current package remains

`dist/` is **43 files / 53.59 MB**.

| Part | Files | Size (MB) | Date | Note |
|---|---:|---:|---|---|
| `dist/8Cetra-3a9262d-win64.zip` | 1 | 15.61 | 2026-10-19 08:37 | the only zip |
| `8Cetra-3a9262d-win64.zip.sha256` | 1 | 0.00 | 2026-10-19 08:37 | checksum |
| `dist/8Cetra/` (portable app) | 25 | 36.39 | 2026-10-19 08:37 | `8Cetra.exe` 5.32 MB (08:34), Qt/MSVC DLLs, plugins, `README-FIRST.txt` |
| `dist/shots/` | 15 | 1.58 | 2026-10-09 01:01 | old verification screenshots |
| `dist/VERIFICATION-REPORT.md` | 1 | 0.02 | 2026-10-09 03:23 | verification of an older zip (`518f428`) |

The 133-zip graveyard from 10-17 (1,913.67 MB) was rotated twice (07-fix-status H-01/G-06 and the later
`package_dist.ps1` rewrite), and `package_dist.ps1` now **prunes every older zip and its checksum after a new
package verifies**. Keep-newest-N is therefore **already enforced at N=1**; no manual pruning is needed. The only
optional reclaim here is `dist/shots/` + the old `VERIFICATION-REPORT.md` = **1.60 MB**, risk none.

---

## 5. `scratch/` — 8.71 GB, 26.6 k files, 116 areas, and 6 live git worktrees

`scratch/` is **26,637 files / 8,706.64 MB**, up from 9,421 files / 3,083.78 MB on 10-17
(**+17,216 files, +5,622.86 MB in two days**). It is `/scratch/`-ignored (`.gitignore:13`), 0 tracked files.
1,090 of the files (125.49 MB) are loose at the `scratch/` root; the rest sit in 116 first-level directories
(2 of them empty).

### 5.1 First-level areas, top 20 by size

`Doc cites` = occurrences of that area in current `docs/*.md` (see §5.6; 0 means no current doc names it).

| Area | Files | MB | Last write | Doc cites | What it is |
|---|---:|---:|---|---:|---|
| `ff8/` | 968 | 1,360.62 | 2026-10-18 09:32 | 114 | FF8 bank/driver/seq/trace evidence (grew +464.62 MB) |
| `lfo/` | 436 | 1,323.70 | **2026-10-19 18:16** | 14 | LFO measurement traces, logs, sweeps; **live session** |
| `verify-head/` | 2,837 | 1,075.29 | 2026-10-18 14:28 | 0 | **linked git worktree** (HEAD `bc51994`) |
| `crash/` | 2,688 | 677.93 | 2026-10-18 14:35 | 0 | crash/ASan round: `asan-src/` worktree + repro PSFs/logs |
| `ff5/` | 1,799 | 599.72 | 2026-10-15 09:43 | 59 | FF5 A/B, trace, tempo, oracle evidence |
| `ff6/` | 1,911 | 433.67 | 2026-10-18 21:20 | 91 | FF6 evidence |
| `verify-r11/` | 2,896 | 423.62 | 2026-10-19 08:39 | 0 | **linked git worktree** (HEAD `89ca113`) |
| `lead/` | 1,202 | 381.96 | 2026-10-18 02:54 | 35 | lead-session traces (`ff5_voice_pitch.jsonl`, 150.6 MB) |
| `verify/` | 289 | 370.27 | 2026-10-18 14:31 | 10 | old verification data (`psf-cache/` is 328.44 MB) |
| `ff9alloc/` | 143 | 251.71 | 2026-10-18 13:11 | 8 | FF9 allocator probes |
| `nes/` | 1,359 | 198.09 | 2026-10-17 01:59 | 22 | NES evidence |
| `verify-r10/` | 1,622 | 191.94 | 2026-10-19 01:31 | 0 | **linked git worktree** (HEAD `852732c`) |
| `verify-wt/` | 1,507 | 175.31 | 2026-10-18 13:51 | 0 | **linked git worktree** (HEAD `44f5564`) |
| `ff7export/` | 275 | 142.99 | 2026-10-18 14:09 | 2 | FF7 export probes |
| `lead-verify/` | 108 | 99.69 | 2026-10-18 15:06 | 0 | lead verification |
| `ff9audit/` | 61 | 95.70 | 2026-10-18 13:10 | 8 | FF9 audit evidence |
| `verify-final/` | 1,308 | 93.44 | 2026-10-18 14:43 | 0 | **linked git worktree** (HEAD `91ff0fe`) |
| `bake/` | 100 | 91.17 | 2026-10-18 13:59 | 0 | target-bake probe output |
| `ff9/` | 816 | 77.60 | 2026-10-18 14:09 | 14 | FF9 evidence (`ff9_joshw.7z`, 60.9 MB) |
| `mcp/` | 1,074 | 72.84 | 2026-10-19 18:12 | 2 | MCP transcripts, head-check probes; live |
| (scratch root files) | 1,090 | 125.49 | 2026-10-19 18:13 | — | `sb_track4.wav` 50.5 MB, `.exe` probes, `.jsonl` traces |
| `lead-round2/`, `lead-landing/`, `lead-ff9audit/`, `lead-ff9/` | 155 | 180.30 | 10-18 | — | lead-session follow-ups |
| `ff9drums/` | 52 | 38.85 | 2026-10-18 10:11 | 11 | FF9 drum evidence |
| `ff3fix/`, `vibfix/`, `_cleanup_quarantine/` | 93 | 74.80 | 10-17 | — | FF3 fix, vibrato fix, 10-17 root-clutter quarantine |
| `conv/` | 747 | 11.08 | 2026-10-19 08:43 | 0 | conversion probes |
| `workspace-audit-2026-10-19/` | 2 | 50.34 | 2026-10-19 18:16 | — | this audit's artifacts (`file-inventory.csv` + this fragment) |
| all other 87 entries | — | **127.39** | — | — | qtprobe, cmp*, ui_map_*, psftest*, round*, etc. |
| **Total** | **26,637** | **8,706.64** | | | |

### 5.2 File-type census (top 17 by size)

| Ext | Files | MB | Ext | Files | MB |
|---|---:|---:|---|---:|---:|
| `.jsonl` | 477 | 3,116.39 | `.txt` | 2,226 | 230.49 |
| `.bin` | 142 | 872.78 | `.pdb` | 13 | 115.90 |
| `.obj` | 1,235 | 678.25 | `.minipsf` | 330 | 64.32 |
| `.log` | 627 | 569.08 | `.cpp` | 2,337 | 64.01 |
| `.json` | 1,798 | 504.71 | `.7z` | 1 | 60.93 |
| `.wav` | 1,874 | 498.85 | `.csv` | 90 | 60.10 |
| `.dll` | 212 | 461.54 | `.spc` | 831 | 52.37 |
| `.lib` | 36 | 372.57 | | | |
| `.psf` | 656 | 341.64 | | | |
| `.exe` | 684 | 328.97 | | | |

The remaining 313.74 MB is spread across all other extensions. About 6.6 GB of `scratch/` is machine output that
no one reads by hand: jsonl traces (3.12 GB), build objects and libraries copied into worktree builds (`.obj`
0.68 GB + `.lib` 0.37 GB + `.dll` 0.46 GB + `.pdb` 0.12 GB + `.exe` 0.33 GB = 1.96 GB), logs (0.57 GB), and
PSF/SPC/WAV renders (0.96 GB). Only ~0.43 GB is human-readable text (`.txt`, `.md`, `.py`, `.tsv`,
`.h`/`.cpp` sources).

### 5.3 Largest files in `scratch/`

| MB | Path | Note |
|---:|---|---|
| 710.5 | `verify-head/FF7PSF/Final Fantasy VII (Japan) (Disc 1).bin` | duplicate copy of the root fixture (inside a worktree) |
| 150.6 | `lead/ff5_voice_pitch.jsonl` | cited by docs 44/52/53 |
| 94.7 | `crash/asan-src/build/core/akseq_core.lib` | build output |
| 72.0 | `ff8/traces/110-long.jsonl` | FF8 trace, cited |
| 69.6 | `ff8/traces/203-long.jsonl` | FF8 trace, cited |
| 69.2 | `ff8/traces/102-long.jsonl` | FF8 trace, cited |
| 60.9 | `ff9/ff9_joshw.7z` | FF9 reference archive |
| 58.4 | `crash/asan-src/build/ui/akseq-qt.pdb` | build output |
| 50.5 | `sb_track4.wav` | scratch root render |
| 50.3 | `workspace-audit-2026-10-19/file-inventory.csv` | this audit's companion artifact |
| 49.0 | `ff6/D/fr_216.bin` | FF6 oracle data |
| 47.3 / 46.8 / 42.7 | `ff8/traces/213-long.jsonl`, `305-long.jsonl`, `208-long.jsonl` | FF8 traces |
| 44.3 | `verify-r11/build/core/akseq_core.lib` | build output |

### 5.4 `scratch/lfo/` — 1.32 GB created today

New since 10-17 and still being written at 18:16: 436 files, 1,323.70 MB. Composition: `lfo/logs/` 114 files
**559.67 MB**; ~50 FF6/FF7/FF8/FF9 sweep traces at 17–22 MB each; `ff6-sweeps/` 7.12 MB; scripts and
measurement notes (`measurements_2026-10-19.md`, 26.5 KB). Doc 82 (`docs/82-lfo-oracle.md`, committed today)
cites 14 `scratch/lfo/` paths. This is live round evidence: keep until the LFO round closes, then archive the
traces/logs and keep the scripts plus the doc.

### 5.5 Git worktrees living inside `scratch/` — 2.59 GB

`git worktree list` shows **12 registered worktrees** for this repository: the main tree, 6 under `scratch/`,
4 elsewhere under `C:\AI_Work\`, and 1 in `%TEMP%`.

| Path | HEAD | Files | MB | Build dirs (MB) | Dirty/untracked entries | Fixture dirs |
|---|---|---|---:|---:|---:|---|
| `scratch/verify-head/` | `bc51994` | 2,837 | 1,075.29 | 306.77 | **3** (2 modified + `?? FF8PSF/`) | **real 711.29 MB copy of `FF7PSF/`**; junctions to FF8PSF, FF9PSF, FF123NES, FFAPSX, FFOPSX, PSF |
| `scratch/crash/asan-src/` | `bc51994` | 2,409 | 629.56 | 611.63 | **3** (2 modified + `?? FF8PSF/`) | junctions to FF8PSF, FF9PSF |
| `scratch/verify-r11/` | `89ca113` | 2,896 | 423.62 | 365.34 | **1** (`?? FF8PSF/`) | junctions to FF123NES, FF8PSF, FF9PSF |
| `scratch/verify-r10/` | `852732c` | 1,622 | 191.94 | 170.12 | 0 | none |
| `scratch/verify-wt/` | `44f5564` | 1,507 | 175.31 | 157.65 | **14** (modified core headers/sources + more) | junctions to FF8PSF, FF9PSF |
| `scratch/verify-final/` | `91ff0fe` | 1,308 | 93.44 | 75.53 | **5** (modified sources/tests) | junctions to FF8PSF, FF9PSF |
| **total inside scratch** | | **12,579** | **2,589.16** | **1,687.04** | | |

Worktrees are one checkout of the *same* `.git`, so the checked-out commits are not lost if the directories are
removed — but **four of the six have uncommitted modifications** (about 20 modified/untracked entries in total
across `verify-head`, `crash/asan-src`, `verify-wt` and `verify-final`), and `verify-head` contains a
**real 711.29 MB duplicate of the user's `FF7PSF/` disc image**.
The fixture directories `FF8PSF/`, `FF9PSF/`, `FF123NES/`, `FFAPSX/`, `FFOPSX/`, `PSF/` inside the worktrees are
**NTFS directory junctions pointing at the repo-root directories**, not copies. That matters for deletion: a
naive recursive delete that follows junctions would delete the real fixtures. Remove junctions first, then use
`git worktree remove` (a write operation; flagged for the user, not performed here). `.git/worktrees/` holds 11
small metadata dirs totalling ~0.6 MB; `.git` grew 65.4 → 104.33 MB in two days largely because of them.

Worktrees of this repo **outside** the repo (Lead's workspace scope, sizes for context):
`C:\AI_Work\Akao_Sequencer-hex-verify` 1,181.55 MB / 2,999 files (HEAD `540f304`),
`C:\AI_Work\8cetra-preview-pkg` 1,111.09 MB / 2,787 files (`e5f35f8`),
`C:\AI_Work\8cetra-pkg2` 200.21 MB / 1,152 files (`80992b9`),
`C:\AI_Work\Akao_Sequencer-verify` 21.84 MB / 700 files (`dab7fc5`),
`%TEMP%\akao-base` 64.17 MB / 856 files (`e541351`). Together those are **~2.58 GB** of extra checkouts of this
single repo outside its own directory — directly relevant to the "extra workspaces" concern, but counted in the
Lead's workspace total, not in this fragment's 13.86 GB.

### 5.6 Which `scratch/` paths current docs cite

Searched only `docs/**/*.md` (no search in generated directories).

- **All docs:** 59 of 102 `.md` files cite at least one `scratch/` path (667 distinct path strings).
- **Current docs only** (`docs/*.md`, 78 files — excluding `docs/archive` and `docs/audits`):
  **49 of 78 docs cite `scratch/`**; 558 distinct strings reduce to **421 distinct paths**, of which **322 exist
  today and 99 are already missing**. Cited-area ranking: `ff8` 114, `ff6` 91, `ff5` 59, `lead` 35, `nes` 22,
  `ff9` 14, `lfo` 14, `ff1dis` 11, `quantam` 11, `ff9drums` 11, `verify` 10, `mesen_verify_report.md` 9,
  `ff9alloc` 8, `ff9audit` 8, `verify_mod_echo.md` 6, `ah_research` 5, `listen` 3, `eon_*` 3,
  `_cleanup_quarantine` 3, `reference-midi` 3, plus ~90 single-citation paths.
- Missing cited paths (already broken before any deletion): e.g. `scratch/ah_research/` (5 citations to a
  directory that does not exist), `scratch/arch-recon/REPORT.md`, `scratch/mesen_rydia.tsv`,
  `scratch/brr890-mcp/out/owa_focus/spu_ram.bin`, `scratch/task2_ff4_audio.py`, `scratch/patch_*` scripts and a
  long tail of `scratch/eon_*.out.txt`, `scratch/mod_*.out.txt`.
- Areas with **zero** current-doc citations: the 6 worktrees themselves (`verify-head`, `verify-r11`,
  `verify-r10`, `verify-wt`, `verify-final`, `crash/asan-src` build dirs), `ff7export`, `bake`, `lead-round2`,
  `conv`, all build output. These are the safest to remove first.
- Most-cited single artifact: `scratch/mesen_verify_report.md` (16,733 B, 9-12 citations depending on the doc set).

### 5.7 `scratch/` recommendation

1. **Keep (do not delete):** `mesen_verify_report.md`, `scratch/reference-midi/` (the user's two reference
   MIDIs), `scratch/_cleanup_quarantine/root-audio-2026-10-17/` provenance WAVs (see §10 item 5), and the
   scripts/JSON summaries that docs 24/31/32/44/49-53/61-67 cite.
2. **Archive between rounds, not delete:** the whole tree outside the keep set. It is 8.7 GB of reproducible
   evidence with a 421-path paper trail; compress/move to an external archive drive. Deleting it wholesale breaks
   the reproduction trail but not the product — nothing in `CMake`, `ctest`, `core/`, `ui/` or the packaged app
   reads `scratch/`. Note that the genuinely irreplaceable items inside it are the three provenance WAVs and two
   user MIDIs listed in §10 item 5; extract those before any archive/delete.
3. **Delete without archiving (regenerable, zero citations):** the 6 worktree build dirs (1,687.04 MB together
   with the worktrees), `scratch/verify/psf-cache/` (328.44 MB of generated PSF renders), the `crash/` repro
   PSFs/logs (~48 MB outside the worktree), and `qtprobe/b*` builds (1.24 MB).
4. **Promote first:** per the 10-17 audit D-2/S-02, a handful of cited probe scripts are worth moving to
   `tools/repro/`; the rest are one-use `patch_*.py`-class scripts that must not be promoted (AGENTS.md 6b).

---

## 6. Root loose files — down from 336 files/123.60 MB to 32 files/4.28 MB

The 10-17 cleanup (H-01/H-04) removed 314 `.obj` files (115 MB) and quarantined the root audio/screenshots;
commit `33e4610` untracked `test.mid` and ignored it. Today's 32 root files break down exactly as follows.

| Set | Count | Size (MB) | Detail |
|---|---:|---:|---|
| Tracked | 12 | 0.07 | `.gitattributes`, `.gitignore`, `.ignore`, `AGENTS.md`, `CMakeLists.txt`, `FF6-IMPLEMENTATION-PROMPT.md`, `LICENSE`, `README.ja.md`, `README.md`, `run-cetra.cmd`, `run-cetra.ps1`, `theme.qss` |
| Ignored | 17 | 3.73 | 13 `*.obj` (3.30 MB, all new since 10-17 — the cleanup's H-01 deleted 314 and they have regrown from 10-18/10-19 probes); `FF6_flute_CARTRIDGE_looped.wav` (0.37 MB, the one root file 07-fix-status says was held open and left behind); `FF7 999 Unused_edited.spc` (0.06 MB); `akseq-settings.txt` (1,608 B, machine-local state); `test.mid` (1,454 B, local-only per G-01) |
| Untracked, **not ignored** | 3 | 0.44 | `Auto-save Copy of fierce_example_repeat mid.cwp` 275,977 B (new 10-18 21:15; hash differs from the quarantined 10-17 copy, so it is a *new* Cakewalk autosave, not a duplicate); `ff9map.png` 90,680 B (SHA256 identical to `shots/ff9map.png`); `preferences.png` 90,496 B (unique) |

Scrap candidates: the 13 `.obj` (3.30 MB, regenerable), the root `FF7 999 Unused_edited.spc` export, `ff9map.png`
(duplicate of `shots/ff9map.png`), `preferences.png` (uncited screenshot), and possibly the 0.26 MB Cakewalk
autosave **after** the user confirms it is not an edit they want (it is user data, so REVIEW rather than delete).
The three untracked-not-ignored files are also a hygiene hazard: a `git add -A` would sweep them into the repo.

---

## 7. Fixtures, `legacy/`, `shots/`, `docs/`, empty dirs — what must stay

Fixture evidence: CMakeLists.txt:65-78 defaults `AKSEQ_FIXTURE_DIR` to **`<src>/FF7PSF`** (the B-01 fix) and
warns at configure if it is absent; tests consume the other directories through compile definitions
`AKSEQ_FF4_DIR`, `AKSEQ_FF5_DIR`, `AKSEQ_FF6_DIR`, `AKSEQ_FF8_DIR`, `AKSEQ_FF9_DIR`, `AKSEQ_NES_DIR`
(tests/CMakeLists.txt as cited below). Tracked references were counted with read-only `git grep -l`.

| Directory | Files | MB | Tracked | Consumed by (evidence) | Verdict |
|---|---:|---:|---:|---|---|
| `FF7PSF/` | 98 | 711.36 | 2 (`instruments.json`, `names.json`) | default `AKSEQ_FIXTURE_DIR`; 98 tracked files name `FF7PSF`; 90 `.minipsf` + psflib + the user's 710.46 MB disc image | **KEEP — never delete** |
| `FF8PSF/` | 171 | 25.27 | 0 | `AKSEQ_FF8_DIR` for `ff8_import`, gate and SPC tests (`CMakeLists.txt:958-1017`); 28 tracked files name it; `info.txt` is untracked-not-ignored | KEEP (active FF8 round) |
| `FF9PSF/` | 108 | 24.52 | 0 | `AKSEQ_FF9_DIR` for `ff9_import` etc. (`CMakeLists.txt:968-1017`); 20 tracked files name it; new since 10-17 | KEEP (FF9 round) |
| `FFAPSX/` | 57 | 0.43 | 0 | **0 tracked references, 0 doc mentions**; contains 56 FF5-PSX `.psf` + 1 `.psflib`, created 10-18 09:22 | **REVIEW** — unreferenced fixture (probably staged for FF5-PSX work); keep while that round is open, delete if it does not land |
| `FF123NES/` | 12 | 3.17 | 0 | `AKSEQ_NES_DIR` for `nes_volume`, `nes_notes`, `nes_volume_audit`, `nes_ff3_diag` etc. (`CMakeLists.txt:778-815`); 3 ROMs + 3 NSFs | KEEP |
| `FF4SNES/` | 118 | 10.93 | 6 | `AKSEQ_FF4_DIR`; 46 tracked files; 69 `.spc` + 29 audition WAVs + 6 tracked JSON/TSV | KEEP |
| `FF5SNES/` | 77 | 7.32 | 6 | `AKSEQ_FF5_DIR`; 120 tracked files reference it; 68 `.spc` + 1 `.sfc`; **the 40 audition WAVs that were present on 10-17 are gone**, while the tracked `audition/manifest.tsv`, `audition/names.json` and `audition/candidates.json` remain | KEEP fixtures; **REVIEW the audition mismatch** (see hazards) |
| `FF6SNES/` | 95 | 16.20 | 1 | `AKSEQ_FF6_DIR`; 56 tracked files reference it; `.spc` count fell **166 → 86** since 10-17, `.psf` 6, `.sfc` 2 (7.00 MB) | KEEP; REVIEW the 80-file `.spc` prune (see hazards) |
| `legacy/` | 3 | 0.50 | 3 | `legacy/win32-shell/main.cpp` (521,910 B) + CMakeLists + README; retired Win32 shell, opt-in build; tracked | KEEP as reference (tracked, tiny) |
| `shots/` | 442 | 32.63 | 0 | ignored by `.gitignore:80` (G-02); 267 files / 16.97 MB are `vu-pixels/` probe pixel dumps; 14 docs across the whole `docs/` tree cite `shots/` paths and several of those paths are already missing (`open-modal-ff5.png` now lives under `docs/shots/`) | SCRATCH-EVIDENCE: prune probe pixels and stale round screenshots, keep the ~15 files current docs point at |
| `docs/` | 124 | 6.94 | 123 | 78 root `.md` 3.70 MB; `docs/archive/` 16 files 0.90 MB; `docs/audits/` 8 files 0.21 MB (`00`–`07`); `docs/images/` 21 tracked images 2.10 MB; `docs/shots/` 1 file; 1 untracked image from the live session | KEEP (documentation) |
| `PSF/`, `test/`, `FFOPSX/` | 0 | 0.00 | 0 | `.cwz`/minipsf contents deleted 10-17; empty dirs left behind; `PSF/` and `FFOPSX/` are junction targets used by scratch worktrees | Remove after junctions are removed; zero bytes |

Tracking totals: 713 tracked files / 22.73 MB = **0.16%** of the 13,862 MB working tree.

---

## 8. Reclaim summary

Risk key: NONE = regenerable and uncited; LOW = regenerable/duplicated, small or no doc impact; MEDIUM = cited
evidence or live sessions; HIGH = user data / uncommitted work. Do not execute any of this while the concurrent
sessions are still writing (see §10).

| # | Candidate | Path | Size (MB) | Risk | Action | What breaks if wrong |
|---|---|---|---:|---|---|---|
| 1 | 15 non-canonical build trees | all `build-*` except `build-ui` | **3,852.36** | LOW | DELETE (after live sessions end) | nothing permanent; rebuild cost only; removes wrong-binary hazard |
| 2 | 6 scratch git worktrees | `scratch/verify-head`, `verify-r11`, `verify-r10`, `verify-wt`, `verify-final`, `crash/asan-src` | **2,589.16** | MEDIUM | `git worktree remove` per tree after preserving the uncommitted changes and after removing junctions | losing uncommitted diffs (workspace updates, not product); commits themselves are in `.git`; junctions must not be followed by a recursive delete |
| 2a | duplicate `FF7PSF` copy inside `verify-head` | `scratch/verify-head/FF7PSF/` | 711.29 | LOW (hash first) | remove with the worktree | root `FF7PSF/` is untouched; only verification isolation is lost |
| 2b | worktree build output | 7 build dirs inside scratch worktrees | 1,687.04 | LOW | removed with row 2 | rebuildable |
| 3 | generated PSF render cache | `scratch/verify/psf-cache/` | 328.44 | LOW | DELETE | script regenerate; docs cite `scratch/verify/` scripts/data rather than the cache |
| 4 | traces/logs/renders | `scratch/**` jsonl/log/json/bin/wav the current docs do not cite | up to ~4,800 | MEDIUM | ARCHIVE outside the checkout | reproduction trail for docs; no code/test reads any of it |
| 5 | whole scratch tree | `scratch/` | up to **8,706.64** | MEDIUM-HIGH | ARCHIVE between rounds; never delete the keep set in §5.7 | 49 current docs cite 421 paths (99 already missing); user reference MIDIs and provenance WAVs physically live under `scratch/` |
| 6 | probe pixel dumps + stale rounds | `shots/vu-pixels/` + older round dirs | up to ~25 of 32.63 | LOW-MEDIUM | prune uncited, keep ~15 cited files | docs links to deleted shots (several already missing) |
| 7 | root host objects | root `*.obj` (13) | 3.30 | NONE | DELETE | regenerable |
| 8 | root strays | `FF6_flute_CARTRIDGE_looped.wav`, `ff9map.png` dup, `preferences.png`, root `.spc` export | 0.54 | NONE-LOW | DELETE; REVIEW the 0.26 MB Cakewalk autosave separately | none except losing an uncited screenshot; autosave is user data |
| 9 | quarantine minus provenance | `scratch/_cleanup_quarantine/` zero-reference WAVs/PKFs and root-clutter PNGs | ~5.1 | LOW | REVIEW then DELETE | the 3 provenance WAVs + PKFs (7.29 MB) must stay: shipped headers cite them |
| 10 | old dist artifacts | `dist/shots/` + `dist/VERIFICATION-REPORT.md` | 1.60 | NONE | DELETE | nothing |
| 11 | empty dirs | `PSF/`, `test/`, `FFOPSX/` | 0.00 | NONE | remove after junctions | none |
| 12 | unreferenced fixture | `FFAPSX/` | 0.43 | LOW | REVIEW / keep for FF5-PSX round | delete only if the PSX work is cancelled |
| | **Low-risk reclaim subtotal (rows 1, 2, 3, 7, 8, 10)** | | **≈6,775** | | | |
| | **With scratch archived (row 5) instead of deleted** | | reclaim to ~13.5 → ~4-5 GB | | | |

Do **not** count as reclaimable: `FF7PSF/` (711 MB, product input data), `FF8PSF/`/`FF9PSF/` (active-round
fixtures), the FF1/4/5/6 fixture files, tracked JSON/TSV, `docs/`, the tracked files in `shots`/`legacy`, and
`build-ui` (the one canonical build tree).

---

## 9. Delta vs the 2026-10-17 audit

| Top-level | 10-17 (MB / files) | 10-19 (MB / files) | Delta |
|---|---|---|---|
| `scratch/` | 3,083.78 / 9,421 | 8,706.64 / 26,637 | **+5,622.86 / +17,216** |
| `build-*` (4 trees → 16) | 612.67 / 2,836 | **4,241.32 / 24,299** | +3,628.65 / +21,463 |
| `dist/` | 1,950.04 / 306 | 53.59 / 43 | −1,896.45 / −263 |
| root loose files | 123.60 / 336 | 4.28 / 32 | −119.32 / −304 |
| `shots/` | 1.84 / 30 (tracked) | 32.63 / 442 (untracked) | +30.79 / +412 |
| `docs/` | 4.50 / 81 | 6.94 / 124 | +2.44 / +43 |
| `core/` | 4.80 / 131 | 6.66 / 188 | +1.86 / +57 |
| `ui/` | 1.97 / 62 | 2.74 / 74 | +0.77 / +12 |
| `tests/` | 2.03 / 89 | 3.27 / 122 | +1.24 / +33 |
| `tools/` | 2.99 / 172 | 4.62 / 302 | +1.63 / +130 |
| `locales/` | 0.09 / 2 | 0.26 / 2 | +0.17 / 0 |
| `app/` | 0.64 / 10 | 0.21 / 13 | −0.43 / +3 (Win32 shell moved out) |
| `legacy/` | — | 0.50 / 3 | **new** (retired Win32 shell, tracked) |
| `FF7PSF/` | 711.29 / 96 | 711.36 / 98 | +0.07 / +2 |
| `FF8PSF/` | 24.73 / 170 | 25.27 / 171 | +0.54 / +1 |
| `FF9PSF/` | — | 24.52 / 108 | **new** |
| `FFAPSX/` | — | 0.43 / 57 | **new** |
| `FF6SNES/` | 20.66 / 174 | 16.20 / 95 | −4.46 / −79 |
| `FF4SNES/` | 9.94 / 114 | 10.93 / 118 | +0.99 / +4 |
| `FF5SNES/` | 7.41 / 116 | 7.32 / 77 | −0.09 / −39 |
| `FF123NES/` | 2.14 / 10 | 3.17 / 12 | +1.03 / +2 |
| `LOOPAUDITION/` | 13.29 / 79 | deleted | −13.29 / −79 |
| `test/` | 10.50 / 1 | deleted (empty dir remains) | −10.50 / −1 |
| `PSF/` | 0.0003 / 1 | deleted (empty dir remains) | ~0 / −1 |
| `.git/` | 65.4 / — | 104.33 / 6,484 | +38.93 (11 linked worktrees) |
| **Working tree excl. `.git`** | **6,588.95 / 14,235** | **13,862.29 / ~53,020** | **+7,273.34 / +38,785** |

**What changed and why**

- **Cleanup executed as recommended (07-fix-status H-01/H-04/G-01..G-06):** ~5.6 GB reclaimed on 10-17 —
  147 dist zips → 1, old build trees deleted (incl. a 2.63 GB `build-verify-debug`), 314 root `.obj` deleted,
  `LOOPAUDITION/` + `test/test.cwz` + `PSF/single_note_test.minipsf` deleted, root audio/screenshots quarantined,
  reference MIDIs moved to `scratch/reference-midi/`, `test.mid` and `FF7PSF/instruments.txt` untracked,
  16 historical docs archived and `docs/STATE.md` added. Every one of those effects is visible in the table above.
- **New work since then added ~13 GB:** the 6 scratch worktrees (2.59 GB, all created 10-18), `scratch/lfo/`
  (1.32 GB, created 10-19), `scratch/crash/` (0.68 GB), 15 new build trees (4.24 GB, created 10-18/10-19),
  new docs 68-89 + `docs/82-lfo-oracle.md` + `STATE.md` (2.44 MB), FF9PSF/FFAPSX fixtures (25 MB), and the
  `shots/` growth from untracked-but-kept screenshots (32.63 MB).
- **Two fixture prunes are undocumented in the 07-fix-status tracker:** FF6SNES 166 → 86 `.spc` (−80 files) and
  FF5SNES's 40 audition WAVs (with the tracked audition manifest/names/candidates left in place).

---

## 10. Surprises and hazards (things the next reader should know)

1. **There are 27 CMake build trees, not 17.** 16 at the root, 7 inside scratch worktrees, 3 micro `qtprobe`
   builds, 1 zlib subbuild. All top-level trees share one identical Release/Ninja/MSVC configuration; the names
   are session labels, not distinct builds. Build output is 42.5% of the working tree (5.93 GB).
2. **Six git worktrees of this repo are nested inside the repo itself** (`scratch/verify-head`, `verify-r11`,
   `verify-r10`, `verify-wt`, `verify-final`, `scratch/crash/asan-src`) and four more exist outside it
   (`C:\AI_Work\Akao_Sequencer-hex-verify`, `C:\AI_Work\Akao_Sequencer-verify`, `C:\AI_Work\8cetra-pkg2`,
   `C:\AI_Work\8cetra-preview-pkg`) plus one in `%TEMP%`. Together the external ones are ~2.58 GB — the
   "extra workspaces" the user is seeing. The in-repo ones are 2.59 GB.
3. **Naive deletion of a scratch worktree could destroy real fixtures.** `FF8PSF/`, `FF9PSF/`, `FF123NES/`,
   `FFAPSX/`, `FFOPSX/`, `PSF/` inside the worktrees are directory junctions to the repo root. A recursive
   delete that follows junctions would delete the real fixture data. Remove the junctions first
   (single-level, no `-Recurse`) and then `git worktree remove` the tree.
4. **Four of six scratch worktrees contain uncommitted modifications** (verify-head 3 dirty entries, asan-src 3,
   verify-wt 14, verify-final 5 — modified sources and untracked fixture refs). They are workspace amendments,
   but they are uncommitted and would be lost by a plain directory delete. Commit or diff them first.
5. **The provenance files are now inside the deletion candidate.** `tifavibrato.wav/.pkf`,
   `cello_comparison_vibrato.wav/.pkf` and `kick.wav` (the three WAVs shipped headers/tests cite as the source of
   measured constants, 7.29 MB) now live in `scratch/_cleanup_quarantine/root-audio-2026-10-17/`, and the user's
   two reference MIDIs live in `scratch/reference-midi/`. Both are inside gitignored `scratch/`. If scratch is
   archived or deleted wholesale, the provenance goes with it — extract these 7 files first.
6. **FF5SNES audition data is now inconsistent.** The 40 audition WAVs present on 10-17 are gone, but the tracked
   `FF5SNES/audition/manifest.tsv`, `names.json` and `candidates.json` (which describe them) remain;
   `tools/check_ff5_audition.py` therefore has nothing to check. FF4SNES kept its 29 audition WAVs, so the two
   SNES fixture sets now follow different policies. Not reclaimable; just needs a decision.
7. **FF6SNES lost 80 `.spc` oracle files** (166 → 86) between the audits. CMake still points `AKSEQ_FF6_DIR` at
   the directory and several tests name specific `.spc` files; without running ctest (forbidden here) it is not
   possible to say whether those tests now SKIP or still pass. Flagged as REVIEW, not as a delete opportunity.
8. **`FFAPSX/` (57 files, 0.43 MB) is completely unreferenced** — 0 tracked-file references and 0 doc mentions.
   It holds the FF5 PSX PSF set, created 10-18, so it is probably staging for a PSX/FF9-adjacent round.
9. **`shots/` is no longer tracked** (30 files on 10-17, 0 today; `.gitignore:80`), yet 14 docs across the
   `docs/` tree cite `shots/...` paths and several of those paths are already missing. It is 32.63 MB of
   untracked evidence — keep the cited files or docs links break further.
10. **Root `.obj` files have already regrown**: 13 files / 3.30 MB, all created 10-18/10-19, after the 10-17
    cleanup deleted 314. Compile probes are still writing objects into the repo root.
11. **The root strays that are not ignored are a `git add -A` hazard**: `Auto-save Copy of ...cwp`,
    `ff9map.png` (byte-identical to `shots/ff9map.png`), `preferences.png`. The autosave is a *new* 10-18 file
    (hash differs from the quarantined 10-17 copy) — treat it as user data.
12. **The tree is being actively written right now.** 5 build trees, `scratch/lfo`, `scratch/mcp`, `tests/`,
    `ui/`, `core/`, `tools/` and `docs/` all have mtimes inside the audit window; HEAD moved to `616d44c` at
    18:16:46. A mass delete at this moment would race live builds and could delete in-flight evidence.

---

## 11. Uncertainties

- No build, ctest, selftest or app launch was performed (read-only audit), so fixture-skip status after the
  FF5/FF6 prunes is **not verified**; it needs a normal `ctest` run by the Lead after the sessions finish.
- The 711.29 MB `FF7PSF` copy inside `scratch/verify-head` was not hash-compared with the root fixture (too large
  for a cheap check); it is almost certainly identical, but confirm before deleting the worktree.
- Sizes/counts are one snapshot of a tree that changed during measurement (±0.05%); the Lead's 13.59 GB figure
  and this fragment's 13.86 GB differ partly because of that drift and partly because of `.git`/scan timing.
- `FFAPSX` authorship/purpose is inferred from filenames and mtime, not from a doc.
- The 10-17 audit's companion reports in `docs/audits/` still exist and themselves cite old scratch paths; the
  421-path citation count excludes `docs/audits/` and `docs/archive/` deliberately.

---

## Appendix — commands used (read-only)

```powershell
Get-ChildItem -LiteralPath <path> -Recurse -File -Force | Measure-Object Length -Sum
Get-ChildItem -LiteralPath <path> -Force | Where-Object { $_.Attributes -band [IO.FileAttributes]::ReparsePoint }
git -C <repo> ls-files ; git -C <repo> status --porcelain ; git -C <repo> check-ignore -v -- <path>
git -C <repo> worktree list ; git -C <repo> log -1 --format='%h %ci %s'
Select-String -Path CMakeLists.txt,tests\CMakeLists.txt -Pattern 'AKSEQ_[A-Z0-9_]+_DIR|FF[0-9A-Z]*PSF'
Select-String -Path docs\*.md -Pattern 'scratch/[A-Za-z0-9_ .\-/\\]+' -AllMatches
Get-FileHash -LiteralPath <file> -Algorithm SHA256   # only for the root-duplicate candidates
```

No audio file was opened. No executable was launched. No file outside
`scratch/workspace-audit-2026-10-19/A-main-repo.md` was written.
