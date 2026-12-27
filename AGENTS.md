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
  the user was launching `dist\8Cetra\8Cetra.exe` — **19 hours older, with none of the fixes**. Since v0.8.0 the
  user runs **`dist\8Cetra\8Cetra.exe`**; `build-ui\ui\akseq-qt.exe` is the development build (`run-cetra.cmd`
  launches that one). Before claiming anything, confirm which binary the user runs and verify against **that**.

  This includes packaging: `tools/package_dist.ps1` now defaults to `-BuildDir build-ui` and refuses a tree whose
  Qt kit differs from the one it would deploy (audit 07 H-03). Pass `-BuildDir build-ui` explicitly anyway — and
  remember the run **prunes every older `8Cetra-*.zip`, including a release asset** (copy that out first).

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

`scratch/` is ~13 GiB (multi-hundred-MB JSONL traces), `dist/` ~38 MB, and `build-ui/` ~630 MiB of objects (the
other session build trees were deleted on 2026-10-25). A `Select-String -Recurse`, `rg` or `Get-ChildItem
-Recurse` from the repository root reads those before it reaches source, which is slow and is how a search for a
symbol ends in an emulator trace.
Scope searches to `core/`, `ui/`, `tests/`, `tools/`, `docs/` (or use the glob/grep tools, which take an
explicit path), and leave `legacy/` alone unless the question is about the retired shell. The repository's
`.ignore` lists these for tools that honour it. Audit report 00 section 2 records the sizes.

### 6b. `scratch/` scripts are not product tools (audit 04 S-02)

`scratch/` contains one-off `patch_*.py` / probe scripts that REWRITE `core/` and `ui/` sources in place (2,092
uncited loose files were deleted on 2026-10-25; the rule stands for what remains).
They are untracked, unreviewed, and written for a single measurement; several were used during the audit itself
and two of them changed a file while a build was running. They are not shipped, not tested, and not safe to run
against a checkout without reading them first. Never add them to `tools/`, never invoke one as part of a build
or verification, and prefer a reviewed `edit` with a `git diff` over a scripted rewrite. If a probe is worth
keeping, promote it deliberately (a named tool, tests, a comment saying what it measures) rather than running
the scratch copy.

## 7. Verification bar for this project

Leave the tree in this state before reporting done:

