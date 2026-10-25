# 10 — Markdown staleness / handover audit, 2026-10-25

**Report + fix record.** Three read-only auditors scanned every project Markdown file for stale data,
outdated handover/status claims, broken references and numbering/index defects. This document records what
was found, what was fixed in the repo, and what remains as a recommendation. Nothing outside Markdown was
changed; no build, test or binary was run by the audit.

- **Date:** 2026-10-25, 10:40–11:10 America/Vancouver.
- **Snapshot audited:** HEAD `3f11667` + the workspace cleanup executed earlier the same day
  (`docs/audits/09-workspace-cleanup-audit-2026-10-25.md` §12: repo 14,928.8 MiB / 41,237 files, one build
  tree, zero worktrees).
- **Scope:** all 177 tracked `.md` files (plus untracked notes excluded by policy): 132 top-level `docs/`,
  16 `docs/archive/`, 10 `docs/audits/` + 6 `docs/audits/08-workspace-evidence/`, root READMEs/AGENTS/prompts,
  `legacy/README.md`, 7 `tools/**/README.md`. `.mimocode/node_modules` package docs and `scratch/` notes were
  excluded as not project documentation.
- **Method:** three read-only sub-audits — (1) authoritative/handover documents (STATE, READMEs, AGENTS,
  open-work, release notes, audits 00–09, tool readmes); (2) all 129 active feature docs machine-scanned for
  relative-link resolution, deleted build-tree/scratch/worktree paths, stale counts/versions, status headers,
  pending language and duplicate numbering; (3) archive/audits scan plus a global link-integrity pass.
  `ctest -N` was **not** run; test-count claims are static `add_test` registrations (173 in `build-ui`).
- **Units:** MiB, 1024-based.

## 1. Headline

| Finding | Result |
|---|---|
| Broken relative Markdown links | **0** — 262 relative targets across 177 files all resolve; the only 2 regex misses are C++ (`](const`, `](bool`) |
| Wrong-topic duplicate-number references | 0 (the collisions are ambiguous shorthand, not misdirection) |
| Docs that knew v0.8.0 shipped | **0 before this audit** — not STATE, not either README, not the docs index |
| HIGH stale/contradictory claims | 14 (8 active-doc status headers; 6 archive/handover docs presenting finished work as live) |
| MED stale paths/counts/status | ~20 (deleted build-tree recipes, dead `testdata/` paths, superseded refs, index gaps) |
| LOW dated measurement records | ~37 — left as history |
| Audit report status | audit 09 top summary contradicted its own §12 (Tier 2 recorded executed) |

The systemic problem: the documentation was **one release behind**. The release, the icon assets, the
self-updater, the 2026-10-19/10-25 cleanups and the closing of every feature round had all happened, but the
files that a reader (or a new agent) is told to read first still described the pre-release tree.

## 2. Fixed in this audit

### 2.1 Authoritative documents

- **`docs/STATE.md`** — header now says the first sections are current and the rest is a dated round log;
  snapshot **2026-10-25**; **v0.8.0 released** (tag `bd9cc1b`, artifacts, unsigned/portable, the
  `package_dist.ps1` prune-of-release-asset caveat, 173 registered tests); `07-fix-status.md` demoted from
  "authoritative" to the closed 2026-10-17 tracker; **UI-04's off-thread half closed** (`f48db1c`); the two
  cleanups recorded (2026-10-17 and 2026-10-25: +11.41 GiB, repo 14,928.8 MiB / 41,237 files, one build tree,
  zero worktrees, zero junctions); duplicate "Verification bar" heading renamed; deleted session tree names
  (`build-lead`, `build-ctvdr`, `build-crash`, `build-verify`, `build-mcp`, `build-check`) marked history.
- **`AGENTS.md`** — `package_dist.ps1` defaults to `-BuildDir build-ui` (not `build-release`), refuses a
  mismatched Qt kit, and prunes older `8Cetra-*.zip` including release assets; the user runs
  `dist\8Cetra\8Cetra.exe` since v0.8.0; verification-bar test snapshot updated to **173 registered tests in
  `build-ui`** (64 in the deleted `build-mcp` was the old figure); `scratch/` 13 GiB, `dist/` 38 MB,
  `build-ui/` ~630 MiB; the nonexistent `tools/mesen_run.ps1` reference removed; scratch probe-script count
  updated after the 2026-10-25 cleanup.
