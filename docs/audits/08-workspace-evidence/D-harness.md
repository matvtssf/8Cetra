# D-harness: `C:\AI_Work\deepseek-harness` checkout audit

- Audit date: 2026-10-19 (America/Vancouver), auditor: `harness-auditor` (shared task `task-4`, team Lead `lead`)
- Scope: quantify the 20.59 GB apparent size of the DeepSeek Harness source checkout, split regenerable from source-of-truth, and estimate a *safe* reclaim. Read-only audit.
- Method: metadata-only directory walks plus small-file reads; NTFS hardlink-aware sizing (open each file, read its file ID and link count); junctions/reparse-point directories are skipped so each pnpm-linked directory is counted once at its real target. No deletes, moves, renames, installs, builds, package-manager runs, or git write commands. `git` was used only for read queries (`ls-files`, `status`, `diff`, `log`, `for-each-ref`, `reflog`, `count-objects`) with `--no-optional-locks`.
- **Do not act on partial numbers:** this file is the finished report; there was no placeholder left behind.

## 1. Headline numbers

| Metric | Value |
|---|---|
| Apparent size (sum of file sizes per path, no junction following) | **22,106,570,404 bytes = 22.11 GB decimal = 20.59 GiB** (the "20.59 GB" headline is GiB) |
| Apparent file count | **156,781** (matches the audit context exactly) |
| Unique physical data inside the checkout (hardlinks counted once) | **13,996,451,957 bytes = 13.996 GB = 13.04 GiB** |
| Hardlink double-counting in the apparent total | **8,110,118,447 bytes = 8.11 GB = 7.55 GiB** (mostly one torch/CUDA install hardlinked into two tmp trees) |
| Data hardlink-shared with the user-level pnpm store **outside** the checkout | **1,441,305,005 bytes = 1.44 GB** across 50,770 files |
| Tracked source-of-truth in the working tree | **10,338 tracked files, 71,382,256 bytes = 71.4 MB** |
| Git history (`.git`) | **358,271,659 bytes = 358.3 MB** (3 packs, 607,350 packed objects) |
| Safe physical reclaim identified | **~11.9-12.1 GB** (85-87% of unique physical), almost entirely `tmp/` caches/venvs that are regenerable but need owner confirmation - see section 8 |
| Uncommitted developer work | **12 modified tracked files (+74/-26 lines) plus 3 untracked agent notes - must not be discarded** (section 7) |
| Is the installed harness dependent on this checkout? | **No** - installed app is a separate 0.2.1-rc.2 packaged Electron build; see section 9 |
| Is the checkout abandoned? | **No** - source edits 2026-10-17, `.git` activity 2026-10-18, active feature branch. Deleting the checkout itself is **NOT recommended**. |

## 2. Per-top-level-child table (headline deliverable)

All sizes are apparent bytes unless noted. "Physical if deleted alone" = bytes that would actually be freed if that tree were deleted and nothing else changed (hardlink groups shared with another tree are excluded). Last write = newest file mtime inside the child.