- zero warnings in `ui/` (the bar is zero-warning, not zero-error — warnings have found real bugs here);
- **`ctest` IS THE RELEASE GATE, NOT AN ITERATION CHECK (user, 2026-11-16: "I dont know what the purpose of that
  ctest is, it is quite irritating, it slows my computer down to a crawl too"; and 2026-11-14: "there has to be a
  way to do the ctest where it doesn't take literally 15 minutes each time you push a feature").** The per-push
  command is `pwsh -File tools/verify_area.ps1` — with no arguments it derives the affected areas from
  `origin/main..HEAD` plus the working tree (so a commit that is about to be pushed is covered; `-Base HEAD~3`
  for an older base, `-Area <name>` to force one area, `-List` to see the selection) and ran **17 tests in 16.8 s**
  for the last GC/UI push, measured 2026-11-14. `pwsh -File tools/verify_fast.ps1` (~26 s) is the cross-family
  smoke set. Then run the affected test executables (`pwsh -File tools/devbuild.ps1 -Target <test>,...` to relink
  them) and `--selftest-*`. Run the FULL suite only when the user asks or immediately before a release — never per
  feature push, never concurrently with a build or another agent's run: it is 250+ separate programs, ~10–15
  minutes of one core plus heavy fixture I/O on a shared tree, and that is what made the user's machine crawl;
- `ctest` — **every** test listed by `ctest -N --test-dir build-<tree>` passes, and **every `gate_` test is
  green**. The count is not the contract and a number written here goes stale: **[last measured 2026-10-25 in
  `build-ui`: 173 registered tests — a static `add_test` count, not a ctest run; it was 64 in the now-deleted
  `build-mcp` on 2026-10-12, which is the point]**. `ctest -N` is the list; this line is only a snapshot of it,
  so do not treat a stale count as a reason to skip the suite: run it and read what it says;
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
  Zone.Identifier stream.** `tools/mesen_launch.ps1` is the launcher (the older `tools/mesen_run.ps1` is gone);
  every invocation is a window the user may have to click through.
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
- The sidebar/rail is shown **only when a song is loaded**; with no song it disappears together with the tabs,
  and the no-song body (which carries the default background) takes the whole width. This supersedes the older
  "always visible" rule — the user, 2026-10-24: *"make the sidebar disappear when no song is loaded"*.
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

## 11. Multiple LLMs share this checkout — CHECK IN before you write, CHECK OUT when you finish.

**The user's instruction, 2026-10-24:** *"wipe the current checkin file we have and replace it with a 'Check in
and out', we also can't really treat it like a log. I'm noticing these LLMs are posting full logs on it causing
the file to get massive and that just kills context. They should only need to summarize briefly what they're
working on, and then when they're done, they remove their check-in"*

Four LLMs (and their subagents) edit this one working tree at the same time. There is no lock: `git status` is
shared, the filesystem is shared, and an unannounced edit, revert, build or process kill from one agent lands in
the middle of another agent's work. `AGENT_CHECKIN.md` is the only place another agent can see what is being
touched *right now* — and it must stay readable at a glance. The previous version of this rule demanded a claim
row, a status column, handoff essays, an append-only journal and an archive; the file grew to 43 KB of logs and
became useless to the agents it existed for. This section replaces that with a one-line check-in / check-out.

### 11a. The protocol: one row in, same row out

1. **Read** `AGENT_CHECKIN.md` in full at the start of every task, and again after any gap.
2. **Check in** before your first write: append ONE row — `Claim`, `Agent`, `Started`, `Working on` (one short
   line), `Write scope` (exact repo-relative paths/prefixes; `none` for read-only work). No notes, no plan, no
   history, no log.
3. **Check out** when you finish, when you are blocked, or when you hand the work over: **DELETE your row.** Do
   not mark it "done" and leave it — that is the log behaviour this rule removes. An empty table means nobody is
   working; a leftover row makes the next agent wait for work that is already over.
4. Keep the whole file **under ~40 lines**. If it grows, prune only your own row; never rewrite or prune someone
   else's.

### 11b. Identity

Pick one stable agent id `<model-or-tool>:<role>` (e.g. `deepseek-flash:lead`, `mimo:ffx`) and reuse it. A
subagent gets its id from whoever spawned it; do not invent a new one per task.

### 11c. Scope and conflicts

- Write scope must be honest and narrow: `core/src/play/snes_auto_bank.cpp`, not `core/`.
- Before writing, compare your scope against every row. If it overlaps an active row, shrink your scope, pick
  different work, or — if the overlap is genuinely required — put a short `COORD` note **in your own row** naming
  the other claim and do that part after they finish. Never edit a file an active row claims.
- A row whose owner has gone quiet is not yours to delete. Note it in **your own row** (`COORD: <claim> looks
  stale since <time>; evidence: <what you checked>`) and work elsewhere. Only the owner removes a row.
- The board is advisory coordination, not permission: sections 5–7 still apply, and the board cannot make a
  destructive or unsafe action safe.

### 11d. Subagents

- The **spawner** writes the row (id, one-line task, exact scope) before spawning. Parallel subagents get
  disjoint scopes; if two need the same file, run them in sequence.
- Put this protocol in the subagent's prompt: its id, its scope, "read `AGENT_CHECKIN.md` before writing", "edit
  only your own row", "remove your row before you report".
- When a subagent returns, the spawner removes the row.

### 11e. Shared state: builds, tests, packages, processes

- One `build-ui`, one `akseq-qt.exe`, one `package_dist.ps1`. Do not start a build, test run, packaging or an
  emulator that another row names as active. If you must, say so in your own row first.
- Never kill another agent's process, and never `git checkout/restore/reset/clean` a path an active row claims.
- A build or package you start and finish inside a turn needs no extra row; one you leave running does.

### 11f. Editing the board

- Target edit on **your own row only**, against a unique anchor. If the file changed under you, re-read it and
  re-apply just your change — never overwrite the file.
- If the file is missing, recreate it with exactly this template:

```markdown
# AGENT_CHECKIN — who is working now

Read `AGENTS.md` section 11. This is **check-in / check-out, NOT a log.**

- Before your first write: add ONE short row — one line of work and the exact paths.
- When you finish, are blocked, or release the work: **DELETE your row.**
- The LAST agent out commits and pushes (section 11h) before deleting the final row.

| Claim | Agent | Started | Working on (one line) | Write scope |
|---|---|---|---|---|
| <agent-id>/<slug> | <agent-id> | <ISO 8601> | <one short line> | <`path`, `dir/` or `none`> |
```

No other sections. An empty table means nobody is working.

### 11g. The board is machine-local, not source

`AGENT_CHECKIN.md` is git-ignored and must never be committed. If a handoff has to survive beyond this machine,
the facts belong in the commit message body or `docs/`, not in the board.

### 11h. The last agent out commits and pushes

**The user's instruction, 2026-10-24:** *"the last LLM to be working should always push and commit if others have
not yet."*

Uncommitted work is the failure section 9 exists to prevent, and with several agents on one tree it is the
**last one still working** that has to save it — everyone else may already be gone, leaving finished work sitting
unpushed in the working tree. So:

- **Your own verified work is committed and pushed before you check out** (section 9, as always).
- **Before deleting your row, check whether you are the last one.** If yours is the only row in
  `AGENT_CHECKIN.md`, you are the last agent working. Run `git status --short` and `git log origin/main..HEAD`,
  then:
  - commit + push **your own** changes, with explicit paths;
  - commit + push finished work left dirty by agents **whose rows are already gone** — explicit paths only, and
    name each file and its owning claim in the message body (that is what makes section 9's "never sweep silently"
    honest rather than a loophole). If you cannot tell whether that work is finished, leave it and report it;
    never guess;
  - push any local commits an earlier agent left unpushed.
- **Never commit a file an active row still claims**, and never `git add -A` — a fixture or another agent's
  half-finished edit goes permanent in history that way (section 9).
- If the push is rejected because the remote moved, fetch, then rebase only if the conflicting files are yours;
  otherwise stop and report exactly which files and claims are blocking.
- Say in your final report what you committed for other agents and what you deliberately left dirty, so the user
  and the next round can see the tree's state without reading `git status`.

### 11i. Commit credit for the agent

Every commit an agent makes carries a `Co-authored-by: <Agent> <email>` trailer naming the agent that did the
work, using the identity listed in `CONTRIBUTORS.md`. The human owner stays the commit's author; the trailer is
the agent's durable credit and is what a GitHub account can later be linked to (see `CONTRIBUTORS.md` for why an
unlinked email does not appear in the contributor graph). One trailer, the agent that did the work — not a list
of every agent that has ever touched the tree.

