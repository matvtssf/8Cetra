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
* **FIRST ATTEMPT AT THE JAPAN-CARTRIDGE SAMPLES (2026-10-26; superseded by 124.6).**
  `buildSnesRomSlotBankForImport` used to refuse the WHOLE recorded map when one slot could not be built, so
  every program fell back to the address-ordered auto bank -- the wrong sample for all of them. That round made
  the builder map the slots it could and SKIP the ones it could not. Its diagnosis (that a few regional
  sample bytes differed) turned out to be wrong: the payloads are all identical, only their ADDRESSES moved.
  The skip fallback remains as the honest failure mode for a genuinely absent sample, and the content join in
  124.6 now supplies every row of the Japan ROM.
  Tests: `tests/ct_snes.cpp` damages one recorded slot of the US cartridge and asserts exactly that slot is
  skipped and reported; `tests/sntp_iso.cpp` now pins the CONTENT JOIN on the disc's own Japan ROM instead.
* **Opening a PSX row headlessly needed a real hand-off file.** The staged self-contained PSF1 now carries a
  minimal valid PS-X EXE header (`"PS-X EXE"` at offset 0) and is staged through the OS temp dir, then the
  app's cache/local-data dir, then the working directory - so a run that can only write inside its own tree
  still opens PSX rows instead of failing with a staging error. The file is deleted once the document is in
  memory.
* Verification (that round): full `ctest --test-dir build-ui` - **186/186 passed**; `tests/sntp_iso.cpp` 38+
  checks green; `tests/ct_snes.cpp` 512 checks green. The 124.6 round re-measured the suite at the numbers in
  that section.

REMAINING before 124.6: for a matched Japan-ROM song the few slots whose regional sample bytes the recorded
plan could not describe played SILENT instead of wrong. That paragraph describes the 2026-10-26 state; 124.6
closes it (every row is now located by content; the only rows that can be silent are ones an image genuinely
does not hold, which the Japan disc has none of). Disc sound-effect detection for these games is still
deferred by the user's own priority.

## 124.6 The Japan cartridge's samples, loaded by content (2026-10-27)

The user, after the paired list shipped: *"When it scans, it does pull the SNES songs in (good), but it plays
everything with the wrong samples. I understand Square probably put in a slightly different ROM or it could be
the japanese version of the game, but we need it to load the correct samples per song please."* Both halves of
that guess are right, and 124.5a's diagnosis was not: the payloads do not differ, their ADDRESSES do.

### What the disc's Japan cartridge actually is (measured on `CTPSX/iso`, `ROM.BIN`)

Extracted from the disc's own ISO9660 tree and compared with the US fixture byte for byte:

* **76.04 %** of the 4,194,304 bytes are identical (3,189,457 bytes); the differences are elsewhere in the
  cartridge (text/graphics), not in the music.
* **all 1252 plan payloads are byte-identical**, and **1251 of them sit exactly 0x92 bytes lower** than the US
  record (`0x740B6 -> 0x74024`). The 1252nd is a 36-byte all-zero/0xFF edge sample whose bytes also occur at its
  recorded offset, so it resolves either way. The driver image and the whole music block moved with them
  (`0x724C5 -> 0x72433`, `0x7730D -> 0x7727B`), which is why the cartridge still probes, lists and decodes as
  `ct` (95 headers, same track spans for 80 of the 82 real songs).
* **the percussion array is translated differently again**: its 83 x 36-byte records sit at **0x7182B**
  (`-0x46`), and **81 of the 83 records are byte-identical** to the US array. The Japan cartridge's records
  81/82 carry other data (its array holds its 81 kits; the US dump pads record 82 empty and record 81 with a
  kit), so the song-indexed kit gate correctly refuses those two.
