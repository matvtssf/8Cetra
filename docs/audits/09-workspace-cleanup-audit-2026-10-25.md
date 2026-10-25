# 09 — Workspace cleanup audit: `C:\AI_Work`, 2026-10-25

**Report + execution record.** The audit itself (10:00–10:45) deleted, moved, renamed, built and launched
nothing; §1–§11 are that as-found snapshot. The owner approved the recommended plan; **Tier 1 was executed from
10:26 and the repo-only Tier 2 from 10:38** — §12 records exactly what was removed, with before/after
measurements and verification. Tier 3 (harness `tmp/`) was declined by the owner, and the outside-repo items
are out of scope (the workspace is `Akao_Sequencer` only).

- **Date:** 2026-10-25, 10:00–11:05 America/Vancouver.
- **Scope:** the whole `C:\AI_Work` directory (the repo plus its 19 top-level siblings), as audit 08 did. The
  repo's `scratch/`, its 19 `build-*` trees, `dist/`, root clutter, the untracked set and the sibling
  worktrees/copies get the detail; everything else is summarised.
- **Snapshot caveat:** the tree is live. The user's `akseq-qt.exe` **PID 57976** runs from `build-ui` (started
  00:03) and `scratch/update/` was written at 01:33 by an update-test run. All counts are one snapshot
  10:00–10:45; nothing was built, tested or launched by this audit. No process was touched.
- **Units:** MiB/GiB (1024-based), matching audits 00–08.
- **Method:** metadata scans (`DirectoryInfo` walks, reparse points detected and **not** descended), NTFS
  file-ID/`fsutil hardlink list` checks for >30 MB duplicate claims, read-only git plumbing, `docs/` citation
  greps, and four parallel **read-only** sub-audits (scratch 16.1 GiB; 19 build trees + dist + .git; root
  clutter + untracked triage + fixtures; `C:\AI_Work` siblings). No recursive content search under
  `scratch/`, `dist/`, `build*/` or `.git` (AGENTS.md §6a). Prior art: `docs/audits/08-workspace-cleanup-audit.md`
  (2026-10-19) and its evidence fragments.

---

## 1. Headline numbers

| Measure | Value |
|---|---:|
| Repo (`Akao_Sequencer` main worktree) | **23,922.1 MiB / 82,280 files** (23.36 GiB) |
| Tracked source inside it | **1,144 files / 38.68 MiB** — 0.16% of the repo |
| `C:\AI_Work` total, apparent | **46,895.5 MiB = 45.80 GiB** (repo 23.36 GiB + 19 siblings 22.43 GiB) |
| `C:\AI_Work` unique physical (estimate) | **≈ 38.3 GiB** (≈ 7.5 GiB is harness `tmp/` hardlink double-counting) |
| Disk free on C: | **171.2 GiB** of 930 GB |
| Reclaim offered by this audit | **23.25 GiB** of real space if Tiers 1–3 are approved (§10) |
| Executed 2026-10-25 (Tier 1 + repo-only Tier 2) | **+11.41 GiB free space**; repo → **14,928.8 MiB (14.58 GiB)** — §12 |
| Repo size on 10-19 after audit 08 Tier 1 | 7.01 GiB |
| Growth in the six days since | **+16.35 GiB** — the cleanup has fully regrown |

### 1.1 What the repo is made of (MiB)

| Category | MiB | Share | Notes |
|---|---:|---:|---|
| `scratch/` evidence | **16,088.1** | **67%** | 166 subdirs + 2,232 loose root files; **+819.02 MiB of fixture bytes is reachable through 11 junctions and is NOT scratch's own size** (see §4.7) |
| 19 `build-*` trees | **6,548.8** | **27%** | 18 non-canonical = 5,916.4 |
| Fixture sets (21 dirs) | 977.4 | 4% | product input; never delete |
| `.git` | 86.8 | 0.4% | history |
| `dist/` | 78.1 | 0.3% | the user's packaged app + 2 zips |
| Product source dirs (`core` 12.3, `ui` 4.0, `tests` 5.4, `tools` 29.5, `docs` 12.1, `app` 0.2, `legacy` 0.5, `locales` 0.3) | 64.3 | 0.3% | 1,144 tracked files live here |
| `.mimocode/` (machine-local AI tool config) | 48.8 | 0.2% | not repo state; `node_modules` 48.75 rebuildable |
| Test output dirs at the repo root | 7.3 | — | `rd-convert-scratch` 2.7, `ffx_hardening_tmp` 1.9, `ffx_export_oracle_tmp` 1.6, `ff7-export-scratch`, `Testing/` |
| Root loose files | 21.2 | — | 51 `.obj` = 16.5, `snes_auto_bank.i` = 4.0 |
| **Total** | **23,922.1** | | |

### 1.2 What regrew since the 10-19 cleanup

| Item | 10-19 after Tier 1 | 10-25 | Delta |
|---|---:|---:|---:|
| Repo | 7.01 GiB | **23.36 GiB** | **+16.35 GiB** |
| `scratch/` | ≈ 5.7 GiB (post-worktree) | **16.1 GiB** | +10.4 GiB |
| Root `build-*` trees | 1 (`build-ui`) / 0.39 GiB | **19 trees / 6.40 GiB** | +5.8 GiB |
| Linked git worktrees | 0 (main only) | **5** (4 top-level + 1 in `scratch/`) | +5 |
| Extra repo copies at `C:\AI_Work` | 0 | **1 full clone** (`8cetra-clean`, 337 MiB) | +1 |

Tiers 2–4 of audit 08 were never executed: the harness `tmp/` is byte-for-byte its 10-19 apparent size, and
`Kikuta_patch`, `Sarah_game` and `dsh-custom-backup` are unchanged. The only sibling that grew is
`PSF-SPU-Player` (+166 MiB of trace cache from the 10-24 FFX round).

---

## 2. Root causes (why the same clean-up is needed again)

1. **One build tree is written policy, nothing enforces it.** All 19 trees are the same Release/Ninja/MSVC
   configuration, differing only in name (`build-crash`, `build-midi`, `build-rd-ff7` …). Each round
   configured its own; several are component trees of one round (four `build-rd-*` trees from docs/137).
2. **Verification worktrees are never removed.** The 10-19 audit removed 11; **5 regrew on 10-22/24**, and a
   fresh 337 MiB clone (`8cetra-clean`) joined them. `git worktree remove` is never part of round close-out.
3. **`scratch/` is append-only.** New islands this week: `psxresearch` 2.26 GiB, `ctsfx` 1.60, `ds` 1.20,
   `ps2` 0.74, `update` 0.47. `verify/psf-cache` was **deleted on 10-19 (328 MiB)** and has regrown to
   **905 MiB**.
4. **Probes write into the repository root.** 51 `.obj` files (16.46 MiB) and a 4.01 MiB preprocessed dump
   (`snes_auto_bank.i`) regrew after the 10-19 deletion of 314 objects.
5. **Generated test/work directories sit at the repo root** (`rd-convert-scratch`, `ffx_*_tmp`,
   `ff7-export-scratch`, `Testing/`) and are not ignored.
6. **Assets are added without being committed.** `ui/8Cetra.rc/.ico/.svg` are required by committed code but
   are absent from `HEAD`/`origin/main` (§6.1) — a repository defect disguised as untracked dirt.
7. **Evidence is cited but never rotated.** 93 current docs cite `scratch/` paths (597 distinct paths; 505
   resolve today). That is why scratch cannot simply be deleted, and why it never gets smaller.

---

## 3. Build trees — delete 18, keep `build-ui` (5,916.4 MiB)