## 12. NEVER DELETE USER DATA — no exceptions, no "cleanup"

**The user's instruction, 2026-10-27:** *"it is deeply concerning to me that you delete anything on here without
my knowledge"* — after an agent deleted the CTPSX iso BIN and two fixture sets by recursively deleting a
temporary worktree whose fixture folders were **junctions to the real ones**. The delete followed the links.

Rules, for every agent and subagent in this checkout:

- **Fixtures are user data.** Every gitignored path (`CTSNES/`, `CTPSX/`, `FF*SNES/`, `PSF` sets, `testdata/`,
  `scratch/`, `dist/`, anything a user supplied) is READ-ONLY unless the user explicitly asked for that exact
  change. Do not delete, overwrite, move, "clean", or regenerate them as a side effect of another task.
- **No recursive delete of anything you did not create in this session.** `Remove-Item -Recurse`,
  `rmdir /s`, `rd /s`, `git clean`, `git worktree remove --force` are forbidden on repo paths and on any
  directory that can contain links. If a temporary tree must go, delete only files you created, by explicit
  path, and leave the tree for the user.
- **Never junction/mklink/symlink fixture folders into a build or worktree.** That is what caused this
  incident: the link was deleted and the target's contents went with it. Accept test SKIPs instead, or copy
  only the few files a specific check needs into a location you own under `scratch/`.
- **Before any delete, enumerate first:** `Get-ChildItem <path> -Recurse -Force -Attributes ReparsePoint`
  (or `dir /AL /S`) and prove there are no links. If there is any doubt, do not delete; report it.
