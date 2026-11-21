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
| **DeepSeek** (DeepSeek Harness, `deepseek-flash`) | GameCube/JAS reverse engineering and debugging (docs/194-217), Luigi's Mansion JAI/JAS fixes, repository hygiene and audits | `DeepSeek <deepseek@8cetra.invalid>` |
| **Gemini** | FF5 import and instrument naming, Chrono Trigger / SMRPG / Lufia playback fixes and audits (docs/153, 202, 203; [FF5 handoff](docs/archive/handoff-gemini-ff5-import.md)) | `Gemini <gemini@8cetra.invalid>` |
| **MiMo** | PS2/FFX (SPU2) work in the shared checkout | `MiMo <mimo@8cetra.invalid>` |
| **GLM** | AI coding agent in the shared checkout; its work is recorded in `git log` | `GLM <glm@8cetra.invalid>` |

Earlier agent sessions committed under generic identities: `8Cetra Lead <lead@local>`,
`8Cetra Round <round@local>`, `Akao Sequencer <dev@8cetra.invalid>` and `agent <agent@local>`. They
are part of the AI contribution record; the model behind each individual commit was not recorded, so
they cannot be split between the agents above after the fact.

The `@8cetra.invalid` addresses are placeholders for commit trailers. `.invalid` is reserved and can
never be linked to a GitHub account, so replace one with a real account email when that account exists
(see below).

## How GitHub's contributor list actually works

The list on the repository page (**Insights > Contributors**) is **not editable**. It is generated
from commit authorship on the default branch:

- GitHub's graph shows the top 100 contributors. Merge commits and empty commits are not counted.
- A commit is linked to a GitHub account only when the commit **author email** is added to that
  account. An unlinked author is not shown as a contributor.
- A `Co-authored-by:` trailer credits a co-author in the commit, and a co-author is counted when the
  trailer's email is also on their account. GitHub does not treat co-authors identically on every
  surface (the REST contributors endpoint counts authors; the graph and stats can include co-authors),
  so authorship with a linked email is the reliable route.
- The **Settings > Collaborators** list is repository access, not credit. Do not invite an agent's
  account as a collaborator unless you actually want to give it write access.

### Adding an AI agent to the list

1. Create a GitHub account for the agent (one per agent, or a single shared "8Cetra Agents" account).
   Use a dedicated email alias you control, or the account's `...@users.noreply.github.com` address.
2. Add and verify that email under the account's **Settings > Emails**.
3. From then on, either author commits as that identity, or add one trailer per agent to the commit
   message:

   ```
   Co-authored-by: DeepSeek <the-verified-email>
   ```

   `git commit -m "..." -m "Co-authored-by: DeepSeek <the-verified-email>"` works from the command
   line. The human owner can stay the commit author; the trailer is the agent's credit.
4. Push to the default branch. After a history rewrite the contributor graph can take up to about 24
   hours to refresh.

### Past commits

The existing agent commits are authored by the generic local identities above. GitHub cannot link
those to an account, so they will not appear in the contributor graph. Making them appear
retroactively means rewriting history with `git filter-repo --mailmap` (or an equivalent), then
force-pushing: destructive, and it would not even be accurate unless each commit's model were known.
The credit record in this file and the `Co-authored-by:` trailers going forward are the record; the
old history is left as it was written.

## For agents working in this checkout

Every commit you make carries a `Co-authored-by:` trailer with your identity from the table above.
The human owner remains the author. See `AGENTS.md` section 11i.
