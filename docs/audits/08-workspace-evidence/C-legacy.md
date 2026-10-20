# C — Legacy projects and small folders in `C:\AI_Work`

Read-only audit of the 15 top-level `C:\AI_Work` folders that are **not** the main repo
(`Akao_Sequencer`, 13.59 GB) and **not** the harness checkout (`deepseek-harness`, 20.59 GB).
Both of those are other audit tracks and are out of scope here.

- **Date:** 2026-10-19
- **Auditor:** legacy-auditor (read-only; see "Method and guardrails")
- **Deliverable:** `scratch/workspace-audit-2026-10-19/C-legacy.md` (this file)
- **Total in scope:** 15 folders, **590.27 MB**, 7,119 files, largest 361.45 MB (`Kikuta_patch`)

Quick verdict index:

| Verdict | Folders |
|---|---|
| **KEEP** (required by the product, the harness, or unique user work) | `PSF-SPU-Player`, `helper_sources`, `dsh-plugins`, `dsh-markdown-viewer`, `waveform_to_FM`, `Kikuta_patch` (with prune), `Sarah_game` (with prune), `TranslatorTestPyApp` |
| **KEEP-BUT-PRUNE** | `Kikuta_patch`, `Sarah_game`, `PSF-SPU-Player` (scratch cache only) |
| **ARCHIVE-BEFORE-DELETE** | `dsh-custom-backup`, `dsh-rename-tools`, `destmodal_obj`, `Akao_Sequencer-acl-recovery`, `dsh-acl-recovery` |
| **DELETE** (safe, verified) | `B70Test` |
| **REVIEW** (cited external reference; human call) | `_external` (`soundcraft`) |

**Nothing was deleted, moved, renamed, built, run, or launched.** This document only recommends.
The unique-data list in §6 is the part that must be read before any cleanup: several of these
folders are the only copy of something.

---

## 1. Method and guardrails

- Size, file-count and last-activity figures come from metadata scans
  (`Get-ChildItem -Recurse -File` + `Length`), never from reading file contents of generated trees.
- No recursive content search was run over `node_modules/`, `build*/`, `scratch/`, `dist/` or `.git/`
  (AGENTS.md §6a). The only content searches were over the main repo's `docs/`, `tools/` and `tests/`
  source trees, the auditors' own deliverable directory, and small config/manifest files (`< 200 KB`).
- Git commands were read-only (`status`, `log`, `branch`, `remote`, `rev-list`, `show-ref`,
  `bundle list-heads`). No `checkout`/`reset`/`clean`/`stash`, no index or ref writes.
- No executable, `.cmd`, `.bat` or `.ps1` was run. (`tools/` scripts inside these folders were only
  read, never invoked.)
- Path conventions: all paths below are absolute Windows paths; sizes are MB (1 MB = 1,048,576 bytes).

> Note on an existing file in the deliverable directory: `scratch/workspace-audit-2026-10-19/`
> already contained `cross-analysis.md` and `file-inventory.csv` (produced by another track).
> They were not modified.

---

## 2. Dependency evidence (what is actually cited or loaded)

This is what separates "looks abandoned" from "safe to delete". Four independent sources were checked.

### 2.1 `docs/20-diagnostic-tools.md` — the external-oracle contract

| Citation | What it says |
|---|---|
| `docs/20-diagnostic-tools.md:6-7` | The two oracles "live **outside the checkout**. They were moved out of `Akao_Sequencer\helper_sources\` so that they are not deleted when scratch or build trees are cleaned" |
| `docs/20-diagnostic-tools.md:17` | `AKAO MML Compiler source` → `C:\AI_Work\helper_sources\AKAO_MML_Compiler_Source_v1.05\` |
| `docs/20-diagnostic-tools.md:130-132` | Path plus "**Also** `C:\AI_Work\helper_sources\AKAO_MML_Compiler_Source_v1.05_2026-10-07.zip` (the as-received archive)"; provenance "Donated by BRR890. `AKAO_MML_Compiler_Handover.txt` is its own handover note" |
| `docs/20-diagnostic-tools.md:401-402` | "it drives PSF-SPU-Player's own `psf_spu_trace` target (built from `C:\AI_Work\PSF-SPU-Player`, see that repo's `MCP-BUILD.md`)" |
| `docs/20-diagnostic-tools.md:591` | `tools\psf_trace.ps1` "drives PSF-SPU-Player's own core" |
| `docs/20-diagnostic-tools.md:22-23` | "**Neither is a dependency**: nothing in the build, the tests or the packaging reads these paths. They are **oracles**" — the build/test claim is true, but the *tools* scripts do read them (§2.3) |

`docs/14-mml-view.md:6` repeats the compiler path as the MML-dialect reference, and `docs/README.md:103`
indexes both oracles by the same paths.

### 2.2 `docs/20` says "moved out of `Akao_Sequencer\helper_sources\`"

Verified: `C:\AI_Work\Akao_Sequencer\helper_sources` **does not exist** today. The surviving copy is
exactly the top-level `C:\AI_Work\helper_sources` audited here. If this folder were deleted, the
external-oracle contract in docs/20 §20.4 would point at nothing.

### 2.3 `tools/` scripts depend on `C:\AI_Work\PSF-SPU-Player` (and therefore on its built exes)

- `tools/psf_trace.ps1:108-111` — `$PlayerRoot = ... else { 'C:\AI_Work\PSF-SPU-Player' }`
  (override `AKSEQ_PSF_PLAYER`), and `:174` points the user at `C:\AI_Work\PSF-SPU-Player\MCP-BUILD.md`.
- `tools/psf_mcp_client.py:40-41` — `PLAYER_REPO = os.environ.get("AKSEQ_PSF_PLAYER", r"C:\AI_Work\PSF-SPU-Player")`.
- `tools/psf_export_compare.py:13`, `tools/psf_selfcontained.py:5-11`, `tools/spu_volume_trace.py:2-5`
  cite the player as the trace oracle.
- `tests/CMakeLists.txt:1003-1010` confirms the *test suite* does **not** need the external checkout;
  the dependency is on the diagnostic tool path, not on `ctest`.

### 2.4 The installed DeepSeek Harness loads files from `C:\AI_Work\dsh-plugins` and `C:\AI_Work\dsh-markdown-viewer`

The active desktop profile config is
`C:\Users\I'm Mat Man\.dsh\profiles\desktop\cordis.patch.yml`:

- `:164-168` inserts `id: peak-hours` with
  `name: 'C:/AI_Work/dsh-plugins/dsh-peak-hours/lib/index.js'` — an **absolute path into the audited
  folder**. Verified that file exists (`lib/index.js`, 769 bytes, 2026-10-13).
- `C:\Users\I'm Mat Man\.dsh\profiles\desktop\package.json:21-34` lists profile bundles that are
  installed under `.dsh\profiles\desktop\node_modules\` (published copies, not links) —
  `dsh-agent-auto-continue`, `dsh-antigravity`, `dsh-llm-local-server`, `dsh-markdown-viewer`,
  `dsh-model-guidance`, `dsh-quota-panel`, `dsh-ui-imgrescale`.
- The **web** profile, `C:\Users\I'm Mat Man\.dsh\profiles\web\package.json:8-15` and
  `pnpm-lock.yaml`, declares `file:` dependencies that resolve **directly into** the audited folders:
  `dsh-agent-auto-continue`, `dsh-antigravity`, `dsh-llm-local-server`, `dsh-model-guidance`,
  `dsh-quota-panel`, `dsh-ui-imgrescale` (all under `C:/AI_Work/dsh-plugins/…`) and
  `dsh-markdown-viewer` (`C:/AI_Work/dsh-markdown-viewer`).

Consequence: `dsh-plugins` and `dsh-markdown-viewer` are **live or load-path-referenced** — REVIEW at
worst, never DELETE.

### 2.5 `README.md` credits two of these folders' contents

- `README.md:279-281` credits BRR890's PSF SPU Player for playback measurement and the donated
  AKAO MML compiler that "settled our MML dialect" → covers `PSF-SPU-Player` and `helper_sources`.
- `README.md:287-289` credits **SoundCraft** (`https://github.com/storytold/soundcraft`, MIT/Apache-2.0)
  as the source of studied UI-smoothness techniques → makes `_external\soundcraft` a *cited
  reference*, not an orphan download.
- `docs/81-instrument-standard.md:723,876,894` documents `--shot-dialog instdest` and
  `shots/instdest.png`, `shots/instdest-ff4.png` as evidence → `destmodal_obj` is the throwaway probe
  behind that evidence.