- **Prefer quarantine over delete:** rename to `<path>.quarantine-<timestamp>` and tell the user. Deletion is
  irreversible; a rename is not.
- **State the exact resolved paths in your report** for any destructive action you did take, and restore from
  the user's backups if anything was lost — then say so plainly, with what is still missing.
- This rule overrides any convenience or cleanup instinct, and it is not waived by "the task needed a clean
  build" or by another agent's instructions.

## 13. Prove the rule, then check OUR code implements it

The Luigi's Mansion instruments were wrong for a day because a mapping rule was correctly derived and never
traced into our own lookup. `docs/217-gc-jas-debugging-lessons.md` records the full post-mortem; the five
habits below are the durable part.

- **A proven rule is not an implemented rule.** When a spec or a probe establishes how a mapping works, open the
  live code that performs it and print what our code resolves next to what the spec says. "The structure is
  right" and "our code uses it" are different claims, and only the second one ships. The wave lookup was keyed
  by list position while the format keys it by C-DF entry id — 559/559 entries differed, and every instrument
  silently loaded the wrong sample with 0 missing waves.
- **Measure a hunch against the corpus before patching.** "AFC probably uses only 8 coefficient pairs" would
  have broken the decoder; a histogram showed 411,643 frames using indices 8-15. Count usages first; the probe is
  cheaper than the review.
- **Diff a new implementation against the working one in the same file.** A second walker re-introduced three
  bugs the first one did not have (voices killed on note-on, missing `0x08`/`0x0C` parameter scaling, a tempo
  scalar instead of a tempo map). The old code is the cheapest specification available.
- **Slice a score over time before believing it.** One number over a whole clip mixes code defects with
  recording artifacts: 0.484 aggregate was 0.82 over the real music and a menu SFX plus fadeout over the rest.
  Print per-second correlation and RMS whenever a medium score appears at `lag = 0, transpose = 0`.
- **Name the library behind every measurement.** `tools/build_gc_render.ps1` links `build-ui/core/akseq_core.lib`
  and compiles only the tool, so a `core/` edit has no effect until `pwsh -File tools/devbuild.ps1 -Target
  akseq_core` runs. A result that contradicts a source edit is the stale-library smell first, the decoder second.

## 14. Building & packaging on macOS (`8Cetra.app`)

Every agent working in this repository must know how the macOS build works so Windows changes do not break
macOS and macOS packages can be produced consistently:

- **Environment & tree:** Built on the macOS (`x86_64`, Apple Clang 14+, Qt 6.7+, Ninja) machine/VM against
  the repo (e.g. mounted via SMB share `Akao_Sequencer`). Always use a **local** out-of-tree build directory
  on macOS (e.g. `~/build-mac`), never a Windows `build-ui/` tree over SMB.
- **Configure & build:**
  ```sh
  cmake -S <repo-path> -B ~/build-mac -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_PREFIX_PATH=/path/to/Qt/6.x/macos
  cmake --build ~/build-mac --target akseq-qt
  ```
  On `APPLE`, `ui/CMakeLists.txt` sets `OUTPUT_NAME "8Cetra"`, `MACOSX_BUNDLE TRUE`, and
  `MACOSX_BUNDLE_BUNDLE_NAME "8Cetra"`, producing `~/build-mac/ui/8Cetra.app` (`Contents/MacOS/8Cetra`) with
  the CoreAudio backend (`app/audio/coreaudio_output.cpp`, `app/audio/audio_devices_mac.cpp`).