| Child | Apparent size | Files | Physical if deleted alone | Last write (local) | Classification |
|---|---:|---:|---:|---|---|
| `tmp` | 19,906,440,521 (19.91 GB) | 69,009 | **11,854,722,149 (11.85 GB)** | 2026-10-17 12:07 | GENERATED scratch/caches (gitignored) - contains nested clones, REVIEW before delete |
| `node_modules` | 1,562,431,709 (1.56 GB) | 65,457 | 81,370,989 (81.4 MB) | 2026-10-10 11:52 | GENERATED (gitignored); 1.44 GB is hardlinked to the user-level pnpm store |
| `.git` | 358,271,659 (358.3 MB) | 641 | 358,271,659 (358.3 MB) | 2026-10-18 13:42 | SOURCE OF TRUTH (history) - do not touch |
| `packages` | 118,095,714 (118.1 MB) | 13,836 | 118,095,714 (118.1 MB) | 2026-10-17 12:08 | MIXED: 39.7 MB tracked source (5,109 files) + 78.4 MB generated build output |
| `website` | 52,948,841 (52.9 MB) | 1,075 | 52,948,841 (52.9 MB) | 2026-10-08 18:34 | MIXED: 58 KB tracked source (8 files) + 52.9 MB generated `.dist`/`.generated` |
| `.pnpm-store` | 37,386,092 (37.4 MB) | 889 | 18,741,732 (18.7 MB) | 2026-10-04 22:18 | GENERATED leftover store (gitignored) |
| `.tmp-fix` | 21,111,402 (21.1 MB) | 12 | 21,111,402 (21.1 MB) | 2026-10-17 12:06 | UNTRACKED SCRATCH (not gitignored) - unique debug state, REVIEW, do not delete |
| `apps` | 17,321,647 (17.3 MB) | 848 | 17,321,647 (17.3 MB) | 2026-10-08 18:41 | MIXED: 2.8 MB tracked source + 13.3 MB `apps/web/dist` + ~1.2 MB other untracked |
| `.agents` | 15,090,914 (15.1 MB) | 2,955 | 15,090,914 (15.1 MB) | 2026-10-04 22:30 | SOURCE OF TRUTH (2,952 tracked agent notes + 3 untracked new notes) |
| `snapshots` | 4,874,160 (4.87 MB) | 882 | 4,874,160 (4.87 MB) | 2026-10-04 22:30 | SOURCE OF TRUTH (tracked test fixtures, 881 tracked + 1 modified) |
| `docs` | 4,050,671 (4.05 MB) | 375 | 4,050,671 (4.05 MB) | 2026-10-08 18:26 | SOURCE OF TRUTH (tracked docs) |
| loose files at root | 3,264,524 (3.26 MB) | 49 | 3,264,524 (3.26 MB) | 2026-10-08 18:45 | MIXED: 45 tracked (1.06 MB) + 2 `.tsbuildinfo` (2.16 MB) + `deepseek-subreddit.png` + `launch_deepseek_harness.bat` |
| `scripts` | 2,681,980 (2.68 MB) | 249 | 2,681,980 (2.68 MB) | 2026-10-08 18:30 | SOURCE OF TRUTH (tracked) |
| `vendor` | 1,447,298 (1.45 MB) | 242 | 1,447,298 (1.45 MB) | 2026-10-08 18:36 | MIXED: 293 KB tracked (74 files) + ~1.15 MB `lib/` build output |
| `native` | 307,543 (307.5 KB) | 104 | 307,543 (307.5 KB) | 2026-10-04 22:30 | MIXED: 168 KB tracked (78 files) + ~139 KB `lib`/`.tsbuildinfo` output |
| `python` | 262,786 (262.8 KB) | 46 | 262,786 (262.8 KB) | 2026-09-19 07:42 | MIXED: 253 KB tracked (37 files) + ~9 KB nested `node_modules` shims |
| `.github` | 242,349 (242.3 KB) | 38 | 242,349 (242.3 KB) | 2026-09-13 22:06 | SOURCE OF TRUTH (tracked CI/review config) |
| `benchmarks` | 142,763 (142.8 KB) | 37 | 142,763 (142.8 KB) | 2026-09-19 07:42 | MIXED: 136 KB tracked (31 files) + 7 KB nested `node_modules` shims |
| `coverage` | 135,791 (135.8 KB) | 16 | 135,791 (135.8 KB) | 2026-10-08 18:35 | GENERATED stale vitest coverage HTML (gitignored) |
| `.dsh` | 55,227 (55.2 KB) | 14 | 55,227 (55.2 KB) | 2026-10-03 17:16 | LOCAL RUNTIME data (untracked rollback JSONL), not ignored, tiny |
| `patches` | 3,367 (3.4 KB) | 3 | 3,367 (3.4 KB) | 2026-09-13 22:06 | SOURCE OF TRUTH (tracked pnpm patches) |
| `examples` | 3,156 (3.2 KB) | 3 | 3,156 (3.2 KB) | 2026-09-08 19:23 | GENERATED only (nested `node_modules/.bin` shims, gitignored) |
| `.dsh-build` | 290 (290 B) | 1 | 290 (290 B) | 2026-10-08 18:36 | GENERATED build cache marker (gitignored) |
| `.claude` | 0 B (symlink dir only) | 0 | 0 | 2026-08-19 18:16 | 1 tracked symlink (`skills`); no regular files |