- **`README.md` / `README.ja.md`** — added **Download 0.8.0** (zip, `.sha256`, portable, unsigned,
  release notes, self-update); "FF8/FF9 import is new and rough" replaced with the current shipped status;
  Read/Import/Export tables updated for FFX/PSF2, NDS/2SF, SMD/WDS, MIDI, Impulse Tracker, SPC/PSF2/IT output;
  build/run instructions now use `tools/devshell.ps1` + `build-ui` and explicitly **do not** use
  `run-cetra.cmd`/`vcvars64.bat` (they contradicted AGENTS §7); every `build/` path corrected to `build-ui/`;
  the retired Win32 shell is `legacy/win32-shell/main.cpp`, not `app/main.cpp`.
- **`docs/releases/0.8.0.md`** — release date/tag/download/portability line; commit range corrected to
  **199**; the "0.8.2 build updated to 0.8.3" sentence now says "two test builds of the next version" (no such
  versions exist).
- **`docs/audits/09-workspace-cleanup-audit-2026-10-25.md`** — top summary now records that Tier 1 and the
  repo-only Tier 2 were executed and Tier 3 was declined; the LFO round is no longer called open (owner closed
  all feature rounds); untracked count 10 (7 icon images + 3 tool scripts).
- **`docs/README.md`** — Start-here block now links audit 09, audit 08, the release notes and the historical
  07; **7 missing current docs added to the index** (58, 67, 89, 132-nsnes, 145, 146, 147) plus
  `releases/0.8.0.md`; the false "The index table is complete." replaced with a dated currency statement; a
  numbering-collision note added for 21/82/132 and the archived-number set.
- **`docs/11-open-work.md`** — new **§0 CURRENT OPEN WORK (2026-10-25)** (bug-squashing only; the `FF123NES/`
  fixture gap that makes `nes_volume`/`nes_notes` skip; cleanup follow-ups; the 07 remainder); the audition
  reverb item marked **CLOSED** (docs/80, UI-07); the FF123 extension item marked **UNVERIFIED**; the FF7
  vibrato question marked **ANSWERED** (docs/32 `f = 6.53/code`); the §45 "build-tree exe needs Qt on PATH"
  claim corrected (the build now deploys Qt beside the exe, docs/57); "VERIFIED THIS ROUND" dated.

### 2.2 Active feature docs — status headers and recipes

| Doc | Fix |
|---|---|
| `09-editor-ui` | "specified, not built" → built (U1–U7), with the later editing rounds named |
| `23-snes-akao-v1` | "reverse engineering in progress" → research complete; FF4 input + SPC output shipped |
| `137-radical-dreamers` | "Phase A research / in progress" → shipped and verified 2026-10-24 (§8) |
| `133-akao-snes-v3-sd2` | "Phase C pending" → Phase C step 1 (verbatim-first `sd2` writer) landed |
| `134-suzukisnes` | "Phase C pending" → `sd3`/`smrpg` writers register/export verbatim-first |
| `138-impulse-tracker` | "in flight" → landed 2026-10-24 (docs/139–142) |
| `121-nds-nitro-2sf` | "§8 deliberately left empty" → §8 filled and extended |
| `125-ff7-disc-images` | reproduction commands now build/run `build-ui` (was the deleted `build-smd`) |
| `117-instrument-catalog`, `126-nes-sound-effects` | verification sections mark their session trees deleted and give the `build-ui` re-run |
| `49`, `50` | broken `docs/82-ff6-lfo-oracle.md` refs → `docs/82-lfo-oracle.md` |
| `114-effect-tab-coverage` | "Ship the ADSR tab (in flight)" → shipped (docs/115/116) |
| `02-formats-psf-akao` | "Next: trace the dmaf wait" → answered in the next section |
| `19-ui-spec` | "current" now carries the last-revised date and the two later supersessions (flat knobs, rail) |
| `128-snes-noise-clock` | current-tense "ctest 150/150" dated, 173-count note added |
| `20-diagnostic-tools` | cached scratch dir noted as created-on-demand after the cleanup |
| `04-verification-and-testing` | retired `testdata/`/`tests/goldens/` paths replaced by the per-game fixture sets |
| `31-ff4-per-channel-echo` | stale "should be renamed to 31" note replaced with the resolved numbering |
| `05-roadmap-and-milestones` | SPC import/export and sample-bank builders marked executed later |
| `104-psx-to-ff9-conversion` | "research only, nothing changed" → implemented and shipped 2026-10-20 (§10, docs/107) |
| `14-mml-view` | dead `docs/13` citation removed |

