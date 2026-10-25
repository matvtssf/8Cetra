# 34 — The Song Info tab: from a ported Win32 screen to a readout and a modal
> **HISTORICAL (verified 2026-10-25): the Song Info round is complete; the two cosmetic opens were never blockers and screenshot paths moved to scratch/shots/ (audit 08 §12).**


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
   - **Rom**: the songs `listSnesSongs` read, with game title (from `probeSnesRom`), driver, AKAO version,
     tracks, hardware channels ("8 of 8"), address, length in bytes.
     **ALL FOUR OF THOSE COME FROM THE OPENED ROM AND THE REGISTRY AS OF 2026-10-14**, and three of them
     were wrong before that: the driver and the AKAO row were hardcoded (`driverById("ff4")` and the literal
     `"SNES AKAO V1"`) so an FF5 or FF6 ROM reported FF4's driver and FF4's generation, and the address row
     was handed `0`/`0` for FF5 and FF6 ("a table entry, not a ROM address") so every song of two games
     printed `0x0` and `0`. The dialog now takes the driver id from `akaoSnesDriverForRom`, reads the
     generation from the registry, and shows the address in the terms that are true for each driver — a ROM
     offset for FF4 and FF6, an **ARAM base** for FF5, whose row is relabelled rather than printing a ROM
     offset the cartridge does not have. Looked at, both games, from the shipped binary
     (`--rom ... --shot-dialog songlist`): FF5 → `FINAL FANTASY V  SNES AKAO V3  ARAM BASE 0x1b80  1554`;
     FF6 → `FINAL FANTASY VI  SNES AKAO V4  ROM OFFSET 0x85ca2  1916`.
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
   **2026-10-13:** a round of mine briefly re-opened this by moving the limit to the song's SOURCE driver (64
   KiB for an FF5/FF6 import) and showing the whole imported library as the used figure. **The user corrected
   that**: the limit is the current output driver's maximum — 512 KiB, and 64 KiB only once a SNES output
   driver exists — and the used figure is the loaded song's own working set. The red meter is gone; see "The
   ARAM readout" below for the rule and the measurements, and for the rejected rule recorded beside it.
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

> **CLOSED 2026-10-13** by the ARAM round below: `refreshSongPanel` now copies `aramFigures()` into
> `SongFacts` and derives nothing, so the tab and the transport read one computation. The `118 KiB` above
> was a unit mismatch — the tab printed `kib()` (bytes/1024) and the transport printed `asK()` with a `K`
> suffix, so the numbers were never actually two different sums for the FF7 case; their being *derived*
> twice is what this round removed.

## The ARAM readout: the LOADED SONG's working set, against the OUTPUT driver's maximum (2026-10-13)

**The user's report, verbatim:** *"The ARAM target at the top right of the UI is not for the entire sample
library, it is only to show the estimated RAM usage of the currently loaded SONG."*

### ⚠ THE FIRST READING OF THAT REPORT WAS WRONG, AND THE USER CORRECTED IT

I read the sentence as a complaint that the figure was *song-scoped* and built a round on it: the meter was
made to show the whole imported library, and its limit was moved from the session driver to the song's own
source driver (64 KiB for an FF5/FF6 import). **Both of those were wrong**, and the user said so directly:

* *"your purpose was to ensure that the usage in the ARAM pane only showed what the currently loaded song was
  using, NOT what the full sound library was using."*
* *"The purpose of the ARAM output is to show the maximum of the current driver. Because FF7 is the only
  current OUTPUT driver, 512K must be used. In the future when we have SNES output drivers, THEN we will use
  64K."*
* *"The song's sequence data, and the amount of RAM used for the samples used in that song only. That being
  said samples may swap in and out at any time based on what the musician uses from the master sound library,
  the usage should be re-evaluated if that's the case."*
* *"and the reverb selected of course, too, and the driver's usage etc. Basically anything used at that time
  and not the unused samples in the song."*

The report was a complaint that the number was **counting the wrong thing** (and, before this round, that it
was derived in **three different places**). It was never a request to change which machine's maximum it is
measured against. The rejected rule and the corrected one are recorded here rather than quietly overwritten,
because a reader who finds the old table in a git diff needs to know which way it went and who decided.

### The rule, as it now stands