All 19 are git-ignored CMake output (`.gitignore:3 /build-*/`, zero tracked files, zero reparse points).
18 of 19 are identical **Release / Ninja / MSVC 14.51 / CMake 4.3.1 / `AKSEQ_FIXTURE_DIR=FF7PSF` /
`BUILD_TESTING=ON`**; only `build-midi` differs (VS 18 multi-config, tests-only, no Qt, no shell). 10 trees
contain a runnable but *different* `akseq-qt.exe` — the exact wrong-binary trap AGENTS.md §5 records.

| Tree | MiB | What it was for (docs/commits) | Verdict |
|---|---:|---|---|
| **build-ui** | **632.4** | **CANONICAL**; PID 57976 runs from it; exe 10-25 00:02 (`62346c0`) | **KEEP — never delete** |
| build-upd | 274.0 | self-updater end-to-end proof; **its exe == shipped `dist/8Cetra/8Cetra.exe`** (HEAD `bd9cc1b`) | **DELETE** (optional keep until `build-ui` is relinked; binary survives in `dist/`) |
| build-rd | 563.4 | Radical Dreamers round (docs/137) | DELETE |
| build-tabs | 512.6 | effect-tabs round (docs/115/116) | DELETE |
| build-smd | 494.6 | XG driver + FF7 disc-image round (docs/119/125) | DELETE |
| build-crash | 476.2 | CT driver crash/iteration tree (docs/94) | DELETE |
| build-catalog | 468.2 | instrument-catalogue round (docs/117) | DELETE |
| build-midi | 449.2 | MIDI import (docs/143); only non-Ninja tree | DELETE |
| build-nds-probe | 433.8 | NDS import probe (commit `9f0ca6b`, docs/121) | DELETE |
| build-ctout | 427.7 | CT native-output/writer (docs/94) | DELETE |
| build-ctdrv | 422.6 | CT V4 driver (docs/94) | DELETE |
| build-sntp | 251.9 | TOSE SNTp importer (docs/102–112) | DELETE |
| build-loops | 218.6 | 10-20 single-file SPC/PSF round (docs/108) | DELETE |
| build-rd-ff7 | 189.4 | RD component: FF7 conversion | DELETE |
| build-rd-decode | 173.1 | RD component: SNES decoder | DELETE |
| build-rd-writer | 158.8 | RD component: writer/SPC export | DELETE |
| build-rd-rom | 156.4 | RD component: ROM route | DELETE |
| build-ff9w | 126.8 | FF9 V3 writer (docs/109) | DELETE |
| build-ps1seq | 119.1 | Sony SEQ importer (docs/100–107) | DELETE |
| **Total 18 non-canonical** | **5,916.4** | | **SAFE DELETE** |

**Unique-artifact check:** none. There is no crash-repro material, no doc-cited output and no user data in any
tree. `build-upd`'s provenance (commit, timestamp, source hash) is also inside `dist/8Cetra/README-FIRST.txt`
and `files.json`. The four ad-hoc probe exes in `build-ctdrv` have no source under `tools/` and their
measurements are already in docs/94.

**Locks:** only PID 57976 (`build-ui`). `build-ui\package-build.log` ends
`LINK : fatal error LNK1104: cannot open file 'ui\akseq-qt.exe'` (00:03) — the running app holds the exe, which
is why the 01:34 package was produced from `build-upd`. Every other tree was last written ≥ 8 h before this
audit; no ctest/ninja/cmake process exists.

### 3.1 `dist/` — keep the portable folder and the release asset

| Item | Size | Verdict |
|---|---:|---|
| `dist/8Cetra/` (portable app, 42 files) | 41.65 MiB | **KEEP — never delete** (AGENTS.md §5: this is what the user runs) |
| `8Cetra-0.8.0-win64.zip` + `.sha256` | 18.23 MiB | **KEEP** — v0.8.0 release asset (zip = dev zip + `files.json` + `release.json`) |
| `8Cetra-bd9cc1b-win64.zip` + `.sha256` | 18.23 MiB | **optional DELETE** — `package_dist.ps1` dev package; same exe + README, regenerable |
| exe inside both zips | 9.36 MiB | SHA-256 `63C22E07…` = `build-upd\ui\akseq-qt.exe` = `dist/8Cetra/8Cetra.exe` |

Both zips are intentional: `publish_release.ps1` produced the 0.8.0 asset from the dev package at 01:34.
Caveat: the **next** `package_dist.ps1` run prunes every `8Cetra-*.zip`, including the 0.8.0 asset — copy it
elsewhere first if it must be retained.

`.git` (86.8 MiB): 2 packs, 2,289 loose objects, prune-packable 0, garbage 0, no stale worktree registrations.
**Nothing safely prunable; do not run `git gc`/`prune` as part of this cleanup.**

---

## 4. `scratch/` — 16,088.1 MiB of its own bytes (16.1 GiB)

166 depth-1 subdirectories + **2,232 loose root files (380.93 MiB)**. The tree is gitignored, but it is **not**
free to delete: `tests/ct_snes.cpp:1545` **hard-reads `scratch/ct/samples/brr/001.brr` and the test fails
without it**; `tests/snes_sample_transplant.cpp` soft-reads four `scratch/conv/*.spc` (prints a skip if
absent); and tests/UI write into `scratch/update/`, `scratch/selftest-*`, `scratch/mcp/`. The larger cost,
though, is the citation trail: **93 current docs cite 597 distinct scratch paths, of which 505 exist today**.

### 4.1 The large islands (MiB)

| Dir | MiB | What it is | Docs citing | Verdict |
|---|---:|---|---:|---|
| `psxresearch` | 2,257.3 | PSX format RE probes (docs/100–115) | 13 | KEEP |
| `lead` | 1,827.3 | lead-session evidence; includes `clean-head` worktree 586.8 | 18 | PRUNE-PART |
| `ctsfx` | 1,599.7 | Chrono Trigger SFX hardware audit (docs/130–135); `audit2` 967.2 is uncited | 6 | KEEP, `audit2` INVESTIGATE |
| `ff8` | 1,360.6 | FF8 bank/driver/sequence traces | 12 | KEEP (−78.7 MiB hash-proven duplicates) |
| `lfo` | 1,323.7 | LFO measurement traces (the LFO round shipped; docs/147) | 3 | KEEP |
| `ds` | 1,201.4 | VGMTrans DS exports/MIDI oracle (docs/121) | 1 | KEEP |
| `verify` | 997.4 | `psf-cache` 905.1 (delete) + 92.3 cited probes | 13 | PRUNE-PART |
| `ps2` | 735.7 | PS2/FFX evidence (docs/122/123/144) | 4 | KEEP |
| `ff5` | 599.7 | FF5 A/B + MCP traces | 4 | KEEP |
| `ff6` | 539.7 | FF6 evidence | 13 | KEEP |
| `update` | 467.8 | updater **test output**, written 2026-10-25 01:33 by the update test; `e2e/` + `release/` payloads | 0 | **DELETE** (regenerates; e2e part medium, §4.2) |
| `smdwds` | 262.8 | Xenogears SMD/WDS evidence | 3 | KEEP |
| `ff9alloc` | 251.7 | FF9 allocator traces | 1 | KEEP |
| `ct` | 203.1 | Chrono Trigger analysis; **hard ctest dependency** (`tests/ct_snes.cpp:1545` reads `scratch/ct/samples/brr/001.brr`) | 2 | **KEEP** (move to tracked fixture before any rotation) |
| `nes` | 198.1 | NES evidence | 8 | KEEP |
| `nspcaudit` | 161.5 | N-SPC audit; `exe2.asm` == `exe3.asm` (32.33 MiB each) | 1 | KEEP − one duplicate |
| `ff7export` | 143.0 | FF7 export matrix | 2 | KEEP |
| `nds` | 119.3 | NDS 2SF research | 3 | KEEP |
| `lead-verify`, `bake`, `lead-round2`, `crash`, `lead-landing`, `lead-ff9audit`, `ff3fix`, `lead-ff9` | 453.1 | uncited lead/FF9/FF3 evidence rounds | 0 | DELETE after round sign-off |
| `workspace-audit-2026-10-19` | 50.9 | 10-19 audit inventory (CSV + 6 md + 13 preserved worktree drafts) | 4 (history) | **MOVE-OUT then delete** |
| `_cleanup_quarantine` | 12.8 | 7 provenance files + 2 user Cakewalk autosaves + old root research audio | 3 | **PRESERVE-FIRST**, remainder delete |
| 84 dirs < 1 MiB | 23.3 | old one-off probes; 14 cited small dirs kept | — | mostly DELETE |
| Loose root files | 380.9 | 2,232 files: `.wav` 289.2, `.png` 31.4, `.exe` 15.3, `.jsonl` 11.9, `.psf` 11.0, `.txt` 4.1, `.py` 594 scripts 1.4 … | 116 paths/28 docs | **DELETE-AFTER-PRESERVING ≈356.1** |