- **Bundle & package:**
  1. From the clean, committed tree run `sh tools/package_mac_release.sh` (defaults: `$HOME/build-mac`,
     `$HOME/Qt/6.7.3/macos`; pass `BUILD_DIR` and `QT_DIR` to override). It runs `macdeployqt`, removes all
     old resource copies, extracts `library/` from `git archive HEAD`, copies the committed `locales/`,
     `sound/` and `docs/driver-status.md`, verifies the bundle, and writes
     `8Cetra-<ver>-macos-x86_64.zip` plus its `.sha256` in `BUILD_DIR`.
  2. **Never copy the working-tree `library/` or `library/banks/` directly.** A development tree carries
     gitignored game fixtures there (`library/banks/<game>/*.sfc|.nes|.n64`, `library/drivers/.../*.psf*`,
     extracted set images); they must not ship. The bundle has exactly one `Contents/MacOS/library/` copy
     and no `Contents/MacOS/banks/`. The committed library data is only JSON catalogues, Markdown notes,
     WAV samples and the FermataX template.
  3. **Watch out when packaging Windows afterwards:** `tools/package_dist.ps1` prunes older `8Cetra-*.zip`
     files in `dist/` (section 5), so move or back up `dist/8Cetra-*-macos-x86_64.zip` before running it.
- **Verification on macOS:**
  - `cmake --build ~/build-mac --target test_audio_devices` and run `~/build-mac/app/audio/test_audio_devices`
    to verify CoreAudio endpoint enumeration.
  - Launch `~/build-mac/ui/8Cetra.app/Contents/MacOS/8Cetra --exit-after 2000` (or `--shot-dialog preferences`)
    to confirm the bundle starts and renders with `Fusion` style and CoreAudio labels.
- **Apple Clang 14 / Qt 6.7 portability:** Avoid MSVC-only `_dupenv_s`, `std::from_chars` on `double`,
  structured-binding lambda captures, and parenthesized aggregate `emplace_back(...)` (`2e3dc62e`, `97a2f303`).