| | what it is |
|---|---|
| **LIMIT** | `runningDriver().budget.aramBytes` — the CURRENT OUTPUT driver's maximum. 512 KiB today, because ff7 is the only `Current` output driver. It becomes the SPC700's 64 KiB the day a Super Famicom driver is `Current` — not before, and not per-import. |
| **USED** | the loaded song's LIVE working set: the samples **this song** uses + `seq_.size` + the driver runtime + the echo buffer for the **selected** reverb preset. |
| **SAMPLES** | the distinct articulations the song's programs select, resolved through `AkaoBank::articulationForProgram` — the same call the Player sounds notes with — summed as the gap from each `spuStart` to the next distinct `spuStart` in the bank. Recomputed on every refresh, so re-mapping a slot in the import modal moves the number. |
| **FF7** | the exception that made the old rule look sound: FF7 loads its whole bank for every song, so there the song figure and the bank total are the same bytes. One-Winged Angel overwrites part of the library for its choirs; the choir section is a second collection in the bank, so its bytes are counted in the bank total. |
| **counted, not charged for** | programs that select no sample (percussion and noise voices) contribute 0 bytes and are NAMED — `snes-aram samples:` prints how many. Inventing bytes for them would be the lie this meter is not supposed to tell. |
| **the library total** | kept BESIDE the song figure, never instead of it: `snes-aram samples:` and the card's sentence both name the bank's total and its articulation count, and the pane's samples hint carries them too. |

### What changed in the code

* `aramFigures()` — one function, four parts, and the parts sum to `used`. The limit comes from
  `runningDriver()`; the sample term from `aramFillSamples()`.
* `aramFillSamples()` — the new half with the rule in it: every `0xA1` ProgramChange in every track, resolved
  through the bank's own program map, deduplicated by articulation, measured as extents. Nothing cached,
  nothing read from a frozen table, so the number tracks the song as it is right now.
* `refreshSongPanel` copies `aramFigures()` into `SongFacts` — **no derivation in the panel at all.** Before
  this round the same quantity was derived in three places (the pane's `aramFigures()`, the tab's own
  `SongFacts` arithmetic, and the tab's separate budget lookup), which is how the same song could read two
  numbers in two surfaces.
* the card's first cell is `SONG SAMPLES` (it read `SAMPLE LIBRARY`, which is what it was counting); the card
  names the library total beside it, and the pane's samples hint does the same.
* the pane gained the DRIVER cell the card already had, so the bar and the readout sum to the same four parts.
* `snes-aram:` prints `songSamples` as its own term plus a `snes-aram samples:` line carrying both readings —
  the bank's bytes/articulations and the song's bytes/articulations/programs/unmapped — because a single KiB
  number cannot show which of the two a run is reporting.

### Measured (`build-ui\ui\akseq-qt.exe`, `--rom … --snes-song N --replace-bank`)

The old figure is beside the new one so a reader can see WHICH QUANTITY is which: the loaded-slot set the
snapshot's driver had in ARAM (the per-song bank this round's `--replace-bank` built before task-1), the
per-song bank's bytes, and now the song's own selected set.

| song | old (per-song bank) | **new: song's working set** | library in the bank |
|---|---|---|---|
| **FF5** 0 `Ahead on our Way` | 15 articulations, 62,128 B | **42,576 B across 8 articulations, from 8 programs** → 53 KiB used / 512 KiB (10%) | 236,336 B / 40 |
| **FF5** 1 `A Presentiment` | 15 articulations, 78,864 B | **69,872 B across 9 articulations, from 10 programs** → 80 KiB / 512 KiB (16%) | 236,336 B / 41 |
| **FF5** 2 `Four Valiant Hearts` | 14 articulations, 69,296 B | **54,688 B across 8 articulations, from 8 programs** → 65 KiB / 512 KiB (13%) | 236,336 B / 40 |
| **FF6** 0 `Opening Theme` | 71 articulations (already game-wide), 421,376 B | **32,864 B across 5 articulations, from 5 programs** → 44 KiB / 512 KiB (9%) | 421,376 B / 71 |
| **FF6** 4 `Battle Theme` | 71, 421,376 B | **48,880 B across 10 articulations, from 10 programs** → 59 KiB / 512 KiB (12%) | 421,376 B / 71 |
| **FF6** 23 `The Decisive Battle` | 71, 421,376 B | **53,376 B across 9 articulations, from 9 programs** → 63 KiB / 512 KiB (12%) | 421,376 B / 71 |
| **FF7** `101 The Prelude` (PSF, the unchanged case) | 472 KiB, 99 articulations | **472 KiB / 99 articulations = the whole bank**, as the user says FF7 loads it → 487 KiB / 512 KiB (95%) | 472 KiB / 99 |