Sum of rows = 22,106,570,404 bytes / 156,781 files, matching the totals above. `.claude` contributes no files because `skills` is a reparse-point directory (skipped by the method, 7,894 such junction/symlink dirs in total, mostly pnpm `node_modules` links).

## 3. Where the 20.59 GiB goes

Top of the pile (apparent):

1. `tmp/` - **19.91 GB apparent / 11.85 GB physical** (18.54 GiB apparent): 90% of the whole tree by apparent size.
   - `tmp/uv-cache` (8.13 GB) + `tmp/omnivoice/.venv` (8.15 GB) = a torch-with-CUDA install and its uv package cache, ~8.05 GB of which is the *same data* hardlinked between the two paths.
   - `tmp/hf-cache` (3.27 GB): HuggingFace model blobs for `k2-fsa/OmniVoice` (2.45 GB + 0.81 GB blobs).
   - `tmp/whisper` (177.5 MB): `ggml-base.en.bin` 148 MB + `whisper-bin-x64.zip` 8.4 MB.
   - `tmp/pkuseg-home` (94.8 MB): spaCy ontonotes zip + extracted data.
   - `tmp/TalkWithMe` (69.3 MB): clone of `github.com/scorbo2/TalkWithMe` (3,407 files) **with 12 modified tracked files**.
   - `tmp/omnivoice` also contains a clone of `github.com/k2-fsa/OmniVoice` **with `uv.lock` modified**.
   - loose `tmp/` files: 6.2 MB of one-off probes/scripts (`antigravity-*`, `compare-*`, `build-references.py`, audio `.wav`s, `commit-msg.txt`, ...).
2. `node_modules` - 1.56 GB apparent, 1.46 GiB; nearly all of it is hardlinked to the user-level pnpm store (`%LOCALAPPDATA%\pnpm\store\v11`), so only 81.4 MB is owned by the checkout.
3. `.git` - 358.3 MB (341.7 MiB): `objects` 356.9 MB (3 packs / 607,350 objects; `count-objects`: size-pack 346,590 KB), 516 loose objects, hooks/refs/logs only ~45 KB. This is history, not waste.
4. `packages` (118.1 MB) + `website` (52.9 MB) + `apps` (17.3 MB): mostly **generated build output** (lib/, dist/, .tsbuildinfo), with only ~42.6 MB of tracked source.
5. Everything else (`.agents`, `snapshots`, `docs`, `scripts`, config) is ~28 MB of tracked source and documentation.

## 4. Hardlink accounting - why 22.11 GB "apparent" is 13.996 GB physical

`Get-ChildItem`/`du`-style sums count every directory entry, and this checkout has three hardlink populations:

1. **tmp/uv-cache <-> tmp/omnivoice/.venv.** Example evidence: `tmp/uv-cache/archive-v0/1GZvddu-NSFFF1l9/torch/lib/dnnl.lib` and `tmp/omnivoice/.venv/Lib/site-packages/torch/lib/dnnl.lib` are both 2,325,850,314 bytes (2.33 GB), both report `LinkType = HardLink`, and `fsutil hardlink list` returns exactly those two names for one file. Same for `torch_cuda.dll` (1.03 GB each), `cublasLt64_12.dll` (674.7 MB each), and 28,943 more file pairs. Total: **28,946 hardlinked files, 8,051,718,372 bytes (8.05 GB) counted twice**; deleting either side alone frees only 79-97 MB, deleting both frees 8.23 GB.
2. **node_modules -> user-level pnpm store.** Example: `node_modules/.pnpm/@openai+codex@0.153.4-win32-x64/.../codex.exe` (295.4 MB) has links at `C:\Users\I'm Mat Man\AppData\Local\pnpm\store\v11\files\c6\c5e591...74284-exec` and in the checkout; `claude.exe` (218.7 MB) likewise. **50,770 files / 1,441,305,005 bytes (1.44 GB)** have links outside the checkout. That data lives on the same disk but belongs to the user-level store, which is shared with other projects and is outside this audit.
3. **.pnpm-store internal duplication.** The in-repo `.pnpm-store` (37.4 MB, 889 files, `files/` with 256 hash-prefix dirs + `index.db` 102 KB) is itself hardlinked internally: 18.7 MB unique, 37.4 MB apparent. Sample node_modules links resolve to the AppData store, so this in-repo store is at most a partial leftover from a previous `store-dir` configuration; it is gitignored either way.

