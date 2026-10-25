# 08 — Workspace cleanup audit: `C:\AI_Work`, 2026-10-19
> **HISTORICAL SNAPSHOT (2026-10-19; verified 2026-10-25): superseded for current state by docs/audits/09-workspace-cleanup-audit-2026-10-25.md. The 10-19 Tier 1 ran as §12 records; Tiers 2-4 in §10 were never executed as written - the 10-25 audit ran a different, repo-only Tier 2, and the owner declined the harness tmp/ tier.**


**Report only. Nothing has been deleted, moved, renamed, built, launched or committed by this audit.**
Deletion is proposed in §10 and requires the owner's approval; §12 records what was executed after that
approval (initially empty).

- **Date:** 2026-10-19, 18:14–18:40 America/Vancouver.
- **Scope:** the whole `C:\AI_Work` directory — all 21 top-level entries, 231,018 files. This extends the
  2026-10-17 audit (`docs/audits/00`–`07`), which covered only the `Akao_Sequencer` working tree.
- **Snapshot caveat:** the main tree was **being written and committed by another session during the
  audit**. HEAD moved `4576638 → 1bec779d → 3731575 → 616d44c → 54c3b72` (18:26:02), the working tree
  went from 37 dirty entries to 8, and `build-ui` was relinked at 18:25. `akseq-qt.exe` PID 48616 (the
  user's running app) is the only product process; no process runs from any linked worktree.
- **Method:** metadata scans (`Get-ChildItem -Recurse -File | Length`), hardlink-aware deduplication
  (NTFS file IDs + `fsutil hardlink list`), junction detection, and read-only git queries. No build,
  ctest, GUI, emulator, or audio file access. No recursive content search under `scratch/`, `dist/`,
  `build*/` or `node_modules/` (AGENTS.md §6a).
- **Units:** this report follows `docs/audits/00-01` and uses **MiB/GiB (1024-based)** as "MB/GB"; the
  harness section converts its decimal-GB figures explicitly.
- **Evidence fragments (full detail, measurements and command appendixes):**
  `docs/audits/08-workspace-evidence/` — `A-main-repo.md`, `B-worktrees.md`, `C-legacy.md`,
  `D-harness.md`, `cross-analysis.md`, `hardlink-analysis.md`. The raw 231,018-row inventory
  (`file-inventory.csv`, 50 MB) stays in `scratch/workspace-audit-2026-10-19/`.

---

## 1. Headline numbers

| Measure | Value |
|---|---:|
| Top-level entries in `C:\AI_Work` | **21** (all directories; no loose files at the root) |
| Files | **231,018** |
| Apparent size (sum of directory entries) | **37.21 GiB** (≈ 39.95 GB decimal) |
| Unique physical size (hardlinks counted once, estimate) | **≈ 28.1 GiB** (≈ 30.2 GB) |
| Hardlink double-counting in the apparent total | **≈ 9.1 GiB** — harness `tmp/` alone is 7.55 GiB of it |
| Tracked source in the main repo | 713 files / 22.73 MiB = **0.16%** of its working tree |
| Disk free before cleanup | 182.4 GiB of 930 GB |

### 1.1 The 21 top-level entries

| Top-level | Files | Apparent GiB | Unique-physical GiB | What it is | Verdict |
|---|---:|---:|---:|---|---|
| `deepseek-harness` | 156,781 | 20.59 | 13.04 | DeepSeek Harness source checkout (dev copy; the installed app is independent) | **KEEP the repo; prune `tmp/` caches (§6)** |
| `Akao_Sequencer` | 59,484 | 13.64 | 12.69 | The product repo (main git worktree) | **KEEP; prune build trees + scratch (§3–§4)** |
| `Akao_Sequencer-hex-verify` | 2,999 | 1.15 | 1.15 | **Git worktree** at `540f304`, with a separate 710.5 MiB copy of the FF7 disc image | **REMOVE** (`git worktree remove`) |
| `8cetra-preview-pkg` | 2,787 | 1.08 | 0.38 | **Git worktree** at `e5f35f8`; package-verification build + 8 logs | **REMOVE** (hardlinked fixtures free nothing) |
| `Kikuta_patch` | 2,518 | 0.35 | 0.35 | Finished 2026-09 SNES ROM-hack ("The Unbreakable Unity"), **no git** | **KEEP; prune duplicate ROM snapshots (~300 MB)** |
| `8cetra-pkg2` | 1,152 | 0.20 | 0.20 | **Git worktree** at `80992b9`; old package build | **REMOVE** |
| `dsh-custom-backup` | 69 | 0.11 | 0.11 | 2026-09-13 backup of the harness custom layer (114.8 MiB git bundle) | **ARCHIVE, then remove** |
| `Sarah_game` | 2,674 | 0.07 | 0.07 | Personal Vite/Three.js game repo (clean, 5 commits, no remote) | **KEEP; prune `node_modules/` (53.6 MiB)** |
| `Akao_Sequencer-verify` | 700 | 0.02 | 0.02 | **Git worktree** at `dab7fc5`, source-only | **REMOVE** |
| `PSF-SPU-Player` | 222 | 0.02 | 0.02 | **Live external oracle** (docs/20): 10+ docs drive its built `psf_spu_trace.exe` / `ff8_pc_trace.exe` | **KEEP — never delete** |
| `_external` | 450 | 0.01 | 0.01 | Pristine clone of SoundCraft (cited in README for the UI-smoothness study) | **REVIEW** (re-clonable) |
| `dsh-rename-tools` | 183 | <0.01 | <0.01 | One-off 2026-10-01 session-title migration; `backup/` is user session-log copies | **ARCHIVE, then remove** |
| `waveform_to_FM` | 839 | <0.01 | <0.01 | User's self-authored waveform→YM2612 FM fitter, no VCS | **KEEP (prune `.tmp/` only)** |
| `dsh-plugins` | 66 | <0.01 | <0.01 | Live harness plugin sources; `dsh-peak-hours` is loaded by absolute path from the active desktop profile | **KEEP — never delete** |
| `destmodal_obj` | 10 | <0.01 | <0.01 | Throwaway probe build for a UI dialog (0.80 MiB of `.obj`/`.exe`) | **ARCHIVE probe source, delete build junk** |
| `TranslatorTestPyApp` | 55 | <0.01 | <0.01 | User's translator extension, no VCS | **KEEP** |
| `helper_sources` | 10 | <0.01 | <0.01 | Donated BRR890 AKAO MML compiler + as-received zip; docs/20 §20.4 external oracle | **KEEP — never delete** |
| `B70Test` | 1 | <0.01 | <0.01 | One 4-byte `test.txt` | **DELETE** |
| `dsh-markdown-viewer` | 16 | <0.01 | <0.01 | Live harness plugin + web-profile `file:` dependency | **KEEP** |
| `dsh-acl-recovery` | 3 | <0.01 | <0.01 | ACL-repair backup/report for `deepseek-harness` (2026-10-01) | **ARCHIVE, then remove** |
| `Akao_Sequencer-acl-recovery` | 3 | <0.01 | <0.01 | ACL-repair backup/report for the product repo (2026-10-04) | **ARCHIVE, then remove** |
| **TOTAL** | **231,018** | **37.21** | **≈ 28.1** | | |

Two things this table makes obvious: **90% of the apparent bytes are the harness checkout and the product
repo**, and **the four "extra workspaces" the user noticed are all git worktrees of the product repo** —
not independent projects.

### 1.2 What changed since the 2026-10-17 audit (repo only)

The 10-17 cleanup did land — `dist/` went from 133 zips to 1 (−1.90 GiB), root `.obj` from 314 to 13,
`LOOPAUDITION/`/`test.cwz`/`PSF/` deleted, ~5.6 GB reclaimed. Two days of new work then added **+7.27 GiB
to the repo** and it is all visible in today's numbers:

| Item | 10-17 | 10-19 | Delta |
|---|---:|---:|---:|
| `scratch/` | 3.01 GiB / 9,421 files | **8.50 GiB / 26,637 files** | **+5.49 GiB / +17,216** |
| Root `build-*` trees | 4 trees / 0.60 GiB | **16 trees / 4.14 GiB** | +3.54 GiB |
| `.git` | 65.4 MiB | **104.3 MiB** (11 worktree registrations) | +38.9 MiB |
| `shots/` | 30 tracked files / 1.80 MiB | **442 untracked files / 31.9 MiB** | +30.1 MiB |
| `docs/` | 4.50 MiB | 6.94 MiB | +2.44 MiB |
| `dist/` | 1.90 GiB / 133 zips | **53.6 MiB / 1 zip** | −1.85 GiB (fixed) |
| FF9/FFAPSX fixtures | — | +24.5 MiB / +0.4 MiB | new |

The repo is **13.64 GiB for 22.73 MiB of tracked source** (0.16%). Build output is now **42.5% of the whole
working tree** (5.79 GiB: 16 root trees + 7 build dirs inside scratch worktrees + micro trees).

---

## 2. The "extra workspaces": 11 git worktrees of one repo

`git worktree list` shows **12 entries: the main tree plus 11 linked worktrees**. Four sit beside the
repo at the top of `C:\AI_Work` (the ones the user saw), six are nested inside the repo's own
`scratch/`, and one is in `%TEMP%`. **All 11 are detached HEADs whose commits are already in `main`**
(`git merge-base --is-ancestor` = yes; 0 commits not in main; the only refs are `main` and
`origin/main`; no stashes; no stale/prunable registrations).

| Worktree | HEAD | Purpose (evidence) | Dirty entries | Real reclaim |
|---|---|---|---|---:|
| `C:\AI_Work\Akao_Sequencer-hex-verify` | `540f304` | hex-viewer Japanese verification; full standalone fixture copy | 8 stale-index "M" (content == HEAD) | **1,181.5 MiB** |
| `C:\AI_Work\8cetra-preview-pkg` | `e5f35f8` | isolated package build/verification; 8 logs (138 KB) | 8 logs + junction | **389.9 MiB** (apparent 1.09 GiB; fixtures are hardlinks) |
| `C:\AI_Work\8cetra-pkg2` | `80992b9` | earlier package build | 0 | **200.2 MiB** |
| `C:\AI_Work\Akao_Sequencer-verify` | `dab7fc5` | source-only verification checkout | 0 | **21.8 MiB** |
| `%TEMP%\akao-base` | `e541351` | 7-day-stale clean checkout | 0 | **64.2 MiB** |
| `scratch/crash/asan-src` | `bc51994` | ASan crash investigation; 2 builds | 2 M + junction | **629.6 MiB** |
| `scratch/verify-r11` | `89ca113` | round-11 verification | junction only | **423.6 MiB** |
| `scratch/verify-head` | `bc51994` | head verification; FF7PSF copy is a **hardlink** to main's | 2 M (== HEAD) + junction | **354.1 MiB** |
| `scratch/verify-r10` | `852732c` | round-10 verification | 0 | **191.9 MiB** |
| `scratch/verify-wt` | `44f5564` | FF8/FF9 import worktree | 4 superseded drafts + 2 untracked | **175.3 MiB** |
| `scratch/verify-final` | `91ff0fe` | final verification | 5 (dirt already in main/history) | **93.4 MiB** |

**No unique commits exist in any worktree; no commit-worthy uncommitted work exists either.** The only
never-committed bytes are superseded drafts whose substance is already in `main` (`07d4942`, `b10c1ef`):
`song_edit.cpp` in `asan-src`/`verify-head`/`verify-final`, and four FF8/FF9-import files in `verify-wt`.
Optional provenance patches can be captured first (cheap, recommended).

**Reclaim: 3.64 GiB total** — 1.81 GiB from the four top-level siblings + `%TEMP%\akao-base`, and 1.82 GiB
from the six nested worktrees (already counted inside the repo's 13.64 GiB). Removing the nested six drops
the repo's unique physical footprint from 12.69 GiB to **10.86 GiB**.

### 2.1 Two traps found (important for whoever executes)

1. **Junctions.** Seven worktrees contain `FF8PSF/`, `FF9PSF/`, `FF123NES/`, `FFAPSX/`, `FFOPSX/`, `PSF/`
   as **NTFS directory junctions into the main repo's fixtures**. A naive recursive delete that follows
   reparse points would walk into `C:\AI_Work\Akao_Sequencer\FF8PSF` etc. and destroy the real fixtures.
   Remove the junction entries first (single-level `rmdir` / `[IO.Directory]::Delete(dir, $false)`) or use
   `git worktree remove`, which does not follow them.
2. **Hardlinked FF7 disc image.** `Final Fantasy VII (Japan) (Disc 1).bin` (710.5 MiB) appears in main,
   `8cetra-preview-pkg`, `Akao_Sequencer-hex-verify` and `scratch/verify-head`. Main + preview-pkg +
   verify-head are **three hardlinks to one physical file**; only `hex-verify` has a second physical copy.
   Removing `hex-verify` therefore frees 710.5 MiB; removing preview-pkg/verify-head frees none of it.

---

## 3. Build trees: 27 CMake trees, 5.79 GiB, 42.5% of the working tree

Sixteen `build-*` trees sit at the repo root (4.14 GiB / 24,299 files), seven more live inside the
scratch worktrees (1.65 GiB), plus four micro trees. **Every root tree has the same CMake configuration**
(Release/Ninja/MSVC 14.51, `AKSEQ_FIXTURE_DIR=FF7PSF`, `BUILD_TESTING=ON`); only `build-asan` differs
(RelWithDebInfo/ASan). The names (`build-alloc`, `build-brr`, `build-enc`, `build-t1`…`build-t8`, …) are
**session labels, not different products**.

| Tree | MiB | Last write | Runnable app exe | Status |
|---|---:|---|---|---|
| `build-ui` | 389.0 | 10-19 18:25 (live) | yes | **CANONICAL — keep** |
| `build-asan` | 519.3 | 10-19 01:55 | yes (ASan) | stale diagnostic; rebuildable |
| `build-lead` | 360.7 | 10-19 08:33 | yes | superseded by `build-ui` |
| `build-t7` | 339.9 | 10-18 21:22 | yes | one-off test matrix |
| `build-t6` | 338.3 | 10-18 21:22 | yes | one-off |
| `build-t5` | 337.3 | 10-18 21:22 | yes | one-off |
| `build-t8` | 332.4 | 10-18 20:50 | yes | one-off |
| `build-t4` | 329.3 | 10-18 21:22 | yes | one-off |
| `build-ps1` | 222.2 | 10-19 18:14 | no | **recently active — wait for idle** |
| `build-t3` | 192.4 | 10-18 21:22 | no | one-off (tests only) |
| `build-t2` | 186.3 | 10-18 21:22 | no | one-off |
| `build-t1` | 186.1 | 10-18 21:20 | no | one-off |
| `build-alloc` | 176.7 | 10-18 14:06 | no | one-off (103 test binaries) |
| `build-enc` | 124.1 | 10-18 13:47 | no | one-off |
| `build-tbl` | 107.1 | 10-19 18:06 | no | **recently active — wait for idle** |
| `build-brr` | 100.4 | 10-19 18:05 | no | **recently active — wait for idle** |
| **Total (16)** | **4,241.3** | | 8 app exes | |

**Why they multiplied:** each workstream/session configured its own tree rather than sharing `build-ui`,
and one experiment created the eight-tree `build-t1`…`t8` matrix. The previous audit's "one build tree"
bar is not enforced by anything; `verify_both.ps1` builds additional trees by design.

Hazards: **8 of 16 trees contain a runnable, different `akseq-qt.exe`** — exactly the wrong-binary trap
AGENTS.md §5 records (the user runs `dist\8Cetra\8Cetra.exe`/`build-ui`; an older exe in another tree
looks identical). Three trees were written 15–23 minutes before this snapshot by a live session, and
`build-ui` is in use by the running app (PID 48616).

**Reclaim: 3.76 GiB** by keeping `build-ui` and deleting the other 15 (including `build-asan`, which is
rebuildable in minutes). If the ASan tree is wanted for ongoing memory work, keep it and reclaim 3.25 GiB.

`dist/` does **not** need your attention: the 10-17 rotation is enforced by `package_dist.ps1` (it prunes
every older zip after a package verifies). Today it holds exactly the current zip (15.61 MiB), its
`.sha256`, the portable folder (36.4 MiB) and 1.6 MiB of old verification shots/report.

---

## 4. `scratch/`: 8.50 GiB, 26,637 files — evidence, not product

`scratch/` is gitignored and **nothing in CMake, `ctest`, `core/`, `ui/` or the packaged app reads it**.
It is 8.50 GiB, up from 3.01 GiB on 10-17. Composition:

| Area | MiB | What it is | Current docs cite it? |
|---|---:|---|---|
| `ff8/` | 1,329 | FF8 bank/driver/sequence traces | 114 |
| `lfo/` | 1,292 | LFO measurement traces/logs (**still being written today**) | 14 |
| `verify-head/` (worktree) | 1,050 | linked worktree + build | 0 |
| `crash/` | 662 | ASan worktree + repro PSFs/logs | 0 |
| `ff5/` | 586 | FF5 A/B, trace, tempo evidence | 59 |
| `ff6/` | 423 | FF6 evidence | 91 |
| `verify-r11/` (worktree) | 414 | linked worktree + build | 0 |
| `lead/` | 373 | lead-session traces (`ff5_voice_pitch.jsonl` 150.6 MiB) | 35 |
| `verify/` | 362 | old verification data (`psf-cache/` 328.4 MiB is generated renders) | 10 |
| `ff9alloc/` | 246 | FF9 allocator probes | 8 |
| `nes/` | 193 | NES evidence | 22 |
| `verify-r10/` (+ r11 etc.) | 187 | linked worktree + build | 0 |
| `verify-wt/` (worktree) | 171 | linked worktree + build | 0 |
| `ff7export/`, `lead-verify/`, `ff9audit/`, `ff9/`, `mcp/`, … | ~600 | probe outputs | some |
| loose root files (`.wav`, `.exe`, `.jsonl`, …) | ~123 | one-shot renders/probes | — |

File types: **`.jsonl` 3.04 GiB, `.bin` 0.85, `.obj` 0.66, `.log` 0.56, `.json` 0.49, `.wav` 0.49**
— about 6.4 GiB of it is machine output nobody reads by hand.

**Citation audit:** 49 of 78 current docs cite `scratch/`; 558 distinct strings reduce to 421 distinct
paths, of which **322 exist today and 99 are already missing** (the evidence trail is already partly
broken). The cited islands are `ff8/` (114 citations), `ff6/` (91), `ff5/` (59), `lead/` (35), `nes/` (22),
`lfo/` (14), `ff9alloc/` (8), `ff9audit/` (8), plus `mesen_verify_report.md` (9–12 citations).

**The provenance files now live inside the deletion candidate.** The 10-17 cleanup moved the three WAVs
that shipped headers/tests cite as measured-constant provenance (`kick.wav`, `tifavibrato.wav`,
`cello_comparison_vibrato.wav` + their `.pkf` files, 7.29 MiB total) into
`scratch/_cleanup_quarantine/root-audio-2026-10-17/`, and the user's own reference MIDIs into
`scratch/reference-midi/`. **Extract these 7 files before archiving or deleting any of `scratch/`.**

**Recommendation:** archive the whole tree between rounds (it is reproducible evidence with a documented
paper trail, not product), or cull the ~4.5 GiB of generated jsonl/log/bin/wav renders that current docs
do not cite while keeping the cited islands and the provenance files. Do not delete `lfo/` while the LFO
round is open. Deleting `scratch/` wholesale is *possible* (no code reads it) but breaks the reproduction
trail of 49 current docs — a deliberate medium/high-risk choice, not a free win.

---

## 5. Root clutter: small now, but regrowing

32 files / 4.28 MiB at the repo root (down from 336/123.60 MiB after the 10-17 cleanup):

- **13 `*.obj` (3.30 MiB)** created 10-18/10-19 after 314 were deleted — compile probes still write
  object files into the repo root. Regenerable, safe to delete; the leak will recur without a policy fix.
- Tracked 12 files (0.07 MiB): `.gitignore`, `.ignore`, `AGENTS.md`, `CMakeLists.txt`, READMEs, LICENSE,
  `theme.qss`, `run-cetra.*`, `FF6-IMPLEMENTATION-PROMPT.md` — keep.
- Ignored: `FF6_flute_CARTRIDGE_looped.wav` (0.37 MiB, left behind on 10-17 because a process held it
  open), `FF7 999 Unused_edited.spc` (0.06 MiB export), `akseq-settings.txt`, `test.mid`.
- **Untracked and NOT ignored (a `git add -A` hazard):**
  `Auto-save Copy of fierce_example_repeat mid.cwp` (276 KB, **new Cakewalk autosave — user data**;
  hash differs from the quarantined 10-17 copy), `ff9map.png` (byte-identical to `shots/ff9map.png`),
  `preferences.png` (uncited screenshot).

Recommendation: delete the 13 `.obj` + root `.spc` + duplicate `ff9map.png` (~3.4 MiB), move the Cakewalk
autosave to `scratch/_cleanup_quarantine/` (do not delete — it is user data), and put the probes'
output directory under `scratch/` so objects stop regrowing.

`shots/` (31.9 MiB, untracked since G-02) has grown past the documented set: 267 files / 16.97 MiB are
`vu-pixels/` probe dumps; prune uncited probe output and keep the ~15 files current docs point at
(~25 MiB reclaim, docs links to some already-missing paths stay broken either way).

---

## 6. `deepseek-harness`: 20.59 GiB apparent, 13.04 GiB physical — `tmp/` is 91% of it

This is the **largest entry in `C:\AI_Work`**, and it is a source checkout of the DeepSeek Harness
(0.1.5-rc.2, branch `feat/web-estimated-completion-bar`). The installed app that runs this session is a
**separate, newer packaged build (0.2.1-rc.2) and does not depend on this checkout** — verified from
process paths and the checkout's own launcher note.

| Child | Apparent | Physical if deleted | What it is |
|---|---:|---:|---|
| `tmp/` | 18.54 GiB (19.91 GB) | **11.04 GiB (11.85 GB)** | TTS/voice experiment caches: uv-cache + omnivoice venv (torch+CUDA, 8.23 GB physical together), hf-cache OmniVoice model blobs (3.27 GB), whisper (0.18 GB), spaCy data, two nested clones |
| `node_modules/` | 1.46 GiB | **0.076 GiB** | 1.44 GB of it is hardlinked into `%LOCALAPPDATA%\pnpm\store` (shared, stays) |
| `.git/` | 334 MiB | 334 MiB | History — do not touch |
| `packages/` + `website/` + `apps/` | 0.18 GiB | 0.18 GiB | Tracked source (~43 MiB) + generated `lib/`/`dist/` builds |
| `.tmp-fix/` | 20.1 MiB | 20.1 MiB | **Unique patched-JS debug state — do not delete** |
| `.agents/`, `snapshots/`, `docs/`, `scripts/`, configs | ~28 MiB | ~28 MiB | Tracked source / test fixtures — keep |

The apparent 20.59 GiB is inflated by **8.11 GB of hardlink double-counting** (28,946 files where
`tmp/uv-cache` and `tmp/omnivoice/.venv` are the same physical data — proven with `fsutil hardlink list`;
e.g. `dnnl.lib` 2.33 GB exists once, under two names). **`tmp/` physical is 11.85 GB, not 19.91 GB.**

**Uncommitted work must not be discarded:** 12 modified tracked files (+74/−26 lines) in
`packages/session/session-title-llm/`, six `apps/cli` expected-output fixtures and one snapshot — the
newest source edit is 2026-10-17, i.e. active. Also inside `tmp/` are two nested clones with local edits
(`TalkWithMe`, 12 modified files; `omnivoice`, `uv.lock` modified) — preserve those source trees if
`tmp/` is culled.

**Safe reclaim: ~11.9–12.1 GB decimal (≈ 11.1–11.3 GiB)**, split into: `tmp/` caches/venvs 11.85 GB
(11.04 GiB, requires owner sign-off because of the nested clones), build outputs 148.2 MB, in-tree
`node_modules`/`.pnpm-store` share 100.1 MB. Do **not** delete the checkout itself, `.git`, `.tmp-fix/`,
the untracked `.agents` notes, or the two nested clone source trees. Counting the 1.44 GB that is
hardlinked to the user-level pnpm store as in-tree reclaim would be wrong.

---

## 7. Legacy projects and small folders: 590 MiB, ~492 MiB reclaimable

Full detail in `08-workspace-evidence/C-legacy.md`. The important split is "looks old" vs. "nothing else
has a copy":

| Folder | MiB | Verdict | Reclaim |
|---|---:|---|---:|
| `Kikuta_patch` | 361.4 | **KEEP-BUT-PRUNE.** Finished (2026-09-05) SNES ROM hack, **no git**; all source/notes/art/recordings are unique. Reclaim is only duplicated ROM/SPC snapshots in `backups/` (133 files, 271.8 MiB), 15 diagnostic ROMs in `builds/` (32.5 MiB) and 7 intermediate ROMs in `history/` (12.2 MiB) | **≈300 MiB** |
| `dsh-custom-backup` | 115.3 | **ARCHIVE-BEFORE-DELETE.** 114.8 MiB git bundle of the harness custom layer mostly superseded, **but it holds one ref the live repo no longer has** and an untracked file with no live copy | ≈115 MiB (after archive) |
| `Sarah_game` | 73.9 | **KEEP-BUT-PRUNE.** Clean personal repo; `node_modules/` rebuilt by `npm install` | **53.6 MiB** |
| `_external` (SoundCraft) | 13.8 | **REVIEW.** Pristine, re-clonable public clone cited in README | 13.8 MiB (optional) |
| `PSF-SPU-Player` | 16.9 | **KEEP — never delete.** Live oracle; tools hardcode the path, 10+ docs cite its built exes; unique uncommitted MCP/tracer work | 4.5 MiB cache only |
| `dsh-rename-tools` | 3.4 | **ARCHIVE-BEFORE-DELETE** (one-off, already applied; `backup/` is user session history) | 3.4 MiB |
| `destmodal_obj` | 0.9 | Delete `.obj`/`.exe`/`moc` (0.80 MiB); archive probe source + `instdest-ff8.png` | 0.8 MiB |
| `waveform_to_FM` | 2.5 | **KEEP** (user's own tool, no VCS); prune `.tmp/` | 0.4 MiB |
| `dsh-plugins` / `dsh-markdown-viewer` | 1.5 | **KEEP — live plugins**, `dsh-peak-hours` loaded by absolute path from the active profile; web profile `file:` deps | ~0 |
| `helper_sources` | 0.3 | **KEEP — never delete** (docs/20 external oracle) | 0 |
| ACL-recovery pair | 0.1 | Archive JSON/report, delete restore `.ps1` | ~0.1 MiB |
| `B70Test` | 0.0 | **DELETE** (4 bytes) | 0 |
| `TranslatorTestPyApp` | 0.3 | **KEEP** (user's own, no VCS) | 0 |

**Never delete (unique, no other copy):** the whole `PSF-SPU-Player` checkout including its untracked
tracer/MCP sources and built exes; `helper_sources`; all non-ROM `Kikuta_patch` files (logo artwork, nine
WAV recordings, `.asm` sources, 200+ probe scripts, original ROM, final build, handoff docs); the two
nested clones in harness `tmp/`; `dsh-plugins` + `dsh-markdown-viewer`; `dsh-custom-backup`'s bundle and
patches; `dsh-rename-tools/backup/` session logs.

---

## 8. Cross-cutting scratch census (whole `C:\AI_Work`)

| Extension | Files | Size |
|---|---:|---:|
| `.dll` | 812 | 10.14 GiB (99% harness venv/torch + Qt deploy copies) |
| `.lib` | 439 | 6.46 GiB (mostly torch static libs + MSVC build trees) |
| `.bin` | 636 | 3.08 GiB (FF7 disc images ×4 names, 2 physical; FF6 oracle) |
| `.jsonl` | 894 | 3.07 GiB (scratch traces + wrapper logs) |
| `.obj` | 5,654 | 2.68 GiB (build trees) |
| `.log` | 1,141 | 563 MiB (build/test logs in build trees, worktrees and scratch) |
| `.wav` | 2,253 | 541 MiB (scratch renders + audition sets) |
| `.exe` | 2,574 | 1.82 GiB (build trees, harness tools, probes) |

- **Hardlink-corrected duplication:** logical duplicate bytes >2 MiB total **10.78 GiB**, but real
  physical duplication is only **2.32 GiB** — dominated by the second FF7 disc copy (710.5 MiB), Qt
  deploy DLLs copied into each build tree (~1.2 GiB), and build-tree `.lib`/`.obj` repeats; the harness
  venv/uv-cache "duplicates" are hardlinks and free nothing until both sides are deleted.
- **Scratch-named loose files:** 2,506 files / 757 MiB in the main repo (logs 563 MiB, probes, `.bak`),
  77 files / 31.7 MiB in Kikuta backups, trivial elsewhere.
- **Age profile:** the repo is 75% newly written (10-13 Oct 19: ~10.47 GiB); the harness is 96% older
  than 10-13 (Sept 10 model caches). The legacy folders are weeks-to-months old, untouched.

---

## 9. What must never be deleted (verified list)

1. `Akao_Sequencer` main worktree — active repo, uncommitted feature work; **do not run git write
   commands in it** (no reset/checkout/clean/stash) on account of this cleanup.
2. Fixtures: `FF7PSF/` (711 MiB, product input + the user's disc image), `FF8PSF/`, `FF9PSF/`,
   `FF4SNES/`, `FF5SNES/`, `FF6SNES/`, `FF123NES/` and the tracked JSON/TSV data.
3. `build-ui` (the one canonical build tree; the running app uses it).
4. `docs/`, `locales/`, `shots/` files cited by docs, `theme.qss`, tracked files generally.
5. The 7 provenance files now under scratch (`_cleanup_quarantine/root-audio-2026-10-17/` and
   `reference-midi/`), and `scratch/mesen_verify_report.md`.
6. `PSF-SPU-Player` (source + `source/build/mingw32-release`) and `helper_sources`.
7. `dsh-plugins` (especially `dsh-peak-hours`), `dsh-markdown-viewer`.
8. `Kikuta_patch` non-ROM files, `waveform_to_FM`, `TranslatorTestPyApp`, `Sarah_game` repo/src/history.
9. `dsh-custom-backup` bundle/patches/untracked, `dsh-rename-tools/backup/` (archive, then delete).
10. deepseek-harness: the checkout itself, `.git`, tracked working tree, the 12 modified files, the 3
    untracked `.agents` notes, `.tmp-fix/`, and the two nested clone source trees inside `tmp/`.
11. The user's Cakewalk autosave at the repo root (move, don't delete).

---

## 10. Recommended cleanup plan (requires approval)

Ordered by bytes per unit of risk. Sizes are unique-physical GiB unless noted.

### Tier 1 — safe now, no data judgement (~8.0 GiB)

| # | Action | Reclaim | Notes |
|---|---|---:|---|
| 1 | Remove all 11 git worktrees (§2), after saving two optional draft patches and the 8 preview logs | **3.63 GiB** | `git worktree remove`; unlink junctions first; commits are all in main |
| 2 | Delete 15 non-canonical `build-*` trees, keep `build-ui` | **3.76 GiB** | Wait until the live session idles: `build-ps1`/`build-tbl`/`build-brr` were touched 15–23 min ago; `build-ui` is in use |
| 3 | Delete `scratch/verify/psf-cache/` (generated PSF renders) | 0.32 GiB | Regenerable |
| 4 | Delete root regrown `.obj` (13), root `.spc` export, duplicate `ff9map.png`; move Cakewalk autosave to quarantine | ~0.004 GiB | User data moved, not deleted |
| 5 | Delete old `dist/shots/` + `dist/VERIFICATION-REPORT.md`; prune uncited `shots/vu-pixels/` and stale round shots | ~0.03 GiB | Keep the ~15 files docs link |
| 6 | Harness build outputs (148 MB) + in-tree `node_modules`/`.pnpm-store` share (100 MB) | ~0.24 GiB | `pnpm install`/`pnpm run build` restores; does not touch tmp or git state |
| 7 | Empty leftover dirs `PSF/`, `test/`, `FFOPSX/` (0 bytes) | 0 | After junctions removed |

### Tier 2 — biggest win, owner sign-off needed (~11.0 GiB)

| # | Action | Reclaim | Trade-off |
|---|---|---:|---|
| 8 | Delete harness `tmp/` caches and venvs (`uv-cache` + `omnivoice/.venv` together, `hf-cache`, `whisper`, `pkuseg-home`, loose probes), **preserving** `.tmp-fix/`, the untracked `.agents` notes, `tmp/TalkWithMe` and `tmp/omnivoice` source trees | **≈ 11.0 GiB** | Re-download ~11.8 GB + rebuild the torch/CUDA venv if those experiments are needed again |

### Tier 3 — legacy prune (~0.36 GiB direct; +0.12 GiB if the backup is archived off this disk)

| # | Action | Reclaim |
|---|---|---:|
| 9 | `Kikuta_patch`: delete duplicated ROM/SPC snapshots only (backups 260 MB, diagnostic ROMs 30.5 MB, intermediate ROMs 12 MB); keep every `.asm`/`.png`/`.wav`/`.md`/original ROM/final build | ≈ 300 MiB |
| 10 | `Sarah_game`: delete `node_modules/` (53.6 MiB) and `dist/` | ≈ 54 MiB |
| 11 | `PSF-SPU-Player/scratch/trace-cache/`, `waveform_to_FM/.tmp/`, `destmodal_obj` build junk, ACL restore scripts, `B70Test` | ≈ 6 MiB |
| 12 | Archive `dsh-custom-backup` bundle+patches and `dsh-rename-tools/backup/`, then remove the folders | ≈ 118 MiB (off this disk) |

### Tier 4 — `scratch/` evidence (5.7 GiB after the worktree removals; pick one)

- **Keep as-is** — preserves the reproduction trail of 49 docs; costs 5.7 GiB.
- **Cull uncited generated data** (jsonl/log/bin/wav renders >30 days old or with zero doc citations,
  excluding `lfo/` while its round is open) — ~4.5 GiB, medium risk to the evidence trail.
- **Archive the whole tree to another disk** — 5.7 GiB freed here, trail preserved elsewhere.
- **Delete it all** — 5.7 GiB, but breaks 322 existing cited paths and destroys nothing the product reads.

### Not reclaimable without deleting something you need

- `FF7PSF`/`FF8PSF`/`FF9PSF`/FF4-6/NES fixtures (~0.83 GiB) — product data.
- `build-ui` (389 MiB) — canonical build tree.
- `deepseek-harness` source + `.git` (~1.5 GiB after tmp/build pruning) — the developer's checkout.
- `PSF-SPU-Player`, `helper_sources`, live plugins, Kikuta source/art/recordings — unique.

**If Tiers 1–3 are executed: ≈ 19.4 GiB reclaimed, `C:\AI_Work` goes from ≈ 28.1 GiB physical to ≈ 8.7 GiB.
Adding the cull or the archive of Tier 4 (5.7 GiB of scratch after worktree removal): ≈ 25 GiB
reclaimed, leaving ≈ 4 GiB.**

---

## 11. Root causes and prevention (so this does not regrow)

1. **One build tree is written policy but nothing enforces it.** Every session configures its own tree.
   Suggest a `tools/clean_builds.ps1` that removes root `build-*` dirs other than `build-ui` after
   asserting they are not locked/held by a running process, and a line in AGENTS.md §7: "delete your
   session build tree when the round closes".
2. **Verification worktrees are never removed.** `git worktree add` is cheap; cleanup is not automatic.
   Suggest: after a verification round, `git worktree remove` + `git worktree prune`; never create
   worktrees under `scratch/` unless they are removed at round end (they are also why `.git` grew 65→104 MiB).
3. **`scratch/` is an append-only evidence dump.** Keep it, but archive it between rounds and keep
   provenance assets (the 7 WAV/MIDI files) outside it; 99 of its cited paths are already missing.
4. **Root `.obj` leak:** probes compile into the repo root. Point their `-Fo`/CMake output at `scratch/`.
5. **Fixture prunes are undocumented:** FF6SNES lost 80 `.spc` files (166→86) and FF5SNES lost its 40
   audition WAVs between audits while tracked audition manifests remain. Decide the policy once and
   record it (tests may now SKIP; a normal `ctest` run should confirm).
6. **Harness `tmp/` model caches:** 11.85 GB of re-downloadable data from 2026-09-10. A one-line
   cleanup command (or a documented "tmp is disposable" policy) would have prevented the biggest item.
7. **`shots/` is untracked but docs cite it** — decide whether evidence screenshots live in
   `docs/images` (tracked) and prune the rest.

---

## 12. Execution record

### 2026-10-19 20:04–20:07 — **Tier 1 approved and executed**

The owner approved **Tier 1 only** ("just do tier 1"). Nothing from Tiers 2–4 was touched. Every deletion
was resolved and checked to be under `C:\AI_Work\Akao_Sequencer` (or the two explicitly named external
worktree paths); the worktree fixture **junctions were unlinked before any removal**, so no recursive
delete could follow them. Preserved first (in `scratch/workspace-audit-2026-10-19/preserved-worktrees/`,
13 files): both draft patches from `asan-src` and `verify-wt`, `verify-wt`'s two untracked files, and the
8 `preview-pkg` verification logs.

| Tier-1 item | What was done | Apparent size removed |
|---|---|---:|
| 11 git worktrees | Junctions unlinked, then `git worktree remove` (forced only where dirty). `git worktree list` now shows **only main**; `prune --dry-run` is clean. `%TEMP%\akao-base` removed too. | 5.04 GiB apparent / **3.64 GiB physical** |
| 15 non-canonical build trees | `build-alloc`, `build-asan`, `build-enc`, `build-lead`, `build-t1`…`build-t8` deleted by this run (**3,422.6 MiB / 19,016 files**). `build-brr`, `build-ps1`, `build-tbl` were already absent by execution time (removed outside this cleanup), so only `build-ui` remains. | 3.34 GiB this run |
| `scratch/verify/psf-cache/` | Deleted (generated PSF renders) | 328.44 MiB |
| Root clutter | 13 regrown `*.obj`, `FF7 999 Unused_edited.spc`, byte-identical `ff9map.png` deleted; user's new Cakewalk autosave **moved** to `scratch/_cleanup_quarantine/root-clutter-2026-10-19/` (not deleted) | 3.45 MiB |
| `dist/` extras | `dist/shots/` and the old `dist/VERIFICATION-REPORT.md` deleted (zip rotation left untouched) | 1.60 MiB |
| `shots/` probe dumps | Uncited probe output in `vu-pixels/`, `round87/`, `round87b/`, `round4/`, `lead-vu/` deleted file-by-file against a docs-citation set; cited files (e.g. `leakmap.py`, `map.png`) kept | 18.37 MiB |
| Empty dirs | `PSF/`, `test/`, `FFOPSX/` removed (0 bytes; their worktree junctions were already unlinked) | 0 |
| Harness build outputs + installs | `packages/**/lib`, `vendor/*/lib`, `website/.dist`+`.generated`, `apps/web/dist`, `*.tsbuildinfo`, `coverage/`, `.dsh-build/` deleted after confirming each is gitignored/tracked-free; root `node_modules/` and `.pnpm-store/` removed (regenerable). `.tmp-fix/`, `.agents/` notes, `.git`, tracked source and the 12 modified files untouched. | 1,666 MiB apparent / **≈0.24 GiB physical** (node_modules was mostly hardlinked to the user pnpm store) |

**Measured result (metadata scan, 20:06):**

| Measure | Before Tier 1 | After Tier 1 |
|---|---:|---:|
| `C:\AI_Work` total, apparent | 37.21 GiB / 231,018 files | **26.55 GiB / 112,864 files** |
| `C:\AI_Work` top-level entries | 21 | **17** |
| `Akao_Sequencer` | 13.64 GiB, 16 root build trees | **7.01 GiB, only `build-ui`** |
| Git worktrees of the repo | 11 | **0 (main only)** |
| `deepseek-harness` | 20.59 GiB apparent | 18.96 GiB apparent (only build outputs/node_modules pruned; `tmp/` untouched) |
| Disk free on C: | 182.43 GiB | **189.62 GiB (+7.19 GiB)** |

Verified after execution: all fixtures intact (`FF7PSF` disc image present, FF8PSF/FF9PSF/FF123NES/FFAPSX/
FF4-6SNES directories present); main HEAD unchanged at `2ddc618` with the other session's six untracked
files untouched; harness `git status` unchanged at 19 entries (12 modified tracked files preserved, not
discarded); no `akseq-qt`/build processes were running; nothing outside `C:\AI_Work` was modified.

Notes and deviations: the summed deletion estimates are ≈7.56 GiB physical vs +7.19 GiB actual free-space
change (NTFS cluster accounting, the hardlinked `node_modules`, and drift from the concurrent session);
`build-brr`/`build-ps1`/`build-tbl` (~430 MiB) had already been removed before this run and are not counted
as ours; `packages/**/lib` was one directory level deeper than the audit's one-level estimate and was
therefore deleted in the run as well (57.9 MiB). **Remaining: Tier 2 (harness `tmp/`, ≈11.0 GiB), Tier 3
(legacy prune, ≈0.36 GiB) and Tier 4 (scratch evidence, 5.7 GiB) are not executed.**

### 2026-10-19 20:20 — post-Tier-1 follow-ups (shots, tools caches, ACL-recovery folders)

Owner follow-up: "the shots folder can probably be moved to the scratch folder… what is up with the tests
folder? and the tools?" Actions taken after answering that question with evidence:

- **`shots/` moved to `scratch/shots/`** — 142 files / 14.25 MiB (all untracked/ignored evidence; 0 tracked),
  with the pre-existing `scratch/shots/map.png` renamed to `map-2026-10-16.png`. Twelve references in five
  current docs (`81`, `85`, `87`, `88`, `89`) and one in `docs/STATE.md` were updated from `shots/…` to
  `scratch/shots/…`; every cited screenshot path was verified to resolve at the new location. The root
  `shots/` folder is gone. Historical docs (`docs/archive/`, `docs/audits/00-07` and the evidence fragments)
  keep their original `shots/` paths as dated snapshots.
- **`tools/` generated artifacts pruned** — 2.48 MiB removed: 123 `__pycache__/*.pyc` files (1.80 MiB),
  `tools/ff5/diagnostics/ff5_dump.exe` (672 KiB) and `tools/ff5/diagnostics/_logs/` (5 logs, 29 KiB). All
  were gitignored build/measurement output; **zero ignored files remain under `tools/`**. The 170 tracked
  tool sources (170 files after the prune) were left untouched, as were the 3 untracked scripts belonging
  to the concurrent session.
- **`tests/` left untouched by design** — it is 122 tracked source files (118 `.cpp`), and `ctest -N` in
  `build-ui` lists **127 registered tests including 9 `gate_` tests**; the 3 `.cpp` files that look
  unregistered (`spu_gauss`, `spu_rate`, `spu_hardware`) are registered through a `foreach` loop at
  `tests/CMakeLists.txt:609`. There are no orphan test sources. `tests/` is product verification source,
  not scratch.
- **ACL-recovery artifact folders archived and removed from the workspace root** —
  `C:\AI_Work\Akao_Sequencer-acl-recovery` and `C:\AI_Work\dsh-acl-recovery` (three files each: original
  DACL backup JSON, the generated restore `.ps1`, and the JSONL repair audit trail; 112 KB total) were
  copied to `scratch/_cleanup_quarantine/acl-recovery-2026-10-19/` and the top-level folders removed.

After the follow-ups: `C:\AI_Work` has **15 top-level entries** (was 17 after Tier 1, 21 before); the repo
is 7.006 GiB / 24,340 files with `tests/` 3.27 MiB, `tools/` 2.14 MiB, `scratch/shots/` 14.28 MiB and no
root `shots/`.

---

## 13. Uncertainties

- The tree was changing during the audit (HEAD moved five times; `build-ui` relinked at 18:25); all
  counts are one snapshot ≈ 18:15–18:30 with roughly ±0.1% drift.
- Unique-physical sizes are hardlink-corrected for the measured large groups; sub-2 MiB hardlink groups
  were not individually enumerated, so totals carry a small uncertainty.
- The FF7 disc copy inside `scratch/verify-head` was not hash-compared (it is hardlinked to main's own
  file, so it cannot differ without also changing main's).
- Whether the FF5/FF6 fixture prunes cause test SKIPs is **not verified** — this audit ran no ctest.
- `_external/soundcraft` and `dsh-custom-backup` disposal are owner judgement calls; archiving the
  dsh bundle off-disk is the only way that row becomes real reclaim.
