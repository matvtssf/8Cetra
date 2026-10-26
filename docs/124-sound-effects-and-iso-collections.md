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

## 124.5 The second ISO family: TOSE SNTp discs (FF6 PSX, Chrono Trigger PSX), 2026-10-26

The user, after the FF7 ISO shipped: "I really don't think our ISO support should only work on FF7." The
FF7-only reader is therefore gone as an architectural fact: `codec/psx/disc_image.{h,cpp}` owns the
ISO9660/sector/cue layer and each engine gets a detector on top of it. FF7 is one detector; the TOSE SNTp
games (FF6 PSX, Chrono Trigger PSX) are the second.

### What a Chrono Trigger PSX disc offers (measured on `CTPSX/iso/Chrono Trigger (Japan).bin`)

* `SND/CROBGM.BIN` (2,211,840 B): 102 `SNTp` song overlays.
* `SND/OMKBGM.BIN` (3,575,808 B): 97 more overlays.
* `SND/CHRONO.VB` (407,584 B): the sample payload, byte-identical to the `CTPSX/ct.psflib` payload.
* `ROM.BIN` (4,194,304 B, root): the Chrono Trigger SNES cartridge itself, left on the disc by Squaresoft -
  HiROM map mode 0x31, region 0x00 (Japan), valid checksum complement, header at 0xFFC0.
* 199 overlay blocks dedupe to **158 unique sequences**, of which **75** are byte-identical to the 75
  `CTPSX/*.psf` sequences; the other 83 are disc-only arrangements.

### The engine (`codec/psx/sntp_iso.{h,cpp}`, commit `bbaa308`)

* **Overlay predicate** (content, never a file name): descriptor `{u32 2, u32 0x0C, u32 seq_off}`, an `SNTp`
  bank at +0x0C whose 16-byte records fit before the sequence, and a sequence header `0x22`/`0x23`, 48 ppqn,
  1..64 tracks.
* **Naming**: SHA-256 over the sequence bytes with the trailing zero padding trimmed; the title comes from the
  generated table `codec/psx/psx_song_titles_generated.h` (75 CT + 79 FF6 entries, generated from the PSF
  fixtures by `tools/make_psx_song_titles.py`; only hashes and titles are committed).
* **Payload by content**: every overlay's per-song table yields sample start units; a candidate file is the
  payload when those starts resolve to PSDPCM block chains ending in END and the referenced bodies cover a
  large share of their span. Measured: `SND/CHRONO.VB` scores 81 % (320,384 of a 394,144-byte span; two
  divergent table entries are skipped), the best non-payload file on the disc scores 16 %, and the gate is the
  measured 60 % separation. No file name, offset or order is trusted.
* **Embedded cartridge**: only on a complete header (printable 21-byte title, known map mode, ROM-size byte
  consistent with the file, checksum complement XOR 0xFFFF, plausible reset vector), so a random file cannot
  pass. Its songs are listed through the EXISTING SNES driver registry (`akaoSnesDriverForRom` + `listSongs`),
  and CT is stamped `ct` exactly as a directly-opened CT cartridge is.
* **Decode**: the disc's overlay is placed at the game's overlay VMA, the disc's payload at `0x80180000`, and a
  minimal `SNTp` library bank at `0x801F8000` is synthesised around the payload; `importSntp` then produces the
  same `PsxImport` a `.minipsf` does - including the user's sample-body names by SHA-256. A change to the disc
  between scan and decode re-hashes the sequence and is refused rather than decoded as a wrong song.

### The UI (this round)

`openIsoDisc` is now a router: FF7 AKAO first, then the SNTp probe; neither claiming the image is one named
refusal. A claimed SNTp disc builds a **PAIRED catalogue** in `buildSntpIsoOffer`: for every SNES song the
embedded cartridge offers, its row is followed directly by the PSX conversion of the same title (pairing by
normalised title, titles marked ` (SNES)` / ` (PSX)`), with disc-only PSX rows after the pairs. That is the
user's "play the snes and the psx versions back to back" as one list position apart.

* A PSX row decodes through `decodeSntpDiscSong`, is written as a temporary self-contained PSF1, and handed to
  the ordinary `openSong` PSF path - so the import, instrument model, mapping rules, sample names and playback
  setup are the same code a real `.minipsf` runs. The temporary file is removed once the document is in memory.