* **two Japan-only headers**: headers **81 and 82 carry the same 681-byte track region**, which matches no US
  plan row (the US plan's 81/82 are 1388/797 bytes) but is byte-identical to the snapshot
  `CTSNES/999 Unknown Fanfare.spc` -- the one capture that matched no US header. The index-keyed table can
  never describe it.

### The fix: join on content, and key the unmatched capture by its track

* `core/include/akseq/codec/snes/ct_rom_sample_fingerprints_generated.h` (new, generated by
  `tools/make_ct_rom_sample_fingerprints.py`, provenance-stamped): one FNV-1a 64 anchor (payload[0..16)) and
  one SHA-256[0..7] verifier per slot-plan row, one SHA-256[0..7] per percussion record, and a
  **content-keyed plan** for the Unknown Fanfare capture (its 15 rows' slot/loop/tuning/envelope plus its
  track-region SHA-256). **No game bytes are baked -- only hashes and plan numbers.**
* `play::buildSnesRomSlotBankForImport` now:
  * uses an INDEX plan only when its recorded `trackSpan` equals the image's song span (the US dump's path,
    unchanged and still scan-free);
  * otherwise looks up a content-keyed plan by the image's track-region SHA-256 (the Japan-only headers);
  * resolves every row by content: the recorded US offset is tried first and verified against the baked
    SHA-256; failing rows are found by ONE pass over the image with the FNV anchors and accepted only on a
    full SHA-256 match. A row the image genuinely lacks is SKIPPED and reported, never read from a guessed
    address;
  * sets `sourceBrrOffset` to the IMAGE's offset, so an export copies the bytes the image really holds;
  * locates the percussion array by its measured shape **and** by how many of its 83 records match the baked
    hashes -- the shape gate alone accepted a lookalike table at ROM 0x70E0B in the Japan image, whose records
    score 0/83, while the real array scores 81/83 there and 83/83 on the US dump;
  * titles the Japan-only headers from the content plan's capture, through the same track hash, so the song
    list reads `Unknown Fanfare` instead of a positional placeholder.
* The report keeps the US line unchanged and adds, for a moved image: the relocated-row count, the uniform
  offset when one is measured, the found percussion base, and (for a content-keyed song) the plan's track hash
  and title.

### Verification

* `tests/ct_snes.cpp` (fixtures): **519 checks, 0 failures** -- the fingerprint tables are index-aligned,
  non-zero and complete; the content plan holds the capture's 15 rows with one fingerprint and one envelope
  pair each and resolves only by its track hash; the damaged-slot check now asserts a genuinely absent payload
  is skipped, not read.
* `tests/sntp_iso.cpp` (the real disc): **55 checks, 0 failures** -- on the disc's own Japan ROM, song 1's
  bank builds with **no skipped row**, every one of its 11 rows reads the plan payload at `romOffset - 0x92`,
  the relocation is named (`uniform offset -0x92`), and all rows join the user's sample-name manifest. The
  Japan-only headers 81/82 build the content-keyed plan (`Unknown Fanfare`, **15 of 15 rows located by
  content**) and the song list titles both rows `Unknown Fanfare`.
* Full `ctest --test-dir build-ui`: **187/187 passed (404.24 s)**.
* The shipped-path measurements (below) are on `build-ui\ui\akseq-qt.exe` and, after packaging, on
  `dist\8Cetra\8Cetra.exe`.

### The shipped path, measured

```
--rom <Japan ROM extracted from the disc> --snes-song 24 --report
  snes-bank: CT ROM slot bank: 76 articulation(s) ... 13 recorded interior loop(s) ... 17 row(s) tuned ...
    9 resident row(s) ... 3 drum row(s) ... ; the image's samples are a REGIONAL RELOCATION of the recorded
    cartridge: 17 of 17 row(s) were located by content fingerprint ... (uniform offset -0x92); its percussion
    record array sits at ROM 0x7182B ...
  trackName: sfx / sfx / sfx / sfx / water / timpani / sfx / sfx     (identical to the US dump's song 24)
--rom <Japan ROM> --snes-song 81 --report
  snes import: rom song 81 'Unknown Fanfare' -> 8 track(s), 285 note(s)
  snes-bank: CT ROM slot bank: 72 articulation(s) from the content-keyed capture Unknown Fanfare ...
    this song's track region (SHA-256 0x3CCFDAFA77D67DD8) matches the content-keyed plan Unknown Fanfare ...
    15 of 15 row(s) were located by content fingerprint ...
```

Sweep of all 82 real songs on the Japan ROM: **80 build their recorded index plan relocated by content, 2
build the content-keyed plan, 0 fall back to the address-ordered auto bank** (before this round all 82 did).
The US cartridge keeps its byte-identical fast path: no scan, no relocation sentence, and its songs 81/82 stay
on their index plans. On the disc catalogue, `--iso` row 48 (`Fanfare 1 (SFC/SNES)`, target `ct`) opens with
the same track names as `--rom "CTSNES/Chrono Trigger (USA).sfc" --snes-song 27` (trumpet, trumpet, B3, B3, B3,
ebass, Drum 2: rsnare, Drum 7: kick).

