# Impulse Tracker folders: the song list's rows and preview (2026-10-25)

The user's request, verbatim:

> Let's add music previewing for folders with impulse tracker files please.

and, naming the folder to try:

> i:\music work is your best bet for that

The `.it` format itself — container reader, sample/instrument bank, canonical import and the module
writer — landed in docs/138–docs/142. What this round adds is the part the user asked for and those
documents did not cover: a folder of modules is now a **collection the song list can browse, describe
and audition**, and clicking a row in the Open modal or the Songs tab plays it, instead of the folder
showing nothing or the click reporting an error.

## 1. What was missing, and why a folder of modules did nothing

Three separate gaps, each measured before the fix and each covered by a failing assertion afterwards:

| # | Surface | Before | Where |
|---|---|---|---|
| 1 | `MainWindow::folderSongPaths()` | listed `.minipsf/.psf/.spc/.mini2sf/.2sf/.minipsf2/.psf2/.nes` only, so an `.it` file was not a row at all. The user's folder `I:\music work` holds **80 `.IT` modules, 3 `.spc` and 1 `.minipsf2`** at its root: before this change it listed **4** rows, after it lists **84**. (The 31 `.it~` tracker backups in that folder are correctly NOT rows: their extension is `.it~`, not `.it`.) | `ui/shell.cpp` |
| 2 | `MainWindow::previewPlaySong()`, folder branch | handled `.spc` (snapshot route) and `.nes` (cartridge route), then fell through to `psf::loadChain` — which cannot read a standalone module, so a `.it` row's click reported the generic preview error. A module is not a PSF: no chain, no `_lib`, no host image, no flattened program. | `ui/shell.cpp` |
| 3 | `SongListDialog` / `SongListPane` row info and the Open modal's output-driver combo | a folder row's facts came from the PSF reader (`loadChain`), which fails on a module, so the info column stayed blank and the combo kept the session default (FF7 in a fresh session). The user's own rule is the same-id default: a file's own writer is what a row should name and preview through (docs/86). | `ui/song_list_dialog.cpp`, `ui/song_list_pane.cpp` |

A fourth, smaller gap was in the open path's structure rather than its behaviour: `openItModule` owned
its own copy of the "read bytes → `detectInputDriver` → `driver->read`" sequence, so a preview would
have been a second importer route that could disagree with the load. `ui/it_preview.h` (below) now owns
that route, and `openItModule` calls it.

## 2. The implementation

### 2.1 `ui/it_preview.h` — one import route, two latencies

A header-only helper in the `song_list_filter.h` / `song_list_tabs.h` idiom (pure functions, no state):

* **`importItModuleBytes(bytes, path)`** — the exact route `openItModule` ran: build
  `driver::InputBytes{kind = ModuleFile}`, ask `detectInputDriver` (the registry's order, not an
  `it`-only codec call), and `read` through the `InputDriver` contract. `importItModuleFile(path)`
  reads the file and calls it. The open path, the preview and the info column therefore cannot
  disagree about which driver reads a file or what it produced.
* **`describeItModuleFile(path)`** — the CHEAP read for the info column: `codec::it::readItFile` for
  the module's own 26-byte song name, version text and counts, then `importIt` with
  `buildBank = false, bakeAutomation = false, finePitchBaking = false` for the track count and the
  first tempo. Building the PSX-ADPCM sample bank would transcode the whole sample section, which is
  acceptable once per click (the preview) and not acceptable on every arrow-key move, so the info
  column uses this read and the preview uses the full one. The no-bank import produces the same
  timeline; its notes simply keep program 0.

### 2.2 Folder listing (`MainWindow::folderSongPaths`)

`.it` joins the extension list (compared lowercased like every other entry). The comment there now
states why a module is a folder row: it is a standalone file the open route (`openSong`'s `.it`
branch) and the preview route both handle, and a folder of modules is exactly the collection the list
exists for.

### 2.3 The preview (`MainWindow::previewPlaySong`, folder branch)

A `.it` branch beside the `.spc`/`.nes` ones, running the open path's steps and then the ordinary
sandbox Player:

1. `importItModuleFile(path)` — the registry import, producing the canonical sequence, the module's
   PSX-ADPCM sample bank and the per-note velocity side table.
2. The bank is handed to the Player as the override (`AkaoBank`), exactly as `openItModule` does.
3. **The velocity lane is the same one the load builds.** The model keeps per-note velocity in a side
   table (docs/138 §4.6) and the Player reads it only from the sequence it is handed, so both the
   transport and the preview expand it through ONE new function,
   `akseq::ui::prepareVelocityForPlayback(sequence, velocities, velocityLane)`
   (`ui/playback.h`/`ui/playback.cpp`): the lane target (`it`/`ffx`) stamps `Event::operand`, every
   other target merges the factor into Volume/Expression. `Playback::load` now calls this function
   too, so the two paths cannot drift.
4. `PlayerOptions` carries the preview's own rate (`playback_.audioSampleRate()`, the same rate rule
   as every other branch), the bank, `flattened_`, `loop`, and `noteVelocityLane` for the `it`/`ffx`
   targets.