Additional doc citations for `PSF-SPU-Player` (all name the `C:\AI_Work` checkout or its built exes):
`docs/21-akao-overlay-voice-research.md:958-971`, `docs/23-snes-akao-v1-reverse-engineering.md:130-132`
(`tools/mcp_server.py`, `psf_spu_trace.exe`), `docs/32-master-modulation-table.md:201-218`
(`source/build/mingw32-release/psf_spu_trace.exe`, with a `Zone.Identifier` check), `docs/64-ff8-driver-code-map.md:57-97`
(`ff8_pc_trace` CMake target and exe), `docs/66-ff8-external-references.md:70,846` (MCP-BUILD.md, "local
read-only checkout"), `docs/73-ff9-external-references.md:16`, `docs/78-ff8-dynamic-channel-allocation.md:1218`,
`docs/79-ff8-drum-instrument-pan-reverb.md:677,891-893,1305`, `docs/82-ff9-dynamic-channel-allocation.md:1213`.

---

## 3. Per-folder findings

### 3.1 `C:\AI_Work\PSF-SPU-Player` — **KEEP** (16.88 MB, 222 files, active 2026-10-17)

| Item | Value |
|---|---|
| Purpose | Source checkout of [brr890/PSF-SPU-Player](https://github.com/brr890/PSF-SPU-Player) v1.63 @ `c741dc0`, instrumented as the **headless PSX/SPU measurement oracle** for this project |
| Git | Repo, branch `main`, HEAD `c741dc0` ("Update PSF SPU Player to Ver 1.63", 2026-10-08). **Not clean** |
| Modified tracked | `source/CMakeLists.txt`, `source/app/psf2_spu2_player.c` (+273 lines: MCP-liveness indicator), `source/src/providers/psf2_provider_audacious.cc`, `source/third_party/psf2_core/upstream/audacious-plugins-master/src/psf/psx.cc`, `.../psx_hw.cc` (5 files, +341/−1) |
| Untracked (unique) | `MCP-BUILD.md`, `tools/` (mcp_server.py, mcp_live.py, mcp_status.py, check_mcp.py, check_live.py, check_indicator.ps1), `source/app/psf_spu_trace.c`, `source/app/ff8_pc_trace.c`, `scratch/` |
| Build outputs | `source/build/mingw32-release/`: `psf_spu_trace.exe` (893,202 B, 2026-10-08), `ff8_pc_trace.exe` (941,757 B, 2026-10-17), `psf_spu_player.exe` (1.10 MB), `libpsf2_provider_imported.a` |
| `scratch/` | `trace-cache/` only: 2 cached traces of "318 You Can Hear the Cry of the Planet" (3 s = 906 KB, 12 s = 3.78 MB). Regenerable by re-running the tracer |
| Classification | **Source** (1.6 MB of real source) + **build output** (10.04 MB under `source/build`, incl. the depended-on exes) + **scratch** (4.47 MB cache) + `.git` 0.48 MB |
| Dependency | **Direct.** `tools/psf_trace.ps1:111` and `tools/psf_mcp_client.py:41` default to this path; docs/20 §20.8 and 8 other docs cite the built tracers by absolute path. Note the shipped GUI oracle used for manual A/B is a *different* copy at `C:\AI_Tools\PSF-SPU-Player-v1.62-win32\` (docs/20 §20.1) — this folder is the **source and measurement build**, not a duplicate of the GUI package |
| Verdict | **KEEP — never delete.** This is not an abandoned project: it is the live oracle checkout, and `source/build/mingw32-release` is depended on. Optional prune: `scratch/trace-cache/` (4.47 MB, regenerable cache) and `tools/__pycache__/` (0.05 MB) → **4.52 MB reclaim**, zero risk; leave all build outputs alone |

### 3.2 `C:\AI_Work\helper_sources` — **KEEP** (0.27 MB, 10 files, active 2026-10-07)

| Item | Value |
|---|---|
| Contents | `AKAO_MML_Compiler_Source_v1.05\` with `akao_mml.py` (119 KB), `akao_mml_gui.py` (55 KB), `akao_late.py`, `ps1_e_commands.json`, `ps1_l_commands.json`, `rs3_commands.json`, `test_tick_display.py`, `akao_mml_gui.pyw`, and `AKAO_MML_Compiler_Handover.txt` (21 KB); plus `AKAO_MML_Compiler_Source_v1.05_2026-10-07.zip` (54,393 B) |
| Git | None |
| Classification | **Source** (donated third-party), + the as-received archive |
| Dependency | **Cited by exact path and exact zip filename** in docs/20 §20.4 and docs/14 §, credited in `README.md:280-281`. It is the tie-breaker authority for the MML dialect in docs/14 (`0xA3` vs `0xA8`, the `0x83` tie boundary, `_patch_address_commands` relocation) |
| Verdict | **KEEP — never delete.** Confirmed the task's question: it *is* cited and must stay. Nothing to prune (all 10 files are the source or its archive; the archive is deliberately retained per docs/20 `:131`) |

### 3.3 `C:\AI_Work\Kikuta_patch` — **KEEP-BUT-PRUNE (≈300 MB)** (361.45 MB, 2,518 files, last activity 2026-09-05)

| Item | Value |
|---|---|
| Purpose | Finished SNES ROM-hacking workspace: "The Unbreakable Unity" (music by Hiroki Kikuta, streaming code by Ikari_01) — a TSSF company splash screen (Mode 7 zoom + SPC700 jingle), a subtitle-caption scene (Mode 3 BG2 subscreen color math), and a 40-minute Kikuta audio stream scene. `README.md`, `HANDOFF.md` (2026-09-03), `HANDOFF_TO_DEEPSEEK.md` (2026-09-04), `codebase_map.md` describe it as **100% complete and verified on Mesen 2** |
| Git | **None.** Every iteration is preserved only by the folders themselves |
| Structure | Loose files + 11 subdirectories: `assets/` (logo artwork + Mode-7 tile/palette/map variants), `backups/` (277.86 MB), `builds/` (32.56 MB), `data/` (0.02 MB, generated caption tiles/maps), `history/` (20.84 MB), `notes/` (ANALYSIS.md), `recordings/` (5.49 MB, 9 WAVs), `rom/` (original + work, 4.00 MB), `screenshots/` (0.66 MB, 653 files), `src/` (0.35 MB, 30 files), `tools/` (1.72 MB, 277 files) |
| Source | `src/splash.asm` (27 KB), `src/captions.asm` (11 KB), the diag/cellsweep iterations, `tools/` (200+ purpose-written Python probes: asar driver, VRAM/CGRAM readers, Mesen MCP snapshots, disassemblers, jingle builders, verification scripts) |
| Build output | `builds/`: 16 `.sfc`/`.smc`/`.spc`/`.wav` (32.53 MB) — final `unity_patched.sfc` plus 15 experimental ROMs (`unity_perfect`, `base`, `splash_diag`, `diag1/3/5/6/7`, `cellsweep`, `spy`, `probe`, `matrix_lean`, `matrix_zoomstart`, `matrix_zoomhalf`, `matrix_hold`) |
| Scratch/backup | `backups/`: 133 ROM/SPC/WAV files = **271.84 MB** (whole-worktree snapshots `PRE_*`, `PRISTINE_VERIFIED`, duplicated nested `backups/backups/`). `history/`: 7 ROM copies = 14.22 MB plus per-increment `.asm` snapshots |
| Unique data | `assets/logo/logo_original.png` + `logo_nobg.png` and the Mode-7 conversions; `recordings/*.wav` (the jingle-authoring attempts, the user's own captures); `src/*.asm` with the full NMI/HDMA/color-math reasoning in `HANDOFF.md`; `rom/original/CompanyLogoAndSong_ORIGINAL.smc` (the untouched source ROM); final ROMs and the last `.asm` state |
| Dependency | None on the main repo. `grep` of `docs/`, `tools/`, `tests/` found **no** reference to `Kikuta_patch`, `Kikuta`, `Unbreakable`, `Ikari_01` or `tssf`; nothing outside the folder links to it |
| Verdict | **KEEP-BUT-PRUNE.** An old *completed* project, not scrap; it is the only copy of a month of work (no VCS). The reclaim is entirely **duplicate ROM binaries**, not content: drop the ~130 snapshot ROMs under `backups/` (**≈260 MB**), the 15 diagnostic ROMs under `builds/` while keeping the final `unity_patched.sfc` + `VERIFY_LOG.csv` + `.sym` (**≈30.5 MB**), and the 6 intermediate ROMs under `history/` while keeping every `.asm` snapshot (**≈12 MB**). Estimated reclaim **≈300 MB**, low risk because `rom/original` + `rom/work` + `PRISTINE_VERIFIED` + the final build already preserve the ROM lineage. Keep all sources, notes, artwork, recordings, screenshots, and `tools/` (the 200+ probe scripts are the project's research record). Do not delete the folder |

### 3.4 `C:\AI_Work\Sarah_game` — **KEEP-BUT-PRUNE (≈54 MB)** (73.94 MB, 2,674 files, last activity 2026-08-20/21)

| Item | Value |
|---|---|
| Purpose | "Sarah's FitPet Game" — a personal Vite + Three.js interactive 3D health-pet web app (chibi ragdoll cat and corgi, procedural Canvas textures, touch controls, 19.5:9 mobile layout) |
| Git | Repo, branch `master`, HEAD `aaf1c56` "feat(v5): update textures for realistic ragdoll mask and corgi markings, clamp ears to head", **clean working tree**, 5 commits, 1,268 tracked files, **no remote** |
| Breakdown | `node_modules/` **53.57 MB** (1,155 files), `.git/` 19.24 MB (1,401 files), `history/` 0.52 MB (99 files, timestamped code backups `v3`…`v5`), `dist/` 0.51 MB (built `index-*.js` 526 KB + CSS + assets), `src/` 0.06 MB, `test/character_test.js` |
| Classification | **Source** (`src/`, `index.html`, `test/`) + **dependency install** (node_modules) + **build output** (`dist/`) + **history backups** |
| Dependency | None on the main repo (no reference found); `package.json`/`package-lock.json` present, so `node_modules` is reproducible with `npm install` |
| Verdict | **KEEP-BUT-PRUNE.** The repo is a clean, complete personal project — keep it (small, unique, and the only copy of the character art). Prune `node_modules/` (**53.57 MB**, regenerable from `package-lock.json`) and optionally `dist/` (**0.51 MB**, rebuildable) → **≈54 MB** reclaim. Keep `history/` (0.52 MB): with only 5 commits it likely holds pre-git iterations, and it is far too small to be worth the risk |

### 3.5 `C:\AI_Work\dsh-custom-backup` — **ARCHIVE-BEFORE-DELETE** (115.25 MB, 69 files, 2026-09-13)

| Item | Value |
|---|---|
| What it is | A manual backup of the **custom local layer of the DeepSeek Harness source repo** as of 2026-09-13, taken while that layer was being rebuilt onto a GitHub fork. Not a backup of the installed desktop app |
| Contents | `repo-all-refs.bundle` **114.82 MB** (120,394,318 B git bundle: all refs of the harness checkout, incl. 12 `refs/dsh/checkpoints/session-*` and `refs/dsh/translation-pairing/snapshots/*`), `worktree-uncommitted.patch` 0.05 MB (docs/config-catalog + model-name edits), `branch-commits/0001-backup-custom-local-layer-2000px-scaler-local-llama-.patch` 0.26 MB (the `940bf300` "backup: custom local layer (2000px scaler, local llama server, auto-continue, vision default + wiring)" commit), `extracted/` 0.07 MB (4 package sources at `0.1.0-rc.8`), `profile-web-config/` (old web-profile `cordis.yml`, `cordis.patch.yml`, `model-guidance.mjs`, pnpm files), `untracked/` (`launch_deepseek_harness.bat`, `tool-progress-model.ts`, `tool-progress.client.spec.ts`), 17 boot logs (0.04 MB), `stop-dsh-server.ps1` |
| Superseded? | **Mostly, but not entirely.** (a) The branch-commit patch is already in `C:\AI_Work\deepseek-harness` as branch `backup/custom-local-2026-09-07` (tip `940bf300`, same subject) — superseded. (b) `extracted/` packages are `0.1.0-rc.8` (2026-09-07); the successors now live in `C:\AI_Work\dsh-plugins` at `1.0.0` and are installed in the profile — superseded. (c) `profile-web-config` is superseded by the live web profile (its `model-guidance.mjs` is literally retained there as `model-guidance.mjs.retired-20260913`). (d) The bundle: 49 refs vs 84 in the live repo today; of three sampled heads, two are present in the live repo but **`0082d9178bf65de5703f74eeb3dbff3e094aea21` (a translation-pairing snapshot) is MISSING** — the live repo no longer has every object the bundle holds. (e) The installed desktop harness is unrelated to this backup's timeframe, so "is it superseded by the installed harness" is the wrong frame: it backs up a *source checkout*, and that checkout still exists |
| Verdict | **ARCHIVE-BEFORE-DELETE.** Archive the bundle + the two patch files + `untracked/` first (≈115.1 MB once archived, reclaim **≈115 MB**), then the rest may be deleted. The 0.04 MB of boot logs and `stop-dsh-server.ps1` are noise. Risk if deleted now: medium — the bundle is the only copy of at least one ref, and `untracked/tool-progress-model.ts` has no live-home equivalent found in the checkout (no `tool-progress*` file exists outside `node_modules`) |

### 3.6 `C:\AI_Work\PSF-SPU-Player\scratch` — see §3.1 (folded into the same verdict)

### 3.7 `C:\AI_Work\dsh-plugins` — **KEEP** (1.34 MB, 66 files, activity 2026-10-10/13, max mtime 2026-10-17)

| Item | Value |
|---|---|
| Purpose | Development worktrees for local DeepSeek Harness plugins (8 folders: `dsh-agent-auto-continue`, `dsh-antigravity`, `dsh-llm-local-server`, `dsh-model-guidance`, `dsh-peak-hours`, `dsh-quota-panel`, `dsh-ui-imgrescale`, plus `_diag/` with two smoke scripts) |
| Manifests | Every folder has `package.json` + `cordis.patch.yml` (+ `README.md` for 4). Versions: agent-auto-continue 1.0.0, antigravity 0.0.4, llm-local-server 1.0.0, model-guidance 1.0.0, **peak-hours 1.0.0**, quota-panel 0.9.1, ui-imgrescale 1.0.0 |
| Loaded by the installed harness? | **Yes — `dsh-peak-hours` is loaded by absolute path** from the active desktop profile (`C:\Users\I'm Mat Man\.dsh\profiles\desktop\cordis.patch.yml:164-168`, entry point verified present: `lib/index.js`, 769 B, 2026-10-13). The other six are *not* loaded from here (the same-named packages are installed under `.dsh\profiles\desktop\node_modules\`, real directories, same versions), **but** the web profile's `package.json:8-15` declares them as `file:` dependencies into these folders, so a `pnpm install` for that profile would break if they vanished |
| Classification | **Source** only (small builds under each `lib/`) |
| Verdict | **KEEP.** At least one folder is live, and the rest are the editable sources behind installed plugins plus declared `file:` deps of the web profile. Task answer: any DELETE recommendation here would be wrong. Optional prune: `_diag/` (0.01 MB) only |

### 3.8 `C:\AI_Work\dsh-markdown-viewer` — **KEEP** (0.12 MB, 16 files, 2026-09-13)

| Item | Value |
|---|---|
| Purpose | Local plugin source: clicking a Markdown path in the dsh web GUI opens it as an in-harness modal instead of VS Code. Has `src/` + built `lib/` (`client.js` 34 KB, `index.js` 12 KB), `scripts/` (build + verify), `cordis.patch.yml`, `package.json` (v1.0.0, private, MIT) |
| Live status | **Yes.** Declared as `file:C:/AI_Work/dsh-markdown-viewer` in the web profile (`package.json:12`, `pnpm-lock.yaml:33-34,118-119`), listed in the desktop profile's bundles (`package.json:30`), and installed at v1.0.0 under `.dsh\profiles\desktop\node_modules\dsh-markdown-viewer` |
| Classification | **Source + small build output** |
| Verdict | **KEEP.** It is one of the plugins that makes the current GUI work; the `file:` dependency also makes it a build input of the web profile. Only the three `restart-web*.log` files (342 B total) are disposable |

### 3.9 `C:\AI_Work\dsh-rename-tools` — **ARCHIVE-BEFORE-DELETE** (3.39 MB, 183 files, 2026-10-01)

| Item | Value |
|---|---|
| Purpose | One-off migration tool (2026-10-01) that appends a user-owned `session/title` event to cold DSH session logs and refreshes the projection-cache title rows. `apply.mjs` acquires the same kernel write-lease semaphore the app uses; `backup/` holds 161 pre-edit session JSON copies; `report.json`/`applied.json`/`survey.json` are the run record |
| Loaded by the harness? | **No.** It is a standalone Node script run once, not a plugin; no config references it |
| Classification | **Scripts** (≈20 `.mjs`) + **backup of user session data** (2.67 MB) + JSON reports (0.62 MB total) |
| Verdict | **ARCHIVE-BEFORE-DELETE.** Reclaim **3.39 MB** after archiving — chiefly `backup/` (2.67 MB of session-log copies, which is user history, so archive rather than discard) and the reports. No live dependency; the edit it performed is already applied. Low risk |

### 3.10 `C:\AI_Work\waveform_to_FM` — **KEEP (prune .tmp)** (2.51 MB, 839 files, activity 2026-09/10-01)

| Item | Value |
|---|---|
| Purpose | A complete self-authored tool: **waveform → YM2612 FM voice fitter** (`ymfit`) — sample-accurate OPN2 core, mixed-integer patch optimiser over all 8 algorithms, Tk GUI, A/B tester, register-dump/`tfi`/VGM/Markdown exporters, 21-check verification suite, and 580 extracted Game Boy wave-channel wavetables (`examples/gbc_waves/`) |
| Git | None |
| Contents | `ymfit/` (40 files), `examples/` (739 files), `reference/` (6 files — upstream ymfm/Nuked sources kept for traceability, not imported), `patches/`, `targets/`, `tests/`, `tools/`, `README.md` (649 lines), `pyproject.toml`, `run_gui.py`, `.tmp/` (17 files, 0.42 MB of one-off fit outputs/logs incl. `fm_fit_results*.json`) |
| Classification | **Source (user's own)** + examples + **scratch** (`.tmp/`) |
| Dependency | None on the main repo; not referenced in `docs/`. But it is a finished personal project with its own verification story — not "left-behind junk" |
| Verdict | **KEEP.** Reclaim only `.tmp/` (0.42 MB) if wanted. Deleting the folder would destroy a working tool with no VCS and no published copy; nothing here justifies that. Examples/gbc_waves is regenerable from the user's BPS_Engine bank via `tools/extract_gbc_waves.py` but is only 0.6 MB |

### 3.11 `C:\AI_Work\_external` (`soundcraft`) — **REVIEW** (13.77 MB, 450 files, 2026-10-17)

| Item | Value |
|---|---|
| What it is | A pristine clone of **SoundCraft** ([github.com/storytold/soundcraft](https://github.com/storytold/soundcraft)) — an open-source, pure-Rust DAW (recording/editing/mixing, egui UI, 16 crates, 3 apps). Branch `main`, HEAD `2578ea6` "Release 0.8.0" (2026-10-17), `origin` set, **clean working tree**, no local changes |
| Why it is here | `README.md:287-289` credits SoundCraft as the source of studied UI-smoothness techniques; the clone is dated 2026-10-17, i.e. during recent UI work. docs/20-era oracles are unrelated |
| Classification | **External source tree**, not build output, not scratch |
| Verdict | **REVIEW, leaning keep-while-relevant.** It is not an orphan (README credits it) but it is 100% recoverable: `git clone` plus tag `0.8.0` restores it exactly, and nothing in the repo, build, tests or harness points at the local path. Human call: keep while the UI-smoothness study is live; if space is needed, delete and re-clone. Reclaim **13.77 MB**, risk: low for the product, low-medium for the study's exact revision (pin `2578ea6` if deleting the only copy matters) |

### 3.12 `C:\AI_Work\destmodal_obj` — **ARCHIVE-BEFORE-DELETE** (0.93 MB, 10 files, 2026-10-18)

| Item | Value |
|---|---|
| Purpose | Throwaway verification harness for `ui/instrument_destinations_dialog.{h,cpp}`: `build_probe.ps1` compiles the real dialog + `theme.cpp` + probe with `cl`/`moc`, links the already-built `build-ui/core/akseq_core.lib`, and runs `probe_instdest.exe` to capture the dialog. `probe_instdest.cpp` says in its own header: "THROWAWAY VERIFICATION HARNESS … it does not build build-ui and is not part of the repo (it lives outside the checkout)" |
| Contents | `probe_instdest.cpp` (0.01 MB) + `build_probe.ps1`, build outputs `instrument_destinations_dialog.obj` (0.29 MB), `probe_instdest.obj`, `theme.obj`, `moc_*.cpp`/`.obj`, `probe_instdest.exe` (0.27 MB), and `instdest-ff7.png`, `instdest-ff8.png` (0.05 MB each) |
| Evidence value | `docs/81-instrument-standard.md:876,894` cites `shots/instdest.png` and `shots/instdest-ff4.png` (`C:\AI_Work\Akao_Sequencer\shots\`, present). `destmodal_obj\instdest-ff7.png` is the same size (56,227 B) as the repo's `shots/instdest.png`, i.e. the repo copy already exists; `instdest-ff8.png` (55,117 B) is the only FF8 capture found |
| Verdict | **ARCHIVE-BEFORE-DELETE.** Delete the 0.80 MB of `.obj`/`.exe`/generated `moc` artifacts; keep (or archive) `probe_instdest.cpp`, `build_probe.ps1` and `instdest-ff8.png` (0.12 MB) as the probe's record. Reclaim **0.80 MB** (0.93 MB for the whole folder). Risk: none for the product — it rebuilt nothing in `build-ui`, and the dialog evidence is in the repo's `shots/` |

### 3.13 `C:\AI_Work\TranslatorTestPyApp` — **KEEP** (0.32 MB, 55 files, activity 2026-07/08, metadata 2026-10-03)

| Item | Value |
|---|---|
| Purpose | "LM Studio Translator Extension": `voice_translator.py` (42 KB host app) + a Manifest V3 `browser-extension/` that routes LM Studio API calls through DNR rules (`127.0.0.1:1234` CORS) and adds a floating translate button / formality badge / hover tooltip on web pages (e.g. X/Twitter). `codebase_map.md` documents it |
| Git | None |
| Contents | `browser-extension/` (9 files, 0.07 MB), `history/` (44 files, 0.21 MB — six timestamped backups + one `backup_20260816_155853`), `voice_translator.py`, `codebase_map.md` |
| Dependency | None. Not referenced by the main repo or the harness |
| Verdict | **KEEP.** Task said "old projects or utility folders someone left behind", but this is the user's own finished tool with no VCS, and it is 0.32 MB — archiving it buys nothing meaningful. If it must go, copy `history/` and the extension to an archive first. No reclaim recommended |

### 3.14 `C:\AI_Work\Akao_Sequencer-acl-recovery` — **ARCHIVE-BEFORE-DELETE** (0.05 MB, 3 files, 2026-10-04)

| Item | Value |
|---|---|
| What it is | Output of the DSH Windows-sandbox ACL repair procedure for `C:\AI_Work\Akao_Sequencer` (2026-10-04): `acl-backup-f16b1198….json` (the original DACL, 214 B), the generated restore script `acl-backup-….json.ps1` (45,460 B), and `acl-report-3599ebc5….jsonl` (11.6 KB audit trail: caller SID/integrity, each inspection and repair action, reasons) |
| Classification | **Procedural/scratch artifact** (a permission-change record), not source |
| Verdict | **ARCHIVE-BEFORE-DELETE.** Reclaim **0.05 MB** — trivial. It records what DACL change was made and how to revert it; keep while any ACL oddity persists, then archive the JSON+report and drop the generic `.ps1` |

### 3.15 `C:\AI_Work\dsh-acl-recovery` — **ARCHIVE-BEFORE-DELETE** (0.05 MB, 3 files, 2026-10-01)

| Item | Value |
|---|---|
| What it is | Same kind of procedure, one week earlier, for `C:\AI_Work\deepseek-harness` (2026-10-01): backup JSON (312 B, records an inherited `S-1-4-1002948608-742001860` ACE), 45,460 B restore `.ps1`, 11.6 KB report JSONL |
| Verdict | **ARCHIVE-BEFORE-DELETE.** Reclaim **0.05 MB**; same reasoning as §3.14. The recorded DACL is a historical snapshot — check the current ACL before relying on it to revert anything |

### 3.16 `C:\AI_Work\B70Test` — **DELETE** (0.00 MB, 1 file, 2026-09-20)

| Item | Value |
|---|---|
| Contents | Exactly one file, `test.txt`, **4 bytes** containing the word `test` |
| Purpose | A scratch test of the "Arc B70 Local" endpoint name used by the harness profile (the profile references `Arc B70 Local (Qwen3.8-27B-GSQ-RCO)` at `127.0.0.1:43187`) |
| Verdict | **DELETE.** Reclaim ≈0.00 MB. No content, no dependency; this was a smoke test |

---

## 4. Answers to the specific questions in the task

1. **`helper_sources/` — cited and must be kept?**
   **Yes.** docs/20 §20.4 (`:130-132`) names the exact folder and the exact as-received zip filename;
   docs/14:6 and docs/README.md:103 repeat the path; `README.md:280-281` credits the donated compiler as
   the MML-dialect authority. Confirmed the intended home is the top-level `C:\AI_Work\helper_sources`
   (the repo-internal `Akao_Sequencer\helper_sources` no longer exists). **KEEP.**

2. **`PSF-SPU-Player` — is `C:\AI_Work\PSF-SPU-Player` the source that must stay, does it have unique
   uncommitted work, what is in `scratch/`?**
   **Yes, it must stay**, and it is *not* a duplicate of the GUI oracle at `C:\AI_Tools\PSF-SPU-Player-v1.62-win32\`:
   the tools point at the `C:\AI_Work` checkout, and 10+ docs cite the built exes there. **Unique
   uncommitted work:** 5 modified tracked files (+341/−1: MCP-liveness indicator in `psf2_spu2_player.c`,
   the AKAO-monitor hook, `psx.cc`/`psx_hw.cc` instrumentation, the CMake targets) and 5 untracked
   items (`MCP-BUILD.md`, `tools/` MCP server + guards, `source/app/psf_spu_trace.c`,
   `source/app/ff8_pc_trace.c`, `scratch/`). None of this is in the upstream repo at `c741dc0`.
   **`scratch/`** holds only `trace-cache/` with two cached JSONL traces of one song (4.47 MB) — a cache,
   regenerable by re-running the tracer, and the one clearly-prunable part. Build outputs in
   `source/build/mingw32-release/` (`psf_spu_trace.exe`, `ff8_pc_trace.exe`, `psf_spu_player.exe`) are
   depended on and must not be deleted.

3. **`Kikuta_patch` — classify each subdirectory; is it an old project with unique history?**
   Yes: a **completed** (2026-09-05) SNES ROM-hack workspace for "The Unbreakable Unity", with **no git**,
   so every file is the only copy.
   - `assets/` — unique artwork (TSSF logo PNGs + Mode-7 tile/palette/map conversions): keep.
   - `backups/` — 277.86 MB, of which 271.84 MB is 133 whole-ROM snapshots (`PRE_*`, `PRISTINE_VERIFIED`,
     a nested `backups/backups/`): prune the ROM copies, keep `PRISTINE_VERIFIED` + all `.asm`.
   - `builds/` — 32.56 MB, final `unity_patched.sfc` + `VERIFY_LOG.csv` + `.sym` plus 15 diagnostic ROMs:
     keep the final, prune the diagnostics.
   - `data/` — generated caption tiles/maps/previews (0.02 MB): keep (tiny, regenerable).
   - `history/` — 20.84 MB, per-increment `.asm` + 7 ROM copies: keep the `.asm`, prune the ROM copies.
   - `notes/` — `ANALYSIS.md`, the ROM analysis: keep.
   - `recordings/` — 9 WAVs (5.49 MB) of jingle/reference captures: **unique user work, never delete**.
   - `rom/` — `original/CompanyLogoAndSong_ORIGINAL.smc` (untouched source ROM) + `work/unity.smc`:
     keep (only pristine copy).
   - `screenshots/` — 653 PNGs (0.66 MB) of verified live states: keep (evidence).
   - `src/` — 30 `.asm` source files including `splash.asm`, `captions.asm`, diag versions: keep.
   - `tools/` — 277 files, 200+ purpose-written Python probes plus `asar/`: keep (the research record).
   - Loose root files — handoffs, prompt files, jingle driver/song `.bin` builds, test ROMs: keep the
     handoffs/src-adjacent files, the 22 `.bin` jingle/songstream outputs are small (≈0.3 MB) and
     regenerable but cost nothing to keep.
   Reclaim is **only** in duplicated ROM/SPC/WAV binaries: ≈300 MB.

4. **`dsh-custom-backup` — backup of what, and is it superseded by the installed harness?**
   It is a 2026-09-13 backup of the **custom local layer of the `deepseek-harness` source checkout**
   (all-refs git bundle + uncommitted-work patch + the custom-plugin packages + the old web-profile config
   + untracked new files + boot logs), not of the installed desktop app. It is **mostly superseded**:
   the branch commit is in the live checkout (branch `backup/custom-local-2026-09-07`, tip `940bf300`);
   the extracted packages are `0.1.0-rc.8` and have successors in `dsh-plugins` at `1.0.0`; the old web
   config is superseded by the live web profile. **Not fully superseded:** the 114.82 MB bundle holds at
   least one ref the live repo no longer has (`0082d917…`, translation-pairing snapshot), and
   `untracked/tool-progress-model.ts` has no live-home equivalent found. → archive the bundle and patches,
   then reclaim ≈115 MB.

5. **`dsh-plugins` — are any loaded/needed by the installed DeepSeek Harness?**
   **Yes: `dsh-peak-hours` is loaded live**, by absolute path, from the active desktop profile
   (`.dsh\profiles\desktop\cordis.patch.yml:164-168`; `lib/index.js` verified present). The other six have
   installed copies at the same versions in `.dsh\profiles\desktop\node_modules\`, and the web profile
   declares `file:` dependencies on six of them. → **KEEP**, not REVIEW/DELETE.

6. **`_external/soundcraft` — what is it (450 files, 0.01 GB)?**
   A pristine clone (HEAD `2578ea6`, "Release 0.8.0", 2026-10-17) of the open-source Rust DAW SoundCraft —
   450 files across 16 crates + 3 apps + packaging/docs. It is the local copy of the project that
   `README.md:287-289` credits for studied UI-smoothness techniques. No local modifications, `origin`
   present. → **REVIEW** (cited reference, fully re-clonable).

7. **`Akao_Sequencer-acl-recovery` (3 files) and `destmodal_obj` (10 loose `.obj`s) — scrap?**
   - `Akao_Sequencer-acl-recovery` (and its twin `dsh-acl-recovery`) are **outputs of the ACL-repair
     procedure**, not source: a backup of the original DACL, a generated restore `.ps1`, and a JSONL
     audit trail. Scrap-grade value, but they document a permission change; **archive then delete**
     (≈0.05 MB each).
   - `destmodal_obj` is a **self-declared throwaway probe build**: `.obj`/`.exe`/generated `moc` output
     (0.80 MB) is scrap; the probe source + `instdest-ff8.png` are the only record of that verification and
     should be archived, not deleted. The dialog evidence itself is already in the repo at `shots/`.

---

## 5. Ranked reclaim table

Ordered by reclaim size. "Risk" is the risk of the *recommended action*, not of deleting the whole folder.

| Rank | Folder | Total | Recommended action | Reclaim | Risk |
|---|---|---|---|---|---|
| 1 | `Kikuta_patch` | 361.45 MB | Prune duplicated ROM/SPC snapshots in `backups/` (≈260 MB), diagnostic ROMs in `builds/` (≈30.5 MB), intermediate ROMs in `history/` (≈12 MB); keep all source/notes/art/recordings/final ROM | **≈300 MB** | Low — `rom/original`, `PRISTINE_VERIFIED` and the final build preserve lineage; folder has no VCS, so keep every text/source file |
| 2 | `dsh-custom-backup` | 115.25 MB | Archive `repo-all-refs.bundle`, both patches, `untracked/`; then delete | **≈115 MB** | Medium if deleted unarchived — bundle holds a ref absent from the live repo; `tool-progress-model.ts` has no live copy found |
| 3 | `Sarah_game` | 73.94 MB | Delete `node_modules/` (regenerable from `package-lock.json`) and `dist/`; keep repo/`src`/`history` | **≈54 MB** | Low — clean git repo, no remote, but 5 commits + `src` stay intact |
| 4 | `_external` (`soundcraft`) | 13.77 MB | REVIEW: keep while UI study is active, else delete (re-clonable at `2578ea6`/0.8.0) | **13.77 MB** | Low for product; pin the commit if the only copy matters |
| 5 | `PSF-SPU-Player` | 16.88 MB | Keep everything except `scratch/trace-cache/` (4.47 MB) and `tools/__pycache__/` (0.05 MB) | **4.52 MB** | None — cached traces are regenerable; do **not** touch `source/build/` |
| 6 | `dsh-rename-tools` | 3.39 MB | Archive `backup/` + reports, then delete | **3.39 MB** | Low — one-off tool, already applied, not loaded |
| 7 | `destmodal_obj` | 0.93 MB | Archive `probe_instdest.cpp`, `build_probe.ps1`, `instdest-ff8.png`; delete `.obj`/`.exe`/`moc` | **0.80 MB** (0.93 whole) | None — throwaway probe, evidence already in repo `shots/` |
| 8 | `waveform_to_FM` | 2.51 MB | Keep; optionally delete `.tmp/` (one-off fit logs/results) | **0.42 MB** | Low — `.tmp/` is scratch; the tool itself is unique user work |
| 9 | `Akao_Sequencer-acl-recovery` | 0.05 MB | Archive JSON + report, then delete | **0.05 MB** | None |
| 10 | `dsh-acl-recovery` | 0.05 MB | Archive JSON + report, then delete | **0.05 MB** | None |
| 11 | `dsh-plugins` | 1.34 MB | Keep; optionally delete `_diag/` | **0.01 MB** | None if `_diag` only; **never** the other 7 folders |
| 12 | `B70Test` | 0.00 MB | Delete | **≈0.00 MB** | None — one 4-byte file |
| — | `helper_sources` | 0.27 MB | Keep — external oracle | 0 | If deleted, docs/20 §20.4 points at nothing |
| — | `dsh-markdown-viewer` | 0.12 MB | Keep — live plugin + `file:` dep | 0 | If deleted, the web profile install and the in-GUI Markdown viewer break |
| — | `TranslatorTestPyApp` | 0.32 MB | Keep — user's own tool, no VCS | 0 | Low value but only 0.32 MB; no reason to touch |

**Totals.** In scope: **590.27 MB**. Recommended reclaim if every row above is executed:
**≈492 MB**, of which ≈354 MB (Kikuta snapshot ROMs + Sarah `node_modules`/`dist`) is duplicate or
regenerable data, ≈115 MB is the `dsh-custom-backup` archive step, ≈18 MB is the optional external
checkout and trace caches, and ≈5 MB is one-off tool/probe/ACL artifacts (`dsh-rename-tools` 3.39 +
`destmodal_obj` 0.80 + the ACL pair 0.10).
No folder needs to be deleted outright except `B70Test` (4 bytes).

**Suggested order of work** (safest first): `B70Test` → acl-recovery pair → `destmodal_obj` build
artifacts → `waveform_to_FM/.tmp` → `Sarah_game/node_modules`+`dist` → `dsh-rename-tools` after archive →
`dsh-custom-backup` after archive → `Kikuta_patch` ROM snapshots (last, and only with a file-level plan
that keeps every `.asm`/`.png`/`.wav`/`.md`).

---

## 6. UNIQUE, IRREPLACEABLE DATA — never delete

These are the things that cannot be recovered from GitHub, npm, a rebuild, or another copy on this machine.

1. **`C:\AI_Work\PSF-SPU-Player` — the entire checkout.**
   - Untracked, never-committed work: `MCP-BUILD.md`; `tools/mcp_server.py`, `mcp_live.py`,
     `mcp_status.py`, `check_mcp.py`, `check_live.py`, `check_indicator.ps1`;
     `source/app/psf_spu_trace.c`; `source/app/ff8_pc_trace.c`.
   - Uncommitted tracked modifications (+341 lines): the MCP-liveness indicator in
     `source/app/psf2_spu2_player.c`, the CMake targets in `source/CMakeLists.txt`, the AKAO-monitor hook
     in `source/src/providers/psf2_provider_audacious.cc`, and the instrumentation in `psx.cc`/`psx_hw.cc`.
   - The **built binaries** `source/build/mingw32-release/psf_spu_trace.exe`,
     `ff8_pc_trace.exe` and `libpsf2_provider_imported.a`: docs/32, 64, 78, 79 and 82 run these exact
     files. Upstream has no such targets, so a re-clone cannot reproduce them without the two untracked
     `.c` files above.
2. **`C:\AI_Work\helper_sources`** — `AKAO_MML_Compiler_Source_v1.05\` (incl.
   `AKAO_MML_Compiler_Handover.txt`) and `AKAO_MML_Compiler_Source_v1.05_2026-10-07.zip`. Donated
   third-party source, not in any repo, and the declared MML-dialect authority (docs/20 §20.4).
3. **`C:\AI_Work\Kikuta_patch` — every non-ROM file.** In particular:
   - `assets/logo/logo_original.png`, `logo_nobg.png` and the Mode-7 tile/palette/map conversions:
     the user's own company-logo artwork.
   - `recordings/*.wav` (9 files): the user's own jingle and reference captures.
   - `src/*.asm` (splash, captions, diag versions) and `tools/` (200+ purpose-written probes):
     the only record of how the ROM hack works; there is **no git repo**.
   - `rom/original/CompanyLogoAndSong_ORIGINAL.smc`: the untouched source ROM.
   - `builds/unity_patched.sfc`, `backups/PRISTINE_VERIFIED/`, `notes/ANALYSIS.md`, the handoff
     documents (`HANDOFF.md`, `HANDOFF_TO_DEEPSEEK.md`, `HANDOFF_CAPTIONS.md`, `codebase_map.md`).
4. **`C:\AI_Work\waveform_to_FM`** — the entire `ymfit` tool and its `reference/` copies; user's own code,
   no VCS. (`.tmp/` is the only scratch part.)
5. **`C:\AI_Work\TranslatorTestPyApp`** — `voice_translator.py`, `browser-extension/` and `history/`;
   user's own code, no VCS.
6. **`C:\AI_Work\Sarah_game`** — the repo (`.git`, 5 commits), `src/` (procedurally generated cat/dog
   character art), `index.html`, `test/`, and `history/` (may contain pre-git iterations).
   `node_modules`/`dist` are the only prunable parts.
7. **`C:\AI_Work\dsh-plugins\dsh-peak-hours`** — loaded live by the installed harness from this path and
   not present in any `node_modules` or registry list; the other six plugin worktrees are the only
   editable sources behind installed packages and web-profile `file:` deps.
8. **`C:\AI_Work\dsh-markdown-viewer`** — the only source of that live plugin.
9. **`C:\AI_Work\dsh-rename-tools\backup\`** — copies of DSH session logs from 2026-10-01; user history.
   Archive, do not discard.
10. **`C:\AI_Work\dsh-custom-backup\repo-all-refs.bundle`** (+ `worktree-uncommitted.patch`,
    `untracked/`) — the only copy of at least one harness ref (`0082d917…`) and of
    `tool-progress-model.ts`. Archive before any deletion.

---

## 7. REVIEW items and open questions for a human

1. **`_external\soundcraft` (13.77 MB)** — the only real judgement call. It is a cited reference
   (`README.md:287-289`), not junk, but it is a clean public clone. Keep it while the UI-smoothness study
   is live; if the 13.77 MB matters, record the revision (`2578ea6`, release 0.8.0) and delete.
2. **`Kikuta_patch` prune scope** — the recommendation is ROM-snapshot-only. Anyone executing it should
   first decide whether the 15 diagnostic ROMs in `builds/` are evidence they still want (they correspond
   to the `diag*.asm` sources, which are kept), and should never touch the `.asm`, `.png`, `.wav`, `.md`,
   or `rom/original` files.
3. **`dsh-custom-backup` archive target** — the bundle is a 114.82 MB git bundle. If no archive location is
   chosen, keep it as-is rather than deleting: it is the only copy of a ref the live repo lost.
4. **`destmodal_obj/instdest-ff8.png` (55,117 B)** — the only FF8 capture of the effect-destinations
   modal found on disk; the repo's `shots/` has `instdest.png` and `instdest-ff4.png` but no FF8 variant.
   Copy it into the evidence archive before deleting the folder.
5. **ACL recovery folders** — the two `acl-backup-*.json` files record DACLs that were modified in
   October 2026; confirm the current ACLs are healthy before archiving them, because they are the
   documented way back.
6. **Folders not in my scope that interact with these:** `C:\AI_Tools\PSF-SPU-Player-v1.62-win32\`
   (the shipped GUI oracle, separate from `C:\AI_Work\PSF-SPU-Player`) and
   `C:\AI_Work\deepseek-harness` (the live checkout the backup bundle mirrors) were read only for
   cross-checks; they belong to the other audit tracks.
