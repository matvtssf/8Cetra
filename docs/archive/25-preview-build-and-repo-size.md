# 25 — The preview build, and how 34.7 MB of Qt DLLs got into the repository
> **HISTORICAL (verified 2026-10-25): the dist/ incident is closed - /dist/ is gitignored and untracked, and v0.8.0 is released. The "preview build, not a release" text and the outstanding history rewrite describe 2026-10-09; the 48 dist files at f8a3d0a remain in history because no rewrite was done.**


This records how the first runnable EXE was produced, and a repository-size problem found while doing
it. Both matter more than usual because the tree is being edited by more than one agent at once.

## 1. What was shipped, and how

`tools/package_dist.ps1` builds the current sources and produces a portable folder plus a zip:

    dist/8Cetra/                 the runnable folder (8Cetra.exe + Qt6*.dll + plugins + MSVC runtime)
    dist/8Cetra-<sha>-win64.zip  the same folder zipped, with a .sha256 beside it

It is a **preview build, not a release**. The project licence is still open (docs/06, OQ-3), so the
artifact is deliberately not labelled a release, and it is unsigned — SmartScreen warns once, which
`README-FIRST.txt` tells the tester about.

What it does that a bare `windeployqt` does not:

* ships the three MSVC runtime DLLs app-local (`msvcp140.dll`, `vcruntime140.dll`, `vcruntime140_1.dll`),
  so a machine without the VC++ 2015-2022 redistributable still starts the app;
* drops the two D3D12 shader-compiler DLLs windeployqt copies anyway (`dxcompiler.dll`, `dxil.dll`,
  15.8 MB together) after checking with `dumpbin /DEPENDENTS` that **nothing** shipped imports them;
* drops Qt's own `translations/*.qm` (5.7 MB): the application installs no `QTranslator` on any path, so
  nothing would ever load them;
* **runs the packaged copy before zipping it** — from a temporary directory outside the repository, with
  a PATH stripped of Qt and Visual Studio, asserting exit codes for a screenshot, `--selftest-edit` on a
  real song, `--selftest-ui`, and `--ui-strings` in both locales. A package is not "done" because the
  files are in it.

## 2. The repository-size problem: dist/ was committed

`package_dist.ps1` writes `dist/`, and `dist/` was neither ignored nor tracked when it was first
written. Another agent then ran a `git add -A`, and **commit `f8a3d0a` swept the entire packaged folder
into the repository**: 48 files, 34.7 MB, of which the bulk is `Qt6Core.dll` (10.0 MB),
`Qt6Gui.dll` (9.5 MB) and `Qt6Widgets.dll` (6.5 MB), plus the 14 MB zip's contents.

That is build output. It does not belong in git at any stage of the project, preview or not, and the
cost is permanent for as long as the history is kept: `.git` carries 35.9 MiB of loose objects as a
direct result.

**Fixed, in two commits:**

| Commit | What it did |
|---|---|
| `acbdd58` | added `/dist/` to `.gitignore`; untracked `dist/8Cetra/translations/*.qm` |
| `518f428` | untracked the remaining 16 DLLs |

It took two commits because the first `git rm -r --cached dist` did not stay staged for the DLLs —
another agent was writing the same index concurrently. **A shared repository with concurrent writers
makes a "stage, then commit" step non-atomic**, and the failure is silent: the first commit reported
success while 16 files it claimed to remove were still tracked. The lesson is not "use a pathspec"
(the pathspec form then refused to commit at all, because the paths it named no longer existed in the
working tree); it is **verify the result, not the command** — `git ls-files dist` after committing is
what caught it.

Files were never deleted from disk. Only the index changed.

## 3. What is still outstanding

The blobs are still in history. `git rm --cached` removes them from the current tree, not from the
objects reachable from `f8a3d0a`, and they stay in `.git` until they are unreferenced *and* pruned:

    # local only: drops the loose objects once nothing references them
    git gc --prune=now

That reclaims the space on this machine and in a fresh clone of the rewritten history, but on GitHub a
force-push is required for the remote to drop them, and for already-pushed blobs GitHub only releases
them through its own support request. **No history rewrite has been done**, because rewriting history
while another agent is committing would orphan its work.

Options, when the tree is quiet:

1. **Leave it.** 35.9 MiB is survivable for a private preview repository. Simplest, and reversible —
   the cleanup can be done later with the same tools.
2. **Rewrite and force-push** with `git filter-repo --path dist --invert-paths`, then ask GitHub to
   garbage-collect. This changes every commit hash from `f8a3d0a` onward, so it must happen when no
   other agent is working in the tree and anyone with a clone must re-clone.

## 4. The other thing concurrent writers change

A build is only meaningful if the sources did not move while it ran. `package_dist.ps1` rebuilds, so on
this shared tree a package can capture **another agent's half-finished edit** and hand the user an EXE
that matches no coherent state of the source.

Two habits, both cheap:

* the script records the commit and whether the tree is dirty in `README-FIRST.txt`, so a bug report
  identifies the exact source;
* when the tree is being written to, build from a **quiet moment** — or from a clean checkout of a
  specific commit — and say which was used. Do not present a live-tree preview as reproducible.
