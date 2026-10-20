# B - Git worktree audit (registered worktrees of Akao_Sequencer)

Audit date: 2026-10-19, read-only, metadata only. Repo: `C:\AI_Work\Akao_Sequencer`
(`main` HEAD at audit close: `616d44c4b55714411b7d346f636bb8ae897e0be1`, "chore(tests): register the measured-law gate, and nothing else", 2026-10-19 18:16:46 -0700).

Task reference HEAD `4576638` was already stale when the audit started: main was `1bec779d`,
then `3731575`, then `616d44c` while the audit ran. `4576638` is verified to be an ancestor of the
current main, so both references give the same answer for every worktree.

Units: MiB / GiB = 1024-based. "Measured" = sum of file lengths under that path (metadata scan),
corrected where noted for junction traversal and hardlinks.

## 0. Bottom line

1. **No worktree holds commits that are not in main.** All 11 linked worktrees are detached HEADs;
   every HEAD is an ancestor of main (`git merge-base --is-ancestor` = 0) and
   `git rev-list --count <main>..<HEAD>` = 0. `refs/heads/main` and `refs/remotes/origin/main`
   (both at `616d44c`) are the only refs in the repository; there are no other branches, no tags,
   no stashes. Nothing is unmerged or unpushed.
2. **No worktree holds commit-worthy uncommitted work.** The only never-committed bytes are
   superseded drafts whose substance is already in main (section 5):
   - `scratch/crash/asan-src`: `core/src/edit/song_edit.cpp` draft (56 insertions, 17 deletions) of
     the PSF-export heap-overflow fix, already committed in main as `07d4942` (the measured
     overflow comment in that draft is present verbatim in main's committed file).
   - `scratch/verify-wt`: FF8/FF9-import drafts of 4 files (`akao_ff8_import.cpp`,
     `akao_ff9_import.cpp`, `tests/CMakeLists.txt`, `tests/ff8_import.cpp`), later committed in
     main as `b10c1ef` / `07d4942`; the draft's markers are present in main's committed files.
   - `8cetra-preview-pkg`: 8 untracked verification logs, 138,164 bytes total - the only bytes
     worth copying before deletion, and only if the package-verification record is wanted.
3. **Reclaim** (junction- and hardlink-corrected):
   - four top-level sibling workspaces: **1,793.4 MiB** (1.75 GiB) - the four the user is worried about;
   - plus `%TEMP%\akao-base`: 64.2 MiB; combined top-level reclaim **1,857.7 MiB** (1.81 GiB);
   - six worktrees nested inside main's `scratch/`: **1,868.0 MiB** (1.82 GiB), which is additional
     space but already counted inside main's 13.64 GiB measurement, so it is reported separately;
   - all 11 together: **3,725.7 MiB (3.64 GiB)**;
   - main tree after all 11 removals: **11,121.8 MiB (10.86 GiB)**, down from 12,989.8 MiB
     (12.69 GiB) of unique physical data now.
4. **Biggest trap: hardlinked FF7 disc image.** `Final Fantasy VII (Japan) (Disc 1).bin`
   (744,974,832 B = 710.5 MiB) appears in main, `8cetra-preview-pkg`, `Akao_Sequencer-hex-verify`
   and `scratch/verify-head`, but `fsutil hardlink list` shows main + preview-pkg + verify-head are
   three links to **one** physical file; only hex-verify has a **separate** physical copy.
   So hex-verify is the one real 710.5 MiB reclaim win (1,181.5 MiB total for that worktree),
   while preview-pkg's apparent 1.14 GiB shrinks to 389.9 MiB of real reclaim.
5. Main is not a removal candidate and is actively changing: HEAD moved twice more during the
   audit (`1bec779d` -> `3731575` -> `616d44c`), and the working tree held 37 status entries
   (20 modified tracked files, 17 untracked entries) at the end of the audit. One product process is running from main's `build-ui`
   (`akseq-qt.exe`, PID 48616); no process is running from any linked worktree.

## 1. Method

- Read-only git only: `worktree list --porcelain`, `rev-parse`, `log`, `status --short`,
  `merge-base --is-ancestor`, `rev-list --count`, `diff --raw/--numstat`,
  `hash-object --path` (no `-w`), `cat-file -e`, `for-each-ref`, `reflog`, `stash list`,
  `worktree prune --dry-run -v`. No `worktree remove`, no real `prune`, no checkout/reset/clean/stash,
  no builds, no executables launched.
- Sizes by metadata scan (`Get-ChildItem -Recurse -File` + `Measure-Object`). No content grep over
  `build*/`, `scratch/`, `dist/`, `.git/` (AGENTS.md 6a). Only small, named text files were read
  (`package-final.log`) or searched (`grep` on one source file, one CMakeLists).
- Junction vs directory: `Get-Item .LinkType` / `.Attributes` (`ReparsePoint`).
  Hardlink groups: `fsutil hardlink list <file>` per candidate large file, cross-checked against
  `hardlink-analysis.md`/`file-inventory.csv` produced by the other audit stream.
- Detached HEADs were compared against main with both `4576638` and the live main HEAD; results
  identical.
- Note on `git status --porcelain=v1 -u normal`: under this Git (2.40.0.windows.1) it returned
  empty output in every worktree while `--short` and `--porcelain` (plain) returned the real
  state. All status data below was therefore taken from `git status --short`; `git diff` was used
  as the independent second witness.

## 2. Registry and git state

`git worktree list --porcelain` at audit close: 12 entries = main + 11 linked worktrees.
`git worktree prune --dry-run -v` printed nothing and exited 0 -> no stale/prunable registrations.
`.git/worktrees/` contains exactly 11 metadata directories matching those 11 paths; none is
`locked` (section 7).

| # | Worktree | HEAD | Commit date (-0700) | Commit subject | Ancestor of main? | Commits not in main |
|---:|---|---|---|---|---|---:|
| - | `C:\AI_Work\Akao_Sequencer` (main, branch `main`) | `616d44c` | 2026-10-19 18:16:46 | chore(tests): register the measured-law gate, and nothing else | (is main) | 0 |
| 1 | `C:\AI_Work\8cetra-pkg2` (detached) | `80992b9` | 2026-10-17 10:04:17 | fix(build): HEAD's shell.cpp referenced a header another workstream had not committed yet | yes | 0 |
| 2 | `C:\AI_Work\8cetra-preview-pkg` (detached) | `e5f35f8` | 2026-10-18 12:29:14 | fix(instrument): the layout check reports NOTE when there is no key map | yes | 0 |
| 3 | `C:\AI_Work\Akao_Sequencer-hex-verify` (detached) | `540f304` | 2026-10-19 08:08:35 | feat(hex): the explanation page speaks Japanese (docs/89 2.6) | yes | 0 |
| 4 | `C:\AI_Work\Akao_Sequencer-verify` (detached) | `dab7fc5` | 2026-10-19 01:50:14 | fix(playback): Convert converts - no track folding onto the S-DSP's eight voices; extra tracks stay silent and red (bug 2, 2026-10-19) | yes | 0 |
| 5 | `...\scratch\crash\asan-src` (detached) | `bc51994` | 2026-10-18 14:10:35 | fix(ff8/ff9): bake the instrument envelope into converted and arranged sequences; one host program per arranged instrument | yes | 0 |
| 6 | `...\scratch\verify-final` (detached) | `91ff0fe` | 2026-10-18 14:35:21 | docs(charts): split the ff7-lfo-forms footer so the longer census line fits | yes | 0 |
| 7 | `...\scratch\verify-head` (detached) | `bc51994` | 2026-10-18 14:10:35 | fix(ff8/ff9): bake the instrument envelope into converted and arranged sequences; one host program per arranged instrument | yes | 0 |
| 8 | `...\scratch\verify-r10` (detached) | `852732c` | 2026-10-19 01:29:03 | fix(spc): bake foreign models on export and spill long FF4 songs into free ARAM - drums and re-export fixed | yes | 0 |
| 9 | `...\scratch\verify-r11` (detached) | `89ca113` | 2026-10-19 08:32:53 | feat(bake): FF4's GAIN envelope becomes the target's ADSR commands - the GAIN -> ADSR direction | yes | 0 |
| 10 | `...\scratch\verify-wt` (detached) | `44f5564` | 2026-10-18 13:47:55 | docs(82): the LFO oracle, part 1 - FF7 fully measured | yes | 0 |
| 11 | `C:\Users\I'm Mat Man\AppData\Local\Temp\akao-base` (detached) | `e541351` | 2026-10-12 17:32:24 | docs(44): how the FF5 PSF export was brought from silence to sounding, and the one question still open | yes | 0 |

All 11 are **detached** (`git rev-parse --abbrev-ref HEAD` = `HEAD`). Every one of their commits is
on `main` and `origin/main` (the refs list is exactly those two refs). Repo-wide stashes: none.
ORIG_HEAD values exist in each worktree metadata (section 7); `verify-r11` has ORIG_HEAD `d4c8d28`
and a 4-entry checkout reflog (moving through `7011685 -> 8782816 -> 64f44ed -> bc0768e ->
89ca113`), i.e. it was reused as a moving verification checkout; none of those intermediate commits
is off main.

## 3. Size, generated directories and reclaim per worktree

"Own" = measured minus bytes reached through junctions (junctions point into main's fixture dirs).
"Hardlinked elsewhere" = files in this worktree that are hardlinks to a file kept elsewhere, so
deleting this worktree frees no space for them. "Reclaim" = own minus those hardlinked bytes
(what actually returns to disk if this one worktree is removed; +/- a few MiB for sub-2 MiB
fixture hardlinks that were not individually classified).

| Worktree | Measured MiB | Files (measured / junction-corrected) | Last write | Build*/ | dist/ | scratch/ | FF7PSF | Junction-shared MiB | Hardlinked-elsewhere MiB | **Reclaim MiB** |
|---|---:|---|---|---:|---:|---:|---:|---:|---:|---:|
| main `Akao_Sequencer` | 13,966.7 | 59,485 / ~45,400 | 2026-10-19 18:16 | 16 dirs, 4,241.4 | 53.6 | 8,706.3 incl. worktrees 5-10 | 711.4 | 255.7 (inside scratch) | 721.1 (inside tree) | n/a (KEEP) |
| 1 `8cetra-pkg2` | 200.2 | 1,152 / 1,152 | 2026-10-17 10:04 | `build-ui` 133.3 | 49.6 | - | - | 0 | 0 | **200.2** |
| 2 `8cetra-preview-pkg` | 1,164.5 | 3,135 / 2,787 | 2026-10-18 12:33 | `build-clean` 293.2 | 50.3 | 0.3 | 711.3 (hardlink mirror) | 53.4 | 721.1 | **389.9** |
| 3 `Akao_Sequencer-hex-verify` | 1,234.5 | 3,290 / 2,999 | 2026-10-19 08:14 | `build` 361.5 | 52.0 | 0.2 | 711.4 (separate copy) | 53.0 | 0 | **1,181.5** |
| 4 `Akao_Sequencer-verify` | 21.8 | 700 / 700 | 2026-10-19 07:53 | - | - | - | - | 0 | 0 | **21.8** |
| 5 `scratch/crash/asan-src` | 679.3 | 2,688 / 2,409 | 2026-10-18 14:35 | `build` 460.0 + `build-rel` 151.7 | - | `ff7-export-scratch` 0.05 | - | 49.8 | 0 | **629.6** |
| 6 `scratch/verify-final` | 143.2 | 1,587 / 1,308 | 2026-10-18 14:43 | `build` 75.5 | - | - | - | 49.8 | 0 | **93.4** |
| 7 `scratch/verify-head` | 1,128.7 | 3,185 / 2,837 | 2026-10-18 14:28 | `build` 306.8 | - | 0.2 | 711.3 (hardlink mirror) | 53.4 | 721.1 | **354.1** |
| 8 `scratch/verify-r10` | 191.9 | 1,622 / 1,622 | 2026-10-19 01:31 | `build` 170.1 | - | - | - | 0 | 0 | **191.9** |
| 9 `scratch/verify-r11` | 476.6 | 3,187 / 2,896 | 2026-10-19 08:39 | `build` 365.3 | - | 1.0 | - | 53.0 | 0 | **423.6** |
| 10 `scratch/verify-wt` | 225.1 | 1,786 / 1,507 | 2026-10-18 13:51 | `build` 157.7 | - | - | - | 49.8 | 0 | **175.3** |
| 11 `Temp/akao-base` | 64.2 | 856 / 856 | 2026-10-12 18:06 | `build` 52.0 | - | - | - | 0 | 0 | **64.2** |

Notes:
- Main's measured 13,966.7 MiB includes the six registered worktrees nested in its `scratch/`
  (2,844.8 MiB measured, of which 1,868.0 MiB is unique to them, 721.1 MiB is hardlinked to main's
  own fixtures and 255.7 MiB is junction traversal). Main's unique physical footprint is
  12,989.8 MiB.
- Main's build-* total is 16 trees: build-alloc 176.7, build-asan 519.3, build-brr 100.4,
  build-enc 124.1, build-lead 360.7, build-ps1 222.2, build-t1 186.1, build-t2 186.3,
  build-t3 192.4, build-t4 329.3, build-t5 337.3, build-t6 338.3, build-t7 339.9, build-t8 332.4,
  build-tbl 107.1, build-ui 389.0 (MiB). That is 4,241.4 MiB of main-side space, out of scope for
  this worktree report but relevant to the overall reclaim question; the build-dir sweep belongs to
  the other audit streams.
- Main's `dist/` is 53.6 MiB (3 files at top plus unpacked `8Cetra/` 36.4 MiB and `shots/` 1.6 MiB).
  Its current zip is `8Cetra-3a9262d-win64.zip` (2026-10-19 08:37), newer than every worktree's
  package, so no worktree dist is the current release.
- "Files" counts include junction-traversed files; the corrected column subtracts the junction
  target's files (FF8PSF 171, FF9PSF 108, FF123NES 12, FFAPSX 57, PSF 0, FFOPSX 0, as applicable).
- Last-write is the newest file mtime in the worktree (metadata only); worktrees 1, 5-11 are
  two days to seven days stale, so nothing is being written there now.

## 4. Junction and hardlink accounting (Lead caution applied)

### 4.1 Directory junctions (zero bytes of their own; targets live in main)

The following entries are NTFS junctions (`Get-Item .LinkType` = `Junction`) pointing at
`C:\AI_Work\Akao_Sequencer\<same name>`. They contributed apparent size to the raw scans and are
excluded from every "own"/reclaim number above. Removing the worktree removes only the junction,
never the target's data.

| Worktree | Junctions to main | Apparent MiB traversed |
|---|---|---:|
| `8cetra-preview-pkg` | FF123NES, FF8PSF, FF9PSF, FFAPSX, FFOPSX, PSF | 53.4 |
| `Akao_Sequencer-hex-verify` | FF123NES, FF8PSF, FF9PSF, PSF | 53.0 |
| `scratch/crash/asan-src` | FF8PSF, FF9PSF | 49.8 |
| `scratch/verify-final` | FF8PSF, FF9PSF | 49.8 |
| `scratch/verify-head` | FF123NES, FF8PSF, FF9PSF, FFAPSX, FFOPSX, PSF | 53.4 |
| `scratch/verify-r11` | FF123NES, FF8PSF, FF9PSF | 53.0 |
| `scratch/verify-wt` | FF8PSF, FF9PSF | 49.8 |

`8cetra-pkg2` and `Akao_Sequencer-verify` have no junctions; their fixture dirs are tiny stubs
(6-12 files each, KB range). `Temp/akao-base` has none either.

### 4.2 Hardlinked files (shared physical data; deletion frees nothing while the other links live)

Confirmed with `fsutil hardlink list` (read-only):

| File | Size (MiB) | Link count | Links observed | Effect on reclaim |
|---|---:|---:|---|---|
| `FF7PSF\Final Fantasy VII (Japan) (Disc 1).bin` | 710.5 | 3 | main, `8cetra-preview-pkg`, `scratch/verify-head` | deleting preview-pkg or verify-head frees **0**; main keeps the data |
| `FF7PSF\Final Fantasy VII (Japan) (Disc 1).bin` in `Akao_Sequencer-hex-verify` | 710.5 | 1 | hex-verify only | deleting hex-verify frees 710.5 MiB (separate physical file) |
| `FF7PSF\Final Fantasy 7.psflib` | 0.68 | 4 | main FF7PSF, preview-pkg, verify-head, main `scratch/lfo` | 0 freed for any single deletion |
| `FF4SNES\Final Fantasy IV (Japan).sfc` | 1.0 | 3 | main, preview-pkg, verify-head | 0 freed for preview/verify-head deletion |
| `FF5SNES\Final Fantasy V (Japan).sfc` | 2.0 | 3 | main, preview-pkg, verify-head | 0 freed for preview/verify-head deletion |
| `FF6SNES\Chrono Trigger (USA).sfc` | 4.0 | 3 | main, preview-pkg, verify-head; single-link copies in hex-verify and verify-r11 | frees only hex-verify's and r11's own copies (4.0 each) |
| `FF6SNES\Final Fantasy VI (Japan).sfc` | 3.0 | 3 | same pattern | same |

Sample checks of mid-size fixture files in `8cetra-preview-pkg\FF7PSF` (`instruments.json`) and in
`FF4SNES`/`FF5SNES`/`FF6SNES` showed further single-link files (own copies), so the fixture trees
are hardlink mirrors only for the big shared files listed above; the residual small files (well
under 1 MiB each) are own copies. `hardlink-analysis.md` independently reports the 4-copy FF7 disc
group as the only >2 MiB hardlink-shared group inside these worktrees besides the two FF6 SNES
ROMs and `fbgemm.dll` (unrelated project). Sub-2 MiB hardlink groups were not individually
enumerated here; the reclaim numbers are therefore stated as +/- a few MiB per worktree. There is
no multi-hundred-MiB surprise left beyond the two rows above.

### 4.3 What each removal physically frees - fixture answer

- `Akao_Sequencer-hex-verify`: **its own 710.5 MiB FF7 disc copy, plus its own full FF7PSF tree
  (745.9 MiB total) and own FF4/FF5/FF6 fixtures - all single-link, all truly reclaimable.**
- `8cetra-preview-pkg`: its FF7PSF disc/psflib and its FF4/FF5/FF6 SFC copies are hardlinks to
  main/preview/verify-head data -> **0 reclaim from them**. Real reclaim is its build-clean,
  dist, own small fixture files and FF7PSF's small remainder: 389.9 MiB.
- `scratch/verify-head`: same hardlink family -> 0 reclaim from the disc/psflib/SFCs; real reclaim
  354.1 MiB (build + own fixture remainder).
- `8cetra-pkg2`, `Akao_Sequencer-verify`, `scratch/crash/asan-src`, `scratch/verify-final`,
  `scratch/verify-r10`, `scratch/verify-r11`, `scratch/verify-wt`, `%TEMP%\akao-base`: no shared
  fixtures affecting reclaim beyond the junctions already excluded; their numbers stand as listed.

## 5. Uncommitted work - exact paths and whether anything is unique

Blob method: `git hash-object --path=<path> <file>` (applies git's clean filter, no write),
compared with the worktree's `HEAD:<path>` blob, main's `HEAD:<path>` blob, main's working-tree
hash, and the shared object database; if not equal to main's version, `git log --all
--find-object=<blob>` (read-only) searched main's history for the content.

### 5.1 `scratch/crash/asan-src` (only worktree with a genuinely never-committed source edit)

| Path | Diff vs its HEAD | Blob | Unique bytes? | Assessment |
|---|---|---|---|---|
| `core/src/edit/song_edit.cpp` | 56 +, 17 - | `5eb3f7a` (not in object DB) | yes | Draft of the PSF-export heap-buffer-overflow fix. Main's committed `song_edit.cpp` (blob `acc9c0e`) contains the same measured comment block and the same guard ("WHICH PROGRAM IS THE WRITE TARGET, AND THE OVERFLOW THIS USED TO CAUSE (measured 2026-10-18)", "heap-buffer-overflow ... WRITE of size 65353", "sequenceInExe <= song.exe.size() && ..."), committed as `07d4942` "fix(export): the PSF-export heap overflow that crashed the shell on the largest documents". The draft is a superseded intermediate, not lost work. |
| `tests/ff7_export.cpp` | 267 +, 2 - | `5ffa369` | no | Blob equals main's `HEAD:tests/ff7_export.cpp` exactly. |
| `FF8PSF\` | untracked | - | no | Junction to main's FF8PSF (no data). |

Other evidence of its purpose: `ff7-export-scratch/` holds 11 regression PSF files
(`overflow-regression.psf`, `shell-407-*`, `shell-214-*`, `shell-409-*`, `shell-205-*`), and it has
two builds, `build` (RelWithDebInfo, akseq_core.lib 94.7 MB) and `build-rel` (Release) - the ASAN
crash investigation of 2026-10-18.

### 5.2 `scratch/verify-wt` (four never-committed FF8/FF9-import drafts)

| Path | Diff vs its HEAD | Blob | Unique bytes? | Assessment |
|---|---|---|---|---|
| `core/src/codec/akao/akao_ff8_import.cpp` | 125 +, 23 - | `92fe2de` (not in object DB) | yes | Draft of the FF8 import round; main's committed file now has the draft's markers (`config::sustainModeBitsFor`, "AND THE RECORD'S ENVELOPE IS BAKED", `envelopeFromComposedRegisters`) - committed in `b10c1ef`/`07d4942`, evolved further since. |
| `core/src/codec/akao/akao_ff9_import.cpp` | 124 +, 23 - | `b17d929` (not in object DB) | yes | Same round, same conclusion. |
| `tests/CMakeLists.txt` | 22 +, 1 - | `b9ab083` (not in object DB) | yes | Adds the `ff7_export` gate target. Main's committed `tests/CMakeLists.txt` now has that block (`add_executable(ff7_export ff7_export.cpp)` ... `set_tests_properties(ff7_export PROPERTIES SKIP_RETURN_CODE 3)`). Superseded. |
| `tests/ff8_import.cpp` | 453 +, 11 - | `78ef435` (not in object DB) | yes | Draft tests for the same round; the round's later committed form is in main. |
| `tests/CMakeLists.txt.head` (untracked) | - | `7bb3bc4` (not in object DB), 73,037 B | yes (backup file) | Manual backup of an older CMakeLists; disposable. |
| `tests/ff7_export.cpp` (untracked) | - | `f6aaee0`, 22,231 B | no | Content is in main's object DB at commits `07d4942`/`e6257fb`. |
| `FF8PSF\` (untracked) | - | - | no | Junction to main. |

Remaining 7 tracked "M" files in this worktree are stale dirt whose current content equals main's
`HEAD` blob or a blob already committed on main: `akao_ff8_import.h`, `akao_ff9_import.h`,
`instrument_standard.h`, `akao_encode.cpp`, `psf_file.cpp`, `tests/akao_encode.cpp`,
`tests/ff9_import.cpp`.

### 5.3 Worktrees with no unique uncommitted bytes

- `scratch/verify-final`: 4 tracked files differ from its own HEAD, but `akao_snes_v1.cpp` /
  `akao_snes_v3_convert.cpp` contents exist in main's history (`b43a57c`, `b2e2a8e`) and
  `song_edit.cpp` (58+/17-) and `tests/ff7_export.cpp` (267+/2-) are content-identical to main HEAD.
  Nothing unique.
- `scratch/verify-head`: `song_edit.cpp` (58+/17-) and `tests/ff7_export.cpp` (267+/2-) are
  content-identical to main HEAD. Nothing unique.
- `Akao_Sequencer-hex-verify`: 8 tracked files report "M" (`FF4SNES/names.json`,
  `FF4SNES/candidates.json`, `FF4SNES/audition/{names,candidates}.json`,
  `FF4SNES/audition/manifest.tsv`, `FF5SNES/names.json`, `FF5SNES/instruments.json`,
  `FF7PSF/names.json`) but the filtered blob equals both its HEAD blob and main's HEAD blob -
  `git diff` is empty; this is stale index stat / CRLF noise, not a content delta.
  Untracked `FF8PSF/` is a junction.
- `8cetra-pkg2`: clean (`git status --short` empty, no staged/unstaged/untracked).
- `Akao_Sequencer-verify`: clean.
- `scratch/verify-r10`: clean.
- `scratch/verify-r11`: only untracked `FF8PSF/` junction.
- `Temp/akao-base`: clean.
- `8cetra-preview-pkg`: no tracked changes; untracked `FF8PSF/` junction plus 8 logs:
  `build.log` (64,701 B), `build-final.log` (31,425), `configure.log` (1,806), `ctest.log` (14,423),
  `ctest-final.log` (10,265), `ctest2.log` (10,265), `package.log` (2,615), `package-final.log`
  (2,664) - total 138,164 B. `package-final.log` records the isolated package verification
  (import audit, launch+screenshot, `--selftest-edit`, `--selftest-ui`, `--ui-strings` en/ja) and
  the zip `8Cetra-e5f35f8-win64.zip`; those are the only bytes in the "extra workspaces" worth
  copying, and only for provenance.

### 5.4 Main repo itself (context, not a removal candidate)

Main's working tree holds substantial in-flight work from the current session: 20 modified tracked
files and 17 untracked entries at audit close, with HEAD moving during the audit (`1bec779d` ->
`3731575` -> `616d44c`). That
work belongs in `main` and must be committed/pushed per AGENTS.md 9; it is not part of any worktree
removal decision and must not be disturbed. Snapshot:
modified - `core/CMakeLists.txt`, `core/include/akseq/driver/driver.h`,
`core/include/akseq/play/akao_bank.h`, `core/src/codec/snes/akao_snes_v1.cpp`,
`core/src/codec/snes/ff4_spc_encode.cpp`, `core/src/codec/snes/ff6_spc_encode.cpp`,
`core/src/driver/builtin_outputs.cpp`, `core/src/play/akao_bank.cpp`,
`core/src/play/target_bake_ff4.cpp`, `docs/47-mcp-and-debugging.md`, `tests/CMakeLists.txt`,
`tests/ff6_spc_export.cpp`, `ui/command_line.cpp`, `ui/command_line.h`, `ui/export_dialog.cpp`,
`ui/export_dialog.h`, `ui/main.cpp`, `ui/playback.h`, `ui/shell.cpp`, `ui/shell.h`;
untracked - `Auto-save Copy of fierce_example_repeat mid.cwp`, `FF8PSF/`,
`core/include/akseq/codec/snes/snes_conversion_table.h`,
`core/include/akseq/play/ps1_sample_transcode.h`,
`core/include/akseq/play/song_drum_bank.h`, `core/src/play/ps1_sample_transcode.cpp`,
`core/src/play/song_drum_bank.cpp`, `docs/images/akao-modulator-support-by-driver.png`, `ff9map.png`,
`preferences.png`, `tests/brr_encode.cpp`, `tests/conversion_table.cpp`,
`tests/ps1_sample_transcode.cpp`, `tools/conv_brr_probe.py`, `tools/conv_evidence.py`,
`tools/make_modulator_support_matrix.py`, `tools/spc_playback_probe.py`.

## 6. Recommendations

Every worktree can be removed without losing commits. Order the removals so that the two
never-committed-draft worktrees are captured first, and the log-only preview worktree last.

| Worktree | Verdict | Reclaim MiB | Required before removal |
|---|---|---:|---|
| `C:\AI_Work\Akao_Sequencer` | **KEEP** | - | Active repo, HEAD moving, uncommitted feature work. Do not touch. |
| `C:\AI_Work\Akao_Sequencer-hex-verify` | **REMOVE** | 1,181.5 | Nothing. Only worktree with a separate physical FF7 disc copy - this is the largest real reclaim. |
| `...\scratch\crash\asan-src` | **PRESERVE-THEN-REMOVE** | 629.6 | Optional: capture the one-file draft `git -C <wt> diff -- core/src/edit/song_edit.cpp > asan-src-song_edit.patch` (73-line stat) before `--force` removal. Its substance is already in main (`07d4942`), so this is provenance only. |
| `...\scratch\verify-r11` | **REMOVE** | 423.6 | Nothing (clean; only an FF8PSF junction). |
| `C:\AI_Work\8cetra-preview-pkg` | **REMOVE** | 389.9 | Optional: copy the 8 logs (138,164 B) if the verification record is wanted. The 710.5 MiB FF7 disc and the SFCs are hardlinks; removal frees nothing for them. |
| `...\scratch\verify-head` | **REMOVE** | 354.1 | Nothing; its dirty files are content-identical to main HEAD. FF7PSF/SFCs are hardlinked to main. |
| `C:\AI_Work\8cetra-pkg2` | **REMOVE** | 200.2 | Nothing (clean; build+dist of old commit `80992b9`; package reproducible). |
| `...\scratch\verify-r10` | **REMOVE** | 191.9 | Nothing (clean). |
| `...\scratch\verify-wt` | **PRESERVE-THEN-REMOVE** | 175.3 | Optional: capture `git -C <wt> diff > verify-wt-draft.patch` plus the two untracked files (`tests/CMakeLists.txt.head`, `tests/ff7_export.cpp`); the draft round is superseded by main `b10c1ef`/`07d4942`. |
| `...\scratch\verify-final` | **REMOVE** | 93.4 | Nothing (dirt already in main/history). |
| `C:\Users\I'm Mat Man\AppData\Local\Temp\akao-base` | **REMOVE** | 64.2 | Nothing (clean; 7-day-stale `%TEMP%` checkout of `e541351`). |
| `C:\AI_Work\Akao_Sequencer-verify` | **REMOVE** | 21.8 | Nothing (clean; source-only checkout at `dab7fc5`, no build outputs). |

Reclaim totals:
- four top-level sibling workspaces (`8cetra-pkg2`, `8cetra-preview-pkg`,
  `Akao_Sequencer-hex-verify`, `Akao_Sequencer-verify`): 200.2 + 389.9 + 1,181.5 + 21.8 =
  **1,793.4 MiB (1.75 GiB)**;
- plus `%TEMP%\akao-base`: **1,857.7 MiB (1.81 GiB)** from outside main's tree;
- six nested `scratch/` worktrees: 629.6 + 93.4 + 354.1 + 191.9 + 423.6 + 175.3 =
  **1,868.0 MiB (1.82 GiB)** additional (already inside main's measured 13.64 GiB);
- all 11: **3,725.7 MiB (3.64 GiB)**;
- main's physical footprint drops from 12,989.8 MiB to **11,121.8 MiB (10.86 GiB)** once the six
  nested worktrees are gone (the four siblings live outside main and are counted separately).

Removal safety notes (for whoever executes; this audit did not execute any of it):
1. Prefer `git -C C:\AI_Work\Akao_Sequencer worktree remove <path>` - it removes the registration
   with the directory. It refuses dirty worktrees; only `asan-src`, `verify-wt` and
   `preview-pkg` are dirty, and only after their optional copies. If a directory is deleted by
   hand instead, run `git worktree prune` afterwards (dry-run first) to drop its metadata.
2. **Junctions are the hazard.** `8cetra-preview-pkg`, `hex-verify`, `asan-src`, `verify-final`,
   `verify-head`, `verify-r11` and `verify-wt` contain `FF8PSF/`, `FF9PSF/`, `FF123NES/`,
   `FFAPSX/`, `PSF/`, `FOPSX/` junctions into main's fixtures. Delete the junction entries first
   (e.g. `cmd /c rmdir <wt>\FF8PSF`, or `[System.IO.Directory]::Delete(<path>, $false)`), or use a
   junction-aware deleter; never point a naive recursive delete/robocopy at these worktree roots
   without excluding reparse points, or it can walk into main's fixtures and destroy them.
3. The hardlinked `FF7PSF` files and `FF4/FF5/FF6SNES` SFCs in preview-pkg / verify-head are
   shared with main; deleting those worktrees leaves main intact (and frees nothing for them).
4. Do not remove main, do not run `git worktree prune` while the current worktrees are still live,
   and do not kill the running `akseq-qt.exe` (PID 48616, main's `build-ui`) - AGENTS.md forbids
   killing a running `akseq-qt`.
5. `%TEMP%\akao-base` is outside the repo; delete its directory and then prune. If Windows cleanup
   removes the `%TEMP%` directory first, the registration becomes stale and shows up in
   `git worktree prune --dry-run`; prune is then safe for that entry.

## 7. `.git/worktrees/` metadata and prune state

`C:\AI_Work\Akao_Sequencer\.git` = 109,397,801 B in 6,481 files (whole objects/refs store).
`.git/worktrees/` = 698,412 B in 66 files - 11 registration directories, all pointing at existing
worktree paths, none locked, no stale entries.

| Registration | Size B | Files | gitdir | locked |
|---|---:|---:|---|---|
| `8cetra-pkg2` | 58,635 | 6 | `C:/AI_Work/8cetra-pkg2/.git` | no |
| `8cetra-preview-pkg` | 61,289 | 6 | `C:/AI_Work/8cetra-preview-pkg/.git` | no |
| `Akao_Sequencer-hex-verify` | 70,643 | 6 | `C:/AI_Work/Akao_Sequencer-hex-verify/.git` | no |
| `Akao_Sequencer-verify` | 69,729 | 6 | `C:/AI_Work/Akao_Sequencer-verify/.git` | no |
| `akao-base` | 42,810 | 6 | `C:/Users/I'm Mat Man/AppData/Local/Temp/akao-base/.git` | no |
| `asan-src` | 63,591 | 6 | `C:/AI_Work/Akao_Sequencer/scratch/crash/asan-src/.git` | no |
| `verify-final` | 63,693 | 6 | `C:/AI_Work/Akao_Sequencer/scratch/verify-final/.git` | no |
| `verify-head` | 63,588 | 6 | `C:/AI_Work/Akao_Sequencer/scratch/verify-head/.git` | no |
| `verify-r10` | 69,645 | 6 | `C:/AI_Work/Akao_Sequencer/scratch/verify-r10/.git` | no |
| `verify-r11` | 72,388 | 6 | `C:/AI_Work/Akao_Sequencer/scratch/verify-r11/.git` | no |
| `verify-wt` | 62,401 | 6 | `C:/AI_Work/Akao_Sequencer/scratch/verify-wt/.git` | no |

Each registration holds `HEAD`, `index`, `ORIG_HEAD`, `commondir`, `gitdir`, `logs/HEAD`.
`git worktree prune --dry-run -v` (read-only) produced no output, exit code 0: nothing is
prunable today. Removing a worktree normally drops its ~60 KB metadata directory; if directories
are deleted by hand instead, `git worktree prune --dry-run` should show exactly those entries
before a real `prune` is run. `ORIG_HEAD` differs from HEAD only for `verify-r11` (`d4c8d28`), all
others point at their current HEAD.

## 8. Raw evidence appendix

### 8.1 Registry

```
$ git -C C:\AI_Work\Akao_Sequencer worktree list --porcelain
worktree C:/AI_Work/Akao_Sequencer            (branch refs/heads/main, HEAD 616d44c)
worktree C:/AI_Work/8cetra-pkg2               HEAD 80992b9 detached
worktree C:/AI_Work/8cetra-preview-pkg        HEAD e5f35f8 detached
worktree C:/AI_Work/Akao_Sequencer-hex-verify HEAD 540f304 detached
worktree C:/AI_Work/Akao_Sequencer-verify     HEAD dab7fc5 detached
worktree C:/AI_Work/Akao_Sequencer/scratch/crash/asan-src  HEAD bc51994 detached
worktree C:/AI_Work/Akao_Sequencer/scratch/verify-final    HEAD 91ff0fe detached
worktree C:/AI_Work/Akao_Sequencer/scratch/verify-head     HEAD bc51994 detached
worktree C:/AI_Work/Akao_Sequencer/scratch/verify-r10      HEAD 852732c detached
worktree C:/AI_Work/Akao_Sequencer/scratch/verify-r11      HEAD 89ca113 detached
worktree C:/AI_Work/Akao_Sequencer/scratch/verify-wt       HEAD 44f5564 detached
worktree C:/Users/I'm Mat Man/AppData/Local/Temp/akao-base HEAD e541351 detached
```

### 8.2 Ancestry check (repeated against final main HEAD `616d44c`)

```
git -C <wt> merge-base --is-ancestor <wt-HEAD> 616d44c   -> 0 (yes) for all 11
git -C <wt> rev-list --count 616d44c..<wt-HEAD>          -> 0 for all 11
git -C main merge-base --is-ancestor 4576638 616d44c     -> 0 (yes; task reference is an ancestor)
refs in repo: refs/heads/main 616d44c, refs/remotes/origin/main 616d44c
git -C main stash list                                    -> empty
```

### 8.3 `git worktree prune --dry-run -v`

```
(no output, exit code 0)
```

### 8.4 `git status --short` for every worktree at audit time

```
main                        -> 20 modified tracked + 17 untracked (section 5.4)
8cetra-pkg2                 -> 0 lines
8cetra-preview-pkg          -> 9 untracked: FF8PSF/, build.log, build-final.log, configure.log,
                               ctest.log, ctest-final.log, ctest2.log, package.log, package-final.log
Akao_Sequencer-hex-verify   -> 8 " M" fixture JSONs (content identical to HEAD; git diff empty),
                               1 untracked FF8PSF/
Akao_Sequencer-verify       -> 0 lines
scratch/crash/asan-src      -> M core/src/edit/song_edit.cpp, M tests/ff7_export.cpp, ?? FF8PSF/
scratch/verify-final        -> M core/src/codec/snes/akao_snes_v1.cpp,
                               M core/src/codec/snes/akao_snes_v3_convert.cpp,
                               M core/src/edit/song_edit.cpp, M tests/ff7_export.cpp, ?? FF8PSF/
scratch/verify-head         -> M core/src/edit/song_edit.cpp, M tests/ff7_export.cpp, ?? FF8PSF/
scratch/verify-r10          -> 0 lines
scratch/verify-r11          -> 1 untracked: FF8PSF/
scratch/verify-wt           -> 11 modified (7 stale, 4 unique drafts) + ?? FF8PSF/,
                               ?? tests/CMakeLists.txt.head, ?? tests/ff7_export.cpp
Temp/akao-base              -> 0 lines
```

### 8.5 Worktree package outputs (all older than main's current dist)

```
main                 dist: 8Cetra-3a9262d-win64.zip 16,366,679 B  2026-10-19 08:37 (+ .sha256, 8Cetra/ 36.4 MiB, shots/)
8cetra-pkg2          dist: 8Cetra-80992b9-win64.zip 15,584,732 B  2026-10-17 10:04
8cetra-preview-pkg   dist: 8Cetra-e5f35f8-win64.zip 15,795,431 B  2026-10-18 12:33
Akao_Sequencer-hex-verify dist: 8Cetra-540f304-win64.zip 16,359,406 B 2026-10-19 08:14
Akao_Sequencer-verify    no build/, no dist/ (source-only checkout)
```

### 8.6 Running product process

```
PROC akseq-qt PID 48616  C:\AI_Work\Akao_Sequencer\build-ui\ui\akseq-qt.exe   (main's build tree)
No process runs from any linked worktree.
```

### 8.7 Project physical footprint estimate

Sum of measured per-path sizes is 20,443,801,640 B (19.04 GiB), but that double-counts the six
nested scratch worktrees (counted both inside main and as their own entries), the 647,752,881 B
reached through junctions, and the shared-inode hardlinks. Deduplicated:
main 12,989.8 MiB + preview's unique 389.9 + hex-verify 1,181.5 + pkg2 200.2 +
Akao_Sequencer-verify 21.8 + akfb 64.2 = **14,847.5 MiB (14.50 GiB)** for these 12 paths.
This is an estimate: sub-2 MiB hardlink groups outside the measured big files were not
individually enumerated. Disk context: C: is 930 GB total with 182.5 GB free at audit time.

## 9. Related artifacts in this audit folder

- `cross-analysis.md` - cross-cutting file inventory (>2 MB) for `C:\AI_Work`; its per-top-level
  figures for these worktrees agree with the "own" column here (preview-pkg 1,111.1 MiB,
  hex-verify 1,181.5 MiB, pkg2 200.2 MiB, Akao_Sequencer-verify 21.8 MiB) - those are logical
  sizes and do not subtract the hardlinked FF7 disc.
- `hardlink-analysis.md` - hardlink-corrected duplicate groups; independently reports the 4-copy
  FF7 disc group (2 distinct physical files, 710.5 MiB physical waste) and the FF6 SNES ROM groups.
- `file-inventory.csv` - full metadata inventory (231,018 files).