Whole-tree result: 156,781 names = **114,424 unique files**; 8,110,118,447 bytes (8.11 GB) of the apparent total is duplicate hardlink bookkeeping. Physical unique inside the checkout: **13.996 GB**. Note this is *disk usage of the checkout*, not "wasted space": the duplicated data is one real copy.

## 5. Regenerable vs source-of-truth

### 5.1 Source of truth (do not prune)

- **Tracked working tree: 10,338 files, 71.4 MB.** That is the entire actual source of the project (TypeScript packages, apps, docs, tests, expected outputs, agent notes, pnpm patches, lockfile).
- **Git history: 358.3 MB in `.git`** (607,350 packed objects; branches `feat/web-estimated-completion-bar` (HEAD, `6882c0c2c6`, 2026-10-08), `master`, `backup/custom-local-2026-09-07`, remote-tracking `origin/master` at `687f282e86`, 2026-10-17 +0800; remote `https://github.com/deepseek-ai/deepseek-harness.git`).
- **`snapshots/` is source, not scratch:** 882 files / 4.87 MB are tracked expected-output fixtures consumed by `test:snapshot` (`vitest.snapshot.config.ts`, `DSH_SNAPSHOT=record/refresh` in root `package.json`). One of them is currently modified (section 7).
- **`.agents/` is source:** 2,952 of its 2,955 files are tracked agent notes (15.1 MB).

### 5.2 Generated / regenerable (untracked, and all classified as such by repo rules)

Untracked total: 22,035,188,148 bytes / 146,445 files. Classified:

| Category | Apparent bytes | Files | Regenerated by | Evidence it is generated |
|---|---:|---:|---|---|
| `TMP_SCRATCH` (`tmp/`) | 19,906,440,521 | 69,009 | re-download/reinstall (uv / HF / whisper / spaCy) | `.gitignore:21 tmp/` |
| `NODE_MODULES` (root) | 1,562,431,709 | 65,457 | `pnpm install` | `.gitignore:3 node_modules/`; `packageManager: pnpm@11.7.0`; `pnpm-workspace.yaml` |
| `GIT_OBJECTS` (`.git`) | 358,271,659 | 641 | n/a - source of truth (listed for completeness) | git repo |
| `BUILD_DIST` | 66,188,444 | 1,174 | `pnpm run build` / `build:web` / `docs:build` | `.gitignore:37 apps/web/dist/`; `website/.gitignore`; targets are `website/.dist`, `.generated`, `apps/web/dist` |
| `BUILD_LIB` (`lib/` outputs under packages/vendor/native) | 62,308,809 | 7,833 | `pnpm run build:lib` | `.gitignore:4 lib/`; `scripts/clean.ts` computes these from tsconfig and deletes them |
| `PNPM_STORE_LEFTOVER` (`.pnpm-store`) | 37,386,092 | 889 | recreated by pnpm if used | `.gitignore:7 .pnpm-store/` |
| `TMP_FIX_SCRATCH` (`.tmp-fix/`) | 21,111,402 | 12 | **not regenerable** - unique patched JS + session dumps | untracked, *not* gitignored (section 7) |
| `TSBUILDINFO` (`*.tsbuildinfo`) | 19,588,768 | 296 | `pnpm run build` | `.gitignore:5 *.tsbuildinfo`; `scripts/clean.ts` deletes them |
| `NESTED_NODE_MODULES` | 1,217,419 | 1,097 | `pnpm install` | `.gitignore:3 node_modules/` |
| `COVERAGE` | 135,791 | 16 | `pnpm run test:coverage` | `.gitignore:13 coverage/` |
| `DSH_RUNTIME` (`.dsh/rollback`) | 55,227 | 14 | recreated by local `dsh` runs | untracked, not gitignored (small) |
| `DSH_BUILD` (`.dsh-build/`) | 290 | 1 | `pnpm run build` | `.gitignore:39 .dsh-build/`; `scripts/clean.ts` target |
| `OTHER_UNTRACKED` | 52,017 | 6 | **not regenerable** - 3 new agent notes + `deepseek-subreddit.png` + `launch_deepseek_harness.bat` | untracked |

