**English** | [日本語](README.ja.md)

# 8Cetra

A sequencer and sound-driver tool for game music across the console families this tree supports:
NES/2A03, Super Famicom AKAO and N-SPC, Nintendo 64 Audioseq, Mega Drive / Sega CD / 32X,
GameCube/Wii JAudio (GameCube discs today), PlayStation AKAO/PSF (FF7–FF9) and PS2/SPU2,
NDS/Nitro 2SF, and Impulse Tracker modules. The
**8 is an octave mark**, not a version. FF7 was the first format, not the definition: AKAO is one
family it reads, and **playback follows the selected output driver** — the PlayStation SPU is one
engine among several.

It opens your own files — a PSF/MiniPSF set and its `.psflib` sample library, an SNES ROM or
`.spc` snapshot, an NES ROM, an N64 ROM or a `.miniusf`/USF set, a Mega Drive/32X ROM (`.md`/`.32x`),
a Sonic CD `.iso` or a `.vgm`/`.vgz`, a GameCube/Wii extracted tree,
`.gcset` or ISO/GCM/RVZ disc image, an NDS 2SF, or an IT module — decodes the music into one
canonical editable song model, shows that score as a two-pane piano-roll sequencer, plays it back
through the selected output driver's own engine using the original samples, and exports the
edited result through that driver's writer, or as a WAV.

The defining constraint is **fidelity**: editing happens on a model that re-encodes to the
original bytes exactly, so an untouched song round-trips byte-for-byte.

## Download

**8Cetra 0.8.26** (released 2026-12-31). Download from the release page and verify with the sibling `.sha256`:

- **Windows:** `8Cetra-0.8.26-win64.zip` (or the portable folder in `dist/8Cetra`) — unzip and run `8Cetra.exe`. Portable, unsigned (Windows shows one SmartScreen warning on first run).
- **macOS (x86_64):** `8Cetra-0.8.26-macos-x86_64.zip` — unzip and open `8Cetra.app` (unsigned bundle: right-click ▸ Open on first run).

Release notes: [docs/releases/0.8.26.md](docs/releases/0.8.26.md); self-update (Windows): Help ▸ Check for Updates (docs/146). The macOS bundle has no in-app installer, so macOS updates are manual downloads.

## Help wanted: bug hunting

8Cetra reads a lot of formats and has a lot of surface area, and one person cannot test all of it. **We need
help going through the features of every tab and every input driver to find bugs**: open your own files,
click through the Song List, Instruments, Info, Tracker, MML and Samples tabs, try the editing, convert and
export paths, and compare playback against the original game or rip. Wrong notes, wrong instruments, wrong
pitch or volume, crashes, hangs, files that will not open, and anything that looks off are all useful.