### 4.2 Deletion candidates, in four risk bands

**A — SAFE NOW: 2,117.81 MiB** (executed under the approval: **1,650.03 MiB** — everything except
`scratch/update/`, which was deliberately held back)

| Item | MiB | Why it is safe |
|---|---:|---|
| `scratch/verify/psf-cache/` | **905.11** | trace cache written by `tools/psf_trace.ps1:118` / `psf_mcp_client.py:47-55`; regenerable via the PSF-SPU-Player oracle. 669.9 MiB of it is **seven runs of one song** (`218_The_Silent_Beyond.*s.jsonl`, 77–113 MiB each). 63 files, oldest 10-20 (regrown after the 10-19 deletion) |
| `scratch/update/` | **467.77** | updater **test output**, 232 files, newest 10-25 01:33. `tests/update/update_tests.cpp:79` writes `update/tests`; `zip_reader_tests.cpp:347` writes `update/zip/tests`; no doc cites the dir. `update/e2e` 404.8 + `release` 59.9 are payload state whose generator was not found in `tools/` → delete-after-confirming no active update e2e (**medium**) |
| `scratch/lead/clean-head/` | **586.85** | dead linked worktree: **0 dirty, 0 unique commits** (`rev-list main..HEAD` = 0, `merge-base --is-ancestor` = yes). Remove with `git worktree remove` — not raw deletion. Contains regenerable `build/` 499.3 + `dist/` 55.2 |
| 85 uncited generated dirs | **157.50** | one-off outputs: `clcheck` 15.7, `sfx_export_sd3` 15.9, `sfx_export_sd2` 12.1, `sfx_export_smrpg` 10.3, `effect-lane` 11.5, `export-spc` 4.2, `nes_high` 4.0, `ui_map_obj` 3.8, plus old psf/cmp/vol/round probes and `__pycache__`; 0 citations each (executed: 174.8 MiB including 12 extra uncited sub-1 MiB dirs) |
| `scratch/selftests-workdir/` real part | **0.58** | generated on every `tools/selftests_all.ps1` run; **11 junctions must be unlinked first** (§4.7) |

**B — EXECUTED 2026-10-25 after the owner confirmed all feature rounds are closed: 453.07 MiB** (all 0
citations): `lead-verify` 99.69, `bake` 91.17, `lead-round2` 62.54, `crash` 48.37, `lead-landing` 48.11,
`lead-ff9audit` 43.53, `ff3fix` 33.53, `lead-ff9` 26.12.

**C — DELETE AFTER PRESERVING: 501.75 MiB**

| Item | MiB | Preserve first |
|---|---:|---|
| Loose root files (uncited part) | 356.06 | 51 cited files = 11.58 MiB (incl. `mesen_verify_report.md`, which 7 docs cite) + 13.29 MiB of `.spc/.psf/.minipsf/.it` song/user files → INVESTIGATE; never wildcard `*.wav` |
| `workspace-audit-2026-10-19` | 50.87 | move `file-inventory.csv` (50.3) + 6 md + `preserved-worktrees/` 13 files to `docs/audits/08-workspace-evidence/` or off-disk, then delete |
| Hash-proven duplicates | 78.7 | keep one copy: `nspcaudit/exe2.asm` == `exe3.asm` (32.33); `ff8/traces/102-balamb-60.jsonl` == `ff8/driver/atrace/102-60s-spu.jsonl` == `ff8/audit/traces/102_Balamb_Garden-60.jsonl` (delete 2 = 35.74); `ff8/traces/908-choir-chant.jsonl` == `ff8/audit/traces/908_Choir_Chant-40.jsonl` (10.61) |
| `_cleanup_quarantine` remainder | ≈ 5.31 | move the 7 provenance files + 2 Cakewalk autosaves out first (§4.4) |
| `conv/` evidence remainder | ≈ 10.8 | move the 4 `.spc` test-evidence files into a tracked fixture first (§4.4); the rest of `conv` is uncited |

**D — INVESTIGATE, do not delete: 1,678.9 MiB.** `lead/live-continuous.jsonl` 468.8 (no writer found in
`tools/`, `core/`, `tests/`); `ctsfx/audit2` 967.2 (0 citations but newest 10-24 — likely the current CT-SFX
audit run); `lead/pkg-old` + `lead/startpkg` 72.7; `lead_tmp` 56.2 (8 `session-*.jsonl` transcripts, possibly
user/session data); `dq4` 84.4; `restore-origins` 29.5 (2025 mtimes — possible user PSF data);
`vol_spc`/`spc_rydia`/`mesen_verify_spc` 0.18 (2009 mtimes).

**Scratch deletion totals:** A **2,117.81 MiB**; A+B **2,570.88 MiB**; A+B+C **3,072.63 MiB (3.00 GiB)**,
leaving ≈ 12.7 GiB of scratch (≈ 11.07 GiB judged KEEP + 1.64 GiB INVESTIGATE). **Executed 2026-10-25:
3,005.5 MiB** — all of A, all of B, and the hash-duplicate + uncited-loose-file parts of C; the remaining
≈ 67 MiB of C (`workspace-audit-2026-10-19` 50.87, `conv` 10.8, quarantine 5.3) and band D were kept. If the
owner wants scratch gone entirely, that is an **archive-first** decision: it frees the remaining ≈ 13.0 GiB but
breaks 505 currently-resolving cited paths, 93 docs' reproduction trail **and the `tests/ct_snes.cpp` hard
read** — audit 08 §10 Tier 4 laid out the same choice, and this audit recommends the cull, not the wholesale
delete.

### 4.3 Duplicate correctness

There are **no hardlinks among scratch's large files** (11 same-size groups ≥10 MiB checked with NTFS file
IDs + `fsutil hardlink list`; all distinct). The only "same file" is the FF7 disc, which is the *real* fixture
reached through a junction. Hash-confirmed duplicates total 78.7 MiB (table above). The `lfo/ff8_form*`,
`lfo/ff9_depth*` and `ff8_form*` same-size groups are fixed-length traces with **different content** — keep.

### 4.4 Provenance that must be copied out before any bulk delete (all verified present)

| Path | Bytes | Why |
|---|---:|---|
| `scratch/_cleanup_quarantine/root-audio-2026-10-17/kick.wav` | 2,530 | measured-constant provenance cited by source/tests |
| `…/tifavibrato.wav` + `.pkf` | 3,371,744 + 70,136 | same |
| `…/cello_comparison_vibrato.wav` + `.pkf` | 3,732,072 + 116,448 | same |
| `scratch/reference-midi/awakening_flute_whatitssupposedtobe.mid` | 285 | user reference MIDI |
| `scratch/reference-midi/fierce_example_repeat.mid` | 36,057 | user reference MIDI |
| `scratch/_cleanup_quarantine/…/Auto-save Copy of fierce_example_repeat mid.cwp` ×2 | 551,954 | **user Cakewalk autosaves — user data** |
| `scratch/mesen_verify_report.md` | 16,733 | most-cited scratch artifact (7 docs) — preserve, do not delete |

