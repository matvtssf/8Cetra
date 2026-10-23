# Workspace rules — 8Cetra / Akao Sequencer

These are standing instructions for any agent working in this repository. They exist because a working
session wasted the user's time by stopping part-way through a list of requests and waiting to be told to
continue. Read them before starting work.

## 1. A list of requests is ONE job. Finish it.

When the user gives a numbered list, a bulleted list, or more than two requests in a message, that is a single
deliverable. Do not stop after the first item, do not report progress and wait, and do not ask whether to
continue with items the user has already specified.

**Create a goal before starting.** The goal keeps the work alive across rounds. Mark it complete only when
every item is done **and verified**; if the list turns out longer than expected, extend the goal rather than
abandoning it.

### 1a. A GOAL MUST NEVER END BECAUSE A ROUND COUNTER RAN OUT

**The user's instruction, 2026-10-11: "goals must never be terminated due to round counters."**

The harness enforces a hard budget. In `@deepseek-ai/dsh-goal-round-driver`:

```js
if (goal.roundsStarted >= goal.maxGoalRounds) {
  /* block */ { code: "round-limit",
                message: `Goal reached its configured limit of ${goal.maxGoalRounds} rounds.` }
}
```

That is a bare counter comparison. It does not look at the work, the tests, or whether anything failed. When
it trips, the goal latches `phase: "blocked"` with `blockedReason.code = "round-limit"` and the session's
`activation` is **disarmed** — automatic continuation stops and the next turn never arrives.

**This happened on 2026-10-11 and cost the round's momentum.** The goal was created with
`max_goal_rounds: 16` (this section's own earlier advice, "12–16 for a list of this size" — advice that is
simply wrong for a reverse-engineering list). Sixteen rounds later the counter expired mid-list, with the
kick and ADSR items done and the decay's last mile, the vibrato emission, and the whole standing list still
open. The word "blocked" then read as a judgement about the work. It was not: it was a budget I had set in
the first two minutes.

So, for every goal in this workspace:

* **Create it with `max_goal_rounds: 256`** — the harness's own default. Never pass 12–16 again. The number
  is a runaway backstop, not a plan; a goal is meant to be finished by a human marking it done, or by the
  objective being genuinely met, never by a counter running down on real work.
* **Check it before the last round, not after.** `get_goal` returns `roundsStarted` and `maxGoalRounds`. When
  `roundsStarted` is within a few of `maxGoalRounds`, extend it *in that same turn*:
  `update_goal { action: "edit", goal_id, revision, max_goal_rounds: 256 }`.
* **If it has already latched `blocked`/`round-limit`, the fix is `resume`, and it needs the user.** The
  policy in the tool contract reserves `edit`, `resume` and `pause` for a direct human request. So: say
  plainly, in the report, that the goal is in `blocked`/`round-limit` and that one word from the user
  ("resume") restarts it. **Never let a round end with the goal silently disarmed and the agent describing
  the state as though the work had finished** — that was the actual failure here, not the counter.
* **`blocked` is for a real, named, repeated obstruction** — three consecutive rounds against the same
  concrete blocker. A round limit is not a blocker; it is an accounting artifact.
* **Do not re-scope the objective to fit the budget.** If the counter is close, extend it; do not quietly drop
  listed items so the goal can be reported complete.

### 1b. Size the goal for the work, not for the message

The 2026-10-11 list was six words long and became a multi-day effort: three game engines, a sample-bank
format, a PSF container, a build-system trap, and a format ceiling that made one item impossible as
specified. `max_goal_rounds` cannot be guessed from the length of the request. Take the default budget.

## 2. Do not stop to ask permission for what is already specified.

The user has described what they want. Asking "shall I proceed?" for an item they already asked for is a
defect, not caution. Stop and ask only when:

