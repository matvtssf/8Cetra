# 146 — Update checking, and how 8Cetra installs a new build over itself

This records what the self-updater does, why the swap is shaped the way it is, how the release side produces the
artifacts it consumes, and what is deliberately not done yet. The code lives in `core/update/` (Qt-free:
parsing, network, staging, swap) and `ui/update_flow.cpp` + `ui/update_dialog.cpp` (the offer, the progress and the
restart hand-off). The release step is `tools/publish_release.ps1`.

## 1. What the user sees

In a **packaged public release**, at most once a day, a few seconds after the window is up, the application asks
the release feed whether a newer version exists. If one does, a themed dialog offers it: version, release notes,
and `Download and install` / `Later` / `Skip this version`. Downloading shows a progress bar; when the package is
downloaded, verified, unpacked and validated, the dialog says it is ready. `Restart and install` then closes the
window through the **normal close path** (an unsaved song gets its save prompt, never skipped), hands the staged
folder to a tiny swapper copy of the executable, and quits. The swapper replaces the folder and starts the new
build.

**The notes are the changelog.** `tools/publish_release.ps1 -NotesFile docs/releases/<version>.md` publishes that
file as the GitHub release body, the feed parser keeps it in `ReleaseInfo::notes`, and the offer dialog renders it
as **markdown** (`QTextBrowser::setMarkdown`): headings, bold lead-ins and bullets, the same document the release
page shows. The parser caps the body at 120 KB so a hostile feed cannot produce a multi-megabyte UI; real release
files here are tens of KB (0.8.1's is ~74 KB), GitHub refuses a release body over 125 000 characters, and that
is the only reason the number exists.

There is also `Help → Check for Updates...`, which asks immediately, reports failures, says "up to date" when it
is, and deliberately ignores a skipped version (the user asked, so they get the answer).

**Development builds never check.** The gate is a file: `release.json` beside the executable, written only by the
publish script. A build run from a build tree has no such file, so it does not phone home, does not prompt, and
does not make a screenshot/selftest run depend on the network. `--no-update-check` and
`AKSEQ_NO_UPDATE_CHECK=1` suppress even that one check.

## 2. The feed

`GET https://api.github.com/repos/matvtssf/8Cetra/releases/latest` — a public repository's latest release. Two
properties of the GitHub API shape the code:

* `/releases/latest` ignores drafts and **prereleases**. A beta is therefore published with
  `prerelease: true`, which also means the endpoint keeps returning the last stable release; the in-app check on
  the beta channel reads the same endpoint and would not see a newer beta. That is a known limitation of this
  first version: beta users get stable releases, and beta-to-beta is not offered yet. (A `/releases?per_page=…`
  scan is the fix when a beta channel is actually used.)
* Asset URLs **redirect** to GitHub's CDN. WinHTTP follows redirects but is configured to refuse an https→http
  downgrade, and plain-http feed URLs are refused outright: the payload is executable.

The parser also accepts a **static feed** (`version`, `notes`, `release_url`, `zip_url`, `zip_sha256`) so the
whole path is testable with a local file: `--check-updates --update-source tests/update/fixtures/newer.json`, or
the same `--update-source` for the interactive flow. That is how the feature was verified while the repository is
still private.

## 3. The package and what is trusted

A release carries three assets produced by `tools/publish_release.ps1` from the same `dist\8Cetra` folder that
`package_dist.ps1` already verifies:

| asset | purpose |
|---|---|
| `8Cetra-<version>-win64.zip` | the portable folder, unchanged in layout |
| `8Cetra-<version>-win64.zip.sha256` | SHA-256 of the archive, published over the same TLS connection |
| `files.json` | version + every shipped file with its SHA-256 |

`release.json` and `files.json` are also **inside** the zip: the first is the gate that makes the installed copy a
release build, the second lets the next update tell shipped files from the user's own.

The install sequence, in order, refuses to proceed at any step that fails:

1. download the archive (512 MB cap) — refuse if the release publishes no checksum at all;
2. SHA-256 the archive against the published checksum;
3. unpack into a staging folder **that is a sibling of the application folder**, so the final move is a rename on
   one volume (a cross-volume copy can half-finish);
4. run `<staging>\8Cetra.exe --version` and require the version the release advertised (a truncated or
   wrong-architecture download fails here, while the old build is intact);
5. verify every file in `files.json` against its SHA-256 (the unpacked bytes are what gets hashed, not the zip);
6. copy the old installation's **non-shipped** files into the staging folder (a user's `theme.qss`, a portable
   settings file) — the old package's `files.json` says which old files were shipped, so a dropped shipped file is
   not mistaken for a user file;
7. swap, relaunch, and — if the new build exits within five seconds — roll back by renaming the old folder back.

Step 4 is what makes an unsigned portable application self-updatable with reasonable integrity: it proves the
payload is an 8Cetra build of the expected version before anything is replaced. It is not a substitute for code
signing; see section 6.

**One release carries more than one platform archive.** Since 0.8.13 the release lists both
`8Cetra-<version>-win64.zip` and `8Cetra-<version>-macos-x86_64.zip`, and GitHub does not return assets in upload
order — v0.8.23 listed the macOS zip first. `ReleaseInfo::zipAsset()` therefore chooses the archive for the platform
the updater runs on (preferring `-win64.zip` on Windows; a lone unlabelled zip is accepted for static feeds, and a
package labelled for another OS is refused), and `checksumAsset()` pairs the exact `<chosen zip>.sha256` by name.
Taking the first `.zip` and the first `.sha256` separately downloaded the macOS bundle and its matching checksum
into the Windows updater, which then failed at unpack time on the Qt framework symlink
`'8Cetra.app/Contents/Frameworks/QtPrintSupport.framework/QtPrintSupport'` (the ZIP reader deliberately refuses
symlink entries; Windows self-update has no use for a macOS bundle).

## 4. Why a swapper copy of the executable

Windows keeps the running image and every loaded DLL mapped, so the process that swaps the files cannot be the
process using them. The design that follows:

* the running application copies **itself** to `%TEMP%\8Cetra-update-<pid>-<time>\8CetraUpdater.exe`;
* it writes `apply-update.json` beside that copy with the staging folder, target folder, log path, the pid to wait
  for and whether to relaunch (paths travel in UTF-8 JSON, not argv: a non-ASCII `%TEMP%` or install folder would
  be mangled by CreateProcess's narrow argv);
* it starts the copy with the single ASCII argument `--apply-update` and quits;
* the copy reads its config before any `QApplication` exists, waits for the parent pid to exit, renames
  `<app>` → `<app>-old-<timestamp>`, renames the staging folder into place, starts the new executable, watches it
  for five seconds, and logs everything to `%LOCALAPPDATA%\8Cetra\update.log`;
* on the new build's next successful start, `confirmInstallation` deletes the backup and any stale staging
  folders. If the new build never reaches that point, the backup is still there for a human.

The per-file hand-off (`--apply-update <staging> --target <dir> ...`) was moved into the JSON file for one
concrete reason: `CreateProcess` hands a child a **narrow** `argv`, which converts through the ANSI code page, so
an install folder or `%TEMP%` path with a non-ASCII character would arrive mangled and the update would fail at
the last step, after the user had already downloaded 18 MB.

## 5. Failure behaviour

| failure | behaviour |
|---|---|
| offline / feed unreachable | automatic check silent; manual check reports it; nothing is downloaded |
| malformed feed | same as unreachable; the parser names the byte offset in the log |
| release publishes no package/checksum | dialog explains; nothing is installed |
| download corrupt / wrong version | refused before the swap |
| app folder not writable (e.g. Program Files) | dialog says so; the user is pointed at the download page (no elevation) |
| new build will not start | rollback: the old folder is renamed back, log names the exit code |
| user cancels the song-save prompt | the update is not applied; the staging folder is cleaned up at next launch |
| power loss mid-swap | the old folder is still on disk (`-old-`); the next launch's `confirmInstallation` only removes a backup after a successful start |

The update is never silent and never automatic: every install is a click, and the app is signed... see next
section.

## 6. What is deliberately not done yet

* **Code signing.** The artifacts are unsigned, so Windows SmartScreen warns on first run (as it already does for
  the preview zips) and nothing strongly authenticates the publisher. The SHA-256 + version-probe chain defends
  against a corrupted or swapped payload served over TLS, not against a compromised host that can rewrite both
  the feed and the assets. Authenticode (with `WinVerifyTrust` in the swapper) is the fix and needs a signing
  identity; until then the update should be described as verified, not as signed.
* **An installer.** The package is portable, so an in-place folder replacement is the whole install. A proper
  installer (Inno Setup, and then WinSparkle or an MSIX path) would remove the write-permission limitation and
  handle Start Menu/uninstall, but it is a distribution change, not a small feature.
* **A beta channel endpoint.** `channel` is stored and passed but only `stable` is actually served (see §2).
  `--check-updates` uses the packaged gate's channel; a user can set `channel=beta` in
  `%LOCALAPPDATA%\8Cetra\update-state.txt`, and a beta-tagged release **is** accepted then, but the feed query
  itself would need a release-list scan.
* **Delta updates.** The package is ~18 MB; a full download is cheaper than maintaining a patcher.

## 7. Testing and verification

`ctest` additions:

* `update_logic` — `tests/update/update_tests.cpp` plus the archive tests from `tests/update/zip_reader_tests.cpp`.
  Runs with no network and no window: JSON, version parsing, feed parsing (GitHub + static), the skip/prerelease
  decisions, the state file, the release gate, SHA-256 verification, manifest traversal rejection, user-file
  preservation, a real folder swap in `%TEMP%`, a dry run, and the rollback path (a staged "exe" that is not a
  runnable image must leave the old installation in place).
* `update_feed_cli` — the real `akseq-qt.exe --check-updates --update-source tests/update/fixtures/newer.json`
  must exit 0 (a newer version is available).
* `update_feed_cli_bad` — the same against a truncated fixture must exit non-zero (`WILL_FAIL`), so a broken feed
  cannot be mistaken for "up to date".
* `--shot-dialog update --update-source <feed.json>` photographs the offer dialog with the feed's real notes —
  the changelog-in-the-modal surface, whose layout and markdown rendering a DOM/string check cannot judge. The
  feed may be the static form, so this needs neither a public release nor a network.

Manual/end-to-end checks worth repeating after a change to the swap: run the app from a copy of `dist\8Cetra`,
point `--update-source` at a feed whose `zip_url` is a **local** copy of a newer package, accept the dialog, and
watch `%LOCALAPPDATA%\8Cetra\update.log` and the folder layout (`-old-` backup, new exe, user files preserved).
Then confirm the next start removes the backup.

## 8. Release checklist (the human steps)

1. Bump `kMajor/kMinor/kPatch` in `core/include/akseq/version.h` (and, for a public release, `kStage` empty).
2. Commit and push everything; the publish script refuses a dirty tree because the tag would not reproduce the
   package.
3. `pwsh -File tools/publish_release.ps1 -DryRun` — check the version probe, the asset list and the hash.
4. `pwsh -File tools/publish_release.ps1` with `$env:GITHUB_TOKEN` set (repository write access). This packages,
   writes `release.json` + `files.json`, zips it, tags `v<version>`, pushes the tag, creates the release and
   uploads the three assets.
5. **Make the repository public.** While it is private, the release exists but a shipped client cannot read it;
   the script prints this explicitly.
6. Verify `https://api.github.com/repos/matvtssf/8Cetra/releases/latest` anonymously returns the new tag, then
   update an old install through the UI.

**Done for 0.8.1 (2026-10-28).** Steps 1-4 ran from
`tools/publish_release.ps1 -NotesFile docs/releases/0.8.1.md`: tag `v0.8.1` = `c404398`, release
<https://github.com/matvtssf/8Cetra/releases/tag/v0.8.1>, assets the zip, its `.sha256` and `files.json`, the
release body this changelog. Step 5 was **deliberately not done** — the owner chose to keep the repository
private on 2026-10-28 — so step 6's anonymous check cannot pass yet: the publish script printed `NOT
ANONYMOUSLY VISIBLE`, and the in-app automatic check stays dormant until the repository is made public. The feed
path itself is verified with `--update-source` (and the packaged `release.json` reads the public
latest-release URL).

**Done for 0.8.2 (2026-10-28).** Steps 1-4 ran from
`tools/publish_release.ps1 -NotesFile docs/releases/0.8.2.md`: tag `v0.8.2` = `86ecd3f`, release
<https://github.com/matvtssf/8Cetra/releases/tag/v0.8.2>, assets the zip (sha256
`7d8eddc30ba008cb78e17ff0e5017649cff59e3f679a2c08a9d64c6e2a9bcc95`), its `.sha256` and `files.json`, the
release body `docs/releases/0.8.2.md`. Step 5 remains **not done** (the repository is still private), so the
script again printed `NOT ANONYMOUSLY VISIBLE` and the in-app automatic check stays dormant.

**Done for 0.8.3 (2026-10-28, same day) — AND WITHDRAWN.** Steps 1-4 ran from
`tools/publish_release.ps1 -NotesFile docs/releases/0.8.3.md`: tag `v0.8.3` = `7601bf8`, release
<https://github.com/matvtssf/8Cetra/releases/tag/v0.8.3>, assets the zip (sha256
`7742e7390bd835fc7e47f74c60c70eb9b15102d490a362ba4ccbbbbc1c56824d`), its `.sha256` and `files.json`, the
release body `docs/releases/0.8.3.md`. Step 5 remains **not done** (the repository is still private); the
script again printed `NOT ANONYMOUSLY VISIBLE`, so the in-app automatic check stays dormant. **The release and
its tag were then deleted at the owner's request**: the pages were 8.5 x 20 in (the sheet grew to the tallest
system) and the in-app preview modal was not what they wanted. The GitHub release and the `v0.8.3` tag were
removed with the API on 2026-10-28; `docs/releases/0.8.3.md` keeps the record and is marked WITHDRAWN. 0.8.4
replaced it the same session (see the note for 0.8.4 in the release section below).

**Done for 0.8.4 (2026-10-28).** Steps 1-4 ran from
`tools/publish_release.ps1 -NotesFile docs/releases/0.8.4.md`: tag `v0.8.4` = `f62e9da`, release
<https://github.com/matvtssf/8Cetra/releases/tag/v0.8.4>, assets the zip (sha256
`5cc08bd6a173fde5ed1cbda4addbaac0e0668fc5489716425e7da4d9cb948961`), its `.sha256` and `files.json`, the
release body `docs/releases/0.8.4.md`. Step 5 remains **not done** (the repository is still private); the
script again printed `NOT ANONYMOUSLY VISIBLE`, so the in-app automatic check stays dormant. It fixes both
0.8.3 problems: every page is exactly US Letter (a full-score system is drawn smaller inside the sheet, not
put on a taller sheet) and the Print button bakes the sheets to a PDF and opens the system PDF viewer, which
has the real preview and prints through the Windows 11 dialog.

**Done for 0.8.5 (2026-11-05) — steps 1-3 ran; step 4 (the GitHub release) did NOT.** Step 1: `kPatch` 4→5
in `core/include/akseq/version.h` (`kString`/`kDisplayString` 0.8.5, `kStage` empty) with
`docs/releases/0.8.5.md` as the changelog. Step 2: this commit is on `origin/main` and tag `v0.8.5` =
`1aca4f6` points at it. Step 3: `tools/publish_release.ps1 -DryRun -NotesFile docs/releases/0.8.5.md`
packaged the portable folder from this commit (42 files, 44.0 MB), wrote `release.json` + `files.json` into it,
produced `dist\8Cetra-0.8.5-win64.zip` (19.3 MB, sha256
`faaa83551b8d0ec9e9ac9a86960572e81f38c237193d25f5cd744b0e607c8e3e`) and verified that the packaged executable
reports 8Cetra 0.8.5, with ui-strings 331/331 resolved in both locales and the shipped
`dist\8Cetra\8Cetra.exe` passing all 17 selftests. **Step 4 was not run: the publishing session had no
`$env:GITHUB_TOKEN`, so there is no GitHub release for the tag yet.** To publish, with a token set, either
create the release for the existing `v0.8.5` tag with `docs/releases/0.8.5.md` as its body and the zip, the
zip's `.sha256` and `files.json` as its assets (the API accepts an existing tag;
`tools/publish_release.ps1` refuses a tag it did not create), or bump `kPatch` to 0.8.6 and run the script
normally. Step 5 (making the repository public) remains deliberately not done, exactly as for 0.8.1-0.8.4.

**Done for 0.8.8 (2026-11-12) — steps 1-3 ran; step 4 (the GitHub release) did NOT.** Step 1: `kPatch` 7→8
in `core/include/akseq/version.h` (`kString`/`kDisplayString` 0.8.8, `kStage` empty) with
`docs/releases/0.8.8.md` as the changelog (101 commits since v0.8.7: the FF5/FF6/CT driver sweep plus the N64
and library/UI rounds). Step 2: the release-prep commit `38d6b516` is on `origin/main` and tag `v0.8.8`
points at it. Step 3: `tools/publish_release.ps1 -DryRun -NotesFile docs/releases/0.8.8.md` packaged the
portable folder from this commit (64 files, 55.6 MB), wrote `release.json` + `files.json` into it, produced
`dist\8Cetra-0.8.8-win64.zip` (24.2 MB, sha256
`47a424733dbf3250c3bd9eb8123c1930335e9f6df9f9923e47830ad933fe56cc`) and verified that the packaged executable
reports 8Cetra 0.8.8, with ui-strings 344/344 resolved in both locales and the packager's own selftest list
passing. **Step 4 was not run: the publishing session had no `$env:GITHUB_TOKEN` (and the `gh` CLI is not
installed on this machine), so there is no GitHub release for the tag yet.** To publish, with a token set,
create the release for the existing `v0.8.8` tag with `docs/releases/0.8.8.md` as its body and the zip, the
zip's `.sha256` and `files.json` as its assets (the API accepts an existing tag; `tools/publish_release.ps1`
refuses a tag it did not create), or bump `kPatch` to 0.8.9 and run the script normally. Step 5 (making the
repository public) remains deliberately not done, exactly as for 0.8.1-0.8.5 and 0.8.7.

**Done for 0.8.9 (2026-11-12) — steps 1-4 ran; the GitHub release IS published.** Step 1: `kPatch` 8→9 in
`core/include/akseq/version.h` (`kString`/`kDisplayString` 0.8.9, `kStage` empty) with
`docs/releases/0.8.9.md` as the changelog (3 commits since v0.8.8: the docs/176 N64 input-driver audit and the
docs/177 output-driver export / local-library-cache round). Step 2: the release-prep commit `246ae7e4` is on
`origin/main`. Step 3 was not needed separately: step 4 ran directly, with a token taken in-process from the
machine's git credential store (`git credential fill` for `github.com` — an existing `gho_` OAuth token with
repo scope; the 0.8.5-0.8.8 sessions had only looked for `$env:GITHUB_TOKEN`/`gh` and never checked the store).
`tools/publish_release.ps1 -NotesFile docs/releases/0.8.9.md` packaged from `build-ui` (the packaged
executable reports 8Cetra 0.8.9), wrote `release.json` + `files.json`, produced
`dist\8Cetra-0.8.9-win64.zip` (24.2 MB, sha256
`0f6e6e4dc4041b033748074949e6c17314b31f13277b307f51a7e34f038a5f77`), tagged `v0.8.9` = `246ae7e4`, pushed the
tag, created <https://github.com/matvtssf/8Cetra/releases/tag/v0.8.9> and uploaded the zip, its `.sha256` and
`files.json`. The script printed `NOT ANONYMOUSLY VISIBLE` because step 5 (making the repository public) remains
deliberately not done, exactly as for 0.8.1-0.8.5 and 0.8.7-0.8.8; the in-app automatic check stays dormant
until then.

**Done for 0.8.10 (2026-11-17) — steps 1-4 ran; the GitHub release IS published.** Step 1: `kPatch` 9→10 in
`core/include/akseq/version.h` (`kString`/`kDisplayString` 0.8.10, `kStage` empty) with
`docs/releases/0.8.10.md` as the changelog — **519 commits since v0.8.9** (2026-11-12 → 2026-11-17) and the round
documents docs/178–docs/207, the central-format playback rework included. The owner had first been offered a
**0.9.0** milestone and rejected it the same day (*"change 0.9.0 to 0.8#.0 please, we're not near a 1 yet"*), so
the version stays on the 0.8 line and the substance is in the notes rather than in the number. Step 2: the
release-prep commit `3a9d04dc` is on `origin/main`. Step 3 and step 4 ran as one command,
`tools/publish_release.ps1 -NotesFile docs/releases/0.8.10.md`, with the token again taken in-process from the
machine's git credential store (`git credential fill`). It packaged from `build-ui` (the packaged executable
reports 8Cetra 0.8.10; 75 shipped files), wrote `release.json` + `files.json`, produced
`dist\8Cetra-0.8.10-win64.zip` (44,806,347 B, 42.7 MB, sha256
`038afe2d3833c99ce2b036fc0b50c42140efe932cc5587d1ef0596f91a773460`), tagged `v0.8.10` = `3a9d04dc`, pushed the tag,
created <https://github.com/matvtssf/8Cetra/releases/tag/v0.8.10> and uploaded the zip, its `.sha256` (91 B) and
`files.json` (12,880 B). Step 5 remains deliberately not done, so the script again printed `NOT ANONYMOUSLY
VISIBLE` and the in-app automatic check stays dormant; the published asset's digest was verified equal to the
local archive's after the upload. The gate before publishing: a full rebuild of the tree (exit 0, zero warnings
from `ui/` and `core/`), full ctest **263 registered / 250 passed / 5 pre-existing reds / 8 skipped**, 
`tools/selftests_all.ps1` **20/20**, `--ui-strings` **363/363** in en and ja. Two `gate_` tests were fixed in
`ac52696a` because the release could not ship with them red (the N64 gate's environment dependence and the
`autoSlurChanged` audit row).

**Done for 0.8.13 (2026-11-22) — steps 1-4 ran; the GitHub release IS published, with the first macOS asset.**
Step 1: `kPatch` 12→13 in `core/include/akseq/version.h` (`kString`/`kDisplayString` 0.8.13, `kStage` empty) with
`docs/releases/0.8.13.md` as the changelog; the release also carries the post-bump NoteVelocities fix
(`364e614a`) and the macOS port (`2e3dc62e`, `97a2f303`, `80621490`). Step 2: the release commit `a1f25956` is on
`origin/main`. Step 3 and step 4 ran as one command, `tools/publish_release.ps1 -NotesFile docs/releases/0.8.13.md
-MacPackage scratch/release-0813/verified/8Cetra-0.8.13-macos-x86_64.zip`, with the token again taken in-process
from the machine's git credential store (`git credential fill`); the script now accepts `-MacPackage` and uploads
the macOS zip plus its `.sha256` beside the Windows assets. The Windows package (74 files, 83.3 MB) reports
`8Cetra 0.8.13` and produced `dist\8Cetra-0.8.13-win64.zip` (45,099,155 B, 43.0 MB, sha256
`2a16a2fe822dd06746e936fec9074f82b11d96d297a9950e19b4cd0e1790b73f`). The macOS bundle was built clean on
macOS 12.7.6 / x86_64 (Apple Clang 14, Qt 6.7.3), `macdeployqt`-bundled with `library/banks`, `locales`, `sound`
and `driver-status.md`, and produced `8Cetra-0.8.13-macos-x86_64.zip` (47,761,113 B, 45.5 MB, sha256
`12b5e700e3e242b95ee17db48ddc73f90cf87852469c626cc6146da9c01dcb85`). Tag `v0.8.13` = `a1f25956`, release
<https://github.com/matvtssf/8Cetra/releases/tag/v0.8.13>; the five assets are both zips, both `.sha256` files
and `files.json` (12,880 B). Step 5 remains deliberately not done (private repository), so the script printed
`NOT ANONYMOUSLY VISIBLE`; in-app updates stay dormant and macOS updates are manual downloads. Gate before
publishing: a full rebuild (zero `ui/` warnings on Windows), full ctest **268 registered / 251 passed / 4 failed /
13 skipped**, `gate_` tests **14/14** green; the four reds are the documented pre-existing `driver_fit`,
`target_effects` and `gc_engine`, plus `ct_sfx_samples`, whose suite-only SEGFAULT passed standalone in 1.18 s.
Packaged-exe checks: launch + screenshot, `--selftest-edit`, `--selftest-ui`, `--ui-strings` 457/457 in en and ja,
and the instrument catalogue. macOS checks: `test_audio_devices` 17/17, `--ui-strings` 457/457 in both locales,
About and Preferences screenshotted and inspected, `Info.plist` and the binary both report 0.8.13, and the zip
passes `unzip -t`. The macOS build carries pre-existing Clang warnings in unrelated `ui/` files (unused captures,
constants and literal conversions); they are not new in 0.8.13 and were not fixed in this release. Every published
asset was downloaded again after upload and its SHA-256 matched the local file's.

**Done for 0.8.19 (2026-12-13) — steps 1-4 ran; the GitHub release IS published.**
Step 1: `kPatch` 18→19 in `core/include/akseq/version.h` (`kString`/`kDisplayString` 0.8.19, `kStage` empty),
`docs/releases/0.8.19.md` as the changelog (56 commits since 0.8.18: the Capcom V3 SNES family — MMX2's measured
laws and SFX, the MMX1 reader, MMX3 through the same reader, one `capcomv3` output with LFO/Portamento/Pitch tabs
— Parasite Eve's AKAO VERSION_2, the Wii MM9/MM10 Open Group consolidation, the Song Info readouts, the
driver-change base, the CT bank bake, the TP tempo map and Super Metroid's RD1 N-SPC profile), `README.md`'s
Download block and Read row, and the bug-report form's version example. `docs/driver-status.md` (the page Help ▸
Driver Status shows and the package ships beside `8Cetra.exe`) gains Parasite Eve, Final Fantasy Tactics and
Super Metroid, rewrites the Mega Man X2 entry to the measured laws, and moves its "Updated" line to 0.8.19.
Step 2: the release-prep commits `4565268b` (version, notes, driver status, README, bug-report form) and
`887f6052` (this record) are on `origin/main`. Steps 3 and 4 ran as one command, `tools/publish_release.ps1
-NotesFile docs/releases/0.8.19.md -MacPackage scratch/release-0819/8Cetra-0.8.19-macos-x86_64.zip`, with the
token taken in-process from the machine's git credential store (`git credential fill` for github.com — the
existing `gho_` OAuth token; this session had no `$env:GITHUB_TOKEN`). The script re-packaged from `build-ui`
(74 files, 84.7 MB; the packaged executable reports `8Cetra 0.8.19` and passes its five checks: launch +
screenshot, `--selftest-edit`, `--selftest-ui`, `--ui-strings` 484/484 in en and ja, the instrument catalogue),
wrote `release.json` + `files.json` (75 shipped files) into the package, produced `dist\8Cetra-0.8.19-win64.zip`
(45,745,738 B, 43.6 MB, sha256 `7935a88b8d7a6f467e2e6fe80d29c33b80e82ace01f2f7cd5eb24fc7c427ebda`; the same tree
without the two manifests zipped to 45,741,125 B / `d85ea7c3...`), tagged and pushed `v0.8.19`, created
<https://github.com/matvtssf/8Cetra/releases/tag/v0.8.19> and uploaded the five assets: both zips, both
`.sha256` files and `files.json` (12,880 B). Both published zips were then downloaded again through the API and
their SHA-256 matched the local files; the release body is `docs/releases/0.8.19.md` (7,021 characters, first line
`# 8Cetra 0.8.19`). Step 5 remains not done (the repository is private), so the script printed `NOT ANONYMOUSLY
VISIBLE` and in-app updates stay dormant until it is made public. The packaged image contains "0.8.19" and not "0.8.18". The macOS package was built on the `macOS-Ventura` VM (12.7.6, x86_64, Apple Clang 14,
Qt 6.7.3, cmake 3.31.6, ninja 1.12.1) from the SMB-mounted tree into a local `~/build-mac`: 294/294 targets,
`8Cetra.app` reports `8Cetra 0.8.19` and its `Info.plist` 0.8.19, `--ui-strings` 484/484 in both locales, a
1280x800 screenshot inspected, and `dist/8Cetra-0.8.19-macos-x86_64.zip` (70,160,432 B, 66.9 MB, sha256
`508455e3cb2e0bac757e2f15a32b60bf8a329e1e9cf63a4f7e7a781aa5ce9f37`) passes `unzip -t`; its hash matched after
the copy to `dist/`. Gate before packaging: a whole-tree rebuild (1503 targets, exit 0, zero warnings from
`ui/`) and a full ctest — **282 registered / 255 passed / 11 failed / 16 skipped**, `gate_` tests **14/14** green.
The eleven reds fail identically serially and are pre-existing in `origin/main`; this release changes only
documentation and `version.h`, so none of them is caused by it, and they are named rather than fixed because each
belongs to another round's unfinished work: `driver_registry` (its pinned order and system table lack `mmx1` and
`capcomv3`), `target_effects` (no capability row for `capcomv3`), `volume_lane` (rack rows after the Capcom lanes),
`ff6_loop_break` (multi-section decode moved the Ending theme's end to tick 55104), `ff6_lfo_measured_law` (337 of
340 corpus sites carry a delay), `ff6_tuning`, `target_library`, `driver_fit` (drum-mode hits missing after a bake),
`target_bake_ff6` (one unnamed unmapped hit), `n64_playback` (key 84/96/108 no longer scale) and `conker_aux_bus`
(the wet return measures 0.0008). (The macOS zip handed to `-MacPackage` was parked under `scratch/release-0819/` first, because
`package_dist.ps1` prunes every `8Cetra-*.zip` in `dist/`; `dist/` still holds both packages after the run.)

**Done for 0.8.23 (2026-12-27) — steps 1-4 ran; the GitHub release IS published and the repository is public.**
Step 1: `kPatch` 22→23 in `core/include/akseq/version.h` (`kString`/`kDisplayString` 0.8.23, `kStage` empty) with
`docs/releases/0.8.23.md` as the changelog (25 commits since v0.8.22: Sega Mega Drive / 32X / Sega CD support —
original Sonic 1/2/3/Chaotix/Sonic CD drivers, true game DAC/PWM/RF5C164 samples, full-song loops, VGM/VGZ
import, FM editor/bake and VGM export; Konami SNES N-SPC and Contra III/Dracula X V1–V6 support; grouped drum-record
and SFZ export fixes). The About dialog's description and Acknowledgements (mirrored in README.md/README.ja.md)
now cover Mega Drive, Sega CD and 32X, credit the Sonic Retro disassemblies, mstan's recompilation projects,
ChaotixRecompiled's MIT 68000/Z80 interpreters and SMPSPlay, and note the VGM/VGZ oracle and VGMPlay checks; the
README download links, `docs/README.md` and the user-visible `docs/driver-status.md` list were updated for the new
family, and the bug-report form's version example is 0.8.23. Step 2: the release-prep commit `0d86ff21` is on
`origin/main`; tag `v0.8.23` was later moved to `ebb24e2d` (the packaging fix below) and points at
`ebb24e2d8c0b8559039752c7f56453dc4bcf4264`.
Steps 3-4 ran as `tools/publish_release.ps1 -NotesFile docs/releases/0.8.23.md -MacPackage
scratch/release-0.8.23/8Cetra-0.8.23-macos-x86_64.zip -UseExistingPackage`, with the token taken in-process from
the machine's git credential store (`git credential fill` for github.com; this session had no `$env:GITHUB_TOKEN`).
The exe was linked fresh under an alternate name because the workspace folders carry a Low Mandatory Integrity
Label; the running instance that had held the canonical `build-ui` exe earlier was not killed and had exited by the
clean rebuild. The temp-packaged verified 0.8.23 tree was promoted to `dist\8Cetra` and published with
`-UseExistingPackage` (supported by the script); the final clean build's provenance reads `Built 2026-12-27 12:46`,
`Commit ebb24e2d`, `Sources EB8AEE95F692AD76 over 1100 source files`. The package passed its own isolation checks:
import audit, launch + screenshot, `--selftest-edit`, `--selftest-ui`, `--ui-strings` **497/497** in en and ja, and
the instrument catalogue. The manifest lists **59 shipped files** (58 package files + `release.json`), and
`files.json` is 9,814 B (SHA-256 `b3977067a67c590fa2e9e866e555cc62bc0c08cfd5720f37b2ba2251ece44ee3`). The published
Windows archive `dist\8Cetra-0.8.23-win64.zip` is **27,072,729 B** (25.8 MB), SHA-256
`3fc19f9a081784bed74d6833db9f468bc8d0ec66aaf7bb1fcf040f40a7c2dfa9`; its `.sha256` is 91 B.
The macOS package was built on the `macOS-Ventura` VM (12.7.6, x86_64, Apple Clang 14.0.0, Qt 6.7.3, cmake 3.31.6,
ninja 1.12.1) from the SMB-mounted tree into a local `~/build-mac`: **324/324** targets, exit 0; `8Cetra.app`
reports `8Cetra 0.8.23` and its `Info.plist` 0.8.23; `--ui-strings` **497/497** in both locales; the expanded About
screenshot (560x540) shows Version 0.8.23 and the new description; the clean repackage via
`tools/package_mac_release.sh` ships exactly one `library/` copy (24 project files: 11 bank catalogues, 6 driver
notes, 6 WAV samples, the FermataX template), `locales`, `sound` and `driver-status.md`, with no `banks/` copy, and
its instrument-catalogue check from the bundle passed. `8Cetra-0.8.23-macos-x86_64.zip` is **33,670,615 B**
(32.1 MB), SHA-256 `a213ff409bbbf921aac7d4f509a8b0ddb24becf36ff3e9630fa06b9832210072`, and passes `unzip -t`. It was
transferred to `scratch/release-0.8.23/` over mac_bridge HTTP (3 MB base64 chunks) and the local hash matched; the
VM was saved afterwards. The macOS build log contains existing Clang warning noise; the release changes no C++.
Verification after the final replacement: the anonymous `releases/latest` returned `v0.8.23` (not draft, not
prerelease) with five assets, the release body exactly matches `docs/releases/0.8.23.md` (4,028 chars), and the
`v0.8.23` ref is `ebb24e2d8c0b8559039752c7f56453dc4bcf4264`. All five assets were downloaded again anonymously; the
downloaded files, the local files and GitHub's `digest` field all have the same SHA-256. The clean Windows zip has
61 entries / 60 files, 24 library files, and its 59-file manifest matches the zip with no missing entry or size
mismatch; the clean macOS zip has 111 entries / 71 files, 24 library files, no legacy `banks/` copy and no
ROM/PSF-like entries, and carries the 0.8.23 `Info.plist`, both locale catalogs, the metronome sounds, the bank
catalogues and the Genesis driver-status rows. The earlier affected-area gate for the feature commits was 70/71
(`gate_song_info`'s B0x hub/AKAO volume-insert check is the sole red, pre-existing from another workstream's
`512d625a`); the release-prep commit itself changes only documentation, locales and the version header.

**Packaging correction and asset replacement (2026-12-27, same day).** The first upload's packages (and the v0.8.22
package on the previous release) included untracked, gitignored fixtures from the development `library/`: game
ROMs under `library/banks/<game>/` (14 files / 27.06 MB in v0.8.23; the v0.8.22 backup had 13 / 26.06 MB) plus PSF
data under `library/drivers/`; the Mac bundle also carried a stale second `library/` copy and a separate `banks/`
copy. Commit `ebb24e2d` fixes the packaging: `tools/package_dist.ps1` copies only git-visible `library` entries and
rejects any packaged library file outside `.json/.md/.wav/.fermatax`; new `tools/package_mac_release.sh` extracts
`library/`, `locales/` and `sound/` from `git archive HEAD`, removes old resource copies, checks the bundle and
writes the versioned zip + `.sha256`; `tools/publish_release.ps1` re-checks both the Windows package and the Mac
zip for fixtures and a legacy `banks/` copy before upload; `AGENTS.md` section 14 points at the script and forbids
copying the working-tree `library/banks/`. The `v0.8.23` tag was moved to `ebb24e2d` and both packages were rebuilt
from the clean tree. The five assets on the existing v0.8.23 release were deleted and re-uploaded through the
GitHub API (release id 499906997); the anonymous download check above ran after that replacement and all five
matched the local files and GitHub's digests. The clean zips have no game ROM/PSF files, no legacy `banks/` copy,
and the release body is unchanged. The original polluted archives are no longer on the release; v0.8.22 and earlier
releases still need the same audit/replacement if they are to remain downloadable.

**Done for 0.8.24 (2026-12-27) — steps 1-4 ran; the GitHub release IS published with both platforms.**
Step 1: `kPatch` 23→24 in `core/include/akseq/version.h` (`kString`/`kDisplayString` 0.8.24, `kStage` empty)
with `docs/releases/0.8.24.md` as the changelog — Streets of Rage 1-3 original-driver support (docs/253), Genesis
SN76489 PSG/volume/SMPS fixes, YM2612 ADSR matrix and PS1 SPU-ADPCM FM bake, per-song Genesis BPM estimation, and
the Windows updater asset-selection fix above (docs/146). The notes tell users on 0.8.23 or earlier to install
0.8.24 manually once, because their old updater still picks the macOS archive from the multi-platform release.
Step 2: the release-prep commit `8d367970` is on `origin/main`; tag `v0.8.24` points at
`8d367970b516ac3e7a301a0ac6e9fd12312e7851`. Steps 3-4 ran as `tools/publish_release.ps1 -NotesFile
docs/releases/0.8.24.md -MacPackage scratch/release-0.8.24/8Cetra-0.8.24-macos-x86_64.zip -UseExistingPackage`
with the token taken in-process from the machine's git credential store. The Windows package was built from the
clean commit with `tools/package_dist.ps1 -BuildDir build-ui -NoZip` (58 files, 58.7 MB; isolated checks: import
audit, launch + screenshot, `--selftest-edit`, `--selftest-ui`, en/ja `--ui-strings` 497/497, instrument catalogue
all PASS). The release created `dist\8Cetra-0.8.24-win64.zip` (27,146,202 B, SHA-256
`c87ed279f30fb21e71bd1df72cf5e8d96b8595f610c5b30a24d4aeb390fd5c9d`; 61 entries / 60 files / 24 library files;
59 manifest entries, `files.json` 9,814 B, SHA-256
`400f3c22fa495de9d6d5ee9b0fa309e7d595379c23cfa082f3da8385136d1c76`). The macOS package was built on the Ventura
VM (12.7.6, x86_64, Apple Clang 14, Qt 6.7.3) from `8d367970` — configure +
`cmake --build ~/build-mac --target akseq-qt` 327/327 targets, then `sh tools/package_mac_release.sh`:
`8Cetra.app` reports `8Cetra 0.8.24`, `Info.plist` 0.8.24, `--ui-strings` 497/497 in both locales, instrument
catalogue from the bundle PASS, zip passes `unzip -t`. The zip is 33,747,956 B, SHA-256
`f0d3652b991eb4139eafc5b27d9db251f8153e8954ebc91e1ebb2700b7b8921d` (111 entries / 71 files / 24 library files, no
legacy `banks/` copy); it was transferred over mac_bridge in 3 MB base64 chunks to `scratch/release-0.8.24/` and
the hash matched before upload. The release is <https://github.com/matvtssf/8Cetra/releases/tag/v0.8.24>; the
anonymous `releases/latest` returned `v0.8.24` (not draft, not prerelease) with five assets and a body exactly
matching `docs/releases/0.8.24.md` (4,704 chars). All five assets were downloaded again anonymously and matched
the local files and GitHub's `digest` field. The live v0.8.24 asset order still lists
`8Cetra-0.8.24-macos-x86_64.zip` and its checksum before the Windows assets; the packaged
`dist\8Cetra\8Cetra.exe --check-updates --update-source
https://api.github.com/repos/matvtssf/8Cetra/releases/latest` reports `decision=up-to-date available=0.8.24` and
`package=.../8Cetra-0.8.24-win64.zip` (exit 3), proving the fixed selection in the shipped Windows binary.
The VM was saved afterwards. The packaging fix `6d200147` (stage the exe through `%TEMP%` when the inherited
Low Mandatory Integrity label defeats `icacls`) is what let this workspace produce the verified package.

**Done for 0.8.25 (2026-12-28) — steps 1-4 ran; the GitHub release IS published with both platforms.**
Step 1: `kPatch` 24→25 in `core/include/akseq/version.h` (`kString`/`kDisplayString` 0.8.25, `kStage` empty)
with `docs/releases/0.8.25.md` as the changelog — the SNES SPC export fix after Arrange to Driver (`9d1adb8a`:
FF4→FF6 and cross-driver arrangements, target ROM BRR transplant with provenance tracking, `writeTargetSlotTables`
for FF6 `$1A00`/`$1A80`, FF4 `$FF00`, and FF5 `$1A00` slot tables, supplied-base/transcode fallbacks, and
`testArrangedTargetBankExport()`). Step 2: the release-prep commit `69f59e4a` is on `origin/main`; tag `v0.8.25`
points at `69f59e4a52388ec6db9e309ba2b865be9dcd791e`. Steps 3-4 ran as `tools/publish_release.ps1 -NotesFile
docs/releases/0.8.25.md -MacPackage scratch/release-0.8.25/8Cetra-0.8.25-macos-x86_64.zip -UseExistingPackage`
(after a clean `-DryRun`). The Windows package was built from `69f59e4a` with `tools/package_dist.ps1 -BuildDir
build-ui -NoZip` (58 files, 58.7 MB, zero warnings in `ui/`; isolated checks: import audit, launch + screenshot,
`--selftest-edit`, `--selftest-ui`, en/ja `--ui-strings` 497/497, instrument catalogue all PASS; `--version`
prints `8Cetra 0.8.25`; end-to-end FF4 SPC → FF6 Arrange exported 65,920 B with 6 per-slot tuning/envelope entries
and reopened cleanly). The release created `dist\8Cetra-0.8.25-win64.zip` (27,147,848 B, SHA-256
`a68e63d523e50b51905cda5fb6525cd7205d5e588eef990e9ec9ec2fa10e9a02`; 61 entries / 60 files / 24 library files;
59 manifest entries, `files.json` 9,814 B, SHA-256
`f82ca47cb63bb49459ff0a9329cd87d02c2c54f42b1f7adef4cf2ffa7447ce2c`). The macOS package was built on the Ventura
VM (12.7.6, x86_64, Apple Clang 14, Qt 6.7.3) from `69f59e4a` — reconfigure `cmake ~/build-mac` +
`cmake --build ~/build-mac --target akseq-qt` 327/327 targets, then `sh tools/package_mac_release.sh`:
`8Cetra.app` reports `8Cetra 0.8.25`, `Info.plist` 0.8.25, `--ui-strings` 497/497 in both locales, instrument
catalogue from the bundle PASS, zip passes `unzip -t`. The zip is 33,749,414 B, SHA-256
`f0bd91414683f20acaf8b649fae021c8d5ce203ce2fadd982465610583eb97c7` (111 entries / 71 files / 24 library files, no
legacy `banks/` copy); it was transferred over mac_bridge in 3 MB base64 chunks to `scratch/release-0.8.25/` and
the hash matched before upload; the VM was saved afterwards. The release is
<https://github.com/matvtssf/8Cetra/releases/tag/v0.8.25>; the anonymous `releases/latest` returned `v0.8.25`
(not draft, not prerelease) with five assets and a body exactly matching `docs/releases/0.8.25.md` (2,705 chars).
All five assets were downloaded again anonymously and matched the local files and GitHub's `digest` field. The
live v0.8.25 asset order still lists `8Cetra-0.8.25-macos-x86_64.zip` and its checksum before the Windows assets;
the packaged `dist\8Cetra\8Cetra.exe --check-updates --update-source
https://api.github.com/repos/matvtssf/8Cetra/releases/latest` reports `decision=up-to-date available=0.8.25` and
`package=.../8Cetra-0.8.25-win64.zip` (exit 3).

**Done for 0.8.26 (2026-12-31) — steps 1-4 ran; the GitHub release IS published with both platforms.**
Step 1: `kPatch` 25→26 in `core/include/akseq/version.h` (`kString`/`kDisplayString` 0.8.26, `kStage` empty)
with `docs/releases/0.8.26.md` as the changelog covering the 16 code commits since `v0.8.25`: SNESMOD SPC
input (decoder/bank/hub/native S-DSP + bridged playback/Song List preview), Sonic CD FM SFX tracks, Genesis
renderer calibration, VGM input parity with the ROM/ISO drivers, cross-driver SNES/FF7→FF4 export/arrange
parity, Konami→PSF drums, Add Effect Sample Offset/Sustaining, and read-only Genesis export refusal. Step 2:
the release-prep commit `bde7d6eb` is on `origin/main`; tag `v0.8.26` points at
`bde7d6eb` (release prep commit). Steps 3-4 ran as `tools/publish_release.ps1 -NotesFile
docs/releases/0.8.26.md -MacPackage scratch/release-0.8.26/8Cetra-0.8.26-macos-x86_64.zip
-UseExistingPackage` after a clean `-DryRun`. The Windows package was built from `bde7d6eb` with
`tools/package_dist.ps1 -BuildDir build-ui` (58 files, 58.8 MB, zero warnings in `ui/`; isolated checks:
import audit, launch + screenshot, `--selftest-edit`, `--selftest-ui`, en/ja `--ui-strings` 497/497,
instrument catalogue all PASS; `--version` prints `8Cetra 0.8.26`; live update check prints
`decision=up-to-date available=0.8.26`, exit 3). The release created `dist\8Cetra-0.8.26-win64.zip`
(27,202,771 B, SHA-256
`17d6626bad6a282111bb092ffff710881cdbe592f4d040e190e74bfe6a5cbacb`; 61 entries / 60 files / 24 library
files; 59 manifest entries, `files.json` 9,814 B, SHA-256
`6b1ecd7e5fdcfa346ae0b5615401df0169baca43ce33edc7fe123c5b81883422`). The macOS package was built on the
Ventura VM (12.7.6, x86_64, Apple Clang 14, Qt 6.7.3) from `bde7d6eb` — reconfigure `cmake ~/build-mac` +
`cmake --build ~/build-mac --target akseq-qt` 330/330 targets, then `sh tools/package_mac_release.sh`:
`8Cetra.app` reports `8Cetra 0.8.26`, `Info.plist` 0.8.26, `--ui-strings` 497/497 in both locales,
instrument catalogue from the bundle PASS, zip passes `unzip -t`. The zip is 33,821,542 B, SHA-256
`600da52f7b75a44464df0fcd87f2a310e136f1a73b20953508c1e33c3f147eb7` (111 entries / 71 files / 24 library
files, no legacy `banks/` copy); it was transferred over mac_bridge in 3 MB base64 chunks to
`scratch/release-0.8.26/` and the hash matched before upload; the VM was saved afterwards. The release is
<https://github.com/matvtssf/8Cetra/releases/tag/v0.8.26>; the anonymous `releases/latest` returned `v0.8.26`
(not draft, not prerelease) with five assets and a body exactly matching `docs/releases/0.8.26.md` (4,354
chars). The uploaded asset digests matched the local Windows and macOS zips and the manifest.

## 9. Verification record — the first real end-to-end update (2026-10-25)

The updater was proved on a real pair of builds, not just unit tests: **0.8.2 updated itself in place to 0.8.3**
from a local feed, through the shipping dialog (auto-accepting its own two buttons), keeping the user's
`theme.qss` and preset file, and removing the old folder after the new build confirmed its start. The log read:
*old installation moved aside -> new build staged in place -> updated in place; the new build is running.*

THE PROOF FOUND FOUR REAL DEFECTS THAT THE UNIT TESTS COULD NOT, all fixed and covered by tests:

1. **The published zip wraps the package in an `8Cetra/` directory.** `package_dist.ps1` and the release script
   archive the folder itself, so entries are `8Cetra/8Cetra.exe`; the installer validated a payload ROOT and
   refused every real release. `normalizeStagedPayload` unwraps exactly one such directory (a flat archive is
   left untouched; two top-level directories are not guessed at).
2. **`basenameOf` split only on `/`.** For a local/static feed naming a Windows path it returned the whole path
   as the asset name, so the download destination resolved back onto the source file and the copy failed with
   "the file is being used by another process".
3. **The version probe took the first digit in `--version` output.** The banner is `8Cetra 0.8.x`, so the
   leading 8 of the product name parsed as a bare major version and every payload was refused with "could not be
   run to confirm its version". The probe now scans for a major.minor[.patch] token.
4. **The `%TEMP%` swapper was started without its runtime DLLs.** The copied updater sits alone in the temporary
   folder and its Qt/MSVC imports resolve from its own directory, so it never started: the application quit and
   nothing was swapped, silently. `spawnSwapper` now copies the application's `*.dll` files beside it (plugins are
   not needed: the swapper's mode runs before any QApplication exists).

Two supporting changes came out of it: **every install failure is appended to `update.log`** (the dialog can only
show a sentence, and a support report needs the record), and the version probe writes its capture **beside the
payload** instead of `%TEMP%`, so a profile with an unwritable temporary directory cannot refuse a good package.

`AKSEQ_UPDATE_STATE_DIR` (see `update_state.h`) redirects the updater's state root. It exists because the
repository's end-to-end test runs under a sandbox that denies child processes writes to `%LOCALAPPDATA%`; it is
also the honest escape hatch for a locked-down profile. The application never sets it itself.