Suggested destination: `docs/` (tracked) or an off-disk archive; verify byte counts/SHA after copying. The rest
of `_cleanup_quarantine` (old root research WAVs, ACL-recovery archive, older pngs ≈ 5.31 MiB) is then
deletable.

**Also preserve/move two test dependencies before any scratch rotation:** `scratch/conv/ev2-ff6-ff4.spc`,
`ev2-ff4-ff6.spc`, `ev6-ff4-samegame.spc`, `ev6-ff6-samegame.spc` (65,920 B each; read by
`tests/snes_sample_transplant.cpp`, which prints a skip if absent — soft), and
`scratch/ct/samples/brr/001.brr` (4,020 B; read by `tests/ct_snes.cpp:1545` — **hard, the test fails
without it**). The clean fix is to move them into a tracked test fixture and update the test paths; until then
keep `scratch/ct` as-is.

### 4.5 `scratch/lead/clean-head` worktree

Detached `75111ba`, last commit 10-22, **clean, 0 unique commits** (all ancestors of `main`). 586.85 MiB /
3,210 files (build 499.26, dist 55.21). **Must be removed with**
`git -C C:\AI_Work\Akao_Sequencer worktree remove scratch/lead/clean-head` — raw deletion would leave a stale
registration. No `--force` needed. After it, `git worktree list` is main + the four top-level worktrees (§8.1).

### 4.6 `scratch/verify/psf-cache`

63 files / 905.11 MiB, oldest 10-20, newest 10-21 — it regrew after the 10-19 deletion removed 328.44 MiB.
Writers: `tools/psf_trace.ps1` line 118 (`$CacheDir = …\scratch\verify\psf-cache`) and
`tools/psf_mcp_client.py` lines 47–55. The JSONL bodies are written by the external PSF-SPU-Player tracer;
re-running the tool rebuilds an entry. No current doc cites any of the 63 files (the 3 cache files docs do
cite are already missing). **Delete.**

### 4.7 The junction trap (`scratch/selftests-workdir`)

The only 11 reparse points in the repo are directory **junctions** created by `tools/selftests_all.ps1:95-102`:

```
scratch\selftests-workdir\{FF4SNES,FF5SNES,FF6SNES,FF7PSF,FF8PSF,FF9PSF,FF12PSF,FFAPSX,FF123NES,CTSNES,CTPSX}
    → C:\AI_Work\Akao_Sequencer\<same name>
```

**A recursive delete over this directory would delete the real fixture content** — including the 710.5 MiB
FF7 disc. The path `…\FF7PSF\disc\Final Fantasy VII (Japan) (Disc 1).bin` resolves through the junction, which
is why `fsutil file queryfileid` matches the real file; `fsutil hardlink list` proves it is **not** a hardlink
(exactly one real path). The 11 junctions reach **819.02 MiB / 1,073 real files**.

Safe procedure, only after the audit is approved:

1. Confirm no selftest/app is using the directory (none now).
2. Unlink each junction **non-recursively** — `[IO.Directory]::Delete($path, $false)` or
   `cmd /c rmdir "<path>"` — one at a time. **Never `Remove-Item -Recurse` on or above a junction.**
3. Verify: 11 entries no longer `ReparsePoint`, fixture counts intact (FF7PSF 94 files / 711.27 MiB, disc
   present), and no reparse points remain anywhere under `scratch/`.
4. Only then remove the remaining real tree (0.58 MiB / 17 files). Everything under `scratch/` can be deleted
   recursively only after this step; never use a wildcard recursive delete across `scratch/`.

---

## 5. Root clutter, tool caches, temp dirs — 54.2 MiB delete-confident

| Item | MiB | Evidence | Action |
|---|---:|---|---|
| Root `*.obj` (51 files) | 16.46 | ignored `*.obj`; compile probes run with CWD=repo root; regrew from 13 on 10-19; `NUL.obj` 1.26, `zan_probe*.obj`, `render_*.obj` ×13 | DELETE |
| `snes_auto_bank.i` | 4.01 | 4.2 MB preprocessed (`-E`) dump; untracked, not ignored; source is `tests/snes_auto_bank.cpp` | DELETE + `/*.i` ignore |
| Root logs/pngs/audio | 0.51 | `ct_err.txt`, `ninspc_err.txt`, `ninspc_spc.log`, `ninspc_trace.txt`, `sd2_suzuki_export.log`; `preferences.png` (uncited), `songlist.png` (**SHA-256 identical to `shots/songlist_dialog_filter.png`**), `FF6_flute_CARTRIDGE_looped.wav` (audit 01 files it SCRAP) | DELETE |
| `tools/` ignored junk | 26.82 | 38 `.pyc` (1.25), 5 `.obj`, 3 `.exe`; `tools/icon_workbench/build/` **24.84** (regenerable; tool source + 92 tracked reference PNGs stay), `cache/` 0.19 | DELETE |
| Repo-root test output dirs | 6.32 | `rd-convert-scratch` 2.74 (files byte-identical in pairs), `ffx_hardening_tmp` 1.90, `ffx_export_oracle_tmp` 1.63 (its `ffx.psf2lib` is identical to `FFXPS2/ffx.psf2lib`), `ff7-export-scratch` 0.05 — tests regenerate these | DELETE (then gitignore) |
| `Testing/` + `core/tests` | ~0 | ctest side-effects; `core/tests` is a **0-byte file** (accidental redirect); `docs/images/8Cetra_desktop_icon.ico` = byte-identical to `ui/8Cetra.ico` | DELETE |

**KEEP at the root:** the 13 tracked files (incl. `theme.qss`, `run-cetra.*`, README/LICENSE/AGENTS),
`akseq-settings.txt` (machine-local state), `test.mid` (ignored local-only), `AGENT_CHECKIN.md`, `.mimocode/`
(config), `shots/` (ignored evidence, docs cite `scratch/shots/`).

`core/`, `ui/`, `tests/` and `docs/` are otherwise **clean** (0 stray cache/log/temp files). `tools/`'s only
junk is the 26.82 MiB above.

---

## 6. Untracked triage — COMMIT, GITIGNORE, DELETE

`git status --short` = 29 entries, **0 modified tracked files**. Several entries are product assets or
provenance that must be committed, not deleted; three groups need ignoring; the rest are deletable.

### 6.1 COMMIT — highest priority: required build inputs missing from the repo

`ui/8Cetra.rc` (89 B), `ui/8Cetra.ico` (53,633 B), `ui/8Cetra.svg` (2,861 B) are **absent from `HEAD` and
`origin/main`** (verified with `git cat-file -e` and `git ls-tree`), yet:

- `ui/CMakeLists.txt:25-41` unconditionally passes `ui/8Cetra.rc` to `add_executable(akseq-qt WIN32 …)` on
  Windows, and embeds `8Cetra.ico` + `8Cetra.svg` via `qt6_add_resources`;
- `ui/main.cpp:87` loads the resource `:/app/8Cetra.ico`;
- `tools/package_dist.ps1:272` copies `ui\8Cetra.ico` into the package;
- commit `46c4100`'s message claims the icon assets are "all tracked" — they are not.