* A SNES row puts the disc's extracted cartridge bytes (read at open time, never shipped) where `openSnesSong`
  expects `romBytes_`, with its song list and driver id, and loads through the existing ROM route. The SNES side
  of an A/B listen is therefore the cartridge's own decode.
* The Song List preview has a branch for both row families, running the same decode each open path runs.

### Verification

* `tests/sntp_iso.cpp` (fixture-backed, SKIP without `CTPSX/iso`): **38 checks, 0 failures** - probe, 73-file
  walk, 158/75/41 counts, payload `SND/CHRONO.VB` at 407,584 B, one embedded cartridge with its exact header
  facts, and decode of two titled songs plus an untitled overlay with the user's `tsax` name on record 0.
* The existing ROM path was separately verified against the extracted Japan ROM: it lists 95 SNES songs.
* UI runtime verification is recorded per commit; see the commit message body for the binary and the check.

### 124.5a Fixes after the first look at the paired list (2026-10-26, same day)

The user's report on the first working build: "PSX versions of songs are playing, SNES versions are playing
wrong samples and are outputting to FF9's driver when they should be targetting the CT SNES driver. Also
instead of using (SNES) can we please use (SFC/SNES)?"

* **The label is `(SFC/SNES)`**, and a paired PSX row is `(PSX)`, in the one catalogue that holds both.
* **The SFC row's target is its own driver, not the disc's PSX target.** An ISO catalogue's source driver is
  the disc's PlayStation id (`ctpsx`), whose configured default output target is FF9 (the earlier instruction
  for source-only PSX systems) - so the Song List's dropdown, and therefore a dropdown-driven PREVIEW of a
  cartridge row, converted it to the PlayStation target. A cartridge row now previews natively: the CT/FF6
  SNES writer, the S-DSP's eight voices, the source's own sample bank - exactly what opening the row plays.
  MEASURED with `--iso <cue> --iso-song N --report`: rows that open the embedded cartridge report
  `target bake target=ct source=ct`, while PSX rows correctly report `target=ff9 source=ctpsx`.
* **The Japan cartridge's samples are now the recorded slot map, not the address-ordered auto bank.**
  `buildSnesRomSlotBankForImport` used to refuse the WHOLE recorded map when one slot could not be built; the
  Japan Chrono Trigger ROM inside the disc matches the US song headers and track spans, but a few of its
  recorded slots decode to 16 frames (regional sample bytes differ). That one-slot failure sent EVERY program
  to the auto bank, i.e. every instrument played the wrong sample. The builder now maps the slots the image
  supplies and SKIPS the ones it cannot (a skipped program plays NO sample rather than a wrong one), and names
  the skips in its report. MEASURED on the extracted Japan ROM, song 1: the recorded bank now builds (71
  articulations from the matched snapshot) with `3 recorded slot(s) SKIPPED ... (last: slot 34 ... decodes to
  16 frames)`, where before it fell back to the 62-row auto bank with no program map.
  Tests: `tests/ct_snes.cpp` damages one recorded slot of the US cartridge and asserts the bank still builds
  with exactly that slot skipped and reported; `tests/sntp_iso.cpp` pins the same behaviour on the disc's own
  Japan ROM.
* **Opening a PSX row headlessly needed a real hand-off file.** The staged self-contained PSF1 now carries a
  minimal valid PS-X EXE header (`"PS-X EXE"` at offset 0) and is staged through the OS temp dir, then the
  app's cache/local-data dir, then the working directory - so a run that can only write inside its own tree
  still opens PSX rows instead of failing with a staging error. The file is deleted once the document is in
  memory.
* Verification: full `ctest --test-dir build-ui` - **186/186 passed**; `tests/sntp_iso.cpp` 38+ checks green
  (including the Japan ROM's recorded bank and its skipped slots); `tests/ct_snes.cpp` 512 checks green
  (509 before the new damaged-slot section).

REMAINING, stated rather than hidden: for a matched Japan-ROM song the few slots whose regional sample bytes
the recorded plan cannot describe now play SILENT instead of wrong. Mapping them needs a Japan-specific slot
plan (the cartridge's own runtime table, or a content join to the US fixture), which is the next research
step, not a rename. Disc sound-effect detection for these games is deferred by the user's own priority.
