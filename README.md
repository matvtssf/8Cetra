**English** | [日本語](README.ja.md)

# Akao Sequencer

A music editor for Final Fantasy VII's original PlayStation soundtrack.

It opens your own PSF/MiniPSF files and their `.psflib` sample library, decodes the AKAO
sequence into an editable score, shows that score as a two-pane piano-roll sequencer, plays it
back through an emulated PlayStation SPU using the original sample bank, and exports the edited
result as a valid PSF — or as a WAV.

The defining constraint is **fidelity**: editing happens on a model that re-encodes to the
original bytes exactly, so an untouched song round-trips byte-for-byte.

## What works

This is a working desktop application, not a prototype. Verified against all 90 FF7 songs
(96,411 notes, 245,107 events, 0 unmodelled):

| | |
|---|---|
| **Read** | PSF1 container, `_lib` chain, overlay flattening, AKAO VERSION_1_0 decode, byte-exact round-trip |
| **Play** | Emulated SPU with the real sample bank, per-song tempo map, counted loops, the file's own `length` and `fade` |
| **Edit** | Drag a note to change pitch; drag its edge to change duration; transpose a track or the song; insert and delete notes; change the meter; set the tempo; unlimited undo/redo |
| **Export** | PSF, byte-diffable against the original; WAV, through the same path that playback uses |
| **Interface** | Two-pane arrangement and notation view, transport ribbon, seek ruler, scrollbars, folder picker |
| **Language** | English and Japanese, complete — switch with F2 |
| **Settings** | Window geometry, language, code page and last song persist to `%APPDATA%\AkaoSequencer\settings.txt` |

## What does not work yet

Stated plainly, because a README that oversells is worse than none:

- **Vibrato and reverb are not emulated.** 88 of the 90 songs use vibrato (`0xB4`, 1,463 events)
  and there are 1,911 events across the three reverb opcodes (`0xC2`, `0xC3`, `0xEA`), and neither
  affects the audio. This is the largest fidelity gap. Characterising them properly needs the
  original driver's behaviour, which is a reverse-engineering problem — see
  `docs/08-playback-fidelity.md`.
- **Japanese text input (IME) is not wired up.** The Japanese interface renders correctly; you
  cannot type Japanese into the tempo field.
- **FF8 and FF9 AKAO are out of scope.** SNES (FF4 SPC/ROM) and NES (FF1, FF2, FF3 ROM) imports are now supported. Custom sample banks remain out of scope.

## You must supply your own fixtures

This repository contains **no** music, sample, or PSF data. FF7's music and its sample bank are
Square Enix property, and much of the original sample material is itself sourced from commercial
sample libraries. We do not redistribute it in any form — not even as test fixtures. The
repository ships a hash manifest instead.

Put the FF7 PSF set and its `.psflib` in `FF7PSF/` (git-ignored):

```
FF7PSF/
  Final Fantasy 7.psflib
  101 The Prelude.minipsf
  102a Opening ~ Bombing Mission.minipsf
  ...
```

The directory name matters for the tests: they look in `FF7PSF/`, and a test that cannot find its
fixtures **skips loudly** rather than passing. The app starts in `FF7PSF/` too, then remembers
whichever folder you last opened. If your files live elsewhere, launch the app and use
**Folder...** in the sidebar, or pass the folder on the command line.

Tests that need fixtures **skip loudly** when they are absent, and a skipped test is never
reported as a pass.

## Building

Requires a C++20 compiler and CMake 3.20+. zlib is used from the system if present; otherwise a
pinned zlib is fetched at configure time.

The desktop application is the **Qt 6 shell** in `ui/`. It needs a Qt 6 kit; point CMake at it:

```sh
cmake -S . -B build -DCMAKE_PREFIX_PATH=/path/to/Qt/6.12.0/gcc_64
cmake --build build
```

`ui/CMakeLists.txt` skips itself when no Qt 6 kit is found rather than failing the configure, so a
machine that only wants to build the core and run the gates still can. The audio backend in
`app/audio/` is separate from both and is built whenever it is present.

The application is `build/ui/akseq-qt.exe` on Windows and `build/ui/akseq-qt` elsewhere. Start it with
no arguments — it opens the folder you last used, or `FF7PSF/` the first time — or pass a song file, or
a folder with `--folder`:

```sh
build/ui/akseq-qt.exe "D:/games/ff7-psf/101 The Prelude.minipsf"
build/ui/akseq-qt.exe --folder "D:/games/ff7-psf"
```

On Windows, `run-cetra.cmd` does the configure, the incremental build and the launch in one step, and
refuses to launch anything if the build fails. Prefer it to invoking a `build*/` binary by hand: this
workspace has accumulated several build directories, and a stale executable has already been mistaken
for a broken fix once.

On Windows, configure from a Visual Studio developer shell so `cl.exe` is on `PATH`. If CMake is
not on your `PATH` either, it ships with Visual Studio — under
`Common7/IDE/CommonExtensions/Microsoft/CMake/CMake/bin/cmake.exe` — and `vcvars64.bat` works
without a developer shell:

```bat
call "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat"
cmake -S . -B build -G Ninja -DCMAKE_PREFIX_PATH=C:/Qt/6.12.0/msvc2022_64
cmake --build build
```

### The retired Win32 shell

`app/` holds the original raw Win32/GDI shell — a single ~10,000-line `app/main.cpp`. **It is no longer
built by default**; the Qt shell replaced it. It is kept so the port stays auditable, and it can still
be built on request:

```sh
cmake -S . -B build -DAKSEQ_BUILD_WIN32_SHELL=ON
```

### Running the tests

```sh
cmake --build build --target test
```

That form needs only `cmake` on your `PATH`. If `ctest` is available, `ctest --test-dir build
--output-on-failure` is the same thing with per-test output; note that CMake installs `ctest`
*beside* `cmake`, so if you are invoking CMake by full path, `ctest` is in that same directory
and is probably not on your `PATH`.

`tools/verify_both.ps1` builds and tests **both** Release and Debug into separate directories.
Both configurations are required to pass: a check that only holds in one of them is not a check.

There is also a smoke test for the application itself, because none of the gates execute it — they
cover the core, and every bug that lives in `app/` is invisible to them:

```sh
pwsh -File tools/smoke_app.ps1
```

It drives the **Debug** build through every path a user has — editing, transposing, mute and solo,
the mixer, both zoom controls, the language and code-page keys, song switches, scrolling — and fails
if the application dies or reports an assertion. It uses Debug deliberately: that is the build with
iterator checking, and a Release run of the same sequence proves nothing. It found a real
out-of-bounds read (`events[-1]` after deleting a note and then transposing) that Release had been
hiding.

## Using it

Everything is clickable. The transport ribbon at the top of the right pane has buttons for
play/stop, undo, redo, **Export WAV** and **Export PSF**. In the sidebar, **Folder...** picks a
different song directory.

**Some controls are the readouts themselves, which is not obvious. Press `F1` in the app** for the
same list below, over the piano roll:

| Click | To |
|---|---|
| the **BPM** number | type a tempo, then Enter (Escape cancels) |
| the **meter** (`4/4`) | cycle through the supported meters |
| the **ruler** above the piano roll | seek there; drag to scrub |
| a **track row** in the arrangement | select that track for the notation pane |

### Keyboard

| Key | Action |
|---|---|
| `Space` | play / stop |
| `Insert` | insert a note before the selection, taking its time from the note before it |
| `Delete` | remove the selected note, giving its time back to the note before it |
| `[` / `]` | transpose the selection down / up a semitone; with `Shift`, the whole song |
| `Ctrl+Z` | undo (`Ctrl+Shift+Z` and `Ctrl+Y` redo) |
| `Ctrl+S` | export the edited song as a PSF |
| `N` | cycle the playhead snap: off → beat → measure |
| `L` | toggle looping for this song |
| `M` | mute / unmute the selected track |
| `S` | solo the selected track (or clear the solo); `Ctrl+S` still exports |
| `F1` | show the controls overlay (`F1` or `Escape` closes it) |
| `F2` | switch language: English ↔ Japanese |
| `F3` | cycle the tag code page: system → Shift-JIS → UTF-8 |
| `Ctrl` `+` / `-` | zoom the notation pane; `Ctrl+Shift` zooms the arrangement |
| `Ctrl` `0` | fit the notation to the pane |
| arrows, `PgUp`/`PgDn` | scroll |
| `Home` | return to the start of the song |

## Command-line tools

```sh
# Inspect one file: header, PS-X EXE fields, tags, `_lib` chain, flattened layout
build/tools/psfinfo.exe "FF7PSF/101 The Prelude.minipsf"

# Verify the container over every MiniPSF in a directory
build/tools/psfinfo.exe --verify FF7PSF

# Decode diagnostics, tempo maps, coverage, rendering, and the edit operations
build/tools/psfinfo.exe --coverage FF7PSF
build/tools/psfinfo.exe --tempo "FF7PSF/101 The Prelude.minipsf"
build/tools/psfinfo.exe --render "FF7PSF/101 The Prelude.minipsf" 0
```

`psfinfo --help` lists every mode. The tool and the application share the same core, so a fix
in one is a fix in both.

## Layout

```
core/       the engine: no UI, no toolkit types
  include/akseq/psf/     PSF1 container (read/write)
  include/akseq/codec/   AKAO decode and re-encode
  include/akseq/play/    the Player, the SPU, the sample bank
  include/akseq/edit/    the edit operations and the undo stack
  include/akseq/view/    piano-roll and song layout geometry
  include/akseq/loc/     localization
ui/         the 8Cetra desktop application (Qt 6 shell)
app/        the retired Win32 shell and audio subsystem
tools/      command-line front ends
tests/      the gates
locales/    en.txt and ja.txt, the source of truth for every user-visible string
docs/       the design dossier — read docs/README.md first
```

## Documentation

Start at [docs/README.md](docs/README.md). Its decision log records every binding design
decision, and its verification log distinguishes claims checked against primary sources from
claims merely recalled.

Two documents are worth reading before changing anything: `docs/03-architecture.md` explains why
this is a re-synthesiser rather than an emulator, and `docs/04-verification-and-testing.md` explains
the rule that a skipped test is never a pass.

## Licence

Not yet chosen — see `OQ-3` in [docs/06-risks-legal-and-open-questions.md](docs/06-risks-legal-and-open-questions.md).
All candidate dependencies are permissively licensed (zlib, MIT, ISC). A `LICENSE` file will be
added before the first public release.

## Acknowledgements

The PSF format was documented by Neill Corlett. AKAO decoding knowledge comes from
[VGMTrans](https://github.com/vgmtrans/vgmtrans) (zlib). The `_lib` chain algorithm follows the
PSF specification; [psflib](https://github.com/kode54/psflib) (MIT) is a useful independent
reference for it. See `docs/02-formats-psf-akao.md` §2.7 for the full list and licence status.