Regenerable total (everything except git history and the ~21.2 MB of unique scratch): **~21.65 GB apparent, ~12.0 GB physical**. The repo's own cleanup target list in `scripts/clean.ts` confirms the build-output set: `.dsh-build/`, `apps/desktop/.desktop-build/`, root `*.tsbuildinfo`, the tsconfig-derived `lib/` outputs, and manifest-less stale package dirs. It deliberately does **not** remove `node_modules/`, `tmp/`, `coverage/`, or `.pnpm-store/`: those are outside its scope, not evidence they are source.

## 6. Scratch / temp / stale findings in detail

- **`tmp/` - 19.91 GB apparent / 11.85 GB physical, 69,009 files.** Gitignored dev scratch. Contents: uv package cache, two Python `.venv`s (torch+CUDA), HuggingFace model cache, whisper model, spaCy data, two *nested git clones* (`k2-fsa/OmniVoice`, `scorbo2/TalkWithMe`), and loose probe scripts/audio. No product code imports `tmp/`; nothing in the build references it. It is not "stale junk" in the sense of unused - the venvs are a working TTS/voice scratch environment - but none of it is project source.
  - REVIEW before any deletion: `tmp/TalkWithMe` has **12 modified tracked files** (`app/*.py`, `chatrooms.yaml`, `personas.yaml` deleted, `settings.js`, `state.js`, `index.html`, tests...) and `tmp/omnivoice/uv.lock` is modified. Deleting `tmp/` destroys that local work; it is not recoverable from this repo. The caches/venvs around them are re-downloadable.
- **`.tmp-fix/` - 21.1 MB, 12 files, untracked and NOT gitignored.** Content: patched `deepseek` message JS (`original-llm-deepseek.js`, `patched-bytes.js`, `inspect.mjs`, `patch-deepseek-messages.mjs`, probes) plus 21 MB of session `.jsonl` dumps. This is in-flight debugging state with no backup anywhere; deleting it is not reclaimable in any meaningful sense. REVIEW / leave alone.
- **`.dsh-build/` - 290 B, 1 file** (`client-build-environment.json`). Gitignored build cache marker; trivially regenerable (and `scripts/clean.ts` deletes it).
- **`snapshots/` - 4.87 MB, 882 files, TRACKED.** Expected-output test fixtures, not temp data. Keep. It is also in the uncommitted-change set.
- **`coverage/` - 135.8 KB, 16 files.** Stale vitest coverage HTML from the 2026-10-08 build; gitignored, regenerable.
- **`.pnpm-store/` - 37.4 MB apparent / 18.7 MB physical, 889 files.** In-repo leftover store (gitignored); node_modules currently links to the AppData store, so this is redundant for the current install. Regenerable.
- **`.dsh/rollback/` - 55.2 KB, 14 files.** Local `dsh` session rollback JSONL created by running the dev build from this checkout; untracked, not gitignored, tiny.
- **Root loose files:** 2.16 MB of `.tsbuildinfo` (generated) plus untracked `deepseek-subreddit.png` (44 KB) and `launch_deepseek_harness.bat` (0.9 KB, a local launcher that explicitly runs the *published* harness from `%USERPROFILE%\.dsh-vscode\server`, not this checkout).

## 7. Uncommitted work - MUST NOT be discarded

The working copy is on branch `feat/web-estimated-completion-bar` with HEAD `6882c0c2c6` (commit dated 2026-10-08 18:44 -0700, "feat(web): add the estimated-completion bar to the input dock"). **There are 12 modified tracked files (+74/-26 lines), and the newest source edit is 2026-10-17 12:08 - two days before this audit. This is active in-flight work, not abandoned state.**

