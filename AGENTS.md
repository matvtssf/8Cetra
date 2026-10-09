# Workspace rules — 8Cetra / Akao Sequencer

These are standing instructions for any agent working in this repository. They exist because a working
session wasted the user's time by stopping part-way through a list of requests and waiting to be told to
continue. Read them before starting work.

## 1. A list of requests is ONE job. Finish it.

When the user gives a numbered list, a bulleted list, or more than two requests in a message, that is a single
deliverable. Do not stop after the first item, do not report progress and wait, and do not ask whether to
continue with items the user has already specified.

**Create a goal before starting**, with `max_goal_rounds` large enough for the whole list (12–16 for a list of
this size). The goal keeps the work alive across rounds. Mark it complete only when every item is done **and
verified**; if the list turns out longer than expected, extend the goal rather than abandoning it.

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
- never present a partial result as a hand-off or as a natural stopping point.

Then the user can simply say "continue" and work resumes. Do not dress up a forced stop as completion.

## 4. Work in small verified increments, not big batches.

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

## 5. Verification bar for this project

Leave the tree in this state before reporting done:

- zero warnings in `ui/` (the bar is zero-warning, not zero-error — warnings have found real bugs here);
- `ctest` 42/42 and the `gate_` tests 5/5;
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

## 6. Product conventions that are not negotiable

- **No emoji anywhere in the product.**
- **One `Theme`** — no colour literals outside `theme.cpp` / `theme.h`.
- The sidebar/rail is **always visible**; tabs are hidden when no song is loaded, but never the rail.
- Icons live in a side rail, not vertical tabs.
- The product is **8Cetra** (the 8 is an octave mark, not a version); AKAO is the format it reads.

See `docs/README.md` for the documentation index and `docs/17-qt-migration-plan.md` for the migration log,
which records each round's findings and open defects.