### 2.3 Historical/handover docs — banners and numbering

Nineteen files received a verified one-line banner under the H1 so a reader cannot mistake a finished round
for live work: `archive/` 15, 17 (said IN PROGRESS), 18, 22 (said "working list"), 25, 26-instrument (partially
acted on), 26-sequencer, 27, 28, 30, 33, 34, 42 (self-contradictory), 53 (said "To-Do list"), 65 (said "Not
implemented"), `handoff-gemini-ff5-import`; `audits/07` ("live tracker" → **2026-10-17 snapshot**) and
`audits/08` (superseded by 09); root `CT-PLAYBACK-AND-OUTPUT-PROMPT.md` and
`FF6-IMPLEMENTATION-PROMPT.md` (both are paste-in briefs for shipped rounds).

Numbering/heading defects fixed: `archive/33` H1 said `# 32`; `archive/30` H1 was unnumbered;
`docs/58` H1 was corrupted (`# F### D5. Tremolo depth -- NOT resolved`).

## 3. Remaining recommendations (not changed — require a decision or a doc-only rename pass)

1. **Renumber the collisions.** `21-` (overlay voice vs locale), `82-` (LFO oracle vs FF9 allocation),
   `132-` (MCP SFX vs N-SPC) share prefixes. Current links all resolve, so a rename pass is safe if done in one
   commit with its link updates; until then the new index note says to cite the full slug. `archive/` also has
   two `26-` files.
2. **Renumber code comments** that point at `docs/16-qt-migration-plan.md` (the file is `docs/17`): `ui/CMakeLists.txt:1`,
   `ui/song_panel.h:10`, `ui/theme.h:5` — code files, outside this Markdown pass.
3. **Small archive leftovers:** `archive/18`'s "MOOT — 8" count lists 7 IDs; `archive/27` still has a
   contradictory "Still open 1. The bar's MOVEMENT is not verified" line below its verified section;
   `archive/26-instrument` line 196 cites `scratch/ff4_detune_math.py` (deleted in the 2026-10-25 cleanup — the
   numbers are the 2026-10-10 measurement); `archive/34`'s two cosmetic opens were not re-checked.
4. **Deep-doc items the active audit could not verify:** `docs/74` §7 lists the FF9 output driver as a future
   round although an `ff9` writer is registered (`builtin_outputs.cpp:236`); `docs/91` §6 sub-lanes may have
   shipped later; `docs/120` "plan only" hub execution is unverified; `docs/104` still cites nonexistent
   `docs/96`/`docs/97` in two lines (the intended companions are 106/107) — fix when that document is next touched.
5. **Unverified claims left as-is:** `archive/handoff-gemini` §4b ("hears nothing") has no later fix naming it;
   `archive/53` §8.4 GUI-thread wedge may still be open; the release notes' "private repository" sentence
   cannot be checked from the checkout; IME status was not re-tested; UI-04 was marked closed from
   `07-fix-status` (`f48db1c`) without re-reading the code path.
6. **Test-count discipline:** the 173 figure is a static `add_test` registration count, not a ctest run. The
   next full verification run should update STATE/README with the run's own result rather than a registration
   count.

## 4. Verification of this audit's fixes

- All edits are Markdown-only; `git diff --stat` shows no source, fixture, build or binary change.
- New `docs/README.md` links were checked against the tree (58, 67, 89, 132-nsnes, 145, 146, 147 and
  `releases/0.8.0.md` all exist).
- The historical banners were inserted programmatically **after each file's first H1 only**, then spot-read:
  H1 + banner + original content, no content removed.
- The repository's Markdown link graph was re-checked by the archive auditor immediately before the fixes:
  **0 broken relative links**, so the inserted banners and index rows do not introduce dangling targets.
- Commit(s): the authoritative and active-doc fixes are in `7d27f77`; this report, the archive banners,
  README.ja, the docs index, open-work and audit-09 corrections are committed together after it.