By area:

| Area | Files | Change |
|---|---|---|
| `packages/session/session-title-llm/` (feature) | `src/index.ts` (+36/-9), `tests/llm.spec.ts` (+23/-2), `README.md`, `README.zh.md`, `README.i18n.yaml` | Implementation + tests + docs for language-stable session-title generation |
| `apps/cli` headless expected outputs | 6 files under `apps/cli/tests/profiles/headless/tests/expected/` (`goal-tools`, `headless-profile`, `invalid-credential`, `missing-credential`, `provider-retry`, `subagent-settlement`) | 1-line each; expected `.jsonl` fixtures rerun/updated for the above feature |
| `snapshots/sdk/session-title-after-turn/session.v3.jsonl` | 1 file | 1-line expected-snapshot update tied to the feature |

Untracked but related in-flight notes (not ignored by git): 3 new agent notes `.agents/notes/implemented/bug-fix/2026-10-04-language-stable-session-titles.{md,zh.md,i18n.yaml}`.

Additional local work that is *not in this repo's git* but exists inside the checkout and would be destroyed by deleting `tmp/`:
- `tmp/TalkWithMe`: 12 modified tracked files in a separate clone of `scorbo2/TalkWithMe`.
- `tmp/omnivoice`: `uv.lock` modified in a separate clone of `k2-fsa/OmniVoice`.

**Rules for any cleanup proposal:** never run `git reset/checkout/clean/stash` in this repo, never discard the 12 modified files or the 3 untracked notes, and do not delete `.tmp-fix/` or the two nested clone source trees. Also note: because this is a public GitHub checkout with three local branches, `git gc`/`prune` is not ours to run and was not run.

## 8. Safe reclaim estimate (pruning only; no recommendation to delete the checkout)

Numbers below are **physical bytes actually freed**, hardlink-corrected. "Apparent" is included for comparison.

| # | Action | Apparent freed | Physical freed | Regenerable by | Cost | Risk |
|---|---|---:|---:|---|---|---|
| A | Delete build outputs: `lib/` (62.3 MB), `website/.dist` + `.generated` (52.9 MB), `apps/web/dist` (13.3 MB), 296 `*.tsbuildinfo` (19.6 MB), `coverage/` (0.14 MB), `.dsh-build/` | 148.2 MB | **148.2 MB** | `pnpm run build` / `build:web` / `docs:build` | minutes of rebuild per target | LOW - gitignored, explicit repo clean targets |
| B | Delete root `node_modules` and `.pnpm-store` | 1.60 GB | **100.1 MB** (81.4 + 18.7) | `pnpm install` | reinstall of 65k files, network + minutes | LOW, but poor value: the other ~1.48 GB is hardlinked to `%LOCALAPPDATA%\pnpm\store` and stays on disk. Pruning that store too would affect other projects - REVIEW, out of scope |
| C | Delete `tmp/` caches and venvs **after owner review**: `tmp/uv-cache` + `tmp/omnivoice/.venv` (must go together), `tmp/hf-cache`, `tmp/whisper`, `tmp/pkuseg-home`, loose probe files | 19.91 GB | **11.85 GB** (all of tmp); ~11.9 GB if the two nested clone source trees are preserved | re-download/reinstall: torch/CUDA venv + HF model + whisper + spaCy | ~11.8 GB of downloads + Python env rebuild | MEDIUM - nothing here is project source, but `tmp/` is a live developer scratch area holding two nested clones with local edits. Deleting the caches/venvs around them is low risk; deleting the clones is not. **REVIEW with the user/developer first.** |
| - | `.tmp-fix/` (21.1 MB, unique debug state) | 21.1 MB | 21.1 MB | **not regenerable** | loses patched-JS experiment + session dumps | HIGH - do not delete |
| - | `.git` (358.3 MB history) | 358.3 MB | 358.3 MB | not regenerable locally | loses all history and branches | do not touch |
| - | Tracked working tree (71.4 MB) | 71.4 MB | 71.4 MB | recoverable from git only if committed | loses uncommitted work | do not touch |