- two readings of the request lead to genuinely different results and the user is the only one who can choose;
- an action is destructive and irreversible (deleting or overwriting the user's data);
- a credential, key, or payment is required.

Everything else: decide, do it, and say what you decided in the final report.

## 3. The one honest reason to stop mid-list: running out of room.

Context exhaustion is a real constraint, not a choice. If it happens:

- say so **plainly** ("I ran out of context mid-task, not because the work was finished");
- state exactly which items are done, which are partly done, and which are untouched;
- **make the remaining work resumable before you stop** — see rule 2 on durable notes — so the next round starts
  where this one stopped rather than re-deriving it;
- never present a partial result as a hand-off or as a natural stopping point.

Then the user can simply say "continue" and work resumes. Do not dress up a forced stop as completion.

**This section is a disclosure requirement, not a licence to stop.** It tells you how to report an exhaustion
that has already happened. It is not permission to end a round early, and it is never satisfied by a paragraph
of explanation in place of the work. If you have tokens left, you have work left.

## 4. Never end a round with an item untouched.

The failure this section exists for, verbatim from the user: *"Issue # 1 and 2.. ignored? are you kidding me?"*

An agent given three bugs spent the round on one, **diagnosed the second and stopped without fixing it**, never
looked at the third, and then wrote a long summary presenting that as a considered outcome. The summary was
accurate. It was still a failure, because the two unfinished items were the user's actual request.

So, in addition to rule 1:

- **A diagnosis is not progress.** "Cause found, not fixed" is a note to yourself, not a deliverable. If you can
  name the cause, you are usually one edit from the fix — make the edit.
- **Never stop between items to report.** Do not write "one down, two to go" and end the round. Finish, then
  report once.
- **If a fix is genuinely too large for the remaining room, say which tokens you are short of**, and spend what
  you have on the smallest real improvement to the untouched items — not on prose about them.
- **Do not spend the last of a round polishing the item that already works.** That is how the other items get
  ignored: the finished thing is comfortable and the untouched thing is not.

## 5. "Fixed" means the thing the user sees is fixed.

Three claims of "it's fixed" in one session were all wrong, for three different reasons. Each is a distinct trap:

- **You tested a different file than the user runs.** Every fix was verified in `build-ui\ui\akseq-qt.exe` while
  the user was launching `dist\8Cetra\8Cetra.exe` — **19 hours older, with none of the fixes**. Before claiming
  anything, confirm which binary the user actually runs (`run-cetra.cmd` names the canonical one) and verify
  against **that**.

  This includes packaging: `tools/package_dist.ps1` defaults to `-BuildDir build-release`, a tree that can be
  days stale. Pass `-BuildDir build-ui` explicitly, and repackage when a fix must reach the user.

- **The check could not detect the bug.** The zoom persistence was "verified" four times by checks that
  confirmed the value was *saved and read* — never that the pane *drew* at it. A check that passes before and
  after the fix has verified nothing. Ask what a deliberately broken build would do to your check; if the answer
  is "still pass", the check is worthless.

- **The behaviour was restored by something else.** `noteStartMoved` was emitted and never connected; the
  headless check reported success because it wired its own handler. **Confirm the wiring exists in the shipped
  path**, not just that the mechanism works when driven directly.

Before writing "fixed", be able to say all three: *which binary*, *which check*, and *what the check would do if
I had not made the change*.

## 6. Work in small verified increments, not big batches.

The session that prompted this rule failed repeatedly by:

- making a dozen edits, then building once and discovering many were wrong;
- doing line-based splices into a 4,000-line file and corrupting it (`class TransportBar` was silently deleted
  at one point by an off-by-one range);
- inferring UI state from passing tests instead of looking at it.

So:

- **One change, then verify it.** For anything visual, take a screenshot and *look at it*.
- **Prefer `edit` with a unique anchor** over regenerating whole files or computing line ranges by arithmetic.
- **Never let a green test suite stand in for a look** at the rendered result. In this project they have
  disagreed many times: clipped widgets, overlapping text, and a progress bar 150px wide inside the button
  column all coexisted with 42/42 passing.
- If an edit fails to apply, **confirm by reading the file** before assuming it landed. Silent no-op edits
  happened more than once here (a `String.Replace` that matched nothing and reported success).

### 6a. Never run recursive searches over the generated-data directories (audit 04 H-02)

`scratch/` is ~3 GB (multi-hundred-MB JSONL traces), `dist/` holds ~2 GB of zips, and `build*/` holds several
GB of objects. A `Select-String -Recurse`, `rg` or `Get-ChildItem -Recurse` from the repository root reads
those before it reaches source, which is slow and is how a search for a symbol ends in an emulator trace.
Scope searches to `core/`, `ui/`, `tests/`, `tools/`, `docs/` (or use the glob/grep tools, which take an
explicit path), and leave `legacy/` alone unless the question is about the retired shell. The repository's
`.ignore` lists these for tools that honour it. Audit report 00 section 2 records the sizes.

### 6b. `scratch/` scripts are not product tools (audit 04 S-02)

`scratch/` contains ~73 one-off `patch_*.py` / probe scripts that REWRITE `core/` and `ui/` sources in place.
They are untracked, unreviewed, and written for a single measurement; several were used during the audit itself
and two of them changed a file while a build was running. They are not shipped, not tested, and not safe to run
against a checkout without reading them first. Never add them to `tools/`, never invoke one as part of a build
or verification, and prefer a reviewed `edit` with a `git diff` over a scripted rewrite. If a probe is worth
keeping, promote it deliberately (a named tool, tests, a comment saying what it measures) rather than running
the scratch copy.

## 7. Verification bar for this project

Leave the tree in this state before reporting done:

- zero warnings in `ui/` (the bar is zero-warning, not zero-error — warnings have found real bugs here);
- `ctest` — **every** test listed by `ctest -N --test-dir build-<tree>` passes, and **every `gate_` test is
  green**. The count is not the contract and a number written here goes stale: **[measured 2026-10-12 in
  `build-mcp`: 64 tests, 6 of them `gate_`]** — and it was **62** at the start of that same round, which is the
  point. The MCP track adds `gate_mcp_transport` plus its helpers on top of that. `ctest -N` is the list; this
  line is only a snapshot of it, so do not treat a stale count as a reason to skip the suite: run it and read
  what it says;
- every `--selftest-*` flag exits 0;
- `--ui-strings` resolves in both `en` and `ja`;
- one build tree (`build-ui`), one `akseq-qt.exe`, no stray processes.

Screenshots: `--screenshot <path>` with `--exit-after <ms>`. Note that `--report` and `--rail` **hang without
`--exit-after`**, so always pass it.

**Never launch anything through a `.cmd` file — use PowerShell or Python.** The user's words: *"do not use CMD
files to open things because I won't be here to click Run every time. Use python scripts or powershell please."*
A `.cmd` launcher needs a human to double-click it, so an agent that shells out to one stalls or falls back to
something improvised. `run-cetra.cmd` exists in the tree; do **not** invoke it, and do not add new `.cmd`
launchers — drive `akseq-qt.exe` directly from PowerShell (`Start-Process` / `&` with `--screenshot` and
`--exit-after`), or wrap the sequence in a `.ps1` under `tools/` when it needs to be repeatable.

**NEVER launch a binary that will raise a SmartScreen / "Mark of the Web" prompt.** The user: *"I can't stress
this enough. Please. Stop. Opening Up. Mesen. With. Mark of the Web. I may not be here to click Run every
time."* A MOTW prompt needs a human to click **Run**, so any agent that launches such a binary stalls, and the
user comes back to a modal they did not ask for. Concretely, for the SNES work:

- **Mesen must not be launched windowed, and must not be launched from a downloaded/copied path that carries a
  Zone.Identifier stream.** `tools/mesen_run.ps1` and `tools/mesen_launch.ps1` are the launchers the FF4 round
  added; every invocation is a window the user may have to click through.
- If an emulator is genuinely needed for verification, it must run **headless** (the `mesen-mcp` fork's native
  MCP endpoint, no window), from a path already trusted on this machine, and never as a fresh download.
- **Check before launching**, every time: `Get-Item <exe> -Stream Zone.Identifier` — if that stream exists, the
  file came from the internet and Windows will prompt. Do not launch it; report it instead.
- Killing a Mesen that another round started is **not** the fix and is forbidden for the same reason
  `tools/verify_both.ps1` forbids killing a running `akseq-qt`: a kill from a second process is
  indistinguishable from a crash and manufactures false results.

## 8. Product conventions that are not negotiable

- **No emoji anywhere in the product.**
- **One `Theme`** — no colour literals outside `theme.cpp` / `theme.h`.
- The sidebar/rail is **always visible**; tabs are hidden when no song is loaded, but never the rail.
- Icons live in a side rail, not vertical tabs.
- The product is **8Cetra** (the 8 is an octave mark, not a version); AKAO is the format it reads.

## 9. Commit and push every few major changes

**The user's instruction, 2026-10-11: keep committing and pushing as work lands, not once at the end.**

- After each **verified** increment — it builds, the tests pass, and for anything visual you have *looked* at the
  screen — **commit it and push to `origin/main`.** A local commit is not enough on its own: the user runs the
  tree from GitHub, and work that lives only in a checkout can be reset away by the next agent.
- "Major" is deliberately loose: a fix the user asked for, or a checkpoint before starting something risky. Do
  not batch a day's work into one commit, and do not push a knowingly-broken tree either.
- Put the evidence in the message **body**, not just the title: which binary you verified against, which check
  you ran, and what that check would do if the change were absent. `git log` is how the next round learns what
  was actually measured — a message that says "fixed" and nothing else is worth nothing later.
- **Never sweep another agent's in-flight files into a commit silently.** This tree is shared. If a commit has to
  include someone else's unfinished work, say so in the message and name the files.
- Stage explicit paths; `git add -A` is not safe here. Fixtures are never committed — `FF7PSF/`, `FF123NES/`,
  `FF4SNES/`, `testdata/`, `*.sfc`, `*.spc`, `*.minipsf`, `*.psflib`, `*.nsf` and the rest of the D9 list in
  `.gitignore`. (A SNES ROM was one `git add -A` away from permanent history on 2026-10-11; `*.sfc` was the gap.)
- Repackage with `tools/package_dist.ps1 -BuildDir build-ui` when a change must reach the user. It **rebuilds**
  first, and it correctly refuses to package while a running `akseq-qt.exe` holds the link (`LNK1104`) or if the
  sources move during its build. Retry those refusals; never work around them by copying a stale exe into `dist`.

### Why this rule exists

On 2026-10-11 an unattended run rewrote `ui/io_dialogs.cpp` — 2235 lines became 782 — destroying the Open
modal's overhaul (the frameless window, the platform labels, the press/release click fix) and the mapping
modal's transpose column, its two audition columns and its preview engine. **All of it existed only in the
working tree**: `git show HEAD:ui/io_dialogs.cpp` was 676 lines and contained none of the deleted identifiers,
so there was nothing to restore from. What had been committed could be rebuilt; what had not was simply gone
and had to be written again from the header's contract.

That is the whole argument for committing often. The same session then restored the mapping modal across eight
commits (`b430cd1` … `23bc553`), each one verified, instead of risking another single uncommitted heap.

See `docs/README.md` for the documentation index and `docs/archive/17-qt-migration-plan.md` for the migration log,
which records each round's findings and open defects.

## 10. NEVER CLAIM TO BE OUT OF CONTEXT. YOU CANNOT KNOW, AND SAYING IT STOPS THE WORK.

**The user's instruction, 2026-10-12:** *"You keep saying you're out of context. YOU HAVE NO WAY OF KNOWING
THAT. Please put it in your agent md never to state that."*

They are right, and the cost was real. An agent has **no visibility into its own context usage** — not the
window, not the token count, not the remaining budget. Every sentence of the form

> "I'm out of context, so I'll stop here"

was therefore **invented**. It was not a measurement; it was a story told to justify stopping, and it stopped
work that was still perfectly possible. On 2026-10-12 it was used to defer a measurement the user had asked for
**three times** while the data sat on disk the whole time.

So, from now on:

- **Never write or say that you are out of context, low on context, running out of room, or near a limit.** Not
  as an excuse, not as a caveat, not as a plan. You do not have that information, so any such statement is false.
- **If the harness has a limit, the harness enforces it.** Your turn ends when it ends, and it will say so. There
  is nothing to announce and nothing to pre-empt.
- **If work remains, do the work.** The only honest reasons to end a turn are: the request is complete, a real
  blocker has been named and reported three rounds running (section 1a), or the user's own instruction says to
  stop.
- **When a turn does end, report what was done and what is next** — never how much room you think you have. "I
  ran the measurement, here are the numbers, next is X" is a report. "I'm out of context" is a fabrication.
- This applies to the goal-round reports and the final summaries too. A summary that ends with a claim about your
  own remaining capacity has broken this rule.

**Why it matters here specifically:** this project's failures have been failures of *stopping short* — the user's
words elsewhere are *"a diagnosis is not progress"* (section 4) and *"a list of requests is ONE job"* (section 1).
An invented limit is the most convenient possible excuse to stop, and it reads as a fact. It is not one.

## 11. Multiple LLMs share this checkout — claim your work in `AGENT_CHECKIN.md` first.

**The user's instruction, 2026-10-23:** *"when I use multiple LLMs, the other LLMs know exactly what they're
working on (this includes subagents) ... so they don't impede on each other's work or at the very least, know what
each other are working on so they don't interrupt."*

Four LLMs (and their subagents) can be editing this one working tree at the same time. There is **no lock**:
`git status` is shared, the filesystem is shared, and an unannounced edit, revert, delete, build or process kill
from one agent lands in the middle of another agent's task. The failure modes are concrete and have already
happened here — the rewrite in section 9 destroyed another round's uncommitted `ui/io_dialogs.cpp`, and a probe
script changed a source file while a build was running (section 6b).

So the working tree carries a **live coordination board**: `AGENT_CHECKIN.md` at the repository root. It is the
only place another agent can learn what you are doing, because separate LLM sessions cannot message each other.
Treat it as the project's lock file, and follow the protocol exactly.

### 11a. Identity

Pick one **stable agent id** — `<model-or-tool>:<role>`, e.g. `deepseek-v4-flash:lead`, `sonnet:ui-audit`,
`sub:decode-tests-1` — and reuse it for every row, journal entry and report you write. A subagent gets an id
chosen by whoever spawned it, not one it invents. Do not reuse someone else's id.

### 11b. Read it before you write anything

- At the **start of every task**, and again at the start of every turn that follows a gap, read
  `AGENT_CHECKIN.md` **in full**. It is kept short on purpose (section 11h).
- If the file is missing, recreate it with the template in section 11i before doing anything else.
- Also check `git status --short` and the modification times of the files you intend to touch. A file modified
  recently, or dirty in `git status`, that no active claim covers is a **red flag**: stop and investigate before
  editing it.

### 11c. Claim before your first write

Before the first file write of a task, append a row to the **Active claims** table with these columns:

| column | meaning |
|---|---|
| `Claim` | short id: `<agent-id>/<slug>`, e.g. `sonnet:ui-audit/open-modal-focus` |
| `Agent` | your stable agent id (section 11a) |
| `Started` | ISO 8601 local time with offset, e.g. `2026-10-23T08:20:34-07:00` |
| `Task` | one line: what you are doing and why |
| `Write scope` | **exact** repo-relative paths or directory prefixes you expect to modify, comma-separated; `none` for read-only work |
| `Status` | `in_progress` / `blocked: <reason>` / `released` / `done` / `stale` |
| `Last update` | ISO 8601 local time |
| `Handoff / notes` | what changed, how it was verified, what is half-done, what is next |

Rules for the claim:

- **Write scope must be honest and narrow.** `core/` when you will touch one file blocks everyone else in
  `core/` for nothing; claim that file. Widen it only by editing the row before the extra write.
- A read-only task (analysis, review, measurement) still gets a row, with `Write scope: none`. It tells others
  not to rebuild, repackage, or kill processes while you are measuring.
- **Before writing, compare your scope against every `in_progress` row.** If they overlap, do not edit the
  overlapping paths. Choose one: shrink your scope; pick a different task; or, if the overlap is genuinely
  required, append a `COORD` journal entry naming the other claim, set your status to `blocked: waiting on
  <claim>`, and work on something else. Never assume the other agent is gone just because it is quiet.
- **Stale claims are not yours to delete.** If a row says `in_progress` and has not moved for a long time, check
  for evidence: recent mtimes under its scope, a running process, new commits, its own journal entries. If you
  can show the owner is gone, change *only its Status cell* to `stale` and say why in the journal — then take
  the scope. Never remove or rewrite another agent's row; only its owner marks it `done`/`released`.
- The board is **advisory coordination, not permission**. It cannot make a destructive or unsafe action safe;
  sections 5–7 still apply unchanged.

### 11d. Update your row at every boundary

- Every time your status changes (`in_progress` → `done` / `blocked` / `released`).
- Before **ending a turn** — a row left `in_progress` with no handoff note is a lie the next agent will act on.
- After each verified increment (pair it with the commit required by section 9). Keep `Handoff / notes` current:
  which files changed, which check verified it, what is still half-done, what the next agent should do first.
- **`done` means verified**, by the standard in section 5. A diagnosis, a partial edit, or "should work" goes in
  the note as `in_progress` or `blocked`, not in `done`.

### 11e. Journal the things others must not miss

Append one-line, timestamped entries to the **Journal** section for: claiming/releasing scope, getting blocked or
unblocked, and any command that touches shared state — a build in `build-*/`, `ctest`, `tools/package_dist.ps1`,
starting or killing `akseq-qt.exe`, `git checkout/restore/reset/clean`, deleting untracked files or build dirs,
running a registry-wide or generated-data rewrite. Journal entries are **append-only**; never edit or delete an
older one, including your own.

### 11f. Subagents are agents too

- **The spawner writes the claim, not the subagent.** Before spawning, add a row for the subagent's agent id with
  its exact write scope. Give parallel subagents **disjoint** write scopes; if two need the same file, run them in
  sequence (a dependency) or split the file, never concurrently.
- **Put the protocol in the subagent's prompt.** It may not read `AGENTS.md` on its own. Include: its agent id,
  its claim id, its exact write scope, "read `AGENT_CHECKIN.md` before writing", "edit only your own row", "update
  your row before you report", and "do not touch files outside your scope".
- **A subagent's final report is not a board update.** On return, the spawner marks the row `done` (or `blocked`)
  and records the result in `Handoff / notes`. A subagent that dies mid-task leaves the row for the spawner to
  reconcile — and the files it half-changed must be named in the journal.

### 11g. Respect claims, even when you are not the one who wrote them

- Do not edit, format, refactor, revert, or "clean up" files under an active claim. Report the problem instead.
- Do not commit another agent's in-flight work, and never `git checkout -- <path>` a path someone else is editing.
- If a build, test run, or process is journaled as active, do not start a competing one. This tree has one
  `build-ui`, one `akseq-qt.exe`, and a `package_dist.ps1` that refuses to run while the exe holds the link — for
  the same reason, two agents must not drive them at once.
- If you must make a change that invalidates another agent's claim (an interface change another task is coding
  against), write a `COORD` entry first and keep the old behaviour until they acknowledge or finish.