Read the FF5 rows carefully, because they are the honest answer to "which quantity is it": the snapshot's
driver had **15 samples resident in ARAM**, and the sequence's programs select **8** of them. The rule the user
gave is "the samples used in that song", so the meter counts the 8 the song selects; the 15 is the driver's
loaded set, which is a different (and larger) quantity. Both are now printed, so neither can be mistaken for
the other. FF5 song 1 is also the row that proves the (section, address) keying: **10 programs resolve to 9
distinct sample addresses**, because two of ff5's slots hold the same sample at different tunings and share one
`spuStart` — counting by articulation index charged those bytes twice (82,768 B before the fix, 69,872 B
after).

**Every figure is now UNDER the maximum (8–18% of 512 KiB), and that is the correct reading rather than a
softening**: the previous `OVER BUDGET 649%` was the imported LIBRARY measured against the SPC700's 64 KiB,
which is a real fact about the cartridge but not what this meter is for. The FF7 row is in the table on
purpose — it is the case the rule must not move, and it reads exactly what docs/17 recorded for this song
(`487K / 512K (95%)`).

**TWO MEASUREMENTS FOUND MY OWN BUGS in the first cut of this code, and both are worth keeping:**

* **The FF7 figure read 717 KiB instead of 472 KiB.** I summed every `AkaoBank::collection`'s `sampleSize`,
  and an FF7 image holds TWO: the ~472 KiB primary and the One-Winged Angel choir. Measured
  `songSamplesKiB=717 libraryKiB=717` for `101 The Prelude`, against docs/17's independently recorded 472 KiB.
  The choir collection is NOT additive — the user's words are that One-Winged Angel *"overwrites some of its
  library"* for the choirs — so the figure is the primary section's bytes. A single-section import bank
  (FF5/FF6) is unaffected.
* **An extent must not cross sections.** The FF7 image's two collections OVERLAP in SPU RAM
  (`akao_bank.cpp`: `0x1010..0x76FA0` against `0x38560..0x75A40`, "whichever is written last owns the bytes"),
  so a gap measured from a primary address to a choir address is not a gap in one section at all. The extent
  search is now per-section, and used samples are keyed by `(collection, spuStart)` rather than by articulation
  index — which is also what stops a shared sample being charged twice.

**`bank->programMap` is populated for both imports, so no core change was needed.** The Lead's fallback plan
was to route an empty `programMap` to the driver teammates; measured instead of assumed, the FF5 and FF6
import banks resolve every program through their own per-song tables (`from N programs` equals or exceeds the
song's distinct sample count on all six runs above, and `0 of which select no sample` on these songs — a song
with a noise/percussion voice will report a non-zero count there, which is the number to watch).

### Found by looking at the screenshots: the FF6 hero badge said "PS1 SPU"

The FF6 capture for this round showed **`PS1 SPU`** in the hero card (and `PlayStation 1` on the Sound Engine
Driver card) above an ARAM meter. The cause is a literal that was never extended:

```cpp
if (driverId == "ff4" || driverId == "ff5") { heroSystemBadge_->setText("SNES S-DSP"); }
else                                       { heroSystemBadge_->setText("PS1 SPU"); }
```

FF6 was missing from both this test and the version badge above it, so an FF6 import fell through to the
PlayStation labels. It is the same defect class as the ARAM budget and it is in the same card, so it is fixed
here: `"ff6"` joins both tests and the version badge names `SNES AKAO V4` (FF4 is V1, FF5 is V3 — three enums
from two codebases, docs/44 §1 / docs/49 §1). Re-shot and looked at
(`scratch/aram/rule-ff6-songs-default.png`): `SNES AKAO V4  SNES S-DSP  CLEAN DECODED`, card badge
`Super Nintendo`. A deliberately broken build (removing `"ff6"` from those two tests again) is exactly what the
pre-fix screenshot shows — `PS1 SPU` above a 512 KiB meter — so the screenshot is the check that catches it;
no test in `ctest` covers the badge string.