A fresh Windows clone of `main` should therefore fail CMake configure ("Cannot find source file … 8Cetra.rc"),
and a package built from such a clone silently ships no icon. **Commit the three files explicitly** (stage the
paths, never `git add -A`). Also worth committing: `FF8PSF/info.txt` (243 B of provenance cited by docs/63 and
docs/66), `docs/images/8Cetra_desktop_icon.png` (master icon art), and the pair
`docs/images/akao-modulator-support-by-driver.png` + `tools/make_modulator_support_matrix.py` (their tracked
siblings follow this convention). `tools/conv_brr_probe.py` / `conv_evidence.py` are unique evidence harnesses
— commit as reviewed tools or move them out; do not leave them untracked.

### 6.2 GITIGNORE additions (so untracked dirt stops reappearing)

```
/*.i                 /Testing/              /CTPSX/*.json
/*.log               *.srm                  /FFAPSX/FF6/*.json
/ninspc_*            /ff7-export-scratch/   /.mimocode/
/*_err.txt           /ffx_export_oracle_tmp/
/*.png               /ffx_hardening_tmp/
                     /rd-convert-scratch/
```

### 6.3 DELETE (already counted in §5)

`core/tests` (0-byte file), the five root log/txt files, `preferences.png`, `songlist.png`,
`snes_auto_bank.i`, `ffx_export_oracle_tmp/`, `ffx_hardening_tmp/`, `rd-convert-scratch/`, `Testing/`, and the
duplicate `docs/images/8Cetra_desktop_icon.ico`.

### 6.4 INVESTIGATE (do not delete)

- `docs/images/` icon candidates (`8Cetra_maestro.ico`, `8Cetra_octave.ico`, `icon_candidate_*.png`; 218 KiB):
  commit `46c4100` explicitly deferred these — owner decides keep or drop.
- `CTPSX/psx_instruments.json` etc. and `FFAPSX/FF6/*.json` (1.21 MiB): byte-identical copies of
  `scratch/psxresearch/psx_sample_names/*`; no code/test reads them; docs/111 calls the wiring "proposed, not
  implemented". **Ignore** rather than delete (or promote deliberately).
- `CCPSX/` fixture (17.7 MiB): cold — **no test references it** (docs/118 says out of scope). Keep unless disk
  pressure; archive-eligible.
- `.mimocode/node_modules` (48.75 MiB): rebuildable from its committed `package-lock.json`, but it is a live
  tool config directory outside git scope — optional reclaim only.

---

## 7. Fixtures — keep all 21 sets (977.4 MiB / 1,962 files)

