# 164 — The driver lists are release-ordered, with the system before the game

> **2026-12-20 capability audit:** this is an earlier round's record. Statements about a driver having no output writer (FF8/FF9, FF4-6/SNES, N64, GC, IT, FFX, ...) describe that round, not today: 22 output writers are registered (19 writable, 3 read-only). The current state is `docs/247-effects-destination-capability-audit.md`.

**User request, 2026-11-08:**

> please reorder the output driver dropdown lists to match their release orders (you don't need to put the
> years in them but it would be nice to have their system name before.. ie: SFC/SNES - Final Fantasy IV,
> SFC/SNES - Final Fantasy V, SFC/SNES - Final Fantasy VI, etc etc.. or PSX - Final Fantasy VII,
> PSX - Final Fantasy V, etc.. you might have to look at their release orders

## 164.1 What changed

1. **`config::kDrivers` is now in release order**, grouped by the hardware the games shipped on, oldest
   platform first, and by first release inside each group. Every list that walks `config::drivers()` picked
   the order up from the one table: the New Song dialog, the Song Info driver-change picker, the
   instrument-destinations target picker, and (through `outputWritersInCatalogueOrder`) the Song List's
   output target and the MIDI-import target.
2. **Every picker's item text is `"<system> - <game>"`.** `config::driverSystemName(driver)` supplies the
   system word (derived from the registered format, not from the playback budget — an NDS import played
   through the PSX SPU at the time of writing, and its games shipped on the DS), and `ui/driver_picker.h`'s
   `driverPickerLabel` composes it with the catalogue's own translated `driver.title.*`. The New Song dialog
   keeps its status suffix (`CURRENT` / `FUTURE`) after the label.
3. The Song List and MIDI-import pickers take their **order** from the catalogue but their **membership**
   from the plugin registry (`outputWritersInCatalogueOrder`): registration order is the "lowest target"
   fallback rule (ff7 first), a different fact, and it is deliberately not the UI order.
4. **Selection is by id, never by position.** The Song List combo preselects `kDefaultDriverId` (ff7), the
   MIDI dialog preselects the session target (ff7 when absent); both lists now start on a Super Famicom
   game, so index 0 is no longer a safe default.
5. Two dialogs gained combo object names (`newSongDriverCombo`, `driverChangeCombo`; the Song List's and the
   instrument-destinations' already had names) so `--selftest-ui` can read their real lists.

## 164.2 The order, with the dates it was derived from

Japanese first-release dates are used throughout: they are the original release for every title here, and
the PlayStation ports are ordered by their own first release. Years are **not** shown in the UI (the user
said they need not be); they live beside the rows in `core/include/akseq/config/driver.h` as comments.

| Group | Id | Label | First release | Source |
|---|---|---|---|---|
| NES | ff1 | NES - FINAL FANTASY I | 1987-12-18 | [FF I](https://en.wikipedia.org/wiki/Final_Fantasy_(video_game)) |
| NES | ff2 | NES - FINAL FANTASY II | 1988-12-17 | [FF II](https://en.wikipedia.org/wiki/Final_Fantasy_II) |
| NES | ff3 | NES - FINAL FANTASY III | 1990-04-27 | [FF III](https://en.wikipedia.org/wiki/Final_Fantasy_III) |
| SFC/SNES | smw | SFC/SNES - SUPER MARIO WORLD (N-SPC) | 1990-11-21 | [SMW](https://en.wikipedia.org/wiki/Super_Mario_World) |
| SFC/SNES | actraiser | SFC/SNES - ACTRAISER (N-SPC) | 1990-12-16 | [ActRaiser](https://en.wikipedia.org/wiki/ActRaiser) |
| SFC/SNES | ff4 | SFC/SNES - FINAL FANTASY IV | 1991-07-19 | [FF IV](https://en.wikipedia.org/wiki/Final_Fantasy_IV) |
| SFC/SNES | ff5 | SFC/SNES - FINAL FANTASY V | 1992-12-06 | [FF V](https://en.wikipedia.org/wiki/Final_Fantasy_V) |
| SFC/SNES | smas | SFC/SNES - SUPER MARIO ALL-STARS (N-SPC) | 1993-07-14 | [SMAS](https://en.wikipedia.org/wiki/Super_Mario_All-Stars) |
| SFC/SNES | sd2 | SFC/SNES - SEIKEN DENSETSU 2 (SECRET OF MANA) | 1993-08-06 | [Secret of Mana](https://en.wikipedia.org/wiki/Secret_of_Mana) |
| SFC/SNES | actraiser2 | SFC/SNES - ACTRAISER 2 (N-SPC) | 1993-10-29 | [ActRaiser 2](https://en.wikipedia.org/wiki/ActRaiser_2) |
| SFC/SNES | ff6 | SFC/SNES - FINAL FANTASY VI | 1994-04-02 | [FF VI](https://en.wikipedia.org/wiki/Final_Fantasy_VI) |
| SFC/SNES | ct | SFC/SNES - CHRONO TRIGGER (V4-CT) | 1995-03-11 | [Chrono Trigger](https://en.wikipedia.org/wiki/Chrono_Trigger) |
| SFC/SNES | sd3 | SFC/SNES - SEIKEN DENSETSU 3 | 1995-09-30 | [Trials of Mana](https://en.wikipedia.org/wiki/Trials_of_Mana) |
| SFC/SNES | rd | SFC/SNES - RADICAL DREAMERS | 1996-02-03 | [Radical Dreamers](https://en.wikipedia.org/wiki/Radical_Dreamers) |
| SFC/SNES | smrpg | SFC/SNES - SUPER MARIO RPG | 1996-03-09 | [Super Mario RPG](https://en.wikipedia.org/wiki/Super_Mario_RPG) |
| PSX | ff7 | PSX - FINAL FANTASY VII | 1997-01-31 | [FF VII](https://en.wikipedia.org/wiki/Final_Fantasy_VII) |
| PSX | xgpsx | PSX - XENOGEARS (PLAYSTATION) | 1998-02-11 | [Xenogears](https://en.wikipedia.org/wiki/Xenogears) |
| PSX | ff5psx | PSX - FINAL FANTASY V (PLAYSTATION) | 1998-03-19 | [FF V ports](https://en.wikipedia.org/wiki/Final_Fantasy_V) |
| PSX | ff8 | PSX - FINAL FANTASY VIII | 1999-02-11 | [FF VIII](https://en.wikipedia.org/wiki/Final_Fantasy_VIII) |
| PSX | ff6psx | PSX - FINAL FANTASY VI (PLAYSTATION) | 1999-03-11 | [Final Fantasy Collection](https://finalfantasy.fandom.com/wiki/Final_Fantasy_Collection) |
| PSX | ctpsx | PSX - CHRONO TRIGGER (PLAYSTATION) | 1999-11-02 | [Chrono Trigger](https://en.wikipedia.org/wiki/Chrono_Trigger) |
| PSX | ff9 | PSX - FINAL FANTASY IX | 2000-07-07 | [FF IX](https://en.wikipedia.org/wiki/Final_Fantasy_IX) |
| PSX | ff1psx | PSX - FINAL FANTASY ORIGINS - FF1 | 2002-10-31 | [Final Fantasy Origins](https://en.wikipedia.org/wiki/Final_Fantasy_(video_game)) |
| PS2 | ffx | PS2 - FINAL FANTASY X (PLAYSTATION 2) | 2001-07-19 | [FF X](https://en.wikipedia.org/wiki/Final_Fantasy_X) |
| NDS | ff3ds | NDS - FINAL FANTASY III (NINTENDO DS) | 2006-08-24 | [FF III DS](https://en.wikipedia.org/wiki/Final_Fantasy_III_(2006_video_game)) |
| NDS | ff4ds | NDS - FINAL FANTASY IV (NINTENDO DS) | 2007-12-20 | [FF IV DS](https://en.wikipedia.org/wiki/Final_Fantasy_IV_(2007_video_game)) |
| NDS | ctds | NDS - CHRONO TRIGGER (NINTENDO DS) | 2008-11-20 | [Chrono Trigger](https://en.wikipedia.org/wiki/Chrono_Trigger) |
| NDS | nds | NDS - NINTENDO DS (2SF) | — (format-generic row) | docs/121 |
| PC | it | PC - IMPULSE TRACKER (IT2) | — (software mixer) | docs/138 |

Group order is hardware generation: NES → SFC/SNES → PSX → PS2 → NDS, then the PC tracker line (not console
hardware, and the line this build added last).

## 164.3 What deliberately did NOT change

* **The plugin registry's registration order** (`builtinOutputDrivers()`): its first entry is the "lowest
  target" fallback (ff7), and `outputTargetForSource` depends on it. The UI sorts by catalogue order; the
  fallback rule is untouched, so an FF1–FF3 import still targets ff7. **That fallback is a target-SELECTION
  rule for sources with no native writer, not the product's playback engine**: the *selected* output driver
  picks the engine (docs/189 D189-2), so an SNES, NES, N64, PS2, GameCube or tracker session runs its own
  engine and only the PS1 drivers run the PS1 SPU.
* **`driver.title.*` catalogue values.** They are used far beyond pickers (Song Info's DRIVER MODE, the
  export modal's Music System row, the driver-status document, the Open modal's info tooltip), so a prefix
  there would have changed every one of those surfaces. The prefix is composed only where the user reads a
  list.
* **`driverChipLabel`** stays `"SNES/SFC"` (the ARAM pane's chip word, asserted by tests); the picker's
  system word is the user's own spelling `"SFC/SNES"`.
* Redundant-looking rows are kept honest rather than special-cased: `PSX - FINAL FANTASY V (PLAYSTATION)`
  and `NDS - NINTENDO DS (2SF)` repeat their platform in the title because the title is also what the Song
  Info card shows (where no prefix appears). Every row follows the one rule; no per-row exceptions.

## 164.4 Where it lives

| File | Role |
|---|---|
| `core/include/akseq/config/driver.h` | the release-ordered table (dates as comments) + `driverSystemName` + two static asserts: every row names a platform, and platform groups are contiguous |
| `ui/driver_picker.h` | `driverPickerLabel` (the one label) and `outputWritersInCatalogueOrder` (the one writer order) |
| `ui/new_song_dialog.cpp`, `ui/driver_change_dialog.cpp`, `ui/song_list_dialog.cpp`, `ui/midi_import_dialog.cpp`, `ui/instrument_destinations_dialog.cpp` | the five lists, all through the shared helpers; id-based preselection |
| `tests/driver_registry.cpp` | pins the exact 29-id release sequence and every row's platform word |
| `ui/shell.cpp` (`--selftest-ui`) | builds the four headless-buildable dialogs, reads their REAL combos and compares text + data key in order |

## 164.5 Evidence (2026-11-08)

* `build-ui` Release build of `akseq-qt` + the gates: **zero warnings in `ui/`** (the tree's pre-existing
  warnings in four `tests/` targets are unchanged by this round).
* `ctest --test-dir build-ui -R "."` — **222/222 passed, 0 failed** (406 s; `driver_registry` carries the
  new order/platform checks).
* `--selftest-ui` (offscreen):

  ```
  driver pickers new song driver list: items=29 expected=29 -> PASS
  driver pickers driver change list: items=26 expected=26 -> PASS
  driver pickers song list output target list: items=16 expected=16 -> PASS
  driver pickers instrument destinations target list: items=29 expected=29 -> PASS
  driver pickers label: ff4='SFC/SNES - FINAL FANTASY IV' ff7='PSX - FINAL FANTASY VII' -> PASS
  ```

* The lists were **looked at**, not only asserted. `--shot-dialog <name> --shot-dialog-dir
  shots/driver-order` captures the dialogs, and the new `AKSEQ_SHOT_COMBO=<objectName>` /
  `AKSEQ_SHOT_COMBO_PATH=<file>` capture hook (inert unless set) photographs the open popup, which is a
  separate window and therefore invisible to the dialog grab:
  `newsong.png` + `newsong-popup.png`, `driver.png` + `driver-popup.png`, `songlist.png` +
  `songlist-popup.png`, `instdest.png` + `instdest-popup.png` (all under `shots/driver-order/`, untracked
  like the other shot folders). Long entries such as
  `SFC/SNES - SEIKEN DENSETSU 2 (SECRET OF MANA)` fit the popup with no elision at the widths the dialogs
  give their combos.
* `tools/package_dist.ps1 -BuildDir build-ui` packaged the round and verified the package in isolation
  (launch + screenshot, `--selftest-edit`, **`--selftest-ui` PASS**, `--ui-strings` 343/343 in both locales),
  and the packaged **`dist\8Cetra\8Cetra.exe` — the binary the owner runs — was re-photographed with the
  same popup hook: its New Song popup is byte-identical** (sha256 `a72bc587…f1924a7`) to the build-tree
  capture, so the reordered lists are in the shipped build. Archive: `dist/8Cetra-90555a3-win64.zip` (named
  for the code commit it was built from, 42 entries, 20,408,950 bytes), sha256
  `A7108508D31D949DE96796366FF24ED0D7C4461FA49D999BC5FD9719C79A5840`. The packaging rule pruned the
  previously present `8Cetra-9420fb5-win64.zip`; it was copied to `C:\AI_Work\_release_hold-20261108\`
  (with its `.sha256`) beforehand.