### REMAINING, stated

* Disc sound-effect detection for these SNTp games is still deferred by the user's priority.
* The Japan cartridge's percussion records 81/82 are not kits, so a song at those indices would take no
  song-indexed kit; no matched song hits that case (the Unknown Fanfare capture strikes no percussion program).
* A future regional revision that changes sample BYTES (not only addresses) will still join any row whose
  SHA-256 matches, and skip (reported) any row that genuinely changed -- it cannot silently substitute.

### 124.6a The SFC/SNES rows' target: their own driver, not FF9 (2026-10-27, same round)

The user, after the samples were fixed: *"except the SFC/SNES music needs to target the Chrono Trigger snes
driver and not FF9 (that seems wrong anyway)."* The **load** was already right (124.5a): a cartridge row opens
natively and `--iso --iso-song N --report` shows `target bake target=ct source=ct`. What was still wrong was the
**Song List's per-row suggestion**, which is what a user reads before opening:

* `SongCatalog` now carries a per-row `sourceDriverId`; `buildSntpIsoOffer` stamps the SFC/SNES rows with the
  embedded cartridge's driver (`ct`) and leaves the PSX rows on the catalogue's own `ctpsx` (-> FF9).
* `SongListDialog::onRowChanged` and `updateCatalogInfoRow`, and `SongListPane`'s info column, resolve the
  suggestion and the DRIVER row through the row's own source first, then the catalogue's. Selecting an
  SFC/SNES row now suggests **CHRONO TRIGGER (V4-CT)**; selecting its PSX pair still suggests FF9, which is
  correct for the PlayStation side.

Pinned by the ISO block of `--selftest-song-tabs` (**PASS**): `song tabs iso target: PASS: SFC row suggests
ct (want ct); PSX row suggests ff9 (want ff9)`. The same run also exposed and fixed an unrelated empty-tab
false FAIL on a disc with zero detected effects (`effectsOk` counted a missing list widget as -1 rows); the CT
disc's 0-effect tab is now a legitimate PASS, and its full ISO line reads `253 music, 0 sound effects`.

### 124.6b Package and the clean-worktree gate (2026-10-27)

Packaged from a **clean worktree** detached at this round's fix commit `e969ef4` (the shared main tree was
carrying another agent's in-flight `akao_snes_v1.cpp` / `akao_bank.cpp` / `snes_gain.h` edits, which are NOT in
the package), with `tools/package_dist.ps1 -BuildDir build-ui`. That worktree's gates: full Release/Ninja build
with the fixtures junctioned in for the tests; **ctest 186/187** -- the single red test is
`ninspc_decode_audit`'s "`$00` is the End event" check, a pre-existing N-SPC item unrelated to this commit (the
same test is red in the shared tree before and after this round's changes); **every CT test is green**
(`ct_snes` 519 checks, `sntp_iso` 55); `selftests_all.ps1` 16/16; `--ui-strings` 261/261 in en and ja; zero
warnings in `ui/`. Artifact: `dist\8Cetra-e969ef4-win64.zip` (18.5 MB, 41 entries, sha256
`44A45276496E6E187F470A873A17CB2C4883D08A15F8A60C94BCF6481E7B90A0`), promoted into `dist\8Cetra`.

The **promoted** `dist\8Cetra\8Cetra.exe` was re-measured on this machine: `--iso <cue> --selftest-song-tabs`
PASS including `song tabs iso target: PASS: SFC row suggests ct (want ct); PSX row suggests ff9 (want ff9)`;
`--rom <Japan ROM> --snes-song 24 --report` prints the content-join relocation and the track names
`sfx/sfx/sfx/sfx/Drum 2: rsnare/timpani/...`; `--iso <cue> --iso-song 48 --report` shows
`target bake target=ct source=ct` and the same track names as the cartridge route. The zip's sha256 matches the
packaged file, and the package's own checks (isolated staging, launch screenshot, `--selftest-edit`,
`--selftest-ui`, ui-strings both locales) all passed.
