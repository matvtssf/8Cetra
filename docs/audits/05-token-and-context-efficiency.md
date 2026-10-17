# 05 — Token and context efficiency audit

**Measured 2026-10-17 ~02:45 (America/Vancouver) against the working tree at commit `093c759` plus the
in-flight FF8 doc edits.** Report only — nothing in this file has been acted on. All sizes are bytes on
disk; the token column is the usual rough `bytes / 4` estimate and is labelled as such.

This document answers the third half of the request: *"make it so my entire token limit doesn't get eaten
in one prompt for some LLMs."* The short version: the repository's **orientation material alone is
~27k tokens**, its **docs set is ~1.13M tokens**, and its **source set is ~2.45M tokens**. A fresh
agent that follows the obvious path (read `AGENTS.md`, `README.md`, then `docs/README.md`) has already
consumed a 32k-context model before it opens a single source file. The fixes are layout and indexing
fixes, not deletions of knowledge.

---

## 1. Measured context cost

### 1.1 The files every session is pointed at

| File | Size | Approx tokens | When it is read |
|---|---:|---:|---|
| `AGENTS.md` | 17.4 KB | ~4,500 | Every session (workspace instructions, auto-injected) |
| `README.md` | 10.8 KB | ~2,800 | First orientation read |
| `docs/README.md` (the "index") | 78.3 KB | **~20,000** | The documented "how to read this dossier" entry point |
| **Total orientation set** | **106.5 KB** | **~27,300** | Before any task work |

A 32k-context LLM is already full. A 128k-context model has spent ~21% of its window on orientation,
2.8% of the *documentation set*. The rest of this file explains why that set is so large and what to do
about it.

### 1.2 By area

| Area | Files | Size | Approx tokens |
|---|---:|---:|---:|
| `core/` (source + headers) | 131 | 4.91 MB | ~1.25M |
| `docs/` (all files incl. images) | 75 | 4.30 MB | ~1.13M |
| `ui/` | 62 | 2.01 MB | ~515k |
| `tests/` | 86 | 1.98 MB | ~506k |
| `tools/` | 153 | 1.82 MB | ~466k |
| `app/` | 10 | 0.65 MB | ~168k |
| **core + ui + app + tests** | **289** | **9.30 MB** | **~2.45M** |

The whole repository cannot be read by any current model. That is normal for a project this age, but it
means **what an agent is told to read first decides whether the session is useful.**

### 1.3 The individual files that break a session on first read

| File | Size / lines | Approx tokens | Problem |
|---|---:|---:|---|
| `core/include/akseq/codec/snes/ff5_rom_songs_generated.h` | 1.81 MB / 18,409 | **~452,000** | Generated song table. One read is larger than most context windows and several times a 128k one. |
| `docs/44-ff5-snes-akao-reference.md` | 401 KB / 4,759 | ~103,000 | "Read this before touching `core/src/codec/snes/`" — the instruction itself exhausts a 128k window. |
| `docs/11-open-work.md` | 363 KB / 4,687 | ~93,000 | Running record, grows forever. |
| `docs/archive/65-ff8-implementation-plan.md` | 274 KB / 2,594 | ~70,000 | Plan + census + appendix in one file. |
| `ui/shell.cpp` | 735 KB / 13,031 | ~188,000 | The whole shell in one translation unit. |
| `app/main.cpp` | 510 KB / 9,413 | ~130,000 | Retired Win32 shell, **not built by default**; kept as port reference. |
| `docs/archive/17-qt-migration-plan.md` | 272 KB / 3,000 | ~69,000 | Migration plan + four months of round logs. |
| `docs/49-ff6-snes-akao-reference.md` | 237 KB / 2,981 | ~61,000 | Verified FF6 reference. |

Five docs exceed 200 KB, three more exceed 100 KB, fifteen exceed 50 KB. The docs' **average** file is
~57 KB (~14k tokens) — a single "look at the relevant doc" is typically a 10–100k token event.

