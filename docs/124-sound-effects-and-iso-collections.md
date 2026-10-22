# 124 — Music / Sound Effects tabs, and ISO sources (FF7 first)

**Status: IMPLEMENTED AND VERIFIED (2026-10-22). Commits `4d5d21e` (tabs, NES/SNES effects, FF7 disc
images, MCP-shutdown fix) and `26b6237` (SNES resident-SFX playback bank).** This document fixed the shape
before code so four workstreams could proceed in parallel without guessing at each other's interfaces;
section numbers are referenced by the code comments, and the evidence documents are `docs/125` (FF7 disc
images), `docs/126` (NES effects) and `docs/127` (SNES effects). The verification record is in `docs/STATE.md`
("The Music / Sound Effects tabs and ISO sources round").

## 124.0 The request

The user, 2026-10-22:

> "Please add 2 tabs in both of the song lists (the modal and the sidebar tab). One tab will be for music, the
> other tab will be for sound effects.
>
> We will limit it to ROMs and ISOs (ISOs is not yet supported)
>
> This prompt will add support for:
> - detecting sound effects in FF1, 2, 3 NES, 4, 5, 6 SNES
> - Please add for detecing and extracting music from ISOs. Start with FF7's ISO and we will work on FF8 and 9
>   later.
> - Once FF7's ISO is supported, please add sound effect detection
>
> Sound effects should be openable in the sequencer and treated the same way as a music sequence."

Two surfaces exist — `SongListDialog` (the modal opened after a source is loaded) and `SongListPane` (the
sidebar Song List tab). Both grow the same two-tab presentation.

## 124.1 Decisions

* **D1 — the tabs are a property of ROM and ISO sources, not folder sources.** The folder list (a directory of
  `.psf` / `.minipsf` files) has no sound-effect source and keeps its single list exactly as it is. The user's
  "limit it to ROMs and ISOs" is read as "the tabbed collection lists are for ROMs and ISOs": a ROM lists its
  songs and its sound effects; an ISO lists its disc's music and sound effects. Folder mode is untouched.
* **D2 — one catalogue type for every family.** `core/include/akseq/collection/song_catalog.h` defines
  `collection::SongKind` (`Music`, `SoundEffect`) and `collection::CatalogSong`; a collection is two vectors
  (`music`, `soundEffects`). The row a list shows carries `sourceIndex`, the family's own handle that its
  `decode*` function takes back. The UI never knows what an index means.