**SUPERSEDED 2026-10-14: THE BRANCH THIS SECTION DESCRIBES IS GONE, AND THE SAME DEFECT APPEARED ONE
LEVEL UP.** The badge and the `driverAkaoVer_` row no longer hardcode `SNES AKAO V1/V3/V4` per driver id:
they read `akaoVersionName(driver->akaoVersion)` like every other version display, because the registry now
carries a real generation for FF1–FF7 (the SNES and 2A03 series have their own enumerators —
`config/driver.h`). The hardcoding below this point was a symptom of `AkaoVersion::Unknown`, and leaving it
in place is exactly how the Song List kept saying `SNES AKAO V1` for an FF5 ROM. `tests/driver_registry.cpp`
now pins every row's generation and both SNES names, so the blank cannot come back silently.

### Found by looking at the default window: the ARAM pane was CLIPPED, and the cause was the channel strip

At the default 800 px window the ribbon's top row overflowed and Qt clipped its rightmost widget — this pane —
so the readout the user asked about read `243K / 64…`. The cause was not the pane: `SpuChannelStrip::setColumns`
demanded **the single-row width (384 px) from its parent pane even when drawing two rows (208 px)**, and it did
that on every resize, so the row's minimum demand was `208 + 244 + 208 + 384 + 208 = 1252 px` in an 800 px
window. The demand now follows the arrangement actually drawn (`singleRowWidth()` for 24 columns, the 12-column
width for two rows), and the min/max pair is re-applied on every resize rather than only when the column count
changes. Re-shot and looked at in the default window (`scratch/aram/rule-ff5-seq-default.png`): the pane renders
in full — `ARAM PSX  93K / 512K (18%)` with all four cells `81K  2K  0B  10K`. A deliberately broken build
(restoring the unconditional `singleRowWidth() + 46`) reproduces the clipping exactly as the earlier capture
shows it.

### A deliberately broken build, and what each check would do

* **Restoring the whole-library sample source** (`figures.samples = bank->samples.size()`) leaves the build
  green, `ctest` green and `--ui-strings` green — no test in this project can see it. What fails is
  `snes-aram:`: `songSamples` jumps from `42` to `231` KiB and the `snes-aram samples:` line reads
  `this song uses 236336 byte(s) across 40 articulation(s)`, i.e. the library, which is the reading the user
  rejected.
* **Restoring the source-driver budget** (`aramOutputDriver()`) shows on the same line as
  `of 64 KiB limit … 'ff5'`, i.e. a Super Famicom maximum over a PlayStation session.
* **A stale sample figure** — caching the program resolution instead of recomputing — is invisible to every
  check here, and that is the reason the code recomputes rather than caches: the user's requirement is that
  the number move when the musician swaps samples, and only a live computation can honour it.

### Verification for the ARAM round

* zero warnings in `ui/` via `tools/ninja_locked.ps1`;
* `ctest --test-dir build-ui` — **69/69, every `gate_` green**, including the Lead's new `snes_library_scope`
  (101 s);
* `--ui-strings` in both locales, 0 FAIL, with the new keys resolving:
  `aram.driver.hint -> Driver runtime (estimated): {driver}`,
  `aram.used.hint -> Used: {used} of {limit} — samples + opcodes + driver runtime + echo`,
  `aram.samples.hint -> Samples used by this song: {samples} ({articulations} articulation(s)); the loaded
  bank holds {library} ({bankArticulations} articulation(s)); {unmapped} program(s) select no sample`;
* `--selftest-ui` exit 0, and the Songs tab's own facts read back out of the shipped panel agree with the
  `snes-aram:` line;
* screenshots looked at (not merely taken), at the DEFAULT window size as well as wide:
  `scratch/aram/FINAL-ff5-seq-default.png` (`ARAM PSX  80K / 512K (16%)`, four cells `68K 2K 0B 10K`) and
  `scratch/aram/FINAL-ff6-songs-default.png` (`Allocation Budget (FINAL FANTASY VII) 44 KiB / 512 KiB (8%)`,
  `SONG SAMPLES 32 KiB / OPCODES 2 KiB / DRIVER RUNTIME 0 KiB / ECHO BUFFER 10 KiB`, badge `WITHIN BUDGET`);
* one build tree (`build-ui`), one `akseq-qt.exe`, no stray processes left by this round.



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