- **Automated Windows -> macOS VM workflow (`macOS-Ventura` + `mac_bridge`):**
  1. Resume headless: `"C:\Program Files\Oracle\VirtualBox\VBoxManage.exe" startvm "macOS-Ventura" --type headless`.
  2. Read the gitignored local `scratch/mac.md` for the `mac_bridge` URL (`http://127.0.0.1:9480`), Bearer token,
     and `/exec` / `/remount` endpoints (never commit `scratch/mac.md` or any token).
  3. In `/exec` commands, prepend `export PATH="$HOME/tools/bin:$HOME/Qt/6.7.3/macos/bin:$PATH"` so `cmake`,
     `ninja`, and `macdeployqt` resolve.
  4. Transfer the resulting `.zip` back to `dist\` over `mac_bridge` HTTP (e.g. chunked `base64` via `/exec`)
     rather than `cp` over SMB, which can stall on large files.
  5. Save the VM state when finished:
     `"C:\Program Files\Oracle\VirtualBox\VBoxManage.exe" controlvm "macOS-Ventura" savestate`.
# =====================================================================================================

## 15. AUDIO / REFERENCE DEBUGGING DISCIPLINE — read this before investigating a "sounds wrong" report

**The user, 2026-11-28:** *"I just need to know that you've learned from this and won't make this mistake again
... we need to make sure you don't fall into bad habits."* This section exists because a GoldenEye note-length
report took a dozen rounds and a release to settle, and the answer was one line of raw evidence that an aggregate
number had been hiding. The rules below are cheap; skipping them is what cost the rounds.

### 15.1 The failing window comes first — never a song-wide aggregate

Open with the **3–5 seconds where the bug is audible**: the decoded events (tick, channel, program, key, velocity,
raw duration, sample, loop flag, envelope) for that span, side by side with a **20–50 ms RMS envelope of our render
and the aligned reference WAV**. Only then, if needed, look at corpus totals.

Totals, medians and averages hide swapped, mis-paired or dropped events, and they hide *small* windows entirely —
a mix that is 10 dB wrong for four seconds and right for three minutes has a healthy median. A number over a whole
song is a **smoke alarm**, never a diagnosis.

### 15.2 Prove the measurement tool before believing any number it produces

Before trusting an A/B — or reporting a "fix" — do all three:

1. **One note, solo, dry:** render a single note, and check with `--voice-timeline` (or the equivalent) that the
   WAV is **exactly silent** after the voice reports inactive. Non-zero after the last voice ends means the render
   loop or a tail is adding to the buffer: inspect for `+=` into **unzeroed** buffers, a stale voice, a reverb path
   that still runs with its send at zero, or an output device feeding back.
2. **Alignment:** state the offset and how it was measured (`ge_onset_match.py`, an onset cross-match), not "roughly
   the same part". A 10-second misalignment turns every later comparison into noise.
3. **Calibration:** compare at the same master/gain, and say what it is. A mix measured at a gain chosen to avoid
   clipping is not a measurement of the song's level.

**A measurement that contradicts the model is the message, not the anomaly.** When a signal disagrees with what the
code should do, chase it *in that round*. Explaining it away twice is how two days were lost.

### 15.3 Read the target's RUNTIME state machine, not only its static tables

Bank tables (envelopes, key maps, samples, loop flags) tell you what the data *is*. They do not tell you what the
driver *does*. Before claiming a discrepancy is in the data, read the driver's event path in the decomp and ask:

* **What does a queued event carry?** A note-off carrying only `(channel, key)` cannot identify a voice, so the
  engine *searches* — and the search order is the behaviour.
* **In what order are voices searched, and where are new ones inserted?** `__mapVoice` appends to the tail and
  `__lookupVoice` (`seqplayer.c:844`) scans head-first, which makes note-off matching **FIFO per (channel, key)**;
  a retriggered key's release lands on the oldest voice, not its own.
* **What happens at boundaries?** `tick < loopStart` vs `<=` for pre-loop setup events (tempo, program, CC), the
  first and last tick of a loop, a note that ends exactly on a loop point.
* **What ends a note in practice?** The envelope release, the sample end, a voice steal, or a sustain-pedal state —
  these produce four different audible lengths from identical data.

For any "the game sounds different" report, the questions in this list are where the answer usually is.

### 15.4 Pin the counterexample in a gate before touching the corpus

Write the **minimal synthetic case** — the exact two-note overlap, the exact loop boundary, the exact byte pattern —
and assert the corrected timing/duration. It must **fail on the old behaviour**. Only then run the whole corpus, and
report the corpus count as corroboration, not as the proof.

### 15.5 The instruments this repository already has (use them, don't rebuild them)

| what | where |
|---|---|
| render a GoldenEye song / note / track, or dump the plan | `scratch/goldeneye/out/ge_render.exe` (`--note`, `--song`, `--solo-track`, `--voice-timeline`, `--overlaps`, `--wet-only`, `--dry-only`, `--levels`, `--dump-notes`, `--pool`, `--tempo-scale`) |
| ours beside the reference, 20 ms envelopes | `scratch/goldeneye/tools/ge_env_side_by_side.py` |
| note decay times, ours vs the reference | `scratch/goldeneye/tools/ge_decay_compare.py` |
| release at matched onsets | `scratch/goldeneye/tools/ge_release_compare.py` |
| alignment (offset + correlation) | `scratch/goldeneye/tools/ge_onset_match.py`, `ge_align3.py` |
| level and clipping, dry vs wet vs full | `scratch/goldeneye/tools/ge_level_compare.py`, the probe's `--wet-only` / `--dry-only` |
| which rip is this song | `scratch/goldeneye/tools/ge_find_rip2.py`, `ge_find_rip_chroma.py` |
| the reference itself (USF oracle) | `scratch/n64/oracle/usf_oracle.py` + `tools/usf_oracle_gui.ps1` (docs/169) |

A habit worth keeping: when a report says "quiet", "short", "clipped" or "no release", the first two questions are
**what is the peak and the full-scale sample count** and **what does the envelope do after the note's own end** —
both answer in one command, and both were the actual answer the last time this section was needed.

## 16. THE CENTRAL FORMAT IS THE ONLY SOURCE — input > hub > output, never input > output

**The user's instruction, 2026-12-01, stated repeatedly and now written here so it stops being re-litigated:**

> "the central format should be outputting to IT and sounding like IT and then exporting to IT (ie: wysiwyg in the
> editor, and outputs to that format and should sound the same as best it can) .. the reason I say that is because
> when I play other songs from other input drivers and I hear them output, then convert to .IT, they sound much
> closer and use the right samples..which tells me something is still trying to convert from GC > IT instead of
> GC > Central format > IT"

That is the architecture, not a preference. Read it as four hard rules.

**16.1 One pipeline.** Every input driver (`gc/jai`, `gc/brsar`, `n64`, `snes`, `psx/psf`, `it`, `midi/sf2`) produces the
hub (`hub::HubScore` + `play::AkaoBank` + native material). Every output — playback, IT, MIDI, SF2, PSX, SNES, N64 —
reads **that**. An input-to-output path that skips the hub is a defect, even when it happens to sound acceptable.

**16.2 A driver may not re-derive what the hub already states.** Re-resolving an archive by program id, re-encoding a
wave for a target that can take PCM, re-reading a JAS instrument when the hub holds its regions, re-fitting an envelope
the import already fitted — each of those is this defect class, and each has already cost a release:
`samples wrong per key` (docs/233 §233.10: the bake re-resolved program 190's region to another program's wave while
the hub was right), `notes ring / energy 3.4x` (§233.6: register copies replacing the hub's envelope), `+2.7x at
12-20 kHz` (§233.8-233.9), the PSX ADPCM generation, and `AkaoBank`'s SPU-shaped fields deciding what a GameCube bank
can carry.

**16.3 WYSIWYG is the acceptance test.** What the editor plays and what an export sounds like must agree, up to what
the target format can physically express. When they differ, the **export** is wrong — not "the target's character",
not "a known limitation", not "expected for this family". If the hub cannot state a fact the editor needs, the hub gains
the field (a lane, a region dimension, a sample row); side channels bolted onto the bank (`sourcePcm`,
`hubEnvelopePrograms_`) are evidence the hub is missing something, and that is a TODO, not a design.

**16.4 Verification is hub-vs-output, not source-vs-output.** An A/B that compares the *game's* render against the
module measures two conversions and blames one. The gate for a "sounds wrong" report is: render the hub (the editor's
own path) and the export, compare per key / per note / per 20 ms; then, separately, compare the hub against the source
to decide whether the **import** is wrong. docs/233 §233.5 measured a 3.4x energy difference that was entirely the
export, and §233.8 a +2.7x brightness that was a missing hub field.

**16.5 The concrete violations to grep for.** `request.bank = playback_.sharedBank()` for a PCM target (use
`hubMaterialBankForExport`); a bake that resolves waves from an archive for a non-PSX target; an `it_write`/`sf2`
branch that reads `bank_.articulations` where the hub has the same fact; any `report` line that says "the target cannot
express X" without a hub lane behind it.


## 17. ANTIGRAVITY / GEMINI SESSIONS MUST RUN THE APP AND THE TEST SUITES IN USER CONTEXT

**The user, 2026-12-02:** *"every other session this happened in, you kept trying to run a file that doesn't work
inside your sandbox instead of running it in user context."*

An agent shell inside Antigravity runs in a **sandbox session with no interactive desktop**. Qt programs
(`akseq-qt.exe`, `8Cetra.exe`, every `gate_*` ctest, anything that links Qt GUI/Widgets) die there at start-up with
**exit code `-1073741502` = `0xC0000142` (STATUS_DLL_INIT_FAILED)**. That is the session, **not a bug in the code, and
not a broken build**. Reporting "the app won't start in my session" and moving on is a defect: it is how a whole
audio-fix round got "verified" without the app ever being run.

So, when you are a Gemini / Antigravity agent:

* **Never** treat `0xC0000142` as a finding. It means: re-run it in user context.
* Run `akseq-qt.exe`, `--screenshot`/`--export-*` flags, and the Qt-linked tests (`gate_ui`, `gate_mcp_transport`,
  `gate_song_info`, ...) through **`python tools/run_user_context.py <log> <exe> [args...]`**. It launches the child on
  the user's desktop (`WinSta0\Default`, `CREATE_NEW_CONSOLE`), waits, returns the child's exit code and leaves its
  stdout/stderr in `<log>` for you to read. Non-Qt core tests and tools (`it_write`, `gc_bake_probe`, `ittool`, ...)
  run fine in the sandbox.
* `tools/verify_area.ps1` / `ctest` reporting `0xc0000142` for a test means that test was **not run**. Re-run those
  tests with the launcher before writing "verify_area passed"; a run that skipped them is not a pass.
* Observe the product the way the user does: **load the song in the app, switch the output driver, export, and
  compare input vs output** (section 16.4). A passing core test is not that observation.