### 1.4 The docs index is not an index

`docs/README.md` is 234 lines but 78 KB because 66 of those lines are table rows averaging **831 bytes**
each, the longest **2,765 characters**. Several rows are self-contained research summaries that duplicate
what is inside the document they point at (docs 44, 49, 51–54, 57, 59, 61–66). Reading the "index" costs
about as much as reading a dozen ordinary docs.

The index also has drift:

- `58-ff5-delays-pitch-speed-modulators-measured.md`, `67-nes-pulse-noise-volume-audit.md` and
  `handoff-gemini-ff5-import.md` are not linked at all (67 is brand new).
- The row for `33-shell-round-resume.md` points at a file whose own heading reads **"32 — The shell
  round"** (numbering collision).
- One source comment cites `docs/16-qt-migration-plan.md`, which does not exist (the file is 17).
- Rows are not in filename order (55 appears after 54, 56–60 after 65, etc.).

---

## 2. Root causes, ranked by cost

### R1. The orientation set is a summary dump, not a router (~27k tokens)

`AGENTS.md` (4.5k) is rules plus **eleven full incident narratives**. The narratives are valuable but are
not needed on every turn. `docs/README.md` (20k) is a literature review. `README.md` (2.8k) is closer to
right but its status section is stale (it still says FF8/FF9 are out of scope, while docs 61–67 and the
FF8 code path exist).

**Fix shape:** rules-only `AGENTS.md` (~2–3 KB) with a link to `docs/lessons.md`; a real
`docs/INDEX.md` with **one line per document** (66 lines x ~120 bytes = ~8 KB, ~2k tokens); a
`docs/STATE.md` (~4 KB) that is the single answer to "what is the current state and what is open".

### R2. Running logs are unbounded files (~500 KB across 11/17/53/65/33/30/26)

The project's own convention is to append to a "round resume" doc every session. That is good for
durability and bad for context: the current item is buried under every previous item. `docs/11` alone is
363 KB; `docs/17` is 272 KB.

**Fix shape:** split each into `docs/STATE.md` (current, capped at ~10 KB) plus
`docs/archive/<name>-history.md` (append-only, never read unless investigating history). A one-time
split of 11 + 17 + 65 recovers ~1,000 KB (~250k tokens) from the default reading path without losing a
word.

### R3. Verified references are single huge files with no section index

docs 44, 49, 61–64 are genuinely the reference for their drivers and must stay. But an agent told
"read docs/44" cannot. Each needs a **§ table of contents at the top with 1-line summaries** and a
standing instruction in the index: *read the § named by the task, never the whole file*. docs/47 already
does this well ("Read §5 when a user reports a playback defect"); docs/44 does not.

### R4. Generated data is tracked and indistinguishable from source

`ff5_rom_songs_generated.h` is 18,409 lines / 1.8 MB of tables. It is correctly marked GENERATED at the
top, but it lives under `core/include/`, matches every `grep -r "song"`, and is included by
`akao_snes_v3_rom.h` (so it is compiled into anything including that header). An agent that greps
`ff5` and then reads a "small" header can pull it in by accident.

**Fix shape:** move generated headers to `core/generated/` (one include-path addition), add to
`.gitattributes`:

```
core/generated/** linguist-generated=true -diff
```

and add one line to `AGENTS.md`: *never read `core/generated/**`; regenerate with the named tool.* This
does not save tokens by itself; it prevents the 452k-token accident.

### R5. Root-directory dirt makes every listing expensive

Root has 303 `*.obj` (111.5 MB), 14 `*.wav` (11.8 MB), 5 `*.pkf`, 3 `*.mid`, plus settings, theme and
launchers: **~380 entries** where a source tree should have ~10. They are git-ignored (correctly), but
they are what `ls`, `Get-ChildItem`, screenshot tools and agent file pickers see first. They also explain
the "where did this binary come from" class of confusion.