**Bottom line:** the only large, genuinely regenerable item is `tmp/` (11.85 GB physical; 8.23 GB is the torch/uv-cache pair, 3.27 GB is the OmniVoice HF model cache, ~0.4 GB the rest). Build outputs add 148 MB and the dependency installs add ~100 MB of truly in-tree data. Total realistic safe reclaim: **~11.9-12.1 GB physical, i.e. 85-87% of the 13.996 GB unique footprint**, lifting apparent size from 22.11 GB to roughly 0.45-0.7 GB - and it requires owner sign-off for the `tmp/` scratch area. A conservative first step that needs no judgement call is Tier A (build outputs, 148 MB) plus `.pnpm-store` (18.7 MB).

**What must NOT be done:**
- Do **not** delete the checkout itself. It is the source repository for the project, with active uncommitted work (section 7), three local branches, and a valid remote. Moving/deleting it would destroy work that exists nowhere else.
- Do **not** touch git state (no reset/clean/stash/gc/prune) to "tidy" the 12 modified files.
- Do **not** delete `.tmp-fix/`, the 3 untracked `.agents` notes, or the two nested clones in `tmp/`.
- Do **not** count the full `node_modules` apparent 1.56 GB (or the 1.44 GB global pnpm store share) as in-tree reclaim: only 81.4 MB of it is actually freed from this checkout.

## 9. Installed harness vs checkout (independence check)

| Fact | Evidence |
|---|---|
| Installed app | `C:\Users\I'm Mat Man\AppData\Local\Programs\DeepSeek Harness\DeepSeek Harness.exe`, FileVersion/ProductVersion **0.2.1-rc.2**, installed 2026-10-17, total 1,043.3 MB / 7,814 files, packaged Electron: `resources\app.asar` 182.8 MB |
| Running session | 11 `DeepSeek Harness.exe` processes, `ExecutablePath` all under the install directory above; harness runtime context reports the current implementation checkout as `...\AppData\Local\Programs\DeepSeek Harness\resources\app.asar\dsh\` - i.e. inside the installed app, not `C:\AI_Work` |
| Checkout version | root `package.json`: `@deepseek-ai/dsh-root` **0.1.5-rc.2**, `packageManager: pnpm@11.7.0`; HEAD `6882c0c2c6` dated 2026-10-08; feature branch has no remote-tracking branch; `origin/master` is further ahead (`687f282e86`, 2026-10-17 +0800) |
| Launcher in checkout | `launch_deepseek_harness.bat` says (verbatim) it "Runs the PUBLISHED harness installed for the VS Code extension, not a local source build" and points at `%USERPROFILE%\.dsh-vscode\server\node_modules\@deepseek-ai\dsh\lib\bin.js` |
| Conclusion | The running harness is a **newer, self-contained packaged build (0.2.1-rc.2)** and does not depend on the 0.1.5-rc.2 checkout. Deleting the checkout would not break this session - but it would destroy the developer's active working copy, so it is still **not recommended**. If the owner ever does remove it, remember it is a git repo with uncommitted work, not a cache. |

## 10. Caveats / method notes

- Apparent sizes include hardlinks; use the physical numbers for space decisions. Bytes are decimal (1e9) unless marked GiB; 22.11 GB = 20.59 GiB.
- 7,894 reparse-point directories (pnpm junction links such as `website/node_modules/*`, `vendor/*/node_modules/@deepseek-ai/*`, `.claude/skills`) were skipped during traversal, so pnpm-linked package trees are counted once at their real target under `node_modules/.pnpm`. This avoids loop inflation and matches how the parent audit's 20.59 GiB figure was produced (our file count 156,781 matches exactly).
- Walk stats: 0 inaccessible directories, 0 inaccessible files, 0 failed file-identity opens. 7.9 s for the full 156,781-file identity pass.
- `git ls-files` reports 10,338 tracked files; 10,336 matched in the worktree byte-for-byte (two paths use git's quoted-path form in output; <= a few KB difference, immaterial to 71.4 MB).
- No writes of any kind were performed by this audit: no deletions, moves, renames, package installs, builds, launches, or git write commands. Read-only metadata scans and individual small-file reads only.
