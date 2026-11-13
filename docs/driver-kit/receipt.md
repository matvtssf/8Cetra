# The driver conformance receipt (fill-in template)

**Part of the driver kit.** Copy this file to `docs/<number>-<family>-driver-receipt.md` (or paste it into
the PR/commit body) when you claim a driver is done, and fill every row. A `Current` catalogue row without a
merged receipt is not conforming (kit gaps G-4) — the receipt is what makes "done" reviewable without reading
the decoder.

**The rules of a receipt.**

* `PASS` means *"I ran this exact command and it exited 0 with this output"*. Put the command and the exit
  code beside the claim. Anything not run is `UNRUN`; anything that needed an absent fixture is `SKIP`
  (S-14). There is no third kind of pass.
* The **falsifier** column is not optional: state what the check would do if the feature were absent. A
  check that passes before and after the change has verified nothing (AGENTS.md §5).
* Check the box **only** when the evidence is in the same change. A receipt filled in from memory is a
  fabrication.
* Fixtures are named but never committed (AGENTS.md §9/§12).

---

## 0. Header

| field | value |
|---|---|
| Driver id(s) and direction | |
| Kit version / date | Driver Kit v1 (2026-11-12) / |
| Contract symbols used (header state) | `core/include/akseq/driver/driver.h`, `registry.h`, `config/driver.h`, `collection/song_catalog.h` @ commit |
| Research document | `docs/<number>-<family>-driver.md` |
| Fact sheet | `docs/<number>-<family>-driver-facts.md` |
| Proposed catalogue status | `Future` / `Current` |
| Tree / binary verified against | e.g. `build-ui` tree at commit …, `build-ui/ui/akseq-qt.exe` (or the test target) — never a different binary than the one that ships |

## 1. Environment and baseline

| item | value |
|---|---|
| Commit at start of the change | |
| Pre-existing red tests (recorded **before** the first edit) | e.g. `driver_fit` (docs/STATE.md); if none, "none" |
| Build command used | `pwsh -File tools\devbuild.ps1 -Target … -Test "…"` |
| Suite result | `ctest --test-dir build-ui --output-on-failure` → _N/M_, with the names of any red |

## 2. Fixtures used (never committed)

| fixture | what it proves | size / hash | how a missing one behaves |
|---|---|---|---|
| | | | `SKIP` by name (CTest `SKIP_RETURN_CODE`) |
| | | | |

Synthetic fixtures (no game data) that run everywhere:

| fixture | what it proves |
|---|---|
| | |

## 3. The standards checklist

Mark each row: `PASS` / `FAIL` / `SKIP` / `UNRUN`. The standard ids and their meaning are in
`docs/driver-kit/standards.md`. Delete Part B if this is an output-only driver, Part C if input-only.

### Part A — common (every driver)

| id | standard (short) | result | evidence: command + result | falsifier (what if absent) |
|---|---|---|---|---|
| S-01 | absence reported, never substituted | | | |
| S-02 | pure function; deterministic model+report | | | |
| S-03 | `canRead` cheap/structural/no overclaim | | | |
| S-04 | refusals by name; no half model | | | |
| S-05 | capabilities match catalogue row | | | |
| S-06 | report counts every loss, deterministically | | | |
| S-07 | driver supplies data, shell owns behaviour | | | |
| S-08 | no hardcoded id chains | | | |
| S-09 | no embedded driver; fixtures not committed | | | |
| S-10 | deterministic bytes | | | |
| S-11 | docs/keys/status/tests together | | | |
| S-12 | one law, one place | | | |
| S-13 | every format claim tagged `[V]/[C]/[?]` | | | |
| S-14 | no unrun check claimed (this table) | | | |

### Part B — input driver

| id | standard (short) | result | evidence | falsifier |
|---|---|---|---|---|
| S-IN-01 | one open path, one result | | | |
| S-IN-02 | name ladder (source → research table → structural label) | | | |
| S-IN-03 | SFX offered when the source has them | | | |
| S-IN-04 | own instruments, never a foreign catalogue | | | |
| S-IN-05 | catalogue rows honest (decode/caveat/address rule) | | | |
| S-IN-06 | one open, one document; `sourceSlot` honoured | | | |
| S-IN-07 | loop from the loop point | | | |
| S-IN-08 | measured timing laws; unmeasured lanes named | | | |
| S-IN-09 | opening is view-state neutral | | | |
| S-IN-10 | correct hardware identity (badge/ARAM/VU/reverb) | | | |
| S-IN-11 | effects reported, tabs from the target | | | |
| S-IN-12 | extensions only where the format has them | | | |
| S-IN-13 | adapter over a codec, not a monolith | | | |
| S-IN-14 | corpus census: every document imports or fails by name | | | |
| S-IN-15 | adapter equivalence (if a direct path exists) | | | |
| S-IN-16 | projection consumes the driver's report | | | |

### Part C — output driver

| id | standard (short) | result | evidence | falsifier |
|---|---|---|---|---|
| S-OUT-01 | report counts every class, drops named | | | |
| S-OUT-02 | `canEncode` before `encode` | | | |
| S-OUT-03 | never truncate to fit; refuse by name | | | |
| S-OUT-04 | no embedded driver; user's base | | | |
| S-OUT-05 | `OutputForm` exact; self-containment stated | | | |
| S-OUT-06 | allocation policy is driver data | | | |
| S-OUT-07 | same-driver round trip | | | |
| S-OUT-08 | foreign model baked; losses named | | | |
| S-OUT-09 | sample/program obligations | | | |
| S-OUT-10 | deterministic bytes | | | |
| S-OUT-11 | status/keys/docs/tests together | | | |
| S-OUT-12 | this receipt | | | |

## 4. Corpus census (paste the summary)

```
corpus: <directories/files, count>
decoded:  N/N            (per-failure names below)
opcodes seen: <histogram summary or link to the research doc table>
loops:    N with loop point, M without (reported)
banks:    …
residuals (named): …
```

## 5. What this change does not do

| item | why | status |
|---|---|---|
| | e.g. `[?]` law not measured → lane named "not projected" | open / named / blocked-by |
| | | |

## 6. Write scope actually touched

| path | change |
|---|---|
| | |

*No file outside this table was edited. Any shared file that had to change is named with the coordination
note from `AGENT_CHECKIN.md`.*

## 7. Sign-off

| question | answer |
|---|---|
| Am I claiming `Current`? On which census/round-trip numbers? | |
| Which checks did I run **after** the final edit (not before)? | |
| Is the receipt in the same commit as the code? | |
| Is the commit message's evidence section complete (binary/tree, check, falsifier)? | |