The `.obj` files are the by-products of diagnostic `.cpp` probes that were compiled with no output
directory (`cl /c probe.cpp` in the repo root). 289 of the 303 basenames match a `scratch/**/*.cpp`
probe. Reclaim: **111.5 MB and ~300 directory entries**, zero source value. Root `.wav`/`.pkf` are
research renders referenced only from source comments as provenance (`kick.wav`,
`tifavibrato.wav`, `cello_comparison_vibrato.wav`, `awakening_flute_whatitssupposedtobe.mid`,
`fierce_example_repeat.mid`); they are not read by any code or test.

### R6. Three ignored storage areas are larger than the repository (~6 GB)

| Area | Files | Size | Nature |
|---|---:|---:|---|
| `scratch/` | 9,418 | 3.08 GB | Per-round probes, traces, renders, throwaway exes. Needed during a round, not between rounds. |
| `dist/` | 304 | 1.94 GB | Portable folder + **133 historical zips** (1.91 GB). |
| Build trees | 2,943 | 0.61 GB | `build-ui` (canonical), `build-release` (Oct 9), `build-nes` (Oct 16), `build-mcp` (Oct 12). |
| `FF7PSF/` | 96 | 0.71 GB | User fixtures (minipsf set + 710 MB disc image). **Must stay**; the app and tests need it. |
| `FF8PSF/` | 170 | 24.7 MB | FF8 fixtures, ignored, needed for the FF8 round. |

Worktree total: **6.51 GB**; the git history itself is only **19.4 MB**. The entire disk burden is
ignored artifacts.

Two concrete follow-ons:

- `dist/` keeps every packaged zip since the first package. Rotating to the **last 2 zips + the current
  portable folder** reclaims ~**1.9 GB**.
- The stale build trees are the exact hazard `AGENTS.md` section 5 documents (verifying against the
  wrong binary). Deleting `build-release`, `build-nes`, `build-mcp` and keeping one canonical
  `build-ui` reclaims ~**350 MB** and removes three ways to run yesterday's code.

### R7. Documentation cites git-ignored evidence paths (41 docs)

41 docs describe reproduction commands under `scratch/…`, which is git-ignored and therefore absent from
a clean clone. The numbers remain, the reproduction does not. This is a documentation defect *and* a
token trap: an agent may try to follow the command, fail, and burn a session re-deriving it.

**Fix shape:** promote the *source* of the reproduction (`.py`/`.cpp` probes, a few MB at most) into
`tools/repro/` with a README, keep the outputs in `scratch/`, and change the doc citations to the tracked
path. Then `scratch/` can be archived to external storage between rounds.

### R8. No CI and no single canonical command block

There is no `.github/` at all. Verification is local, and `AGENTS.md` section 7 hand-describes it. A
single `tools/verify.ps1` (already partly exists as `verify_both.ps1`) plus a 10-line "verification
card" in `docs/STATE.md` would let an agent verify without reading the incident history.

---

## 3. Proposed target layout (for discussion — not applied)

```
AGENTS.md                      ~2-3 KB   rules only; each rule links to docs/lessons.md
README.md                      ~6 KB     current state, build, fixtures, one screenshot
docs/
  INDEX.md                     ~6 KB     one line per doc: number, title, what question it answers
  STATE.md                     ~5 KB     current round, open defects, canonical binary, verification card
  lessons.md                   ~6 KB     the incident narratives moved out of AGENTS.md
  reference/   (44, 49, 61-64, 36-38, 24, 02, ... unchanged)
  archive/     (11, 17, 53, 65, 30, 33, handoff-*, resume-* history splits)
core/
  generated/   (ff5_rom_songs_generated.h etc.; linguist-generated; never read)
legacy/
  win32-shell/ (app/main.cpp etc.; still behind AKSEQ_BUILD_WIN32_SHELL, or tagged and removed)
tools/
  repro/       (promoted probes cited by docs)
```

### Context budget this would produce

