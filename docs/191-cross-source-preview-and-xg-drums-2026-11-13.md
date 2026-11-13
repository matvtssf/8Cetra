# 191 — Cross-source Song List preview (Zelda music in the XGPSX folder) and the Xenogears drum collapse (2026-11-13)

**Status: executed and verified.** Two user reports, both fixed in this round; the XG driver audit the user asked
for found the drum defect's real cause and the documentation sentence that had caused it.

The user's report, verbatim:

> "ok odd. I loaded the Zelda N64 rom to test music and then decided we needed to audit the Xenogears Square
> SMD/WDS output driver, and when I load the folder for XGPSX, I'm hearing zelda music.. lol If I close and
> reopen it plays the XGPSX music.
>
> Fix that, and then we need to audit the Xenogears driver.
>
> It sounds like drums are not playing for Xenogears, and I thought there was an envelope issue but it's more
> like say for "The Stage is Set", #6 bank 38 program 10 is playing for all the drums"

Evidence layout: `scratch/xg-drums/` (the audit's probe scripts and corpus output), `scratch/lead-xg/` (this
round's renders, the deliberate-break logs and the saved pre-break sources).

---

## 191.1 The Song List preview auditioned the LOADED SESSION's catalogue, not the dialog's rows

**Symptom.** After a Zelda N64 source was loaded, opening the XGPSX folder and clicking a row played Zelda
music; after an application restart the same click played the XGPSX file.

**Root cause.** `MainWindow::previewPlaySong` dispatched its branches on the loaded SESSION
(`isNesRomOpen()`, `isN64SetOpen()`, `snesSongs_`, `isIsoDiscOpen()`) and only then fell through to the
folder-file branch. While a Song List dialog is open its `songSelected` signal carries a row number **of the
dialog's own list**, but the session branches ignored that: with a Zelda N64 set open, a Folder dialog over
`XGPSX` sent row *N* into `n64Songs_[N]` and auditioned the N64 set's song. A restart has no N64 session, so
the same click took the folder branch and previewed the right file (docs/47's preview design, docs/119 §2).

**Fix.** The open dialog's own `Mode` now decides the row family (`SongListDialog::mode()`, new accessor):
each session-keyed branch runs only when no dialog is open (the Songs tab, which lists the session's own
catalogue) or when the open dialog is that family. A Folder list therefore always previews its own files.
Files: `ui/song_list_dialog.h`, `ui/shell.cpp` (`previewPlaySong`).

**Also fixed in the same funnel:** `songDisplayTitle_` outlived a cross-source load. After N64 -> XGPSX,
`akseq_status.display_name` still said `01 Title Theme` while path/format/driver/bank were all XG (a fresh
XG load names its own path). The PSF route now clears the title at the document-install point, so a previous
source's title cannot describe a document it does not own. File: `ui/shell.cpp` (`openSong`).

**Verification (which binary, which check, what the check would do without the change).**
On `build-ui\ui\akseq-qt.exe` built from the fixed sources:
`--selftest-songlist-preview` exits 0 and the new case reports

```
songlist preview n64-session-folder: row=18 xgBpm=150.508 n64RowBpm=100.001 folderRowBpm=150.508
PASS: a folder row over an N64 session previews the XGPSX file
```

`xgBpm` is measured through the shipping open path first (not a doc constant); `n64RowBpm=100.001` is the
N64 branch's own output for the same row, i.e. the old dispatch's answer. The deliberately broken build
(dispatch restored to session-only) reported `folderRowBpm=0.000` and the check exited 1, so the pin fails
without the fix. Over MCP, `akseq_load_song` of `XGPSX/119 Stage of Death.psf` after the Zelda N64 source now
reports `display_name = .../XGPSX/119 Stage of Death.psf`.

---

## 191.2 Xenogears drums: every kit hit played the kit's LAST record

**Symptom.** "Drums are not playing for Xenogears ... #6 bank 38 program 10 is playing for all the drums".
The drum track was sounding, but every drum piece was the same sample: bank 38 program 10.

**Root cause.** `core/src/codec/smd/smd_import.cpp` read the SMD percussion table as a **position-indexed**
array: `entry = min(event.velocity, records.size() - 1)` in the program-order walker and again in the
conversion walker, and the drum-kit bake stored `drum.key = record position`. The XG driver indexes its kit
by the **note KEY**, not by a position and not by the status byte:

* loader `0x8003B0AC` stores each 5-byte record at `runtime_table + record.note*4`;
* the percussion note-on `0x8003CC84` reads `runtime_table + key*4`; `0x8003CC90` masks and shifts `$a2`, and
  `$a2` is set by the note handler to `octave*12 + data/19` — the note's KEY (velocity is stored separately).

With a status byte of 32..120 and a 4-record kit, `min(velocity, 3)` is `3` for every hit: all 749 percussion
notes of `119 Stage of Death` became record 4 of 4 = bank 38 instrument **10**, exactly the user's words. The
same collapse exists in all 23 kit songs (e.g. 104: 931 notes -> bank 33 program 14; 209: 1373 -> bank 38
program 10; 216: 2307 -> bank 68 program 5).

**Why the code was wrong: the design record was wrong.** docs/118 §7.10 claimed "a note's status byte
(velocity) indexes the drum table", citing a synthetic-trace measurement whose notes used KEYS 60..67 — a
range 119's kit (records at notes 50/52/53/55) does not contain. Those notes read the table's zeroed slot
(instrument 0, pitch 0, volume 0), which is why they all produced the same SSA/PITCH: evidence of the zeroed
slot, not of velocity selection. docs/118 §6.3 already said the loader indexes by the record's note byte; the
two sentences contradicted each other and the implementation followed the wrong one. docs/118 §6.2/§6.3/§7.10
and §U-6, and docs/119 §2, are corrected in this round with the disassembly addresses and the re-measurement.

**Fix.** Both walkers select the record whose `note` byte equals the note's KEY
(`percussionRecordFor(percussion, event.key)`, one documented helper). A key the kit has no record for reads
the driver's zeroed slot: the note is still emitted — the model's note count is a contract — but silent
(key 0, expression 0, previous art), counted in `percussionUnmatched`, never clamped onto another drum. The
bake stores `drum.key = record.note`. Two new stats (`percussionPrograms`, `percussionUnmatched`) and a report
line make the mapping visible: `percussion: 4-record kit keyed by note [50->7, 52->9, 53->6, 55->10];
749 note(s) selected 4 distinct baked program(s)`.

**Another theory, refuted in this round.** The first fix attempt selected the record by the status byte
(the docs' sentence) instead of by position; on 119 that matched only 56/749 notes and would have dropped 693
notes from the model. The corpus measurement and the disassembly above refuted it before it was committed;
the tests now pin the KEY law so neither wrong selector can return.

**Verification (measured through the shipping importer and by falsification).**

| check | fixed build | deliberately broken build (old positional read) |
|---|---|---|
| `tests/xg_import` (with `AKSEQ_XGPSX_DIR=XGPSX`) | **358 checks, 0 failures**, exit 0 | **exit 1, 24 FAILs** (incl. `FAIL distinct kit-record programs (not one for every drum): 119`, `FAIL model program count: 119`, `FAIL the key with no kit record is counted, not folded onto one`) |
| `psfinfo --xg-import XGPSX/119` | 11 articulations / 11 samples / 149008 bytes; kit line says **4 distinct baked program(s)** | 8 articulations / 8 samples / 110240 bytes; **749 note(s) selected 1 distinct baked program(s)** |
| corpus (46 files) | 23 kit songs, 147 records, **19,425** percussion notes, only **2** keys without a record (one each in 108a/108b, key 76 -> silent key-on) | every kit collapses to its last record |
| `psfinfo --xg-render` 119 (10 s) | peak 7047, RMS 1107 (renders through the real Player and the song's own WDS bank) | — |

The tests are `tests/xg_import.cpp`'s new fixture-free percussion regression (a 3-instrument WDS bank, a
3-record kit at notes 48/50/52, one unmatched key 51; pins keys/expressions/program switches/unmatched counts
that the old positional read fails) plus corpus census and per-song pins (119: 749 notes / 0 unmatched /
4 distinct programs / 11 model programs; 104: 931/6; 209: 1373/4; 125: 1459/5; 216: 2307/9; 108a/b: 382/1/3).

---

## 191.3 What was deliberately NOT changed, and why

* **FF8's `210 The Stage is Set` is not this defect and not this engine.** It imports through
  `akao_ff8_import.cpp`, which indexes FF8's own drum set by the written key (1440 baked drum notes);
  `--ff8-import` confirms it. The user's title referred to the XG battle theme `119 Stage of Death`
  ("battle1"), the only set where "#6 bank 38 program 10" can exist (bank 38 is XG's shared WDS bank).
* **No ADSR/envelope defect was found** on XG non-drum tracks. WDS rate/mode words compose into
  `PsxArtSpec.adsr1/adsr2` and reach the Player as the articulation's per-note default; the user's "envelope
  issue" was the drum collapse giving every drum one instrument's envelope and sample.
* **The unmatched-key slot is inferred zeroed, not directly traced.** docs/118 §7.10's constant-SSA/volume-0
  capture is the evidence; only 2 notes in the whole corpus use a key with no record and both are modelled
  as named silent key-ons.

## 191.4 Files changed

* `core/src/codec/smd/smd_import.cpp`, `core/include/akseq/codec/smd/smd_import.h` — KEY selector in both
  walkers, silent unmatched key-on, `drum.key = record.note`, `percussionPrograms`/`percussionUnmatched`,
  kit report line.
* `tests/xg_import.cpp` — synchronized percussion regression + corpus/per-song pins (contributed by the
  `xg-drums` audit, reviewed and run here).
* `ui/shell.cpp`, `ui/song_list_dialog.h` — dialog-mode preview dispatch, title reset at the PSF install point,
  and the pinned `--selftest-songlist-preview` case.
* `docs/118-smd-wds-fft-engine.md`, `docs/119-xg-input-driver.md` — corrected percussion-selector law with the
  disassembly addresses and the zeroed-slot explanation; this file added to the index by the owner of
  `docs/README.md` (COORD: that file is claimed by the hub-playback-rework row; this round did not edit it).

**Open:** the packaging step (`tools/package_dist.ps1 -BuildDir build-ui`) so `dist\8Cetra\8Cetra.exe` carries
both fixes; the README index entry needs the README owner's row to clear first.
