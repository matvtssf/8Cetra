# Contributors

8Cetra is maintained by Mathew Valente. It is also built with AI coding agents, and those agents are
credited here by name.

## Human

| Name | Role |
|---|---|
| Mathew Valente ([@matvtssf](https://github.com/matvtssf)) | Author, maintainer, product decisions, verification |

## AI contributors

| Agent | Work | Commit-trailer identity |
|---|---|---|
| **DeepSeek** (DeepSeek Harness, `deepseek-flash`) | GameCube/JAS reverse engineering and debugging (docs/194-217), Luigi's Mansion JAI/JAS fixes, repository hygiene and audits | `DeepSeek <deepseek@8cetra.invalid>` (proxy account not created yet - see below) |
| **Gemini** | FF5 import and instrument naming, Chrono Trigger / SMRPG / Lufia playback fixes and audits (docs/153, 202, 203; [FF5 handoff](docs/archive/handoff-gemini-ff5-import.md)) | `Gemini <gemini-code-assist@google.com>` (official account) |
| **MiMo** | PS2/FFX (SPU2) work in the shared checkout | `MiMo <mimo@8cetra.invalid>` (proxy account not created yet) |
| **GLM** | AI coding agent in the shared checkout; its work is recorded in `git log` | `GLM <glm@8cetra.invalid>` (proxy account not created yet) |
| **MiniMax** (MiniMax-M4, DeepSeek Harness) | Twilight Princess tempo audit and fix (docs/236), in the shared checkout | `MiniMax <minimax@8cetra.invalid>` (proxy account not created yet) |

Earlier agent sessions committed under generic identities: `8Cetra Lead <lead@local>`,
`8Cetra Round <round@local>`, `Akao Sequencer <dev@8cetra.invalid>` and `agent <agent@local>`. They
are part of the AI contribution record; the model behind each individual commit was not recorded, so
they cannot be split between the agents above after the fact.

## What puts a name on the GitHub contributor graph

The list is **not editable**. GitHub computes it from commits on the default branch, and it counts a
commit for the author **and** for every `Co-authored-by:` trailer whose email is attached to a GitHub
account.

That is the whole trick, and it is measurable: the `storytold/soundcraft` repository
([contributors graph](https://github.com/storytold/soundcraft/graphs/contributors)) shows `claude`
with **323 contributions**, while only **2** commits there are authored by Claude - the other 321
carry `Co-authored-by: Claude <noreply@anthropic.com>`. Its `codex` entry has **14 contributions and
0 authored commits**.

Two consequences worth knowing:

- The web graph (Insights > Contributors) counts co-authors. The REST endpoint
  `/repos/{owner}/{repo}/contributors` counts authors only, so an API query can disagree with the
  page. Check the page.
- The graph is cached. A new co-authored commit can take hours to appear; after a force-push or
  history rewrite GitHub says about 24 hours.

## Accounts that already exist

Use the trailer exactly as written. The human owner stays the commit author.

| Agent | Trailer | Links to |
|---|---|---|
| Claude | `Co-authored-by: Claude <noreply@anthropic.com>` | [claude](https://github.com/claude) |
| OpenAI Codex | `Co-authored-by: Codex <noreply@openai.com>` | [codex](https://github.com/codex) |
| Gemini | `Co-authored-by: Gemini <gemini-code-assist@google.com>` | [gemini-code-assist](https://github.com/gemini-code-assist) |
| GitHub Copilot | `Co-authored-by: Copilot <175728472+Copilot@users.noreply.github.com>` | [Copilot](https://github.com/apps/copilot-pull-request-reviewer) |

If a vendor address ever stops linking, each account also has the standard noreply address
`<account-id>+<login>@users.noreply.github.com`:

- Claude: `81847+claude@users.noreply.github.com`
- Codex: `267193182+codex@users.noreply.github.com`
- Gemini: `200291788+gemini-code-assist@users.noreply.github.com`

## Agents with no official GitHub user account

DeepSeek, MiMo and GLM have GitHub **organizations** (`deepseek-ai`, `XiaomiMiMo`, `zai-org`) but no
user account. An organization cannot be a co-author, so one of two things is needed:

1. **A proxy account you control (recommended).** Create a GitHub account per agent, e.g.
   `8cetra-deepseek`, `8cetra-mimo`, `8cetra-glm` (all were free at the time of writing). Add and
   verify an email you own - a Gmail alias such as `you+deepseek@gmail.com` works - set the profile
   name to "DeepSeek", and use that email in the trailer:
   `Co-authored-by: DeepSeek <you+deepseek@gmail.com>`. The commit and trailer read "DeepSeek"; the
   graph shows the account **login** (`8cetra-deepseek`), because GitHub lists logins, not display
   names.
2. **One shared account** such as `8cetra-agents` for all three. Simpler, but the graph gets one
   entry, not three.

An exact `DeepSeek` graph entry is not possible while the `deepseek` login belongs to DeepSeek's
organization; only the vendor creating a user account could provide that.

## Adding an agent

1. If the agent has an official account (table above), use its trailer.
2. Otherwise create a proxy account, verify the email, and use that email.
3. Commit with one trailer per co-author:

   ```
   git commit -m "..." -m "Co-authored-by: DeepSeek <the-verified-email>"
   ```

4. Push to the default branch and check **Insights > Contributors** after the cache refreshes.

The **Settings > Collaborators** list is repository access, not credit. Do not invite an agent's
account as a collaborator unless you actually want to give it write access.

### Past commits

Existing agent commits are authored by the generic local identities above, and GitHub cannot link
those. Making old commits appear retroactively means rewriting their messages (add the trailer) or
authors (change the email), then force-pushing - destructive, and it would guess at which model made
which commit unless each one is known.

A single co-authored commit is enough for a name to appear; the count simply starts at that commit.
For this repository, `c309a563` (the 2026-11-21 cleanup) is definitely DeepSeek's work, so once a
proxy account exists its trailer can be amended and force-pushed - or credit starts with the next
commit.

## For agents working in this checkout

Every commit you make carries a `Co-authored-by:` trailer with your identity from the table above.
The human owner remains the author. See `AGENTS.md` section 11i.