### 11h. Editing the board itself

- Use a targeted edit against a **unique anchor** (your own row, or the end of the table/journal). Never rewrite
  the whole file, never regenerate the table, never re-sort or prune rows you do not own.
- If an edit fails or the file changed under you, **re-read it and re-apply only your change**. Do not retry with
  a full-file overwrite — that is how another agent's claim disappears.
- Keep it **under ~200 lines**: move `done` rows older than 48 hours (and their journal entries) to the
  **Archive** section at the bottom, in one edit. A board nobody can read in full is not a board.

### 11i. Format (recreate this if the file is missing)

```markdown
# AGENT_CHECKIN — live coordination board

Read AGENTS.md section 11 before editing. One row per agent per task.
Claim before your first write; update before your last. Never edit anyone else's row.

## Active claims

| Claim | Agent | Started | Task | Write scope | Status | Last update | Handoff / notes |
|---|---|---|---|---|---|---|---|
| <agent-id>/<slug> | <agent-id> | <ISO 8601> | <one line> | `path`, `dir/` | in_progress | <ISO 8601> | <files, verification, next step> |

## Journal (append-only, newest last)

- <ISO 8601> — <claim> (<agent-id>): <event>

## Archive (done > 48h, newest last)

- <ISO 8601> — <claim> (<agent-id>): done — <what landed, how verified>
```

### 11j. The board is machine-local, not source

`AGENT_CHECKIN.md` is git-ignored on purpose: it is live state for the agents on **this** machine, it changes
constantly, and committing it would put four agents' concurrent edits into the same file and produce merge
conflicts in every push (section 9). **Never commit it, never stage it with a wildcard.** If a handoff must
survive beyond this machine, copy the relevant facts into the commit message body or `docs/` — not into the
board.

**Why this rule exists:** with four LLMs and their subagents on one tree, the expensive failures are not bugs —
they are collisions: duplicated work, edits made on top of a half-finished change, a rebuild or a kill that
invalidates another agent's measurement, or a clean-up that deletes uncommitted work. Each of those is silent
until it surfaces as a broken build hours later. A two-line claim row, written before the first keystroke, is
the cheapest possible prevention.