* **D3 — a sound effect decodes into the SAME result type as a song.** NES sound effects decode to
  `codec::nes::NesRomSong` (the music import's own result: sequence + tallies + per-voice ADSR), SNES sound
  effects to `codec::akao::Sequence` through the existing `SnesImportDriver` contract, FF7 disc sound effects
  to the same decoded document the FF7 disc music path returns. The shell then opens a sound effect through
  the same downstream path as a song (player, pianoroll, effects, export), which is what "treated the same way"
  means.
* **D4 — ISO support is structural, not filename-hardcoded.** `codec::psx::ff7_iso` reads ISO9660 disc images
  (`.iso` and raw-2352 `.bin`/`.img`, `.cue` track 1). FF7 is identified from the disc's own content
  (`SOUND/INSTR.ALL` + `SOUND/INSTR.DAT`, the PS-X EXE, module directories). Music is discovered by scanning the
  disc's own files for valid AKAO sequence headers, validated by decoding, deduplicated by sequence id; the
  AKAO header's id is mapped to the game's own music number/title. That is layout-independent and therefore
  survives regional/disc revisions, which hardcoded sector numbers would not.
* **D5 — nothing copyrighted is shipped.** The reader extracts from the user's own disc image. Tests build
  synthetic ISO9660 images in memory from the gitignored `FF7PSF/` fixture (whose minipsf programs are the
  AKAO sequences at file offset `0x800`, a PS-X EXE text at load VMA `0x801d0000` — measured this round), so
  the pipeline is testable without a disc.
* **D6 — real-disc verification is stated honestly.** No FF7 ISO exists in this workspace. The synthetic-ISO
  test proves the reader, the scan, the decode and the bank path; a real retail ISO run must be reported as
  pending the user's image if one is not supplied.
* **D7 — the collection types live in their own include directory.** `akseq/collection/` is data-only (no
  I/O, no Qt). `core/CMakeLists.txt` is OWNED BY THE LEAD this round: agents add source files, the Lead
  registers them (the file is also being edited by the concurrent FF10/PS2 work, so parallel edits are banned).

## 124.2 Workstreams and file ownership

| # | Workstream | Files it owns |
|---|---|---|
| W1 | UI: two tabs in both song lists | `ui/song_list_pane.*`, `ui/song_list_dialog.*`, new `ui/song_list_tabs.*` |
| W2 | NES sound effects FF1/2/3 | `core/include/akseq/codec/nes/nes_sfx.h`, `core/src/codec/nes/nes_sfx.cpp`, `tests/nes_sfx.cpp` |
| W3 | SNES sound effects FF4/5/6 | `akao_snes_import_driver.h`'s SFX members + `core/src/codec/snes/*sound_effect*` / per-driver files, `tests/snes_sfx.cpp` |
| W4 | FF7 ISO music then sound effects | `core/include/akseq/codec/psx/ff7_iso.h`, `core/src/codec/psx/ff7_iso*.cpp`, an ISO9660 module under `core/src/codec/psx/`, `tests/ff7_iso.cpp` |
| W5 | Integration: shell open/load/preview paths, locales, CMake, verification, commits | `ui/shell.cpp`, `ui/io_dialogs.*`, `ui/song_list_filter.h`, `locales/*`, `core/CMakeLists.txt`, `tests/CMakeLists.txt`, `docs/*` |

The concurrent FF10/PS2 work owns `core/{include,src}/akseq/codec/ps2/`, `tests/ffx_import.cpp` and has
uncommitted edits in `ui/shell.cpp`, `ui/song_list_pane.cpp`, `locales/*`, `core/CMakeLists.txt`,
`tests/CMakeLists.txt`. Those edits are PRESERVED, not reverted; commits stage explicit paths and name any
foreign in-flight file included.

## 124.3 Sound-effect sources, as leads stand today

These are documented starting points, not conclusions; each workstream must verify before it claims detection.

* **FF2 (NES)** — five sound effects ride in the music track table as non-looping tracks (indices 2, 8, 9,
  `$14`, `$1E`), and a raw-register SFX mini-driver in bank `$05` (`$BA00–$BB5E`) runs square 2 + noise from
  33 scripts (docs/37 §1). The mini-driver scripts are register writes, not music commands; landing them as
  sequences needs a documented translation.
* **FF3 (NES)** — sound effects use a nearly identical format to the music stream, on square 2 + noise only at
  a fixed 150 BPM, and live in bank `$36`; 97 SFX table entries are reported (docs/38 §1, [Q §track tables]).
* **FF1 (NES)** — percussion and some sound effects are ad-hoc code outside the music engine
  (`bank_0F.asm` in the FF1 disassembly, docs/36 §1/§2). Detection must find data or code the engine actually
  plays; a code-only SFX cannot be claimed as detected.
* **FF4/FF5/FF6 (SNES)** — the AKAO SNES drivers have sound-effect machinery and the games' ROMs carry
  resident SFX sample rows; the sequence side `E9/EA JumpToSfxLo/Hi` exists in FF6's command table (docs/49
  §8). Finding the actual SFX sequence data/table in each cartridge is W3's research task; the `.spc`
  fixture sets' `99*`/`999*` captures may be an oracle.
* **FF7 (ISO)** — the disc's `SOUND/` holds `INSTR.ALL`/`INSTR.DAT` (+ INSTR2) which build the playback bank;
  music sequences are AKAO blobs embedded in game modules (fields/battle/world/minigames — FF7 flat wiki
  `FF7/PSX/Sound/AKAO_sequence`), each with a 16-byte `AKAO` header carrying the game's music number. The minipsf
  fixture set gives 90 (id, title) pairs, which become the disc scan's title table. Sound effects are W4's
  research task after the music path lands.

## 124.4 Verification bar for this round

* `ctest --test-dir build-ui` — every test, the new `gate_`-style checks included, green; `--selftest-*` all
  exit 0; `--ui-strings` resolves in `en` and `ja`; zero warnings in `ui/`.
* The two-tab lists are exercised through the shipped widgets (`clickPreviewForCheck`-style hooks for the
  headless selftest, not by calling shell slots directly), and screenshots are looked at.
* An ISO test builds a synthetic FF7 disc from `FF7PSF/` and asserts: probe identifies it, music entries are
  found with the fixture's ids/titles, dedupe holds, decode returns tracks/notes, and the bank builds from the
  disc's own INSTR files.
* Every claim of "detected" names the ROM/file offset and the count, and a test pins it.
