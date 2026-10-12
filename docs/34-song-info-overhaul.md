# 34 — The Song Info tab: from a ported Win32 screen to a readout and a modal

**Status: landed and verified.** The Songs tab (the user's "Song info" tab) was the Win32 shell's one-screen
arrangement ported whole: Open/New buttons, a 220px file list, and a 27-element detail panel whose lower half
was prose. This round made it a readout, moved the list into a modal, and hid the tab with the rest.

## What the user asked for, and what each became

1. **"We do not need as much text in this screen as is shown."** The panel carried seven sentences of
   explanation the hardware itself does not say: the two export ceilings ("PSF output is limited to 24
   channels; SPC export will be limited to 8", "the SPU has 512 KiB of sample RAM; running out does not drop
   notes"), the channel-allocation rule, the fit/over sentence, the ARAM breakdown line, the priority-todo
   note and the clean/edited state line. All gone. What remains is four sections — SONG (title, file name),
   DRIVER (the registry drop-down and its AKAO version), HARDWARE (tracks, hardware channels, ARAM, the
   meter, the reverb preset), TIMING (length, tempo, loop). The over-budget state is still VISIBLE: it is
   the meter's own fill turning red, which is what the meter was always for.
2. **"Remove the File List / Open and New buttons (they're on the ribbon now)."** The buttons are gone from
   the panel (`SongPanel` lost `folderRequested`/`newSongRequested` and their shell-side connects), and the
   list is gone with them: `SongPanel::songList()` no longer exists, nor `populateSongList`,
   `refreshSongList`, `onSongActivated`, `populateRomSongList`.
3. **"When a minipsf or a rom is loaded, a modal should be opened instead with the file list … wider than
   tall … a second column on the right with basic information."** `ui/song_list_dialog.{h,cpp}` —
   `SongListDialog`, 880×520 (wider than tall), list on the left, info column on the right. Two modes:
   - **Folder**: the `.psf`/`.minipsf` files of the song folder, the loaded song the selected row. The info
     column parses the selection — the same three core calls `openSong` makes, minus the audio, debounced
     250 ms so arrowing a hundred-row folder does not read a multi-megabyte `_lib` per row — and shows
     title (the PSF's own `title` tag when it has one), file name, folder, driver, AKAO version, track
     count, the tags' length, tempo.
   - **Rom**: the songs `listSnesSongs` read, with game title (from `probeSnesRom`), driver, AKAO ("SNES
     AKAO V1" — the registry's PS1 version enum has no entry for the SNES variant, and printing "unknown"
     over an import this build demonstrably decodes would be a lie), tracks, hardware channels ("8 of 8"),
     ROM offset, length in bytes.
   The dialog opens when the load happens: Open → Folder → the picker; `openRom` → the picker over the
   ROM's songs; a `.minipsf` passed on the command line → the picker once the window has painted (200 ms,
   so it shows over the shell). Accept loads through the shipping paths (`openSong` / `openSnesSong`);
   double-click accepts. Every check flag (`--exit-after`, `--screenshot`, `--shot-dialog`, `--report`,
   the selftests, `--mml-*`, `--ui-strings`) sets `suppressModals_` **before** any load runs — learned the
   hard way: the first placement was after the `--rom` handling, and a headless ROM run blocked on a modal
   no one would ever click.
4. **"Hide the Song Info tab when a song isn't loaded just like the other tabs."** The old rule kept the
   Songs tab alive without a song *because it was where a song was chosen*; the modal owns that now, so the
   exception lost its reason. `updateLoadedState` hides all five rail buttons with no song, unchecks them,
   and the stack shows a new empty-state page (index 4): "no song is loaded" + "Use Open on the ribbon to
   load a song.", centred, both lines `locKey`-marked for the runtime language switch. The rail itself
   never hides.

## Defects the screenshots found on the way

Each was invisible in the code and obvious in a capture — the reason AGENTS.md insists on looking.

* **The page chosen before the load survived it.** Startup builds the window (no song: the body landed on
  the empty state) and THEN the song arrived, and nothing re-selected the page — a loaded song over a body
  still saying "no song is loaded". Fix: `updateLoadedState` (the one function every load path ends in,
  via `refreshFromModel`) re-runs `onRailChanged(railIndex_)` when the stack is still on the empty page
  with a song loaded.
* **The dialog cleared its facts after filling them.** `setFolderSongs` ran `setCurrentRow` (which fills
  the path facts and starts the parse debounce) and THEN `clearInfo()` — so the dialog opened with a
  selected row and an empty column, hint still showing. Both setters now clear before selecting.
* **The TIMING section had no heading** — the row sat bare under Reverb. The `addSection` call had been
  written in the comment and not the code; the screenshot is what caught it.
* **`AkaoVersion::Unknown` printed "AKAO unknown"** on the panel for an FF4 import. The panel now shows no
  version when the registry declares no PS1 version; the ROM picker names the variant properly.

## New catalog keys

`song.section.hardware`, `song.section.timing`, `song.nothing.hint`, `songlist.title`, `songlist.hint`,
`songlist.folder`, `songlist.game`, `songlist.akao`, `songlist.length`, `songlist.tempo`,
`songlist.offset`, `songlist.bytes` — added to both `locales/en.txt` and `locales/ja.txt`;
`locgen` and `loc_catalog` enforce the parity. `--ui-strings` still 45/45 in both locales. The removed
prose keys (`driver.limit.*`, `song.aram.fit`, `song.aram.over`, `driver.priority.todo`,
`driver.change.*`, `driver.dialog.*`, `song.bank`, `status.songlist`, `status.rom.offset.hint`) remain in
the catalog — unused, but deleting keys is a catalog edit with its own verification cost and no reader is
harmed by them.

## Verification, as measured

* `ninja -C build-ui` — clean, **zero warnings** in `ui/`;
* `ctest` — **47/47**;
* `tools/verify_checks.ps1` — `selftest-ui` (loaded, 55 lines), `selftest-transport`, `selftest-edit`,
  `mml-click`, `ui-strings en`, `ui-strings ja` all **exit 0, 0 FAIL**; `mml-spans` exits 1 with the same
  1143 overlaps docs/33 records — **pre-existing, unchanged**;
* `--selftest-ui` with NO song — exit 0, asserting the new policy by name:
  `no song: rail=1 tabs=0 emptyPage=1 PASS: no tab is offered, the rail is still there, the body says why`,
  and `songs tab: showsEmptyState=1 PASS` (the old check's claim, restated for the new shape);
* screenshots, before and after, in `shots/songinfo/`: the no-song body (empty page, rail with no tabs),
  the loaded tab (four sections), the folder picker (parsed facts), and the ROM picker over the FF4 Japan
  ROM (`--rom ... --shot-dialog songlist`), plus an FF4 import on the tab (`--rom ... --snes-song 10`);
* one build tree (`build-ui`), one `akseq-qt.exe`, no stray processes.

## Open, stated plainly

1. **The ff4 session's ARAM meter reads red (483 used / 64 total). — CLOSED 2026-10-11**, by the round that
   added the "Current Driver System" row: `refreshSongPanel` now takes the limit, the channel budget and
   `maxTracks` from `runningDriver()` rather than `driverById(driverId_)`, so every import draws the
   PlayStation budget the transport already reported. See the section above.
2. **The folder picker's LENGTH row is empty for files without a `length` tag.** It shows what the file
   says; a dash would read better than an empty field. Cosmetic.
3. **A ROM song's info column shows the driver's 8-track budget, not the song's used tracks** —
   `SnesSongEntry` carries no track count. Decoding each song on selection would answer it; not worth the
   IO in this round.

## The driver row: "Target Driver System" out, "Current Driver System" + Change in (2026-10-11)

**The user's report, verbatim:** *"The Sound Engine Driver pane has the correct system 'PlayStation 1'. The
'Target driver system' is the wrong context. We should actually remove that label/subtext/drop down. What we
should have in that section is: 'Current Driver System' and to the right of that, instead of a dropdown, we
put the label of what current sound driver the sequencer is in (currently by default it's Final Fantasy VII)
and then have a 'Change' button to the right of it, which then opens up a modal similar to the 'New Song'
modal and has only the label (the same label from the New Song modal) 'Music system driver' and have the
dropdown. Currently we won't have any other options in that modal but it may change as more drivers are
supported and unique features are introduced."*

### Why the old row was the wrong context — one member was carrying two meanings

The row was a `DriverDropDown` (plus a `DriverMenu` pop-up) whose value came from
`facts_.driverId` — the id of the driver the SONG CAME FROM. `openRom` stamps that "ff4" and `openNesRom`
stamps "ff1"/"ff2"/"ff3" for provenance, so an FF4 import read **"DRIVER MODE: FINAL FANTASY IV / FUTURE"**
while the build was playing it through the PlayStation driver. Its subtext said *"Music system registry &
hardware limits"* and its hover hint said *"driver migration is not implemented yet: the Change button is a
placeholder"* — a control announcing its own uselessness.

**The fix is a second, distinct piece of state**: `MainWindow::currentDriverId_` (the driver the SEQUENCER
is in, default `kDefaultDriverId` = ff7), separate from `driverId_` (provenance, still what the engine badge
and the export/mapping paths read). `runningDriver()` resolves the session driver first and falls back to
the registry's `Current` row, so a stale id can never hand the panes a budget from hardware this build
cannot run. `shell.h` carries the warning not to collapse the two back into one.

### What is on screen now

| | before | after |
|---|---|---|
| row label | `driver.label` — rendered "DRIVER MODE" | `driver.current` — "Current Driver System" (現在のドライバーシステム) |
| row value | the song's driver id + status word, in a dropdown | the driver in force, as a readout (`driver.title`, mono, accent) |
| subtext | "Music system registry & hardware limits" | gone (the user asked for it removed) |
| control | a pop-up menu of all ten registry rows | a **Change** button → `driver_change_dialog.{h,cpp}` |
| picking something | set `driverId_` (provenance!) and printed a status line | sets `currentDriverId_`, refreshes the pane, names the new driver in the status bar |
| the modal | (the old `driver.dialog.*` keys were orphaned) | title `driver.dialog.title`, ONE row — `newsong.driver` ("Music system driver", the same word New Song uses) → a combo of **`Current` drivers only** — plus OK/Cancel |

**Only playable drivers are offered**, which is the difference from the New Song dialog's list: that one
lists every registry row because a song may legitimately be *written for* a system this build cannot play,
and its status word is the warning. "Which driver is the sequencer running" has no such answer, so the list
is `status == Current` — today exactly one row, which is the user's own expectation. A second `Current`
driver is all it would take for this to become a real choice.

### Found by the screenshots, not by the compiler: the row rendered `[driver.current]`

The first capture showed the raw catalogue key in brackets — `tr()` had not resolved it. Cause: `locgen`
had regenerated the catalog, but ninja had already planned `loc.cpp` as up to date, so the binary held the
OLD table; the build reported success. Second pass fixed it (docs/07 now carries the two-pass rule and the
`--ui-strings` check that turns it into a FAIL line). `driver.current`, `driver.change`, `newsong.driver`
and `driver.dialog.title` were added to `--ui-strings`' list in the same round: **49 of 49 resolved in both
`en` and `ja`**, where the check would have caught this on the first build.

### And the card was contradicting itself for imports, so the budget moved with the row

Screenshotting an FF1 NES import showed the new row naming **FINAL FANTASY VII** above **"3 / 5"** hardware
channels and **"118 KiB / 0 KiB (12131200%)"** — the 2A03's five channels and a *zero* ARAM total (the NES
row's `aramBytes` is deliberately "not yet established"), while the transport one line above reported
`PSX 512K`. That is the same "wrong context" the user named, in the same card, so `refreshSongPanel` now
takes the budget, the channel limit and `maxTracks` from `runningDriver()` instead of
`driverById(driverId_)`. The NES import now reads `3 / 24` and `118 KiB / 512 KiB (23%)`; the FF7 song is
unchanged; **this closes open item 1 below** (the FF4 import's red 64 KiB meter) for every import, and
matches the rule `shell.h` already states where `runningDriver()` is declared.

**Still open, and it is the last disagreement in this card:** the *used* figure. For the NES import the tab
computes `118 KiB` (bank + opcodes + echo) while the transport reports `11K` from `aramFigures()`. `shell.h`
says these were meant to be "ONE SET OF ARAM FIGURES, COMPUTED ONCE", and the Song tab's copy of the
arithmetic is what makes them differ; for the FF7 Prelude they happen to agree (487 KiB). The fix is to
have `SongFacts` read `aramFigures()` rather than recompute, which is a change to how the used figure is
derived and deserves its own round and its own before/after numbers.

### Verification for this round

* `ninja -C build-ui` — zero warnings (twice: the catalog edit needs two passes, §above);
* `ctest` — **55/55**; `tools/verify_checks.ps1` — `selftest-ui`, `selftest-transport`, `selftest-edit`,
  `mml-click`, `ui-strings en`, `ui-strings ja` (49 of 49) all exit 0 with 0 FAIL; `mml-spans` exits 1 with
  the same 1143 overlaps, **identical in the pre-change binary** (pre-existing, docs/33);
* `--selftest-ui` — `songs tab content: loaded=1 driver=ff7 currentDriver=ff7 tracks=13 ...`, i.e. the new
  fact is visible in the headless readout;
* screenshots looked at, not just taken: the pane and the modal in `en` and `ja`
  (`scratch/songtab.png`, `scratch/driver.png`, `scratch/songtab-ja.png`), plus the FF1 NES import before
  and after the budget alignment (`scratch/songtab-nes.png` → `scratch/songtab-nes2.png`);
* one build tree (`build-ui`), one `akseq-qt.exe`, no stray processes.

