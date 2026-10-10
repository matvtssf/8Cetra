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

1. **The ff4 session's ARAM meter reads red (483 used / 64 total).** `refreshSongPanel` takes the budget
   from `driverById("ff4")`, whose registry `aramBytes` is the SPC's 64 KiB — while an FF4 import plays
   through the converted FF7 PSX bank the ribbon correctly reports (483K/512K). Pre-existing (the old tab
   had the same numbers under the prose); the fix is a per-driver notion of "the budget the PLAYBACK uses",
   which is a core/registry decision, not a tab layout one.
2. **The folder picker's LENGTH row is empty for files without a `length` tag.** It shows what the file
   says; a dash would read better than an empty field. Cosmetic.
3. **A ROM song's info column shows the driver's 8-track budget, not the song's used tracks** —
   `SnesSongEntry` carries no track count. Decoding each song on selection would answer it; not worth the
   IO in this round.
