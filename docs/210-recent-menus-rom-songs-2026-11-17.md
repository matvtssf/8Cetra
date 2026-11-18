# Recent menus: ROM songs were never recorded, and the package check rewrote the real settings

**The user's report (2026-11-17):** *"any idea why the recent menus aren't being persistent? do they clear every
time I close the app?"*

## 1. What was measured

The app keeps three recent lists in its settings file — `recentFiles`, `recentFolders`, `recentSongs` — and
**writes them on every record**, not only at close (`recordRecentFile/Folder/Song` end in `saveViewSettings()`).
A round trip was measured first: a copy of the live settings file (one `recentFile0`, no songs) was loaded and
saved by the app unchanged, so the file, the parser and the writer persist correctly.

What the live files showed on this machine:

| file | written | recents |
|---|---|---|
| `C:\Users\…\AppData\Roaming\8Cetra\settings.txt` | 22:32:04 | **none** |
| `<repo>\akseq-settings.txt` (the portable candidate) | 22:39:17, then 22:51:46 | `recentFile0` = the Lufia ROM only |

The user's running session (title `[Lufia & the Fortress of Doom (USA)] A Reunion. And...`) had opened the ROM
and then a song from it. The ROM is in **Files**; **Songs** is empty. That is the defect: the song was never
recorded.

## 2. Defect 1 — six family branches returned before the record

The recent-song record sat at the **end** of `MainWindow::openSnesSong` (the shared tail that FF4/FF6/CT reach).
Every synthesised-image family returns earlier, straight out of `openSpcBytes`:

| line (2026-11-17) | branch |
|---|---|
| 26558 | FF5 (`buildFf5SpcFromRom`) |
| 26589 | an N-SPC cartridge (`buildNinSpcCartSongSpc`) |
| 26622 | an N-SPC variant's `return opened` |
| 26646 | Suzuki/Snescart (`buildSnescartSpcFromRom`) |
| **26662** | **Lufia** (`buildLufiaSpcFromRom`) |
| 26700 | Radical Dreamers (`buildRdSpcFromRom`) |

So opening **any** of those games' ROM songs recorded nothing. The picker's `recordRecentFile` still ran (it is
called from `openFileByPath` before the load), which is exactly the shape observed: the ROM in Files, nothing in
Songs. Files also dedupes to one entry, so a session of "open the ROM, click several songs" leaves a list that
looks as if it was cleared.

**Fix:** `openSnesSong` is now a wrapper around `openSnesSongImpl` (the old body). The wrapper records
`{"snes", songIndex, romPath, currentSongLabel()}` after **any** successful branch, and the old tail record is
gone (one call site, so no duplicate).

## 3. Defect 2 — the package check wrote the user's real settings

`tools/package_dist.ps1` runs the packaged binary four times (`--screenshot`, `--selftest-edit`,
`--selftest-ui`, `--ui-strings`) from a staging folder, but it did not set `AKSEQ_SETTINGS_FILE`. The shell
therefore used the machine's real settings: `%APPDATA%\8Cetra\settings.txt` is the first candidate and it
**exists**, so a packaging run read and rewrote it (the 22:32:04 timestamp above is a packaging run, not a user
session).

That is how a history can look like it clears. The app resolves its settings once per session as **the newest
existing candidate** among `%APPDATA%\8Cetra`, the older APPDATA names, and `<working directory>\akseq-settings.txt`
(the rule is deliberate: the comment at `readableSettingsPath` records the "two files, both written, only one
ever read" defect it replaced). The user's real history had
been written by sessions launched from the repository, i.e. the portable file. A packaged run then **created**
an empty `%APPDATA%` file; from then on a launch whose working directory was the package folder read that empty
file, while a launch from the repository read the portable one. Same app, two histories.

**Fix:** every packaged verification run now gets `AKSEQ_SETTINGS_FILE = <staging>\verify-settings.txt`, the
seam the in-process gates already use, so packaging can no longer create or rewrite the user's settings.

## 4. Verification

**The gate check** (`tests/gate_song_info.cpp`, section `[R]`): open the Lufia cartridge, open a ROM song through
the shipping route, and read the *recording call site* — the gate cannot read the settings file, because a check
run suppresses the write by design (`suppressModals_`). The report is
`recent-record: song-calls=N last=kind=snes index=11 source=… label=…`.

**Falsified:** with the wrapper's record disabled (the old route's behaviour for Lufia), the check fails with
`song-calls=0 last=(none)`; with the wrapper it passes with `song-calls=1 last=kind=snes index=11
source=Lufia1SNES/Lufia & the Fortress of Doom (USA).sfc label=…`.

**Gates:** `gate_song_info` 148/148 PASS (was 145 + the new check), `lufia_spc` / `lufia_lanes_audit` /
`hub_planner` unchanged, package_dist's own four checks remain green.

## 5. Where the recents live, and what is by design

- Recent history is per-settings-file, and the app uses **one** file per session: the newest of
  `%APPDATA%\8Cetra\settings.txt`, the older APPDATA names, and `<cwd>\akseq-settings.txt`.
- A **file** entry is recorded when a file is opened through the picker; a **folder** entry when a folder is
  chosen; a **song** entry when a song is opened (a ROM song after this fix, a `.spc`/PSF through its own
  route).
- Launching the same build with different working directories can therefore show different histories until
  both files have been written by the same launch style. The packaging change above removes the automatic
  way tooling could create the shadowing file; it does not merge two existing histories.