All fixture dirs are product input data, mostly third-party and deliberately gitignored file-by-file
(`.gitignore` explains the D9 policy). **No content is provably duplicated or extraneous; no bulk deletion is
proposed.** Every set except `CCPSX` is referenced by `tests/CMakeLists.txt` lines or a current doc:
`FF7PSF` 711.3 (includes the 710.5 MiB disc — **never delete**), `FFXPS2` 42.1, `DS` 37.2, `FF8PSF` 25.3,
`FF9PSF` 24.5, `FF12PSF` 17.9, `CCPSX` 17.7, `FF6SNES` 14.0, `XGPSX` 13.3, `SMW` 13.0, `CTSNES` 10.7,
`SMRPGSNES` 10.5, `SD3SNES` 9.3, `SD2SNES` 6.7, `FF5SNES` 6.3, `FF4SNES` 5.2, `ActRaiser1and2` 5.0,
`RDSNES` 3.5, `FFAPSX` 1.6, `FF123NES` 1.1, `CTPSX` 1.0 — plus the tracked product data in `instruments/`
(0.45), `sound/` (0.47, shipped metronome clicks) and `wave/` (0.08, the user's noise reference).

One ignore gap found: `*.srm` (the FF4SNES save-RAM file is untracked and not ignored). Add the rule, keep the
file.

---

## 8. Outside the repo (`C:\AI_Work` siblings) — 22,973.4 MiB

**Owner decision 2026-10-25: the workspace is `C:\AI_Work\Akao_Sequencer` only; nothing outside it is to be
touched.** Everything in §8.2–§8.3 (harness `tmp/`, legacy prunes) is recorded for history but is **out of
scope and will not be executed**. The worktree/clone removals in §8.1 were approved and executed earlier the
same day, before this decision.

### 8.1 Worktrees and the clean clone — remove now: 2,804.4 MiB

All five linked worktrees are detached HEADs whose commits are **all ancestors of `main`**; no unique commits
and no unique uncommitted source exist. None has reparse points inside (unlike the 10-19 worktrees), and
nothing runs from them.

| Item | MiB | State | Action |
|---|---:|---|---|
| `C:\AI_Work\8Cetra-nspc-verify` | 1,292.7 | dirty: 2 untracked files only (`.srm` 8,192 B + `ninspc_spc.log` 2,264 B). Holds an **independent physical copy of the FF7 disc** (710.5 MiB, link count 1, distinct file ID) | Copy the 2 files out, then `git worktree remove --force` |
| `C:\AI_Work\akseq-verify-tree` | 532.8 | 12 modified tracked files (+191/−33) whose substance is already in `main` via `b3f39e0` (+263/−31); superseded, not unique. `build-verify` 500.1 | Optional `git diff` patch first, then `git worktree remove --force` |
| `C:\AI_Work\8Cetra-pkg-cursor` | 326.1 | clean; `build-pkg` 237.5 + `dist` 55.5 regenerable | `git worktree remove` |
| `C:\AI_Work\akseq-pkg` | 315.8 | clean; `build-pkg` 228.0 + `dist` 55.2 regenerable | `git worktree remove` |
| `C:\AI_Work\8cetra-clean` | 337.0 | **full clone** (not a worktree), HEAD `122e1f1`, 30 commits behind `main`, clean, 0 unique commits; build 258.3. Only trace of docs/140's packaged-build verification | Copy 477 B of provenance, then delete |
| **Total** | **2,804.4** | | |

Also: `B70Test` (one 4-byte file) → delete. **Executed:** after the worktree removals `git worktree list` is
**main only** (§12).

### 8.2 `deepseek-harness` `tmp/` — Tier 2, needs approval: ≈ 11.0 GiB physical

`deepseek-harness` is 19,416.2 MiB apparent / 81,310 files (unchanged since 10-19 post-Tier-1; last real work
10-17). `tmp/` is 18,984.3 MiB apparent / 69,009 files, of which **≈ 7.5 GiB is hardlink double-counting**
(`uv-cache` and `omnivoice/.venv` are the same physical torch/CUDA bytes) → **≈ 11.0 GiB physical**.
Delete `tmp/uv-cache` + `tmp/omnivoice/.venv` (as a pair), `tmp/hf-cache` 3,118.8, `tmp/whisper` 169.3,
`tmp/pkuseg-home` 90.4, `tmp/pip-cache`, `tmp/pytmp`, `tmp/TalkWithMe/.venv` 46.0.
**Preserve first:** `tmp/TalkWithMe` source+assets (≈20.1 MiB, 21 dirty incl. 8 unique user WAV/JPG assets),
`tmp/omnivoice` source (1.9), `.tmp-fix/` (20.1, unique patched-JS state), the untracked `.agents/` notes,
`tmp/todo-keeper` + `tmp/loop-guard-plugin`. **Never delete `tmp/` wholesale**, and never follow `tmp/pytmp`
symlink loops. The installed app is a separate package; the checkout itself is KEEP.

### 8.3 Legacy prunes — ≈ 655 MiB (owner picks rows)

| Item | MiB | Action / constraint |
|---|---:|---|
| `Kikuta_patch` duplicate ROM/SPC snapshots | ≈ 300 | keep every `.asm/.png/.wav/.md`, original ROM and final build — no git, unique work |
| `PSF-SPU-Player\scratch\trace-cache` | 167.0 | **only after the FFX round closes**; archive or regenerate. Never delete the checkout (live oracle hardcoded in tools/docs) |
| `dsh-custom-backup` | 115.3 | archive bundle + patch off-disk first (holds one ref and one untracked file with no live copy), then delete |
| `Sarah_game\node_modules` + `dist` | 54.1 | `npm install` restores; keep repo/.git/src |
| `_external` (SoundCraft clone) | 13.8 | optional; public, re-clonable |
| `dsh-rename-tools` (`backup/` = user session logs) | 3.4 | archive first |
| `destmodal_obj` build junk + `waveform_to_FM\.tmp` | 1.2 | archive probe source first |
| `B70Test` | 0 | delete |

Keep (never delete): `PSF-SPU-Player` checkout, `helper_sources`, `dsh-plugins` (incl. `dsh-peak-hours`),
`dsh-markdown-viewer`, `Kikuta_patch` non-ROM files, `waveform_to_FM`, `TranslatorTestPyApp`, `Sarah_game`
repo, the harness checkout/.git/`.tmp-fix`/`.agents`/nested clones, and all user data.

---

## 9. Never delete (verified list)

1. **Fixtures**: all 21 sets, especially `FF7PSF` (the user's disc image) and the 819.02 MiB / 1,073 files that
   the 11 junctions point at.
2. **`build-ui`** (canonical, live app PID 57976) and **`dist/8Cetra/`** (what the user runs), plus the 0.8.0
   release zip.
3. **Tracked source**: `core/`, `ui/`, `tests/`, `tools/`, `docs/`, `locales/`, `app/` + `legacy/` (retired but
   tracked and documented), `theme.qss`, `run-cetra.*`, `instruments/`, `sound/`, `wave/`, READMEs/LICENSE.
4. **`.git`** (including the one stash `lead-safety-snapshot-224854-before-repair`) and the tracked work in it.
5. **Scratch provenance**: the 7 quarantine files + `mesen_verify_report.md` + 2 Cakewalk autosaves; the
   cited islands; **`scratch/ct` (hard ctest dependency — `tests/ct_snes.cpp:1545` fails without
   `samples/brr/001.brr`)**; the 4 `tests/snes_sample_transplant.cpp` evidence `.spc` files under
   `scratch/conv/` (soft — the tests skip without them, so they are evidence, not product).
6. **Outside**: `PSF-SPU-Player`, `helper_sources`, `dsh-plugins`, `dsh-markdown-viewer`, `Kikuta_patch`
   non-ROM files, `waveform_to_FM`, `TranslatorTestPyApp`, `Sarah_game` repo, the harness checkout and its
   unique state, and every user-authored file.

---

## 10. Recommended cleanup plan (Tier 1 and repo-only Tier 2 executed; Tier 3 declined; outside-repo items out of scope)

### Tier 1 — **APPROVED AND EXECUTED** (audit estimate 10,892.8 MiB; measured free-space gain 10.08 GiB — §12)

| # | Action | MiB |
|---|---|---:|
| 1 | DONE — Delete the 18 non-canonical `build-*` trees, keep `build-ui` (§3) | **5,916.4** |
| 2 | DONE — Delete `scratch/verify/psf-cache/` | **905.11** |
| 3 | **HELD BACK** — Delete `scratch/update/` test output (e2e/release payloads medium risk) | *467.77 not deleted* |
| 4 | DONE — Remove `scratch/lead/clean-head` with `git worktree remove` | **586.85** |
| 5 | DONE — Delete 85 uncited generated scratch dirs (157.50) + `selftests-workdir` after unlinking 11 junctions (0.58); actual 174.8 + 0.58 | **175.38** |
| 6 | DONE — Delete root clutter, `tools/` ignored junk, repo-root test-output dirs, `Testing/`, `core/tests`, duplicate doc ico (§5) | **53.6** |
| 7 | DONE — Remove the 4 top-level worktrees + `8cetra-clean` clone (§8.1), preserving the 2 nspc files, verify patch and 477 B provenance | **2,804.4** |
| | **Executed total (items 1, 2, 4–7)** | **10,441.8 (10.20 GiB)** |

Optional, not executed: the `8Cetra-bd9cc1b` zip 18.23 and `.mimocode/node_modules` 48.75. (`build-upd` 274.0
was deleted with the other 17 non-canonical trees — its binary is already the shipped `dist/8Cetra/8Cetra.exe`,
and its provenance is duplicated in `dist/8Cetra/README-FIRST.txt`.)

### Tier 2 — repo-only scope, **APPROVED AND EXECUTED** (1,355.5 MiB measured; 1,361.9 MiB free-space gain)

After the owner confirmed all feature rounds are closed, the repo-only Tier 2 subset was executed. The
sibling/legacy prune rows were explicitly ruled out of scope (see §8).

| # | Action | MiB |
|---|---|---:|
| 8 | DONE — `scratch/update` updater end-to-end test output (round closed) | **467.8** |
| 9 | DONE — band B uncited evidence dirs: `lead-verify` 99.7, `bake` 91.2, `lead-round2` 62.5, `crash` 48.4, `lead-landing` 48.1, `lead-ff9audit` 43.5, `ff3fix` 33.5, `lead-ff9` 26.1 | **453.0** |
| 10 | DONE — hash-verified duplicate copies: `nspcaudit/exe3.asm`, two `ff8` 102-trace copies, one `ff8` 908-trace copy | **78.7** |
| 11 | DONE — uncited loose root scratch files: 2,092 of 2,232 deleted; 140 kept (69 doc-cited, 49 song/user formats, 21 notes, 1 live qss) | **356.0** |
| | **Total Tier 2 executed (repo-only)** | **1,355.5** |

**Kept by design:** `workspace-audit-2026-10-19` (50.87, audit provenance), `scratch/conv` evidence remainder
(≈10.8, includes the 4 test-read `.spc`), `_cleanup_quarantine` remainder (≈5.3, provenance/user autosaves),
and the whole band-D INVESTIGATE list (1,678.9: `ctsfx/audit2` 967.2 + `lead/live-continuous.jsonl` 468.8 +
`lead_tmp`, `dq4`, `restore-origins`, …) which was **not** approved for deletion.

### Tier 3 — harness `tmp/` — **DECLINED BY OWNER 2026-10-25**

The owner is still using the TTS/voice experiments under `deepseek-harness\tmp/`; it is left untouched.
The ≈ 11.0 GiB physical reclaim is therefore not part of this cleanup, and nothing outside
`C:\AI_Work\Akao_Sequencer` is to be touched.

### Totals and projections

| Measure | Value |
|---|---:|
| **Tier 1 executed 2026-10-25** | **10,441.8 MiB item sum / +10.08 GiB measured free space** (§12) |
| **Tier 2 (repo-only) executed 2026-10-25** | **1,355.5 MiB item sum / +1.33 GiB measured free space** (§12) |
| Cumulative executed | **+11.41 GiB free space; repo 23,922.1 → 14,928.8 MiB (14.58 GiB)** |
| Tier 3 (declined by owner) | ≈ 11.0 GiB physical — not executed, harness `tmp/` left alone |
| Disk free on C: (measured after Tier 2) | 171.24 GiB → **182.65 GiB** |

Tier 1 + repo-only Tier 2 freed ≈ 11.41 GiB; the repo is now 14,928.8 MiB (14.58 GiB) / 41,237 files, and
every product/fixture/user asset is untouched (verified in §12).

### Optional, not included

- Keep `build-upd` (274.0) until the user closes the running app and `build-ui` is rebuilt from `bd9cc1b`, then
  delete it — or delete now: its binary is already the shipped `dist/8Cetra/8Cetra.exe`.
- Archive the whole of `scratch/` off-disk and delete it: frees further ≈ 12.7 GiB, breaks 505 cited paths
  and the `scratch/ct` hard test dependency.
- `8cetra-clean` may be kept as the last physical trace of docs/140's verification build (337 MiB).

---

## 11. Execution order and safety rules

Steps 1–6 below were executed on 2026-10-25 in this order (with the pre-flight and post-verification checks);
step 7's verification ran; step 8 remains a standing rule. The measured record is in §12. The junction
procedure in §4.7 was followed exactly: the 11 junctions were unlinked non-recursively and the fixtures
verified before the real tree was removed.

1. **Preserve first** (copy + verify bytes/SHA): the 7 provenance files + `mesen_verify_report.md` + 2
   Cakewalk autosaves; the 2 untracked files in `8Cetra-nspc-verify`; optional
   `git -C akseq-verify-tree diff` patch; the 477 B `8cetra-clean` provenance; the
   `workspace-audit-2026-10-19` CSV/md/preserved-worktrees if its scratch copy is deleted; and the test
   dependencies `scratch/ct/samples/brr/001.brr` + 4 `scratch/conv/*.spc` if `scratch/` is to be rotated
   (better: move them into a tracked fixture first).
2. **Commit the missing assets** (§6.1) before/independently of cleanup — this is a repo defect, not a
   deletion item. The working tree should not be left with 29 untracked entries.
3. **Unlink the 11 junctions** in `scratch/selftests-workdir` non-recursively, verify each target fixture is
   intact (FF7PSF 94 files / 711.27 MiB incl. the disc; 1,073 files / 819.02 MiB total), only then delete
   `selftests-workdir` and anything else under `scratch/`. **No wildcard recursive delete across `scratch/`.**
4. **Remove worktrees from the main repo** with `git worktree remove` (never raw deletion), then verify
   `git worktree list` = main only and `git worktree prune --dry-run` is empty.
5. **Delete build trees** in any order after confirming no build process runs; `build-ui` never. If a package
   is wanted, build/package first (never copy a stale exe into `dist`).
6. **Do not touch** PID 57976, `dist/8Cetra/`, fixtures, tracked files, `.git`, or any file an active agent
   claims on `AGENT_CHECKIN.md`.
7. **Verify after execution:** fixture file counts + the FF7 disc present; `git status` back to 0 untracked
   (after the commit); `git worktree list` = main; the app still launches from `dist/8Cetra/8Cetra.exe`
   (no `.cmd` invocation, per AGENTS.md §5); re-measure the repo and record numbers in §12.
8. Never launch a MOTW/SmartScreen-prompting binary, and never invoke `run-cetra.cmd` (AGENTS.md §5).

---

## 12. Execution record

### 2026-10-25 10:26 — Tier 1 (recommended subset) approved and executed

The owner approved the recommended package: **Tier 1 minus `scratch/update/`, plus the §6.1 commit.** Nothing
from Tier 2 or Tier 3 was touched. Deliberately not deleted: `scratch/update/` 467.77 MiB (updater e2e state,
medium risk), `scratch/vol` 0.49 MiB (INVESTIGATE), `scratch/suzukisnes` (0.07 MiB; cited by a 10-24 source
comment), `_cleanup_quarantine`, `workspace-audit-2026-10-19`, `scratch/ct/samples`, the 4
`scratch/conv/*.spc`.

**Pre-flight:** `AGENT_CHECKIN.md` held only this agent's row; the only product process was PID 57976
(`build-ui\ui\akseq-qt.exe`); no ctest/ninja/cmake/msbuild process; 11 junctions confirmed; the full 21-dir
fixture signature was recorded; repo 23,922.1 MiB / 82,286 files; C: 171.24 GiB free. Every deletion target
was re-resolved to a path under `C:\AI_Work`; the 18 build trees were re-checked for reparse points (none);
worktree dirty states were re-verified (2 untracked / 12 modified / clean / clean / clean).

| # | Action | Measured |
|---|---|---:|
| 1 | Committed `ui/8Cetra.rc`, `ui/8Cetra.ico`, `ui/8Cetra.svg`, `FF8PSF/info.txt` and the audit-09 ignore rules — commit **`04b01cf`**, pushed to `origin/main` | 4 files |
| 2 | Preserved 5 files under `scratch/_cleanup_quarantine/preserved-worktrees-2026-10-25/` (2 untracked worktree files, the `akseq-verify-tree` diff patch, 2 `8cetra-clean` provenance files); removed `scratch/lead/clean-head` and the 4 top-level worktrees with `git worktree remove` (force only for nspc-verify/verify-tree); deleted the `8cetra-clean` clone and `B70Test` | 3,391.3 MiB |
| 3 | Deleted the 18 non-canonical `build-*` trees; kept `build-ui` (exe SHA-256 `109E880B…`, unchanged) | 5,916.5 |
| 4 | Deleted `scratch/verify/psf-cache` | 905.1 |
| 5 | Unlinked the 11 junctions non-recursively (`.NET Directory::Delete($p,$false)`), verified targets intact (FF7PSF 94 files / 745,820,466 B, disc present), then deleted `scratch/selftests-workdir`; deleted the 85-dir band-A manifest plus 12 extra uncited sub-1 MiB dirs (actual 174.8 MiB) | 175.4 |
| 6 | Deleted root clutter (51 `*.obj`, `snes_auto_bank.i`, 5 logs, 2 pngs, WAV), the `core/tests` 0-byte file, the four repo-root test-output dirs, `Testing/`, `tools/icon_workbench/{build,cache}`, `tools/**/__pycache__`, and the duplicate `docs/images/8Cetra_desktop_icon.ico` (hash-verified against the now-tracked `ui/8Cetra.ico`) | 53.6 |
| | **Sum of measured item sizes** | **10,441.8 MiB (10.20 GiB)** |

**Measured result**

| Measure | Before | After |
|---|---:|---:|
| Repo (`Akao_Sequencer`) | 23,922.1 MiB / 82,286 files | **16,284.3 MiB / 44,247 files (15.90 GiB)** |
| Root `build-*` trees | 19 / 6,548.8 MiB | **1 (`build-ui`) / 632.4 MiB** |
| Linked git worktrees | 5 | **0 (main only)** |
| `C:\AI_Work` top-level dirs | 20 | **14** |
| Root loose files | 76 / 21.2 MiB | **16** (13 tracked + `akseq-settings.txt`, `test.mid`, `AGENT_CHECKIN.md`) |
| Reparse points under `scratch/` | 11 (junctions) | **0** |
| Disk free on C: | 171.24 GiB | **181.32 GiB (+10.08 GiB)** |
| `git status` entries | 29 untracked | **10 untracked** (docs icon art + 3 tool scripts, deliberately left for review) |

The 10.08 GiB free-space gain vs the 10.20 GiB item sum differs by ≈ 120 MiB from NTFS cluster accounting and
per-directory measurement rounding (the §14 uncertainty); every deleted path was re-resolved before removal.

**Verified after execution:** all 21 fixture dirs are file-count/byte-identical to the pre-flight signature
(FF7PSF 94 files / 745,820,466 B, the 710.5 MiB disc present); no junctions remain under `scratch/`; `git
worktree list` = main only and `git worktree prune --dry-run` empty; `build-ui\ui\akseq-qt.exe` unchanged
(`109E880B…`) and PID 57976 still running from it; `dist/8Cetra/8Cetra.exe` unchanged (`63C22E07…`) with both
zips present; HEAD `04b01cf` is pushed and `origin/main...HEAD` is 0/0; only the expected 10 untracked entries
remain; `scratch/update/`, `_cleanup_quarantine`, `workspace-audit-2026-10-19`, `scratch/ct` and the
`scratch/conv` evidence files are intact.

**Not executed (by owner decision / not approved):** outside-repo legacy prunes and harness `tmp/` (Tier 3 —
the owner is still using those experiments; §8/§10), the band-D INVESTIGATE scratch items (`ctsfx/audit2`
967.2, `lead/live-continuous.jsonl` 468.8, …), `workspace-audit-2026-10-19` 50.87, `scratch/conv` remainder
≈ 10.8, `_cleanup_quarantine` remainder ≈ 5.3, `.mimocode/node_modules` 48.75, and the owner decisions on
icon candidates / PSX research JSONs / `CCPSX` / the optional `8Cetra-bd9cc1b` zip. (`build-upd` was deleted
with the 18 trees; the shipped binary and its provenance remain in `dist/`.)

### 2026-10-25 10:38 — Tier 2 (repo-only) approved and executed

Owner: all feature rounds are closed (bug squashing only), the workspace is `Akao_Sequencer` only, and the
harness `tmp/` is to be left alone. Pre-flight: the board held only this agent's row; only PID 57976 running;
no ctest/ninja/cmake process; no reparse points in the targets; fixture signature recorded.

| # | Action | Measured |
|---|---|---:|
| 1 | Deleted `scratch/update/` (updater end-to-end test output; round closed) | 467.8 |
| 2 | Deleted 8 band-B evidence dirs: `lead-verify`, `bake`, `lead-round2`, `crash`, `lead-landing`, `lead-ff9audit`, `ff3fix`, `lead-ff9` | 453.0 |
| 3 | Deleted 4 hash-verified duplicate copies (re-hashed immediately before deletion): `nspcaudit/exe3.asm`; `ff8/driver/atrace/102-60s-spu.jsonl`; `ff8/audit/traces/102_Balamb_Garden-60.jsonl`; `ff8/audit/traces/908_Choir_Chant-40.jsonl` | 78.7 |
| 4 | Deleted uncited loose root scratch files: 2,092 of 2,232 files; kept 140 (69 doc-cited, 49 song/user formats, 21 Markdown notes, `live_theme.qss`) | 356.0 |
| | **Sum of measured item sizes** | **1,355.5 MiB** |

**Measured result**

| Measure | Before Tier 2 | After Tier 2 |
|---|---:|---:|
| Repo | 16,284.3 MiB / 44,247 files | **14,928.8 MiB / 41,237 files (14.58 GiB)** |
| `scratch/` | ≈ 14,420.8 MiB | **13,065.3 MiB / 29,630 files** |
| Disk free on C: | 181.32 GiB | **182.65 GiB** (+1.33 GiB) |
| Cumulative from audit start | 171.24 GiB | **+11.41 GiB** |

**Verified after Tier 2:** fixture signature unchanged (FF7PSF 94 / 745,820,466 B, disc present); zero reparse
points under `scratch/`; `scratch/ct/samples/brr/001.brr`, the `conv` evidence files and
`mesen_verify_report.md` intact; `scratch/update` gone; PID 57976 still running; `git status` unchanged (10
untracked: 7 docs icon images + the 3 tool scripts). Nothing outside `C:\AI_Work\Akao_Sequencer` was touched.

---

## 13. Root causes and prevention (so it does not regrow)

1. **Enforce one build tree.** Add `tools/clean_builds.ps1` that deletes root `build-*` other than `build-ui`
   after checking no process has an exe under them; add "delete your session tree at round close" to
   AGENTS.md §7. This alone prevented 5.9 GiB.
2. **Close out worktrees.** Add `tools/clean_worktrees.ps1` (`git worktree remove` for every non-main
   registration, preserving untracked files first). Never create worktrees under `scratch/`.
3. **Rotate scratch by class.** `scratch/verify/psf-cache`, `scratch/update`, `scratch/selftests-workdir` and
   `scratch/sfx_export_*` are per-run outputs: delete at round close (junctions unlinked first). Before the
   first rotation, move the two test dependencies into tracked fixtures (`scratch/ct/samples/brr/001.brr` is a
   **hard** read; the four `scratch/conv/*.spc` are soft) and update the test paths. Archive evidence islands
   after their round closes; keep provenance outside them.
4. **Point probe output away from the repo root** (`cl -Fo scratch/...`, and write `snes_auto_bank.i` dumps
   under `scratch/`), so 51 `.obj` do not regrow.
5. **Commit assets when they are added** — the `ui/8Cetra.*` trio would have made a fresh clone unbuildable.
6. **Add the §6.2 ignore rules** and `*.srm`; the repo's file-level fixture policy is otherwise correct.
7. **Stop citing deletable scratch paths as if they were durable** — move the few cited provenance files
   (WAV/PKF/MIDI/report) into `docs/` (tracked) and cite those; 92 cited paths are already missing.

---

## 14. Uncertainties

- **Citation counts** are regex-normalised from `docs/` and can overstate "missing" by ±2% (paths with spaces
  or placeholders truncate). The trend is unambiguous: 505 of 597 current-doc paths resolve today.
- **Harness `tmp/` physical size (11.0 GiB)** is carried from audit 08's file-ID dedupe; today's apparent
  size is identical and six multi-GB hardlink pairs were re-checked as `links=2`, but not all 69k files were
  re-deduped (±2%).
- **Worktree reclaim** is apparent≈physical by spot-check (the FF7 disc copy and the largest build files are
  link-count 1 with distinct file IDs; no reparse points), not a full dedupe.
- `8cetra-clean`'s purpose is inferred from `build-ui/akseq-build-provenance.json` + docs/140; no doc names the
  directory. Its output zip is already rotated out of `dist/`.
- `akseq-verify-tree`'s 12 edits are *superseded by* `b3f39e0`, not proven byte-identical; the optional patch
  makes that reversible.
- `scratch/lead/live-continuous.jsonl` (468.8 MiB) has **no writer** in `tools/`, `core/`, `tests/` — probably a
  harness tool or a deleted script; do not delete until identified.
- `scratch/ctsfx/audit2` (967.2 MiB, 0 citations, newest 10-24) may be the currently-running CT-SFX audit;
  INVESTIGATE, not delete. `scratch/update/` is test output (its writers were found) but its `e2e`/`release`
  payload generator was not, so deleting it is medium risk until confirmed that no update e2e is mid-flight.
  **New this round:** `tests/ct_snes.cpp:1545` hard-reads `scratch/ct/samples/brr/001.brr` — the earlier
  assumption that product code never reads scratch was wrong; that test must pass before and after any
  scratch removal.
- The LFO and FFX rounds are closed (owner, 2026-10-25 — bug squashing only); `lfo/` and the PSF-SPU-Player
  trace-cache are historical evidence, kept but not live work.
- Test counts in §3 are static `add_test` registrations, not a ctest run; `build-midi`'s raw count is 5×
  inflated by the VS multi-config generator (165 distinct).
- Locks are established from process paths + the `build-ui` `LNK1104` log + write times; no handle-level
  enumeration was performed (launching Sysinternals would violate the read-only rule).
- One initial Lead hypothesis was corrected during the audit: the FF7 disc under `selftests-workdir` is
  **not a hardlink** — it is the real fixture reached through a junction (§4.7). Deleting through it would
  have been destructive; that is why the junction procedure is mandatory.
- The tree is live (app running; scratch `update/` recently written); all numbers in §1–§11 are the as-found
  snapshot 10:00–10:45 and will drift.
- **Post-execution state is recorded in §12 and is not folded into §1–§11:** after Tier 1 + repo-only Tier 2,
  repo 14,928.8 MiB / 41,237 files, C: 182.65 GiB free, `git worktree list` = main only, 7 untracked docs
  images. §12 is authoritative for what was removed.
- **Owner scope decisions (2026-10-25):** the workspace is `Akao_Sequencer` only — nothing outside it is to be
  touched (so §8.2–§8.3 are out of scope); the harness `tmp/` is left alone (Tier 3 declined); all feature
  rounds are closed, bug squashing only.
