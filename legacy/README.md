# legacy/ — retired code kept for reference, not built by default

This directory holds code that the product no longer builds, kept because it is the reference for
behaviour the current tree claims to reproduce.

## win32-shell/ — the retired Win32/GDI desktop shell (audit UI-26)

`main.cpp` was the whole application before the Qt 6 migration. It is opt-in only:

```
cmake -S . -B build-legacy-shell -G Ninja -DAKSEQ_BUILD_WIN32_SHELL=ON
cmake --build build-legacy-shell --target akseq
```

Nothing in the shipped product builds it, links it, or includes it. It was moved here from `app/` so the
product directories contain only what the application actually uses:

- `core/` — the portable engine and formats;
- `app/audio/` — the WASAPI backend the Qt shell links (`akseq_audio` is added by the top-level
  `CMakeLists.txt`, deliberately NOT by a shell's CMakeLists);
- `ui/` — the Qt 6 shell, which is the application.

Why keep it at all: it is the only way to answer "did the Qt port change what the old shell did?" for the
phases recorded in `docs/archive/17-qt-migration-plan.md`, and deleting it would destroy that evidence. See
`docs/audits/03-ui-app-bugs.md` (UI-26) for the audit finding that prompted the move.

Do not add new code here, and do not make the build depend on anything in this directory.