**Report a bug:** use **Help ▸ Report a Bug** (it copies your build details to the clipboard and opens the
[bug report form](https://github.com/matvtssf/8Cetra/issues/new?template=bug_report.yml)), or open the form
directly. Include the version from Help ▸ About 8Cetra, the format driver (FF7 PSF, SNES, NES, N64,
GameCube/Wii, NDS, IT, ...), the tab, what you did, and what you expected. A file name or a short description
of the song is enough to start. **Do not attach ROMs, PSF/MiniPSF sets, `.psflib` libraries, or other game
data** - if a file is essential we can arrange a private channel.

**Request a feature:** **Help ▸ Request a Feature**, or the
[feature request form](https://github.com/matvtssf/8Cetra/issues/new?template=feature_request.yml).

## Screenshots

| Background (No Song) | Sequencer & Piano Roll | Instruments & Envelope | Song Info (Wii -> FF7 Convert) |
|---|---|---|---|
| ![8Cetra Background](docs/images/8cetra-background.png) | ![8Cetra Sequencer](docs/images/8cetra-sequencer.png) | ![8Cetra Instruments](docs/images/8cetra-instruments.png) | ![8Cetra Song Info](docs/images/8cetra-song-info.png) |

## What works

This is a working desktop application, not a prototype. It reads every format below and is verified by the
gate suite this tree ships (see `docs/STATE.md`): all 90 FF7 songs plus every SNES, NES, N64, Mega Drive/32X/Sega CD,
GameCube/Wii, PS1, PS2, NDS and tracker format listed. Each family's own reference document is indexed in
[docs/README.md](docs/README.md).

| | |
|---|---|
| **Read** | PSF1 container, `_lib` chain, overlay flattening, AKAO decode (PSX VERSION_1_0/2/3_1/3_2, SNES V1/V3/V4, NES FF1–FF3), PlayStation disc images (ISO9660 `.iso`/`.bin`/`.cue`/`.img`: FF7 AKAO and TOSE SNTp discs open, and AKAO V1_0/V3.x, Sony SEQ+VAB and SNTp streams are detected on any disc), N64 Audioseq/MML (`.n64` ROM, `.miniusf`/USF set), Mega Drive / 32X ROMs (`.md`/`.32x`: the game's own SMPS, MUCOM, Mucom-MD or Ancient 68k/Z80 driver — Sonic 1/2/3 & Knuckles, Chaotix and Streets of Rage 1–3 — music + SFX catalogue, true DAC samples), Sonic CD `.iso` (SNCBNK banks, original SMPS-PCM driver and PCM SFX), explicit VGM/VGZ imports, GameCube/Wii JAudio (GameCube discs: `.gcset`, extracted tree, ISO/GCM/RVZ), PSF2/SPU2 (FFX), 2SF/SDAT (NDS), SMD/WDS (Xenogears, Final Fantasy Tactics), MIDI, Impulse Tracker, RSN/RAR/ZIP SPC archives, byte-exact round-trip |
| **Import** | FF4–FF6 from an SNES ROM or `.spc`, FF1–FF3 from an NES ROM, FF8/FF9 from their PSF sets, N64 from a ROM or a USF set, GameCube/Wii from an extracted tree, a `.gcset` or a disc image, plus the formats under **Read** |
| **Play** | The selected output driver's own engine — PS1 SPU, SNES S-DSP, NES 2A03, N64 RSP, GameCube DSP, PS2 SPU2, Mega Drive YM2612/PSG, Sega CD RF5C164, 32X PWM, or the NDS/IT software mixer — with the real sample bank, per-song tempo map, counted loops, vibrato, tremolo, per-track echo and the sequence's own reverb preset, the file's own `length` and `fade` |
| **Edit** | Drag a note to change pitch; drag its edge to change duration; transpose a track or the song; insert and delete notes; change the meter; set the tempo; unlimited undo/redo |
| **Export** | PSF, byte-diffable against the original; SPC (FF4/5/6, RD, N-SPC, CT), PSF2 (FFX), N64 sequence file, VGM (Genesis/32X: YM2612 FM/DAC, PSG, RF5C164 and PWM), IT module, WAV (>24-channel export supported) — each written by the selected target's own writer, through the path playback uses (a GameCube set has no writer yet and refuses by name) |
| **Interface** | Two-pane arrangement and notation view, pop-out Piano Roll and Effect Rack window with synced playhead, transport ribbon, seek ruler, scrollbars, side-rail tabs (hidden until a song loads), Song List modal & sidebar pane with preview-on-highlight, and Preferences (audio device/backend, MCP server, VST) |
| **Language** | English and Japanese, complete — switch with F2 |
| **Settings** | Window geometry, language, code page, audio device and last song persist to `%APPDATA%\8Cetra\settings.txt` (Windows) or `~/Library/Application Support/8Cetra/settings.txt` (macOS) |

## What does not work yet

Stated plainly, because a README that oversells is worse than none:

- **GameCube/Wii JAudio export writer is not implemented yet.** GameCube/Wii songs can be opened,
  played, edited, and converted to other targets or WAV; writing back to a `.gcset`/JAudio image
  refuses by name.
- **Japanese text input (IME) is not wired up.** The Japanese interface renders correctly; you
  cannot type Japanese into text fields.

## You must supply your own fixtures

This repository contains **no** music, sample or game data — no PSF set, ROM, `.spc`, `.gcset`,
2SF or module. FF7's music and its sample bank are Square Enix property, and much of the original
sample material is itself sourced from commercial sample libraries. We do not redistribute it in any
form — not even as test fixtures. The repository ships a hash manifest instead.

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

Other games' files are opened the same way, from the **Folder...** picker or the command line:
SNES ROMs (`.smc`) and `.spc` snapshots, NES ROMs, the FF8/FF9 PSF sets, N64 ROMs and
`.miniusf`/USF sets, a GameCube/Wii extracted tree, a `.gcset` or ISO/GCM/RVZ image, PlayStation
disc images, NDS 2SF sets, and IT modules. None of that data is distributed here either.

A PlayStation disc the build cannot open is not a dead end: `8Cetra --disc-streams <image>` scans
the whole image (the ISO9660 files and the data outside them) and prints every music and sound
stream it carries — AKAO V1_0/V3.x, Sony SEQ+VAB, TOSE SNTp — with its family, offset and whether
a decode path with an instrument bank exists.

Tests that need fixtures **skip loudly** when they are absent, and a skipped test is never
reported as a pass.

## Instrument definitions (included)

The per-game instrument definitions — program and sample names, General MIDI numbers, drum flags and
the sample libraries the application uses to name what a song plays — live in one tracked `library/banks/`
directory (`ff7.instruments.json`, `ff4.names.json`, …). They are this project's own data and are the one
kind of per-game data that ships with the application: `tools/package_dist.ps1` copies them into the
package's `library/banks/`. The file name is the game id the app detects from the file's **content**,
never from the file's own name, so a renamed or differently downloaded ROM/SPC/PSF still picks the right
catalogue; a game with no catalogue is left unnamed rather than borrowing another game's list. See
[docs/117-instrument-catalog.md](docs/117-instrument-catalog.md) for the layout, the search order
(beside the executable, then the working directory, then the pre-migration locations) and the open item
(there is no bank fingerprint yet, so a game sharing a driver with a known one could be shown that game's
catalogue).

## Building

Requires a C++20 compiler and CMake 3.20+. zlib is used from the system if present; otherwise a
pinned zlib is fetched at configure time.

The desktop application is the **Qt 6 shell** in `ui/`. It needs a Qt 6 kit. Build it in the canonical tree
(`build-ui`) from PowerShell; on this machine `tools/devshell.ps1` puts `cl`, `cmake` and `ninja` on PATH
(never use `vcvars*.bat` or a `.cmd` launcher — AGENTS.md §7):

```powershell
. .\tools\devshell.ps1
cmake -S . -B build-ui -G Ninja -DCMAKE_BUILD_TYPE=Release `
      -DCMAKE_PREFIX_PATH=C:/Qt/6.12.0/win64_msvc2022_64
cmake --build build-ui --parallel
```

`ui/CMakeLists.txt` skips itself when no Qt 6 kit is found rather than failing the configure, so a
machine that only wants to build the core and run the gates still can. The audio backend in
`app/audio/` is separate from both and is built whenever it is present.

The application is `build-ui/ui/akseq-qt.exe` on Windows (Qt is deployed beside it by the build); the released
copy is `dist/8Cetra/8Cetra.exe`. Start it with no arguments — it opens the folder you last used, or `FF7PSF/`
the first time — or pass a song file, or a folder with `--folder`:

```powershell
build-ui/ui/akseq-qt.exe "D:/games/ff7-psf/101 The Prelude.minipsf"
build-ui/ui/akseq-qt.exe --folder "D:/games/ff7-psf"
```

On Windows use PowerShell, never `run-cetra.cmd` or `vcvars64.bat` (AGENTS.md §7):
`. .\tools\devshell.ps1` puts the toolchain on PATH, and `cmake --build build-ui --parallel` is the one-tree
build. The release packages from that tree with `tools/package_dist.ps1 -BuildDir build-ui`.

On **macOS** (x86_64, Apple Clang 14+ and Qt 6):

```sh
cmake -S . -B build-mac -G Ninja -DCMAKE_BUILD_TYPE=Release \
      -DCMAKE_PREFIX_PATH=/path/to/Qt/6.x/macos
cmake --build build-mac --target akseq-qt
```

`macdeployqt` bundles Qt into `build-mac/ui/8Cetra.app` using the CoreAudio backend.

### The retired Win32 shell

`legacy/win32-shell/main.cpp` holds the original raw Win32/GDI shell — a single large file, moved out of
`app/` by audit UI-26; `app/` now holds only the WASAPI audio backend. **It is no longer built by
default**; the Qt shell replaced it. It is kept so the port stays auditable, and it can still be built on
request:

```sh
cmake -S . -B build -DAKSEQ_BUILD_WIN32_SHELL=ON
```

### Running the tests

```powershell
ctest --test-dir build-ui --output-on-failure
```

That needs the toolchain from `tools/devshell.ps1` on `PATH`. If `ctest` is available, `ctest --test-dir
build-ui --output-on-failure` is the same thing with per-test output; note that CMake installs `ctest`
*beside* `cmake`, so if you are invoking CMake by full path, `ctest` is in that same directory
and is probably not on your `PATH`.

`tools/verify_both.ps1` builds and tests **both** Release and Debug into separate directories.
Both configurations are required to pass: a check that only holds in one of them is not a check.

There is also a smoke test for the application itself, because none of the gates execute it — they
cover the core, and every bug that lives in `ui/` is invisible to them:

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

**Export PSF keeps its PS1-era label but is not PSF-only:** it runs the selected output driver's
own writer, so the file it produces is that driver's form — a MiniPSF for the PS1 families, an
`.spc` for the SNES writers, PSF2 for the PS2 one, an N64 sequence file, an IT module — and a
target with no writer yet refuses by name instead of writing a PSF anyway.

The output driver is a per-song target: **Song Info ▸ Current Driver System ▸ Change** picks it
(the New Song dialog and the MIDI/mapping targets use the same list), and every picker is grouped
NES → SFC/SNES → PSX → PS2 → NDS → PC in release order, never PlayStation-first (docs/164).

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
| `Ctrl+S` | export the edited song (the **Export PSF** path — the selected driver's own form) |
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

`psfinfo --help` lists every mode. It is named for the PSF container it started as; it also carries
the N64 and NDS import/render seams (`--n64-*`, `--nds-*`). The tool and the application share the
same core, so a fix in one is a fix in both.

## Layout

```
core/       the engine: no UI, no toolkit types
  include/akseq/psf/     PSF1 container (read/write)
  include/akseq/codec/   per-family decoders and encoders (AKAO, PSX, SMD, N-SPC, S-DSP, 2A03,
                         N64, GC JAudio, SPU2, NDS, Impulse Tracker)
  include/akseq/play/    the Player and the per-driver playback engines (SPU, S-DSP, 2A03, RSP,
                         GC DSP, SPU2) with their sample banks
  include/akseq/edit/    the edit operations and the undo stack
  include/akseq/view/    piano-roll and song layout geometry
  include/akseq/loc/     localization
ui/         the 8Cetra desktop application (Qt 6 shell)
app/audio/  the WASAPI/ASIO (Windows) and CoreAudio (macOS) audio backends
legacy/     the retired Win32 shell (not built by default)
tools/      command-line front ends
tests/      the gates
locales/    en.txt and ja.txt, the source of truth for every user-visible string
docs/       the design dossier — read docs/README.md first
```

## Documentation

Start at [docs/README.md](docs/README.md) — the index that lists every document once, grouped by
format family with a status stamp, and distinguishes checked claims from recalled ones. The
decision log and verification log it used to hold moved to `docs/archive/`
([archive/README-pre-taxonomy-2026-11-07.md](docs/archive/README-pre-taxonomy-2026-11-07.md)).

Two documents are worth reading before changing anything: `docs/03-architecture.md` explains why
this is a re-synthesiser rather than an emulator, and `docs/04-verification-and-testing.md` explains
the rule that a skipped test is never a pass.

What each driver can actually do — which output writers exist, which are read-only/playback-only, the
playback engines and voice pools, multisample support, and where the effects-destination table gets each
of its facts — is audited in
[docs/247-effects-destination-capability-audit.md](docs/247-effects-destination-capability-audit.md).

## Licence

8Cetra is released under the [MIT Licence](LICENSE).

The application links **Qt 6**, which The Qt Company licenses under the GNU LGPL v3 (among other
options). It is used here as an unmodified, dynamically linked library — the Qt DLLs ship beside
the executable, so they can be replaced with a compatible build — and Qt's source is available
from <https://download.qt.io/>. **zlib** (Jean-loup Gailly and Mark Adler) handles PSF
compression under its own permissive licence. **Zstandard (zstd)** by Meta Platforms and contributors
decompresses RVZ disc images under its BSD 3-Clause licence; the licence text is tracked at
`third_party/zstd/LICENSE` and ships in the package's `third-party/` folder. Third-party notices ship
with the package in its `third-party/` folder.

## Acknowledgements

**Formats and hardware.** The PSF format was created and documented by
[Neill Corlett](https://github.com/neillcorlett). The PlayStation hardware reference is
[psx-spx](https://problemkaputt.de/psx-spx.htm) by nocash; the NES hardware reference is the
[NESdev wiki](https://www.nesdev.org/wiki/APU). **Mega Drive / Sega CD / 32X** knowledge comes from the
[Sonic Retro disassemblies](https://github.com/sonicretro) (s1disasm, s2disasm, skdisasm, scddisasm,
smps-rips), mstan's Sonic recompilation projects
([SonicTheHedgehogRecomp](https://github.com/mstan/SonicTheHedgehogRecomp),
[SonicTheHedgehog2Recomp](https://github.com/mstan/SonicTheHedgehog2Recomp),
[sonic3andknucklesrecomp](https://github.com/mstan/sonic3andknucklesrecomp),
[SonicCDRecomp](https://github.com/mstan/SonicCDRecomp),
[segagenesisrecomp](https://github.com/mstan/segagenesisrecomp)),
[ChaotixRecompiled](https://github.com/YuutaTsubasa/ChaotixRecompiled) by YuutaTsubasa, SMPSPlay by
ValleyBell, and [VGMPlay](https://github.com/vgmrips/vgmplay). VGM/VGZ captures from vgmrips.net are
used only as test oracles for note and register timing; game playback reads the ROM/ISO's own driver,
sequence and sample tables.

**AKAO.** Decoding knowledge comes from [VGMTrans](https://github.com/vgmtrans/vgmtrans) (zlib),
the primary machine-readable reference, and from the Qhimm community's FF7 sound documentation.
The `_lib` chain algorithm follows the PSF specification;
[psflib](https://github.com/kode54/psflib) (MIT) by Christopher Snowhill is a useful independent
reference for it. See `docs/02-formats-psf-akao.md` §2.7 for the full list and licence status.

**Code derived from other people's work.** These are not just read — they are still in the source
as ports and transcriptions, so they are listed apart from the reading list above:

- the SPU **reverb DSP** is a port of Neill Corlett's PeOPS reverb, and its eight downsampling
  coefficients are his. The player's licence has not been identified, so treat this as the one
  obligation here that is **unresolved** rather than satisfied;
- [lv2-psx-reverb](https://github.com/ipatix/lv2-psx-reverb) by Michael Panzlaff (ISC) is the
  reference for the reverb delay arithmetic;
- the **noise generator's** LFSR and waveform table are the ones pcsx-r derived and DuckStation ships;
- VGMTrans' AKAO sources are transcribed into `tools/vgmref/` under zlib;
- the **NES decoders** carry verbatim copies of the game drivers' own lookup tables, from
  [Disch's FF1 disassembly](https://github.com/Entroper/FF1Disassembly) and
  [Quantam's FF2/FF3 specifications](https://github.com/TheRealQuantam/RetroDocs);
- the **Mega Drive / Sega CD 68000 and Z80 interpreters** are MIT-licensed code from
  [ChaotixRecompiled](https://github.com/YuutaTsubasa/ChaotixRecompiled) (Copyright (c) 2026
  YuutaTsubasa), used to execute the games' original sound drivers; the licence texts ship beside
  those sources and in the package's `third-party/` notices.

The About modal's Acknowledgements section states the same thing; if the two ever disagree, the
file headers in `core/` are authoritative and both are wrong.

**AI contributors.** Parts of the project were built with AI coding agents. They are credited by name,
with the commit identity each one uses, in [CONTRIBUTORS.md](CONTRIBUTORS.md).

**Verification.** Playback was measured against BRR890's
[PSF SPU Player](https://github.com/brr890/PSF-SPU-Player) (GPL-2.0-or-later), who also donated
the AKAO MML compiler that settled our MML dialect. SNES and NES behaviour was measured with the
[Mesen 2](https://github.com/SourMesen/Mesen2) emulator (GPLv3), and the PSX chip behaviour was
cross-checked against DuckStation and vgmstream. NES research builds on
[Disch's FF1 disassembly](https://github.com/Entroper/FF1Disassembly), GilGalad75's driver
rebuild, and [Quantam's FF2/FF3 specifications](https://github.com/TheRealQuantam/RetroDocs).
Mega Drive, Sega CD and 32X timing was measured against the VGM/VGZ captures as oracles and against
VGMPlay's decoding.

**Dependencies.** [Qt 6](https://www.qt.io/) (LGPLv3) and [zlib](https://zlib.net/). UI
smoothness techniques were studied from [SoundCraft](https://github.com/storytold/soundcraft)
(MIT/Apache-2.0).

8Cetra is a fan-made tool, not affiliated with or endorsed by Square Enix. Final Fantasy is a
trademark of Square Enix Holdings Co., Ltd. No game music, samples or other copyrighted data are
included here — you supply your own files.