5. `applyPreviewOutputTarget` (allocation policy, reserved-voice cursor, hardware voices, echo family)
   and `applySourcePitchPolicy` — the second is the material's own pitch law, which the transport
   derives for the loaded Player; a module is neither S-DSP nor PlayStation, so this sets the
   sample-extending range and clears the S-DSP-only laws.
6. `playback_.playSandbox(...)` and the ordinary preview status updates, identical to the other rows.

### 2.4 The row's default output target

`previewPlaySong`'s same-id fallback (the block that makes a `.spc` row preview through its own game's
writer and a PS2 row through `ffx`) now has an `.it` case: `outputTargetForSource("it")` returns the
`it` writer, so a module row with **no dialog open and no explicit target** still previews through `it`
— the module's velocity lane and 64-written-track dynamic allocation — rather than the session's
default target. The Open modal's combo is handled in its own the surface: `SongListDialog::onRowChanged`
suggests `it` for a `.it` row before the user clicks (the same place the `.nes`/`.spc` rows suggest
their drives), so the visible combo and the preview agree.

### 2.5 The info column

Both song-list surfaces describe a `.it` row from `describeItModuleFile`:

| Field | Value |
|---|---|
| Title | the module's own 26-byte song name when it has one, otherwise the file stem |
| File / Folder | as every folder row |
| Driver | `IMPULSE TRACKER (IT2)` (the registry's own localized title) |
| AKAO version | `IMPULSE TRACKER IT2` (the row's `AkaoVersion::ImpulseTracker`, the same provenance form the other non-AKAO families show) |
| Tracks | the import's track count |
| Tempo | the model's first tempo through `edit::findTempo`, the same call every other row uses |
| Reverb | `None (Bypassed)` — Impulse Tracker has no reverb unit (docs/138) |
| Target driver (modal) | suggested `it`, so the combo names it before the first click |

The Length row stays empty: a module carries no length tag, and its playing time depends on the order
walk and every `Txx`/`Axx` change, so there is no honest single number to print (named limit §5).

### 2.6 The rest

* `--folder` help text now says the flag lists PSF, SPC, 2SF, `.nes` and `.it` songs (it said
  "Folder of .minipsf songs to list", which had been stale for several formats already).
* The open path's `openItModule` reads through `importItModuleBytes`; an import refusal now carries
  the machine-readable code in the same `module: <Code>: <detail>` shape every other import failure
  in the shell uses.

## 3. Verification

**What was run, against which binary.** The canonical `build-ui/ui/akseq-qt.exe` was held by a
running `akseq-qt` image (the shared-checkout situation AGENTS §11e forbids killing), so the build
tree's objects were linked under a second name — the purpose `tools/build_verify_exe.ps1` exists for,
with the output named `akseq-itverify.exe` because another agent was using `akseq-verify.exe` at the
time. Same objects, same code; the canonical link and `tools/package_dist.ps1` are still required
before a change reaches the user (step §4).

* **Build**: `tools/devbuild.ps1 -Target akseq-qt` — every object compiled with the project's
  `/W4 /WX` (zero warnings), then the canonical link failed with the expected `LNK1104` on the held
  exe; the verify exe was linked from those objects.
* **`--selftest-songlist-preview`** (exit 0, every family still PASS). The new line:

  ```
  songlist preview it: folderRows=84 row=43 suggested=1 target=it started=1 peak=16574
  rate=44100/44100 click=55ms -> PASS: a folder of Impulse Tracker modules lists, suggests `it`
  and previews audible audio at the output rate
  ```

  What each number proves: `folderRows=84` — `folderSongPaths()` sees the user's 80 modules plus the
  folder's 3 `.spc` and 1 `.minipsf2` (before the change it was 4); `row=43` — the module
  `I:\music work\ff7ct1.it` is one of those rows; `suggested=1` — a fresh folder-mode
  `SongListDialog` fed that list selects the module's row and its combo says `it`; `target=it` — with
  the session target forced to `ff7` first, the row's own same-id fallback pulled the preview back to
  `it`; `started=1 peak=16574` — the Songs tab's own Preview button reached `playSandbox` and the
  rendered audio is not silence; `rate=44100/44100` — the preview rendered at the device's rate;
  `click=55ms` — the measured import+bank cost of one preview of that 142 KB module on this machine.
* **The check is falsifiable**: with only `folderSongPaths` reverted it reports `row=-1` and fails;
  with only the preview branch reverted, the click falls into `loadChain` and fails with
  `started=0 peak=0`; with only the dialog suggestion reverted, `suggested=0` fails the case.
* **Screenshots** (local evidence, `shots/` is git-ignored):
  * `shots/it-folder-preview/songlist-it-row.png` — the Open modal in Folder mode over `I:\music work`,
    filtered to `ff7ct1`: the row list, and the info column showing the module's own title
    `FF7: Still More Fighting`, 168.00 bpm, 16 tracks, `IMPULSE TRACKER (IT2)` driver / AKAO version,
    folder and `Reverb: None (Bypassed)`, with the target combo on `IMPULSE TRACKER (IT2)`.
  * `shots/it-folder-preview/songlist-it-row-ja.png` — the same row in the Japanese UI: every new label
    resolves (`曲一覧`, `ドライバーモード` → `インパルス・トラッカー (IT2)`, `リバーブ` → `なし（バイパス）`,
    `再生可能。ハードウェアチャンネル 64、AKAO IMPULSE TRACKER IT2。`); the format identifiers stay
    untranslated as docs/07 §7.9 requires.
  * `shots/it-folder-preview/sidebar-it.png` — the app after opening `I:\music work\ff7ct1.it`: the
    Songs tab reads `84 songs in collection`, lists the `.it` rows, marks `ff7ct1` as Active and shows
    the same info card; the status bar says `I:\music work\ff7ct1.it` and the transport `01:42.87`,
    16 tracks, 3593 notes.
* **The open path through the same list**: `--folder "I:\music work" --song 43 --exit-after 5000`
  printed `songSwitch 43: opened` — accepting the folder row opens the module through `openSong`'s
  `.it` branch (the existing docs/138 route), so the new listing did not create a row that can be
  auditioned but not opened.
* **`ctest`**: `ctest --test-dir build-ui` — **179/179 passed, 0 failed** (433 s). The count grew
  from 173 because the parallel N-SPC workstream's six tests are in this tree; all of them are green,
  and none of them touches the song-list surfaces this round changed.
* **The whole verification bar** (`tools/selftests_all.ps1 -Exe ...akseq-itverify.exe`): every
  `--selftest-*` flag with its fixture, plus `--ui-strings` in `en` and `ja` with the two reports
  required to differ — see §3.1 for the measured table.

### 3.1 Selftest gate table

`tools/selftests_all.ps1 -Exe build-ui\ui\akseq-itverify.exe`, 2026-10-25: **16 run, 0 failed,
0 skipped**, exit 0.

| flag | exit | fixture | verdict |
|---|---|---|---|
| selftest-dividers | 0 | nothing | dividers self-test: PASS |
| selftest-ui | 0 | nothing | ui self-test: PASS |
| selftest-transport | 0 | a song | transport self-test: PASS |
| selftest-edit | 0 | a song | edit self-test: PASS |
| selftest-snes-modal | 0 | the FF6 ROM | snes modal self-test: PASS |
| selftest-reverb-bank | 0 | a replaced bank | reverb bank self-test: PASS |
| selftest-nes-import | 0 | a NES ROM | nes import self-test: PASS |
| selftest-songlist-preview | 0 | FF7/FF8/FF9 fixture folders | all families PASS, including `songlist preview it: ... peak=16574 ... PASS` |
| selftest-psx | 0 | FFAPSX/FF12PSF (CT optional) | `psx ctpsx: ... PASS` |
| selftest-individual | 0 | FF4/FF5/CT/FF9/FF7 fixture folders | individual: PASS |
| selftest-convert | 0 | a song | convert self-test: PASS |
| selftest-convert | 0 | the CT snapshot | convert self-test: PASS |
| selftest-song-tabs | 0 | the FF1/FF4 fixture ROMs | song tabs: PASS (2 cartridges/catalogues through both surfaces) |
| selftest-hex | 0 | the FF7 PSF + FF5 SPC folders | hex selftest: PASS |
| ui-strings-en | 0 | nothing | en resolved |
| ui-strings-ja | 0 | nothing | ja resolved (the script also requires the en/ja reports to differ — they did) |

## 4. Shipping

The canonical link and package are the same two commands every round uses, and they must succeed on
the canonical name before a change reaches the user:

```
pwsh -File tools\devbuild.ps1 -Target akseq-qt
pwsh -File tools\package_dist.ps1 -BuildDir build-ui
```

`dist\8Cetra\8Cetra.exe` is the binary the user runs (AGENTS §5); the packaged build is what is
verified there after packaging, not the build-tree exe.

## 5. Named limits

* **No Length value.** A `.it` module has no length tag and its wall-clock length depends on the
  order walk plus every tempo/speed change; the column stays blank rather than printing a guess.
* **The preview pays a full module import per click.** Measured 55 ms for the 142 KB
  `ff7ct1.it` on this machine; the cost is dominated by transcoding the module's samples into
  PSX-ADPCM, so a module with a large sample section costs proportionally more. There is no cache:
  a cache would need invalidation on file change to stay honest, and the other families' previews
  (FF8/FF9 bank synthesis, SPC snapshot decode) pay their own decode per click too.
* **The playback bank is the module's own;** docs/142 §10 records that 10 of the 553-module corpus
  exceed the 512 KiB playback budget — the import reports that and does not enforce it, so such a
  module previews exactly as it opens.
* **The folder list is a snapshot** taken when the surface refreshes, like every other format's rows;
  a file added while the dialog is open appears after the next refresh.
* **`.it` only.** The File card and the folder list accept `*.it`; `.mptm`, `.s3m`, `.xm`, `.mod`
  files are not listed or read (docs/138's scope decision). `.it~` backups are not rows.
* **The info column's track count and tempo come from a no-bank import**, which is the same
  timeline; if a future import option changed the track layout with the bank on, this helper would
  need the same option, and the preview (full import) is the authority.