| Step | Current | Proposed |
|---|---:|---:|
| Rules + state + index | ~27k | **~9k** |
| One reference section | 10–103k | **3–10k** (TOC-guided) |
| Task source files | 5–20k | 5–20k |
| **Typical task total** | **45–150k** | **20–40k** |

That is the difference between "one prompt eats the window" and "a full task fits with room to verify".

---

## 4. Cheap, high-value fixes ranked

| # | Fix | Effort | Tokens saved per session | Risk |
|---|---|---|---|---|
| 1 | Replace `docs/README.md` rows with one-line summaries | 1–2 h | ~18k | none (content moves into each doc) |
| 2 | Add `docs/STATE.md`; stop reading status docs for orientation | 2 h | ~20–60k | low |
| 3 | Add § TOC + "read only this §" to docs 44/49/61–65 | 3–4 h | ~50–90k per use | none |
| 4 | Split running logs into current + archive | 2–3 h | ~10–30k | low |
| 5 | Mark `core/generated/**` and forbid reading it | 15 min | prevents a 452k accident | none |
| 6 | Delete root `*.obj`, move diagnostic outputs under `scratch/diag/` | 15 min | ~300 entries per `ls` | none |
| 7 | Rotate `dist/*.zip` to last 2 and delete stale build trees | 15 min | disk/time, not tokens | low |
| 8 | Trim `AGENTS.md` narratives into `docs/lessons.md` | 2 h | ~2k/session | low (keep every rule) |
| 9 | Promote scratch reproducers to `tools/repro/`, fix 41 doc citations | 1 day | reliability, not raw tokens | medium |
| 10 | Move retired `app/` shell out of the default tree | 1–2 h | ~130k if ever read | medium (build option must move with it) |

**Explicitly not recommended:** deleting docs 44/49/61–64 or the fixture folders. They are the project's
value; the problem is routing, not existence.

---

## 5. What an agent should read, by task (a router to paste into a small model)

- **Any task:** `AGENTS.md`, `docs/STATE.md`. Nothing else by default.
- **UI task:** `ui/shell.cpp` is too large to read; use `git grep -n` for the widget/function name, read
  ±80 lines, then `docs/19-ui-spec.md` §the relevant pane.
- **FF7 codec/player task:** `docs/02` §relevant, `docs/08` §relevant; `core/src/play/player.cpp` only
  the function you need.
- **FF4/FF5/FF6/FF8 import task:** the one reference doc, **one § at a time**, plus its plan doc's
  "current status" section.
- **Diagnosis:** `docs/47-mcp-and-debugging.md` §5 recipe table.
- **Never:** `core/generated/**`, whole `docs/44`, `docs/11`, `docs/17`, `docs/65`, whole `app/main.cpp`,
  whole `ui/shell.cpp`.

---

## 6. Measurements to reproduce

```powershell
# orientation cost
Get-Item AGENTS.md, README.md, docs/README.md | Select-Object Name,Length
# docs total and largest
Get-ChildItem docs -Recurse -File | Measure-Object Length -Sum
Get-ChildItem docs -File | Sort-Object Length -Descending | Select-Object -First 10 Name,Length
# generated data
Get-Item core/include/akseq/codec/snes/ff5_rom_songs_generated.h | Select-Object Length
(Get-Content core/include/akseq/codec/snes/ff5_rom_songs_generated.h | Measure-Object -Line).Lines
# root dirt
(Get-ChildItem . -File -Filter *.obj).Count
# ignored storage
(Get-ChildItem scratch -Recurse -File | Measure-Object Length -Sum).Sum
(Get-ChildItem dist -File -Filter *.zip).Count
# history size (the only part git owns)
git count-objects -vH
```

---

*Companion reports: `01-content-inventory.md` (what is what, per folder), `02-core-bugs.md`,
`03-ui-app-bugs.md`, `04-tests-tools-build-bugs.md`, and `00-audit-summary.md`.*
