# 94 — Chrono Trigger's modified AKAO SNES V4 driver (the "V4-CT" variant)

Snapshot: 2026-10-19. Companion to `docs/49` (FF6/V4), `docs/50` (V4 effects) and `docs/77` (the
per-driver effect matrix). Files: `core/src/codec/snes/akao_snes_v4.cpp` (+ header/rom/convert),
`core/src/codec/snes/ff6_spc_encode.cpp`, `core/src/play/snes_auto_bank.cpp`, `ui/shell.cpp`
(`MainWindow::openV4Spc`), `tests/ct_snes.cpp`.

## 1. The report and the diagnosis

The user, 2026-10-19:

> Chrono Trigger's soundtrack (should be supported, though it must be using a weird modified version of
> the Akao driver from FF6 because it can't open the samples properly). Please get Chrono Trigger opened.
> If it's a different version of Akao driver then we need to add support for it. We'll need to also make
> an instrument definition for it too but I will do that later.

Measured before any change:

* every `CTSNES/*.spc` was refused by the Open modal's `.spc` route with *"does not look like an FF4 or
  FF5 sound snapshot"* — the route knew FF4 (V1) and FF5 (V3) only;
* the CT cartridge (`CTSNES/Chrono Trigger (USA).sfc`) listed and decoded its songs, but with FF6's
  command-length table: CT's driver is a **rearranged AKAO SNES V4**, and on the four opcodes where the
  two tables differ that walk desynchronises (`$F9`..`$FD`). The CT ROM import could not see this because
  the table read failed its content check and fell back to FF6's documented table.
* the samples did not import correctly on the ROM path for the same reason the user named ("we'll need
  to make an instrument definition"): V4's `$DC` operand is an SRC slot whose sample is built at run
  time. The **snapshot** route can prove that map, because the song's loaded DIR page is in the file.

## 2. The driver, measured (fixtures: the CT cartridge + 92 CT `.spc` rips)

### 2.1 Static tables, by offset from the driver's ARAM base `$0200`

| table | CT | FF6 | measured at |
|---|---|---|---|
| note ladder (14 bytes) | `+$1BB3` (ARAM `$1DB3`) | `+$15D1` (`$17D1`) | CT ROM `0x74078`; 91 SPCs `$1DB3`, one `$1D9B` |
| pitch table (12×u16) | `+$1B6D` (`$1D6D`) | `+$158F` (`$178F`) | CT ROM `0x74032`; SPC `$1D6D` |
| command lengths (60 bytes) | `+$13CC` (`$15CC`) | `+$16F9` (`$18F9`) | CT ROM `0x73891`; SPC `$15CC` |

The ladder and pitch table are **byte-identical** to FF6's, which is why the same walk serves both; only
the command-length table differs. The CT cartridge's driver base is ROM `0x0724C5` (found by the ladder's
position and proven by the two other tables' content), and the one `.spc` whose tables sit `$18` lower is
located the same way — the offsets are relative, so a moved image is still read.

### 2.2 The four changed commands

| opcode | FF6 (V4) | CT (V4-CT) | operand bytes |
|---|---|---|---|
| `$F9` | IncCpuSharedCounter, len 0 | **CpuControlledSetValue**, len 1 | value for the CPU jump |
| `$FA` | ZeroCpuSharedCounter, len 0 | **CpuControlledJumpV2**, len 3 | selector (`& $0F`) + u16 destination |
| `$FB` | IgnoreMasterVolume, len 0 | **PercussionOn**, len 0 | — |
| `$FC` | CpuControlledJump, len 2 | **PercussionOff**, len 0 | — |
| `$FD` | End, len 0 | **VolumeAlt**, len 1 | volume, masked to `$7F` |

This table was read from the cartridge (`0x73891`, 60 bytes) and confirmed at ARAM `$15CC` in all 92
ripped snapshots. VGMTrans' `AKAOSNES_V4_CT` map is the reference implementation's reading of the same
driver, and its names are used here (`VGMTrans` is zlib-licensed; no code was copied).

The `$FA` jump is **not followed**: like FF6's `$FC`, whether it branches depends on a value the GAME CPU
writes, and VGMTrans' CT model does not follow it either. The track continues linearly and the command is
counted in the conversion diagnostics. `$FB`/`$FC` are carried as the track's **final percussion state**:
a track that ends in percussion mode is marked `VoiceKind::Percussion` in the model. The percussion
**table** that would re-key its notes is part of the instrument definition the user will write later, so
that mapping is deliberately not invented (see §6).

### 2.3 Tempo

CT's driver starts timer 0 with `$2A` (FF6: `$27`) **and** scales every `$F0` operand by `+20/256` inside
the driver (`newTempo += (newTempo * 0x14) >> 8`). Both are applied in `ff6BpmForTempoOperand(operand,
variant)`:

```
CT:  BPM = 60000000 / (48 * 125 * 0x2A) * (scaledOperand / 256),  scaledOperand = op + (op*0x14 >> 8)
```

The two changes nearly cancel, which is why the same operand sounds at the same tempo as on FF6.
Measured against the oracle: `102 Chrono Trigger.spc`'s first `$F0` operand is 130, scaled to 140, and
gives **130.21 BPM** — exactly the tempo VGMTrans writes into its MIDI for that file.

### 2.4 Where the song lives

* **CT snapshot:** the driver's sequence-init immediate is `e8 24 8d 20 9a 00 da 00` (A = `#$24`,
  Y = `#$20` → ARAM `$2024`), at ARAM `$0C96` in 91 rips and `$0C99` in one. The V4 header is at
  `$2000`, the track region at `$2024`. (FF6: `$1C00`/`$1C24`, immediate at the fixed `$0ACD`.)
* **CT cartridge:** the same V4 headers the format stores in the ROM; the project's existing generic V4
  scan finds **95** of them in `Chrono Trigger (USA).sfc`.

### 2.5 The sample map and the per-slot tuning

V4's `$DC` operand is the S-DSP's **SRC slot**. A snapshot holds the directory the hardware read
(`DIR` = `$1E` → ARAM `$1E00`), so the snapshot route can state `PROGRAM == SLOT` as a reading rather than
a guess. For `102 Chrono Trigger.spc` that is slots `0..39` (17 loaded samples; the song itself names
slots 32..36) — and the song's track data is byte-identical to CT ROM song index 24.

The game's **per-slot tuning words** are also in the snapshot: the driver's instrument loader (found by
its own bytes at ARAM `$1AD2`, `$1ABA` in the shifted rip) copies a two-byte word per slot from ARAM
`$1F00`. The law is the format's, already implemented for FF5/FF6 (`akaoSnesTuningFromWord`): a word
gives a pitch scale `1 + low/256 + high/65536`, hence `unityKey = 69 - 12*log2(scale)` with the fraction
in cents. The slot bank applies it per row, then folds the row's stored-rate offset exactly as the FF6
bank does.

THE SAME FINDER SERVES FF6'S SNAPSHOTS, because the two loaders differ only in their destination pages
(FF6's word/ADSR pages are ARAM `$1A00`/`$1A80`; CT's are `$1F00`/`$1F80`). So the `.spc` route's V4
branch also opens a bare FF6 snapshot, with `PROGRAM == SLOT` and its own tuning: `316 The Prelude.spc`
opens as 8 tracks / 13-articulation slot bank with **13/13 rows tuned from ARAM `$1A00`**, which is the
same per-slot table `ff6_tuning_generated.h` records for the cartridge. That is a by-product of the CT
work rather than its target, and it is reported by the same `spc-bank:` line.

#### 2.5.1 The cartridge route's slot map (2026-10-20)

The `.spc` route above is an ORACLE the cartridge does not contain. A CT song opened from the ROM played
the WRONG samples for exactly that reason: `$DC`'s operand is the S-DSP SRCN slot, the cartridge holds the
sample BYTES, and the per-song loader state that says which slot each sample sat in is runtime state. The
generic auto bank orders its rows by ROM ADDRESS, so `Player::resolveProgram`'s `program % 62` resolved
program 33 to address-order row 33 -- a different sample. It also had to CHOOSE the 30 loop starts (a
packed record carries the loop flag, not the point), had no per-slot tuning words and no resident slot-16
PWM row.

The snapshots supply the missing table, and the two sources are provably the same music:

* **The match.** The ROM's V4 header scan finds **95** headers. **82** are the game's songs (indices
  1..82); index 0 and 83..94 are mis-shaped false positives (a stray 2977-byte candidate and twelve
  near-64-KiB span wraparounds), kept as placeholders so an index means the same thing everywhere. Those
  82 match a snapshot for **90 (song, snapshot) pairs**: 89 carry a byte-identical track region and one
  -- song 50 with `314 Last Battle.spc` -- differs in exactly eight relocated 2-byte absolute pointers (16
  changing bytes, each the ROM word plus the constant delta `0x8015`). The two snapshot files that match
  no ROM song are `999 Ozzie Laugh.spc` (an SFX dump with an empty song region) and
  `999 Unknown Fanfare.spc`.
* **The canonical capture.** Several songs have duplicate captures (`102 Chrono Trigger` and
  `102 Chrono Trigger (Looped)`, `205 Lavos' Theme` and `(Extended)`, `204 People Without Hope` and
  `(Variant 1/2)`, `216 Underground Sewer` and `(No Water)`, `999 Lavos Stirs` and `(Faster)`). The
  generator picks one deterministically: prefer an ID666 title without "(Looped)", then a title with NO
  parentheses (the game's own name, not a ripper's annotation), then a filename without the "999" prefix,
  then the smallest filename. If every capture is annotated the second step is skipped and the choice is
  recorded as `annotated-fallback` -- measured for exactly the Blackbird pair, whose real track names are
  `Blackbird (Inside)`/`(Outside)`.
* **The plan.** For each canonical capture, its live DIR (register `$5D`) is walked under the same rules
  the `.spc` import uses (9-byte BRR blocks to the END flag, echo-ring entries rejected, one row per
  distinct start, the longest packed chain). Each chain row records: the slot, the payload's cartridge
  byte range (the 62 packed records at ROM `0x7730D..0xA8ACC`, first record `0x7730D`/first payload
  `0x7730F`, 202,563 payload bytes -- or the byte-identical resident copy elsewhere, the driver's run at
  `0x740B6`), the loop point as a BRR BYTE offset, and the raw per-slot tuning word from ARAM `$1F00`.
* **The totals.** **1252** plan rows over the 82 songs: 749 resident (cartridge bytes outside the packed
  record bank), 868 looped. Exactly **7 rows / 7 songs** are OMITTED because the payload appears nowhere in
  the cartridge (songs 1/11/17/21/23/39/75 -- the 18-byte `ef288a58...` and 9-byte `475b01d4...` runtime
  edge samples). **9 rows** in 8 songs are DROPPED by the shared import floor (brrBytes < 18, i.e. one
  9-byte block = 16 frames < `kAutoMinPcmSamples` 32) -- the `.spc` route drops them too, so keeping them
  in the plan would break parity.
* **Tuning and PWM.** All 92 captures name tuning table ARAM `$1F00` (the loader is at `$1AD2` in 91 and
  at `$1ABA` in the `$18`-shifted 314 rip, whose immediate still names `$1F00`); the plan bakes the word
  per row. The resident PWM pulse passes the slot-16 test in **92/92** captures (DIR slot 16 -> `$1DC2`, or
  `$1DAA` in 314).
* **Tooling.** `tools/make_ct_rom_slot_map.py` regenerates both this table and the titles (2.5.2) from
  `CTSNES/Chrono Trigger (USA).sfc` + the 92 snapshots, hard-fails on every census drift, and cross-checks
  every row against `CTSNES/sample_library.json` (sha256 identity, equal payload length, and the library's
  per-snapshot `slotsBySong` set). Its output is committed as
  `codec/snes/ct_rom_slot_map_generated.h` (`kCtRomSongPlans[95]` + `kCtRomSlotSamples[1252]`) and stamped
  by `tools/check_generated_provenance.py`. The 7 whole-row omissions and the 9 floor drops are named in
  the header prose and in the tool's report, not hidden.

Song 24 is the measured example: 17 sample rows, SRCN slots 0..39, span 2793, 13 recorded interior loops (12
sample rows + the PWM row's loop at byte 9), 17/17 rows tuned, 9 resident rows, 1 PWM row -- 18 sample rows,
exactly the `.spc` route's 18. (After the driver-audio round of 2026-10-20 the bank also carries the song's
percussion kit: song 24 becomes 22 rows -- 17 samples + PWM + 3 kit drums + 1 silent hole row -- and the
parity test compares all 22; sections 6B and 4.2.) `play::buildSnesRomSlotBankForImport(rom, songIndex)`
builds the bank from the plan (the per-row transcode is the SAME `transcodeSnesBrrSample` the `.spc` slot
bank calls, with the recorded loop start kept), applies `snesTuningKeyForWord`, names rows like the `.spc`
route and appends the shared PWM row. `programMap[slot] = row` and `programMapIsPerSong = false`. The plan's
`trackSpan` is an INDEX gate, not a dump check since 2026-10-27 (docs/124 section 124.6): when the image's song
does not match the index plan's span, the bank builder now (a) tries a content-keyed plan for the track region's
SHA-256 (the Japan register's "Unknown Fanfare" headers) and (b) otherwise resolves each recorded row by CONTENT
(baked FNV anchor + SHA-256 verifier) so a regional revision that moved the same bytes -- the Japan cartridge on
the CT PSX disc, whose payloads are all byte-identical 0x92 bytes lower -- plays the right samples instead of
reading the US offsets. Only a row the image genuinely does not hold is skipped, with a named reason. `ui/shell.cpp`
passes the ROM song index at all
three bank sites (open, Song List preview, mapping-dialog photo), and the report prints the slot-bank line
instead of the auto bank's "NO program->sample map" sentence; a header with no matched snapshot keeps the
auto bank and says why.

#### 2.5.2 The song titles (2026-10-20)

The V4 cartridge names no songs (`Ff6RomSong::title` is ""), so `ff6ListSongs` fell back to
`ff6DiscoveredTitle` -- `Song %02zu (ROM 0x%06X)` -- and the Song List showed 95 positional placeholders.
A title is a CLAIM, and the snapshots carry the game's own: the canonical capture's ID666 title (bytes
`0x2E..0x4D` of the `.spc` container). The generator bakes `ct_rom_song_titles_generated.h`
(`kCtRomSongTitles[95]`, empty for the 13 placeholders, plus the canonical snapshot filename per song), and
`ff6ListSongs` uses it only when the image probes as CT's V4-CT variant AND the same matched plan + track
span the bank uses proves the index is that song -- so a patched dump keeps the honest placeholder rather
than another header's name. Measured: **82 non-empty, unique titles** (the only parentheses left are the
Blackbird pair); song 24 reads `Chrono Trigger` = `102 Chrono Trigger.spc`'s ID666 title. The 13 unmatched
headers keep `Song NN (ROM 0x...)` and the generator's report says which they are and why.

## 3. Implementation

* `Ff6Variant { FinalFantasy6, ChronoTrigger }` is carried by `Ff6DecodeOptions` and recorded on
  `Ff6Song`; the decoder selects the variant's table offsets, compares the read tables against the
  variant's documented copy, and implements the four CT command meanings and the percussion state.
* `probeFf6Rom` identifies the variant from the tables' **positions and content** (FF6 layout first, CT
  layout second); `probeFf6SpcAram` does the same in ARAM and locates the song from each driver's own
  immediate. Neither looks at the cartridge title or the ID666 tag.
* `convertFf6SongToFf7` reads `song.variant`: CT tempo law, CT command meanings (`$F9`/`$FA` counted,
  `$FB`/`$FC` percussion state, `$FD` → `0xA8 Expression`), and no FF6 per-song slot table for a CT song
  (`songOrdinal = -1`).
* `play::buildSnesSpcSlotBankForImport` reuses the generic auto bank's transcode (BRR decode → loop solve
  → 44.1 kHz SPU-ADPCM) and re-orders/re-keys its rows by DIR slot, applying the snapshot's tuning words.
* `MainWindow::openV4Spc` is the `.spc` route's V4 branch (CT and FF6 snapshots): bank first, then the
  variant-aware decode/convert, then playback; the report gains `spc-bank:` and the converter carries
  the variant line in `spc-diag:`.

## 4. Verification (2026-10-19; the cartridge route's round added 2026-10-20 in 4.1)

Build: `build-ui`, zero warnings. Full suite **131/131** (includes the new `ct_snes`, **70 checks**),
`selftests_all` **12/12**, `--locale en|ja --ui-strings` **73/73**.

The oracle is VGMTrans v1.3 (vendored tree, `scratch/vgmtrans-build`) on the same `.spc`:

| measure | VGMTrans v1.3 | 8Cetra |
|---|---|---|
| tracks | 8 | 8 |
| notes | 820 (72/120/53/52/324/79/52/68) | 820 (same per track) |
| duration | 4656 ticks | 4656 ticks |
| tempo | 130.21 BPM | 130.21 BPM |

Shipped-path checks (`build-ui\ui\akseq-qt.exe`):

```
--spc "CTSNES\102 Chrono Trigger.spc"
  -> 8 tracks, 820 notes, endTick 4656, loops at tick 1584, 130.21 BPM
  -> spc-bank: slot bank: 17 articulation(s) for SRCN slot(s) 0..39 ... PROGRAM == SLOT ...
     per-slot tuning 17 row(s) read from ... ARAM $1F00 ... unity key 69 - 12*log2(scale)
  -> spc-mapping: skipped: Chrono Trigger (SNES AKAO V4-CT) -> FF6 needs no translation (PASS)
```

The ROM path agrees exactly: `--rom "CTSNES\Chrono Trigger (USA).sfc" --snes-song 24` reports 8 tracks,
820 notes, 130.21 BPM (song index 24 is the discovered header whose track region is byte-identical to the
snapshot's; the mapping was measured across all 95 headers). The corpus check decodes 91 of 92 CT `.spc`
files; the exception is `999 Ozzie Laugh.spc`, a sound-effect dump whose V4 header describes an **empty**
track region (D == E) and is refused by name as such.

Screenshot: `docs/images/ct-spc-opened.png` — 8 tracks, 820 notes, 130.21 BPM, loop markers, SNES VU
meters. The tests are `tests/ct_snes.cpp`:
* **fixture-free**: the variant's tables/names/differences and the CT tempo law; a synthetic CT snapshot
  built in ARAM (driver tables, loader, sequence-init, header, a two-track stream exercising
  `$F9/$FA/$FB/$FC/$FD`) probed and decoded; a synthetic FF6 control that must stay FF6; empty/garbage
  ARAM refused.
* **fixture-gated**: the numbers above, the slot bank and tuning, the ROM equivalence, and the corpus.

The packaged build the user runs was rebuilt from a CLEAN WORKTREE at the feature commit (because the
shared main tree carried another workstream's in-flight files) and later re-promoted at a HEAD that
contains the CT commits: `dist\8Cetra-80aac26-win64.zip` (sha256 `E144C629…09D`), promoted into
`dist\8Cetra`. The promoted `dist\8Cetra\8Cetra.exe --spc "CTSNES\102 Chrono Trigger.spc"` was re-run on
the promoted copy and reports the same 8 tracks / 820 notes / slot bank / CT `$FA` line; the package's
own checks passed (`--selftest-ui`, `--ui-strings` en and ja 73/73). The clean build's only warnings are
two pre-existing ones in files this round did not touch (`akao_track_consolidate.cpp` C4804,
`tests/nes_ff3_diag.cpp` C4456); `ui/` is warning-free.

### 4.1 The cartridge route: recorded slots, loops, tuning and titles (2026-10-20)

Same gate as above, re-measured on the tree that carries the fix: `build-ui` (Release/Ninja), zero
warnings in `ui/`; **ctest 134/134** (every `gate_` test green; `ct_snes` is now **158 checks**, was 91);
`tools/selftests_all.ps1` **13/13**; `--locale en|ja --ui-strings` **73/73** both. These are that round's
numbers; the driver-audio round (§4.2) re-measured the same tree at ctest 136/136, `ct_snes` 352 checks,
`ui-strings` 77/77 (two new tests from the parallel PSX workstream), and the bank grew from 18 to 22 rows
for song 24 once the percussion kit landed (§6B), so the report and parity lines below describe the bank
BEFORE the kit; §4.2 carries the current output.

Shipped path, `build-ui\ui\akseq-qt.exe`:

```
--rom "CTSNES\Chrono Trigger (USA).sfc" --snes-song 24 --report
  rom: CTSNES\Chrono Trigger (USA).sfc (95 song(s))
  snes import: rom song 24 'Chrono Trigger' -> 8 track(s), 820 note(s), ppqn 48
  snes-bank: CT ROM slot bank: 18 articulation(s) for SRCN slot(s) 0..39 from the matched snapshot
    "102 Chrono Trigger.spc" -- the cartridge holds the sample bytes, the snapshot recorded which slot
    each was loaded into; PROGRAM == SLOT; 13 recorded interior loop(s) kept at the snapshot's own loop
    points (none chosen); per-slot tuning 17 row(s) from the snapshot's ARAM $1F00 ...; 9 row(s) are
    resident samples the ROM holds outside its packed record bank; 0 snapshot-only row(s) the cartridge
    does not hold, plus 0 stale one-block entry/entries ...; 1 PWM row(s): instrument 16's
    driver-resident pulse is row 16 with 33 synthesis frame(s) for the Player ...
  snes import: bank in use: Chrono Trigger slot bank (18 articulations, the game's own sample slots)
  trackName track 1 name=Sample 0 ... track 6 name=Sample 36 ... track 8 name=Sample 0
```

The `.spc` open of `102 Chrono Trigger.spc` reports the same 18 articulations, the same slots 0..39, the
same per-slot tuning and the same track names (`Sample 0`/`Sample 36`); before this round the ROM report
said `auto bank: 62 articulation(s) ... NO program->sample map` and the tracks read `Sample 01`/`Sample 37`
(address order), which was the user's wrong-instrument report.

Measured checks, beyond the report strings:

* **Bank parity, row for row** (`tests/ct_snes.cpp` section F, fixtures present):
  `buildSnesRomSlotBankForImport(rom, 24)` and `buildSnesSpcSlotBankForImport(102 Chrono Trigger.spc)`
  produce a BYTE-IDENTICAL 40,912-byte SPU-ADPCM blob, identical `programMap` entries, 18/18 equal names,
  loop offsets (from row start), unity keys, fine-tune cents, stored rates, DIR slots and the 33 PWM duty
  frames; 13 of the 18 rows carry a recorded interior loop (12 sample rows + the PWM row), none chosen.
* **Plan vs the snapshot's live DIR**: every song-24 plan row's cartridge payload is byte-identical to the
  snapshot's DIR payload for its slot (17/17), every loop offset is the DIR's `loop - start` (17/17), every
  tuning word is the word at `$1F00 + 2*slot` (17/17). Slot 32's plan row: loop byte 3573, 3708-byte
  payload, tuning word `0x00D3` -- the values section C already pins on the `.spc` route.
* **Other table edges**: song 1 (a documented cartridge-absent 18-byte row) builds with 12 articulations
  and its report names the omission; song 4 (a dropped one-block stale entry) builds and matches its
  snapshot bank's blob; song 50 (the pointer-relocated match, `314 Last Battle.spc`) and song 52 (a
  plain-base canonical capture, `999 Lavos Stirs.spc`) build and match their captures' banks; song 0 (an
  unmatched header) keeps `Song 01 (ROM 0x03F83B)` and prints the explicit "no snapshot matched ROM
  header 0 ... the auto bank is used" diagnostic instead of the auto bank's silent success.
* **Titles**: 82 non-empty unique titles, 13 positional placeholders; `ff6ListSongs` returns
  `Chrono Trigger` at index 24 (equal to the snapshot's ID666 title), and the Song List, Song Info,
  window title and the `snes import: rom song ...` line all read that one list. The only parenthesised
  titles left are the Blackbird pair (`Blackbird (Inside)`/`(Outside)`), which are the track names.
* **Song List preview**: `--selftest-songlist-preview` gained a `ct` case --
  `songlist preview ct: row=1 started=1 peak=13900 voices=7 effects snesEcho[present,enabled,...,
  audible=61362] bank=recorded-slot-map -> PASS`. The bank half of that line fails if the preview calls
  `snesBankForImport` without the row's index (the pre-fix wiring): it then reports `bank=AUTO(WRONG)`.
* **Screenshots** (taken with `--screenshot` / `--shot-dialog` on the shipped exe):
  `docs/images/ct-rom-opened.png` (ROM song 24 open: title "Chrono Trigger", 8 tracks, Sample 0/36 rows,
  820 notes, 4656 ticks, ARAM 31K/64K),
  `docs/images/ct-rom-playing.png` (playing at 130.21 BPM, transport label "Chrono Trigger slot bank
  (18 articulations, the game's own sample slots)", VU 1-8),
  `docs/images/ct-rom-songlist.png` (Song List: the rip's real names, row 24 "Chrono Trigger" selected and
  its details panel).
* **Package**: rebuilt from a CLEAN WORKTREE at commit `888ee8e` (the commit this documentation belongs
  to, carrying the four code commits `c565389`, `4e72307`, `5d50cfb`, `f991f97`) with
  `tools/package_dist.ps1 -BuildDir build-ui`, after that worktree passed the full bar itself:
  **ctest 134/134**, selftests **13/13**, `--ui-strings` **73/73** en+ja, zero warnings in `ui/` (the only
  two are the pre-existing `akao_track_consolidate.cpp` C4804 and `tests/nes_ff3_diag.cpp` C4456 outside
  it), and the package script's own isolation checks. Artifact: `dist\8Cetra-888ee8e-win64.zip` (15.8 MB,
  25 files, `8Cetra.exe`, sha256 `060FB744CA08C04E68BC1D6096D5E3E0A3600919F707F9A4C1426C5C6D873F1A`),
  promoted into `dist\8Cetra`. The promoted `dist\8Cetra\8Cetra.exe` was re-run from the repository root:
  `--rom "CTSNES\Chrono Trigger (USA).sfc" --snes-song 24 --report` prints the same
  `rom song 24 'Chrono Trigger'` line, the CT slot-bank line and `Sample 0`/`Sample 36` track names;
  `--selftest-songlist-preview` prints the `ct` row PASS with `bank=recorded-slot-map`; `--selftest-ui`
  exits 0; `--ui-strings` resolves 73/73 in en and ja; a screenshot from the promoted exe saved OK. The
  docs commit that records this package changes no source, so the shipped binary is the `888ee8e` build.

### 4.2 The driver-audio round: drums, PWM, noise, pitch laws, export policy (2026-10-20)

The user's second round on this driver -- *drums blipping, a crash on some ROM-list rows, pitch bends
possibly off, samples not looping correctly by target system, PWM LFO possibly following FF6's vibrato, and
noise generators not engaging* -- was closed by measurement-first fixes (sections 2.5, 6, 6B-6E above).

Build/verification at this commit, measured in a dedicated `build-ctdrv` tree (Release/Ninja): full-tree
build clean (no warnings from the changed files); **ctest 136/136** (every `gate_` test green; the only two
skips are `nes_volume`/`nes_notes`, whose FF123NES fixture set is still absent on the restored tree);
`tests/ct_snes.cpp` **352 checks, 0 failures** (fixture-free sections run on any machine: the V4 region
guard G, the PWM law K, the variant tables A/B, the naming join D); `tests/snes_sample_transplant.cpp`
**475 checks PASS** (CT ROM/.spc exports to ff4/ff5/ff6, payload/loop/DIR/round-trip file-level proof,
PWM source-gap refusal). The shipped path was exercised directly:

```
build-ctdrv\ui\akseq-qt.exe --rom "CTSNES\Chrono Trigger (USA).sfc" --snes-song 24 --report
  rom: CTSNES\Chrono Trigger (USA).sfc (95 song(s))
  snes import: rom song 24 'Chrono Trigger' -> 8 track(s), 820 note(s), ppqn 48
  snes-bank: CT ROM slot bank: 22 articulation(s) for SRCN slot(s) 0..39 ... PROGRAM == SLOT; ...
    per-slot tuning 20 row(s) ...; 1 PWM row(s): instrument 16's driver-resident pulse is row 16 with
    31 synthesis frame(s) for the Player; 3 drum row(s) + 1 silent row from the cartridge's percussion
    record array (ROM 0x71871 + 36*song); ...
  trackName track 1 name=Sample 0 ... track 6 name=Sample 36 / name=Drum 2: rsnare ...
```

Numbers worth keeping: the kit is 12 x `[SRCN,key,pan]` at ARAM `$F120`, mirrored in the cartridge at ROM
`0x71871` stride 36 (82/82 matched songs agree after one measured music-ID swap); 41 drummed songs / 18,659
drum notes re-keyed, 22-row bank (17 samples + PWM + 3 drums + 1 silent on song 24), Player render 353,280
frames peak 18803 with the percussion voice's pitch register at 3931 (kit drum 2's); PWM is a per-frame
triangle, duty 33..63 of 64, 3.048/3.059 Hz measured on two songs, replacing the aliased 1.15 Hz sine and
its old 33 frames (now 31 frames at the driver's own duties); noise converts site-for-site (19 `$CF` sites in
8 songs) through the measured S-DSP -> PSX noise-clock law; pitch bends/vibrato needed no fix because CT's
`$C8` handler and LFO routines are FF6's code (measured, not assumed); CT `.spc` -> SNES-target export now
works (written with the V4-CT reload routine) and carries the original BRR payloads and loops verbatim, while
PSX targets keep the same resampled/exact-loop-solved bank FF4/5/6 use.

**Fixture note (honesty about the tree, not the driver):** partway through the round a concurrent process
in the shared checkout ran `git clean -X` and deleted every gitignored fixture file (`*.spc`, `*.sfc`,
`*.psf`, `*.minipsf`, `*.psflib`) from CTSNES/FF4SNES/FF5SNES/FF6SNES/FF7PSF/FF9PSF/FF12PSF/FF123NES/
FFAPSX/CTPSX. The CT set was rebuilt from the user's local backups and verified against this repository's
committed data -- the ROM bytes match the sha256 recorded in `CTSNES/sample_library.json`, and all 92 `.spc`
files' DIR slot -> payload sha256 maps equal the committed manifest's `slotsBySong` mapping. The other sets
were restored by that same session/its backup. The tests that read fixtures therefore also accept a
512-byte copier header when present and resolve canonical snapshots by track-region content, because a
restored fixture set can have a different filename layout than the generated table; that adaptation is
measured in the test code, not a workaround for wrong data.

**Package (2026-10-20 evening, verified):** rebuilt from a CLEAN WORKTREE detached at commit `5e5b26a`
(the commit carrying the driver-audio fixes and their docs) with `tools/package_dist.ps1 -BuildDir
build-ui`. That worktree's own gates before packaging: full-tree build clean, zero warnings in `ui/` (only
the two pre-existing ones outside it: `akao_track_consolidate.cpp` C4804, `tests/nes_ff3_diag.cpp` C4456);
ctest **136/136** (the only two skips are `nes_volume`/`nes_notes`, whose FF123NES fixture set is still
missing after the fixture incident); `tests/ct_snes.cpp` **352 checks**; `tests/snes_sample_transplant.cpp` **475 checks**; `tools/selftests_all.ps1` **13 run / 0 failed / 1
skipped** (selftest-nes-import, same missing NES ROMs); `--ui-strings` **77/77** en and ja. Artifact: `dist\8Cetra-5e5b26a-win64.zip` (15.9 MB, 25 files,
`8Cetra.exe`, sha256 `1288890A2C68A439FC7EC45C9558E179454C1B66668EDF067E8D36DA252B5BDD`), promoted into
`dist\8Cetra`. The PROMOTED exe was re-run from the repository root: `--rom "CTSNES\Chrono Trigger
(USA).sfc" --snes-song 24 --report` prints `rom song 24 'Chrono Trigger'`, the 22-row CT slot bank
(`PROGRAM == SLOT`, 13 recorded interior loops, 17 tuned rows, 1 PWM row with **31** synthesis frames,
`3 drum row(s) + 1 silent row ... ROM 0x71871 + 36*song`) and track names `sfx` / `Drum 2: rsnare` /
`timpani`; `--selftest-songlist-preview` prints the `ct` row PASS (`bank=recorded-slot-map`);
`--selftest-ui` exits 0; `--ui-strings` resolves **77/77** in en and ja. The package script's own isolation
checks passed (import audit, non-blank launch screenshot, `--selftest-edit` PASS, `--selftest-ui` PASS,
ui-strings both locales). Only docs change after this package, so the promoted binary is the `5e5b26a`
build.

### 2.6 The samples: what the import plays, and the loop unit defect Mesen found

The import's bank for a snapshot is keyed by the S-DSP directory slot (`PROGRAM == SLOT`), rebuilt from the
samples the SPC's own directory describes. The cartridge and the snapshots disagree about what "the sample
set" is, and the union is what the naming workflow below covers:

* **the cartridge's packed bank**: 62 BRR records at ROM `0x7730D..0xA8ACC` (202,563 payload bytes), found by
  the same structural record scan as every other V4 game (length-prefixed records, END on the last block
  only, runs of >= 3 records, regions `0x4000` apart);
* **the snapshots' live directories**: 92 rips, 87 DISTINCT sample streams across them (join on SHA-1 of the
  payload): the 62 cartridge records byte-for-byte, plus 25 samples only the snapshots load (resident SFX and
  the driver's own pulse -- section 6). One song's slot bank is its own chain: `102 Chrono Trigger.spc` loads
  17 samples into DIR slots 0..8 and 32..39.

**THE LOOP DEFECT (fixed 2026-10-19).** `AkaoArticulation` loop addresses are PSX-ADPCM byte addresses, but
the SOURCE loop start is a BRR **byte** offset (`SnesBrrSample::loopOffset`, the directory's `loop - start`).
The auto bank was rounding that byte offset to a multiple of 16 and using it as a PCM **sample** index:
one BRR block is 9 bytes / 16 samples, so slot 32's recorded loop at byte 3573 (block 397 -> sample 6352)
started at sample 3568, nearly three times too early. MEASURED with Mesen 2 on `102 Chrono Trigger.spc`:
its live DIR at `$1E00` is byte-identical to the file, slot 32's entry is `(start 6BCF, loop 79C4)`, and the
hardware voice is heard looping from byte 3573. The second half of the same defect was the loop SOLVER
preferring a later whole period as the loop start when the recorded one did not land on the PSX 28-sample
grid: for CT's 3-block resident SFX loops (loop at byte 27 = sample 48) it moved the start to sample 336, so
the effect repeated several times before looping. `planExactLoop` gained `keepLoopStart` and the auto bank
passes it for every RECORDED loop, so a snapshot's loop start is now preserved (snapped only when it cannot
be solved exactly, with the cents correction the fallback reports).

**MESEN 2 MCP EVIDENCE (headless, `tools/mesen_launch.ps1`, `tools/mesen_ct_probe.py`).** Loading the
snapshot restores the APU; the probe reads it immediately:

```
dir-live: MATCHES the file (0 of 1024 byte(s) differ)
payload: 17 of 17 used slot(s)' first 90 byte(s) match the file
voice: v0 SRCN 32, v1 SRCN 34, v2 SRCN 33, v3 SRCN 33, v4 SRCN 37/39, v5 SRCN 36/35, v6 SRCN 33, v7 SRCN 39/35/38
```

Those are exactly the DIR slots the bank maps `PROGRAM == SLOT` to (programs 32..39), which is the assignment
the user reported as wrong; the assignment was not wrong, the loops were. `tests/ct_snes.cpp` now pins both:
every articulation with a recorded interior loop must start at the DIR's loop TIME (within one PSX block;
0 mismatches now), 12 of the 17 rows loop (slots 1-4, 6-8, 32-35, 38; slot 5 loops AT its start), and slot
32 must begin 0.1985 s in.

## 5. The samples, named (the user's 2026-10-19 workflow)

The user asked, after the driver opened: *"ok copy the instrument py script from FF6 so I can input all the
sample names please"*. The CT copy is the same naming workflow, with its own manifest:

* `tools/make_ct_sample_library.py` writes `CTSNES/sample_library.json`: one row per DISTINCT BRR stream
  (87 rows = 62 cartridge records in ROM order + 25 snapshot-only samples in content-hash order), the
  cartridge facts (ROM address, length, loop facts, PCM statistics), and the four metadata columns the FF5
  and FF6 namers use (`gm_patch`, `gm_bank`, `is_drum`, `drum_note`). `name`/`tags` start EMPTY; re-running
  the generator CARRIES OVER anything already typed, joined on `sha256`, so regenerating never wipes a
  naming pass. It also writes audition BRR + 32 kHz mono WAV pairs under `scratch/ct/samples/`.
* `tools/name_ct_samples.py` is `tools/name_ff6_samples.py` copied for CT over the same `tools/sample_namer.py`
  window: one audition WAV at a time, the GM patch column, the drum flag, plus the GM Bank and Drum NOTE
  boxes; `--report`, `--selftest` (16 checks, including a withdrawn window build), and `--prefill`, which
  writes the names of byte-identical FF6/FF5 samples by content hash (5 CT rows are byte-identical to named
  FF6 samples today). Every commit rewrites the manifest atomically, so no entry is lost and the window
  resumes on the first unnamed row.
* `core/codec/snes/ct_sample_names.{h,cpp}` reads the manifest at RUN TIME and joins it to a loaded sample by
  the SHA-256 of its BRR payload; `buildSnesSpcSlotBankForImport` names each row from it (only when the image
  probes as CT, so another game's byte-identical sample cannot borrow CT's palette). A name typed while the
  app runs therefore appears on the next CT import without a rebuild, on the track list and in the sample
  list -- the user's "the SPCs should have the names".
* The 92 CT `.spc` files are also listed by name in the app now: the song-list folder mode accepts `.spc`
  (one song per file), opens a row through the `.spc` route, previews CT/FF6/FF5 snapshots through the same
  decoder and bank the open path uses, and keeps the loaded row selected. Screenshot:
  `docs/images/ct-spc-folder-list.png` (92 songs, `102 Chrono Trigger` active).
* **The naming pass is DONE and committed (2026-10-20).** The user filled in the 62 cartridge rows through
  the window; the 25 snapshot-only rows were left blank because their use was unclear, so
  `tools/name_ct_sfx.py` (new, rerunnable) proved what they are and named them: rows 63..87 are the
  snapshot-only set (not the packed melodic bank); 9 of them are the loader's RESIDENT SFX set (loaded by
  85..92 of the 92 captures at DIR slots 0..8, the region the game's SFX engine reads), the other 16 are
  scene loads/stale directory entries at high slots (137..251, loaded by 1..13 captures); none is referenced
  by any music program (programs are SRCN slots 32..40) and none is a percussion-kit entry (the kit uses the
  already-named cartridge rows). Every one is loaded by at least one capture, so all 25 are named `sfx` with
  tag `sfx`; the manifest is now 87/87 named (`tools/name_ct_sfx.py --report` prints the per-row evidence
  table; `--write` does the atomic edit through `tools/name_ct_samples.py`'s own Manifest class, which never
  overwrites a name the user typed). The committed manifest is what makes the report's track names read
  `timpani`, `Drum 2: rsnare`, etc. instead of `Sample <slot>`.

## 6. The PWM instrument (measured 2026-10-19/20, supported in the Player)

The user: *"Chrono Trigger supports a PWM setting in some of its music ... it basically modifies and updates
ARAM in real time. We need to support that.. in our player (and ONLY our player) we can synthesize a PWM, but
when it comes to exportation ... stick with the pulse sample on SNES exportation for now. PSX will use a
sample for now."*

### 6.1 What the driver does (measured, not assumed)

* **The sample is driver-resident.** In all 92 snapshots, DIR slot 16 points at a 45-byte BRR stream in the
  driver's own variable area: ARAM `$1DC2` (or `$1DAA` in `314 Last Battle`, whose driver image sits `$18`
  lower). The chain extractor drops it -- it is not part of the song's packed chain -- which is one way a
  song using instrument 16 could lose its sample.
* **It is a pulse wave.** Decoded: block 0 is silent; the loop starts at byte 9 and spans 64 samples whose
  high run is a number of full-scale ($7<<12 = 28672$) samples and whose low run is zero. That is a
  pulse-width-modulated square wave, and the high-run length IS the duty.
* **The duty changes in real time.** The 92 snapshots contain 43 distinct payloads: the driver rewrites the
  loop while the music plays, and the capture caught different moments. The clearest evidence is one song
  captured twice: `102 Chrono Trigger` has duty 0.77, `102 Chrono Trigger (Looped)` duty 0.48.
* **Mesen 2 confirms it live.** On `313 World Revolution` (headless Mesen 2 MCP, `tools/mesen_launch.ps1`,
  one socket per instance): voice 4 sounds **SRCN 16** from frame ~1789, and the resident payload at
  `$1DC2` changes while it plays. The 2026-10-19 capture polled every ~13 emulated frames, which made the
  duty series look like a ~1.15 Hz oscillation; **RE-MEASURED 2026-10-20 with a dense per-frame trace**
  (15,116 polls over 3,753 emulated frames of `313 World Revolution`, `scratch/ct/pwm_fine_313 World
  Revolution.json`; 16,750 polls over 4,935 frames of `308 Undersea Palace`): the payload is rewritten
  **every emulated frame** (3,735 one-frame intervals, only 12 two-frame gaps in the first trace), the duty
  is a **symmetric TRIANGLE** (mean rise 3.06 and fall 3.07 width units per frame, no dwell) running
  **33..63 samples of the 64-sample loop** (31 distinct `k/64` values, the driver's own quantisation), with
  period **19.716 / 19.644 frames** = **3.048 / 3.059 Hz** at 60.0988 Hz. The PCM is exactly two levels (0
  and full scale), so the waveform shape was already right; only the LFO's shape and rate were wrong. It is
  **not** the `$C9` vibrato: song 49 sets `$C9 raw1=4` on the program-16 track (that would be 25.7 Hz) yet
  its duty period is 19.6 frames, and song 57 has no `$C9` there with the same 3.05 Hz.

### 6.2 What the build does with it

* **The import includes it.** `buildSnesSpcSlotBankForImport` recognises the resident entry (CT variant only:
  start in the driver page, `loop == start + 9`, END|LOOP on the last block) and appends it as DIR slot 16
  with `PROGRAM 16` mapped to that row. Songs using instrument 16 therefore play a real pulse row instead of
  falling through the program map. The row keeps the **captured** BRR payload as its source, so an SFC SPC
  export transplants exactly the bytes the snapshot held -- one duty frame -- and a PSX target uses the same
  static sample. That is the user's export rule for this round, stated in the code and here; no PWM is
  synthesised into any exported file.
* **The Player synthesises the duty.** The bank carries the measured law (`AkaoBank::PwmPulse`: triangle
  shape, 3.048 Hz, once-per-emulated-frame update, duty 33/64..63/64) and **31** precomputed PSX-ADPCM
  frames at the driver's own `k/64` duty values, all five blocks long with the loop at block 1.
  `Player::applyPwmFrame` runs at every emulated frame and copies the frame `dutyAt(elapsedFrames)` selects
  into sound RAM at the row's loop address. Only the loop blocks are rewritten, so the voice keeps its
  phase, pitch, envelope and pan: nothing retriggers and the sample's attack block is untouched. This is
  the "synthesize a PWM in our player" half of the request, and it exists in exactly one place -- the
  Player.
* **The law is measured, not approximated (2026-10-20).** The old 33-frame row plus a 1.15 Hz sine was an
  ALIAS of the per-frame triangle above: the 2026-10-19 probe's 13-frame poll turns a 19.7-frame staircase
  into a 4-poll recurrence. The dense trace on two songs agreeing to 0.011 Hz replaced it; the bank frames
  use the driver's own quantised duties, and the Player's per-frame update is the driver's own cadence.
  `PwmPulse` still carries the fields, so a later capture that shows per-song dependence can set them
  without touching the bank layout (no such dependence was measured).
* **One construction for both routes (2026-10-20).** The PWM row moved into `appendCtPwmPulseRow` when the
  cartridge route gained the recorded slot map, so the `.spc` slot bank and
  `buildSnesRomSlotBankForImport` cannot produce different PWM rows: the frames, the law, the tuning
  (`56000` Hz folded into the key/cents), the envelope, the name and the stored first frame are one code
  path. The only difference is the source location -- the `.spc` route names the captured pulse's file
  offset so an SFC export can transplant its bytes; a cartridge has no such offset (the cartridge's
  driver-resident template is an unmodulated DC level, not a played duty), so the ROM route's row carries
  `sourceBrrOffset = 0` and `sourceBrrBytes = 45`, and a SNES-target export of a CT ROM song that SOUNDS
  instrument 16 refuses with that named reason while its `.spc` route exports the captured pulse. The ROM
  bank and the snapshot bank's PWM rows (31 frames each, and the law fields) are compared in section F of
  `tests/ct_snes.cpp`.

### 6.3 Evidence and checks

* `tests/ct_snes.cpp` (352 checks): the `102` chain's 18 sample rows (17 chain samples + the PWM row, plus
  the kit rows for a drummed song -- 22 for song 24); `PROGRAM 16` resolves to DIR slot 16; the row is 45 BRR bytes with loop at byte 9; **31 frames at the driver's `k/64` duties**, each
  exactly 5 PSX blocks; loop address is `spuStart + 16` (one silent attack block); the row's sample bytes
  are the first frame; section K pins the measured law fixture-free (triangle shape, 3.048 Hz,
  once-per-frame update, 33/64..63/64 range, 31 distinct values, `dutyAt()` endpoints and midpoint); the
  converted song is rendered through a real `Player` and produces sound (the frame-writing path runs).
* **The cartridge route's PWM row** is the same row through the same builder: section F builds the ROM slot
  bank for song 24 and the `.spc` slot bank for `102 Chrono Trigger.spc` and compares the whole PWM row --
  31 frames, the law fields, loop offset from the row start and the frame bytes -- with equality; the ROM
  report's line reads `1 PWM row(s): instrument 16's driver-resident pulse is row 16 with 31 synthesis
  frame(s) for the Player`.
* `--report` on `313 World Revolution.spc`: `slot bank: 20 articulation(s) ... 1 PWM row(s): instrument 16's
  driver-resident pulse is row 16 with 31 synthesis frame(s) for the Player (exports keep the captured
  pulse)`.
* **Mesen 2 was only launched headless** from the trusted `F:\InfinityTester` path (MOTW checked first),
  one socket per instance, never `load_rom`; `tools/mesen_ct_probe.py` prints the DIR/payload/SRCN evidence,
  `tools/ct_spc_corpus_probe.py` the corpus-level ARAM deltas, and the dense per-frame PWM traces are
  `scratch/ct/pwm_fine_313 World Revolution.json` / `scratch/ct/pwm_fine_308 Undersea Palace.json`
  (written by `scratch/ct/pwm_fine_probe.py`).

## 6B. Percussion: the twelve-entry kit (measured 2026-10-20)

The user: *"Drum kits aren't supported correctly, they're blipping."* The old build marked a `$FB`/`$FC`
percussion track `VoiceKind::Percussion` but left its notes at their melodic keys through the last program,
so a drum played the wrong sample at up to 3200 cents wrong pitch (mean |pitch delta| 133 / 272 / 1382 cents
on songs 24 / 41 / 50) -- the "blip".

* **The kit is TWELVE 3-byte entries**, `[SRCN, key, pan]` at ARAM `$F120` (the driver's dispatcher at ARAM
  `$0507-$0542` does `div ya,#14`, keeps the note index < 12 and calls `$0720`; indices 12/13 are tie/rest).
  A srcn of 0/0xFF is a **hole** -- "no drum at this index" -- and does **not** terminate the table; the
  14-entry/42-byte reading used by VGMTrans' scanner leaves six uninitialised bytes. Measured over the 92
  rips: 43 distinct non-empty tables, 186 valid entries, holes common (song 112 Battle 1 has holes at
  3,6,8,10).
* **The cartridge holds the same tables**, as 36-byte records at **ROM `0x71871`, stride 36, songs 0..82**
  (83 records). 46 of the 92 snapshots' tables appear verbatim; for the 82 matched songs the cartridge
  record equals the canonical snapshot's `$F120` table 80/82 by identity plus **one measured music-ID
  swap**: record 14 is Robo's Theme (song 15) and record 15 empty -- proven because record 14's slots
  {36,37,38} are not in song 14's plan while song 15's 299 drum hits use exactly record 14's indices
  {0,2,4,5,7}. With the swap, **82/82**. Structural gate: 185 valid entries, 0 out of domain (srcn <=
  0x3F, key <= 0x7F, pan < 0x80), and every valid entry's srcn is a slot the song's plan loads.
* **What the build does.** Both the ROM bank and the `.spc` bank append one row per drum after the PWM row:
  program `64+index` (a CT `$DC` operand is a 6-bit SRCN slot), `unityKey = sourceUnity + 60 - entry.key +
  index` (VGMTrans' `AkaoSnesDrumKitRgn` law; verified `pitchFor(60+k) == pitchFor(entry.key)` for every
  produced row), the entry's pan carried on the row (`percussionPan`) because the driver writes it per note
  over the track pan; a single shared **silent** row stands for a hole (the reference model; no matched song
  hits a hole, so the driver's own hole behaviour is unmeasured). The converter re-keys `$FB`/`$FC`
  percussion notes to program `64+index` / key `60+index` in execution order and clears the track transpose
  at `$FB`, restoring it at `$FC` (the driver's percussion dispatcher ignores transpose). The Player applies
  the row's pan over the track pan for that note only. Result: 41 drummed songs, 18,659 drum notes, 0 hole
  hits with the right record; the report names `N drum row(s) + 1 silent row from the cartridge's percussion
  record array (ROM 0x71871 + 36*song)` and track rows read e.g. `Drum 2: rsnare`.
* **Evidence**: section L of `tests/ct_snes.cpp` pins the 82/82 kit parity, the 22-row ROM/.spc bank parity
  including the kit, 328 re-keyed song-24 notes, the pitch equality and a real Player render (353,280
  frames, peak 18803, percussion voice pitch register 3931 = kit drum 2's); the shipped report for song 24
  shows the kit rows and the named drums.

## 6C. Pitch bend and vibrato: measured identical to FF6 (2026-10-20)

The user: *"Pitch bends might be off."* They are not, and that is now measured rather than assumed:
VGMTrans' V4-CT `EventMap` overrides only `$F9..$FD`, so `$C8 PitchSlide` / `$C9 VibratoOn` / `$CB Tremolo`
keep the shared V4 handlers. The CT driver's own dispatcher (ARAM `$073D`, handler table `$1554`) gives
`$C8 -> $17F2`, which is FF6's shape with the countdown relocated (`$F720 -> $F360`, same `$0150` signed
semitone cell: `inc a; store $F360+x` then fetch and store the semitones). CT's LFO **rate law and depth/
phase step are FF6's code byte-for-byte** modulo scratch cells (CT `$18DE` vs FF6 `$133C` differ only in
`$98/$99 -> $9B/$9C`; CT `$1908` vs FF6 `$1366` only those plus output `$A2 -> $A5`; all 92 snapshots), so
the FF6-measured `f = 102.63/operand` rate law and depth law the converter already emitted for CT are the
driver's own. The converter diagnostic now records that measurement; section M pins `$C8`/`$C9` site -> event
counts on four named songs and song 8's first `$C8` operand pair. The only shared open question remains
docs/49 Q-9 (hardware scaling of the ramp), identical for FF6 and CT.

## 6C2. The music `$C8` ramp engine, measured on the hardware (2026-10-23)

**The user: "Voice of Lavos is a song that is also affected" (pitch modulation).** The chip-level PM law was
fixed separately (docs/135 §2), but the song's *decoded pitch* was still wrong, and the reason is a codec
model, not the PM law. Two Mesen 2 MCP probes read the CT driver's own pitch-engine state cells from the
resumed APU (`scratch/lead/lavos_cells.py`: ARAM + DSP from the first milliseconds; `lavos_engine.py`: the
engine working set at 1.6 kHz of wall time) and `scratch/lead/spc700_full.py` disassembles the driver image
from the cartridge (ARAM = ROM `0x0724C5` + the `$0200` base; verified byte-identical at `$0200/$073D/$17F2`).
Together they give the whole mechanism:

* The `$C8` handler at ARAM **`$17F2`** is FF6's shape: `inc a; store $F360+X` (countdown = L+1) then fetch
  the next sequence byte and store it at `$0150+X` (the slide semitones). X is `2*track` (track 1 -> `$F362`,
  `$0152`).
* The pitch of a virtual note is computed by **`$06BD`**: `octave = A/12`, `note = A%12`, pitch table at ARAM
  **`$1D6D`** (13 entries, 16-bit LE: `0879 08FA 0983 0A14 0AAD 0B50 0BFC 0CB2 0D74 0E41 0F1A 1000 10F3` —
  CT's own table, not FF6's), scaled by `$F380+X + $F3A0+X` (a per-track scale byte; 60 for Lavos track 1),
  summed with the table entry, then shifted by `octave-4` with **16-bit wrap**. Result in `$B5/$B6`.
* The slide-arm/update routine **`$064B`** adds the semitone operand to the track's virtual-note cell
  `$F3A1+X` (so the virtual note accumulates across slides), re-runs `$06BD` for the target, forms
  `target - accumulator` (16-bit, two's-complement negative), divides it by the countdown with a **16-bit
  fraction** (three `DIV YA,X` at `$0684/$0689/$068E`), sign-corrects the 24-bit quotient, and stores the
  **step** at dp `$9B/$9C/$9D`.
* The per-tick consumer at **`$081C`** decrements `$F360+X` and adds that step to a 24-bit **accumulator**
  (`$F4E1+X` low, `$F520+X` mid, `$F521+X` high) = pitch position << 8. The S-DSP PITCH write is
  `(accumulator >> 8) & 0x3FFF` — the accumulator may exceed the 14-bit register, and the hardware register
  write WRAPS rather than clamps.

**Measured on `999 Voice of Lavos.spc`, track 1** (X=2; scale 60; virtual note 59 before the slides):

| sequence | L, S | countdown | measured ramp | end |
|---|---|---|---|---|
| `C8 0D 4E` | 13, +78 | 13 -> 0 (handler stored 14; one tick pre-run) | accumulator>>8 +4228/+4229 per tick: 9284, 13513, 21970, 26198, 30427, 34655, 43113, 51570, 55798, ... | **64255** |
| `C8 84 F0` | 132, -16 | 133 -> (running) | accumulator>>8 ~-104 per tick from 64151; virtual note 121 | (was still sliding) |

The measured DSP PITCH writes are that accumulator masked to 14 bits: `9136, 13513, 5586 (=21970-16384),
13895, 1887, 10345, ...` — the wrapped series ct-sfx reported as "does not fit the SFX law". It is the same
additive law; the difference is that the driver's **target** is computed with 16-bit table arithmetic that
wraps for large |S| (e.g. +78 semitones), while the converter's model uses `P0*2^(S/12)` (which is ~7x
larger for +78 and never wraps). Also measured: `P0` for virtual note 59 is **5056**, exactly `$06BD`'s
output for A=59 with scale 60 (`60*0x10 + 0x1000`), so the base-pitch side of the model is already right.

**SETTLED the next round (2026-10-23, commit `65abcc4`), and the hand decode above is superseded.** A small
SPC700 interpreter (`scratch/lead/spc700_mini.py`, built from the emulator's own opcode tables) RUNS `$06BD`
against the captured live ARAM, and its output matches the hardware exactly: A=59 -> `$13C0` (5056, the
measured note-on base), A=137 -> `$FB00` (64256, the measured slide-A end accumulator 64255), A=121 ->
`$C500` (50432, the measured slide-B target: (50432-64151)/133 = -103.2/tick, the measured -104). The two
operand-flow traps a hand decode missed are now in the code comment: after the second MUL the code moves the
HIGH byte into A and Y keeps the sum's high byte (`YA` is not the low byte alone), and the `$F381+X`
(scaleHigh) branch multiplies the HIGH byte of `$B5` and adds the whole word back. The routine is ported as
`ff6PitchTargetRoutine()` in `akao_snes_v4.h`/`.cpp` (pitch table at ARAM `$1D6D` = driver base `$0200` +
`kCtPitchTableInDriver` `$1B6D`; per-program tuning word at ARAM `$1F00 + 2*program`, the bytes the driver
copies to `$F380+X`/`$F381+X`; the separate `$F3A0+X` addend), and `tests/snes_pitch_target` pins 21
interpreter-vs-hardware cases (29 checks) including the three measured anchors, the `BBS $9B.7` branch, the
scaleHigh branch and the 16-bit shift's wrap. **What was left then — the wiring — is done (commit `5ceb233`) and verified on the app.** The `.spc` route
fills `Ff6ConvertOptions::ctProgramTuning` from the snapshot's own ARAM `$1F00` page (measured: the ROM at
that offset holds unrelated bytes) and `ff6AnnotateCtDriverPitchSlides` walks the converted stream tracking
each track's program, its notes and its `$C8` operands — including the driver's `$C8`-THEN-note order (Lavos
track 1's `C8 0D 4E` arms the note that follows, and the virtual-note cell carries through the key-on) — to
record `(base, from, to, length)` per slide on `Sequence::driverPitchSlides`. The Player's 0xA4 case emits the
driver's integer ramp when a record matches (`snesDriverSlideSeries`: `step24 = trunc(diff<<8/countdown)`,
accumulator from `from<<8`, position `acc>>8`), and `Player::writePitch`'s `WrapSnes` path now MASKS the
14-bit register modulo `voice.stepLimit` (`0x4000*storedRate/outputRate` app units) instead of clamping at
0x3FFF app units — that clamp was a dimension error and had been pinning the carrier. Measured through the
shipped shell's MCP seam on `999 Voice of Lavos.spc`: converter records for track 1 are len 13
5056→64256 and len 132 64256→50432 (the measured values), and the Player's modulation trace plateaus are
11837, 17231, 1866, 7247, 12676, 18026 against the hardware's masked positions ×1.2706 = 11795, 17170, 1724,
7097, 12470, 17844 — the wraps included. Tests: `snes_pitch_target` (41 checks) and `ct_snes` (505 checks,
fixture-gated) pin both halves. Named residual (not the slide target): the software vibrato's depth is
relative to the note base while the driver's tracks the current register, so a large slide's vibrato swing is
smaller than the hardware's. Plan/history: `scratch/lead/lavos_music_c8_FINDINGS.md`.

## 6D. Noise: the driver route, and what a snapshot cannot stream (2026-10-20)

The user: *"Noise generators aren't engaging properly on imported music/sound effects. There's also sound
effects with a streamed noise (I think generated off the CPU ...), that will need to be supported as well."*

* **The converter was dropping the driver's noise route.** `$CF NoiseFreq` / `$D0 NoiseOn` / `$D1 NoiseOff`
  were tallied as "FF6's noise generator has no FF7 equivalent". Wrong: CT's handler table maps
  `$CF -> $1A78` (begins `AND A,#$1F` = FLG.NCK, then updates the per-half noise shadow and the FLG shadow),
  `$D0 -> $1A3C` (sets NON), `$D1 -> $1A68` (clears), and VGMTrans shares one EventMap for FF6 and CT.
* **What the build does.** Both V4 variants now emit FF7's `0xAC NoiseClock` / `0xC4 NoiseOn` /
  `0xC5 NoiseOff`, through a measured S-DSP -> PSX noise-clock law: S-DSP rate `32000/CounterRate[nck]` ->
  nearest PSX clock `44100*2^((clock>>2)-15)` (16 real rates, residual reported in cents; public
  `ff6NoiseClockForSnesNck`). The existing SPU noise generator then engages. Corpus: `$CF` songs convert
  site-for-site (Quiet Beach 4/4, Last Battle 2/2; 19 sites in 8 songs); fixture-free synthetic CT
  (NCK31 -> clock 60) and FF6 (NCK30 -> 56) streams are pinned.
* **The streamed SFX half, stated precisely.** Of the 9 SFX dumps, only `999 Ozzie Laugh` (the no-song-region
  capture) rewrites ARAM sample areas: slots 34/35, 510/509 bytes from offset 0; a denser probe sees 19/22
  distinct payload states over 57 emulated frames, one state per ~14 frames (~4.3 Hz) -- NOT a per-frame
  audio stream -- and the sounding voices use SRCN 0/2/32, not the rewritten slots, so its audio role is not
  established. It is therefore **not claimed as supported**: the importer plays the snapshot's own captured
  bytes, and the driver noise route is converted; a per-frame runtime stream cannot be represented from a
  snapshot/cartridge and would need a per-effect Mesen capture plus a Player animator (the `PwmPulse` shape),
  while game-CPU-triggered SFX are outside any sequence. The measurement is in
  `scratch/ct/noise_stream_report.txt`.

## 6D2. What actually streams in `999 Voice of Lavos`: the APU noise clock (2026-10-20)

The user: *"there's samples in there that seem to be streaming off the CPU or streaming off the APU and
realtime-updating the ARAM which will definitely affect the timbre of the pitch modulation if not supported
... insert them as a sample in our sample list."* Measured with Mesen 2 through the repo's MCP launcher
(`scratch/ct/aram_stream_probe.py`, `scratch/ct/aram_stream_probe2.py`), reading the full ARAM and then every
DIR-referenced payload span at frames spread across the song:

* **No music sample payload is rewritten live in this song.** The DIR's loaded slots (0..8, 16, 32..36) have
  static payloads across the whole song; the only changed spans inside a payload are the echo ring and the
  resident PWM pulse:
  * the **echo buffer** (`$8900..$F0FF`, ESA/EDL from the DSP block) changes every frame -- that is the S-DSP
    echo unit, already modelled by `chip::SnesEcho`, not a sample;
  * **slot 16's PWM pulse** (`$1DC2..`) changes every frame -- the known resident pulse whose duty the driver
    animates (section 6, and the bank's `PWM pulse (instrument 16)` row is the "sample" the sample list
    carries for it). THIS song does not play it;
  * the four per-frame blocks at `$F2xx..$F5xx` are the driver's own software LFO/pan/volume state (the
    measured `$F340` countdown, `$F360` semitones, `$F3E0` step, `$F4C0` accumulator, `$F540` shadow), not
    sample data.
* **What DOES stream and drives the pitch modulation's timbre is the APU's noise generator**: voice 0 runs
  `NON=1` for 305 frames (PMON 42 -> 10 -> 2 -> 0) and is the MODULATOR of voice 1; the FLG noise clock is
  NCK 16 (500 Hz) then NCK 19 (1000 Hz). The PSX noise grid's nearest clocks are **+555 and -531 cents**
  away, and that is exactly the "timbre of the pitch modulation" difference: a noise modulator an octave off
  sounds like a different effect.

**WHAT WAS BUILT.** The S-DSP noise clock law now lives in `akseq/chip/snes_noise.h` and the model carries
the APU's OWN clock: `0xAC NoiseClock`'s operand sets bit 7 and keeps the 5-bit NCK in the low bits (an FF7
song's un-flagged operand keeps the PSX-clock meaning). The Player runs the generator at the exact APU rate
(`ChipState::setSnesNoiseRate`, a phase-accumulated LFSR clock) instead of the quantised PSX clock, and the
FF6/FF4/FF5 writers write the driver's own `$CF`/`$DF`/`$DD` operand back unchanged (masking the flag off;
a PlayStation-sourced model gets the inverse mapping). The report now states both numbers per site, e.g.
`FLG.NCK 16 (500 Hz) carried as the APU's own clock in 0xAC (bit 7 set); ... nearest PSX clock 36
(689.0625 Hz, 555 cents error)`.

**VERIFIED.** `tests/ct_snes.cpp` section W: the song's model carries NCK 16 and 19 flagged, and the
same-game ct export re-imports with the same two NCKs (the written stream's `$CF 16`/`$CF 19`, not a masked
PSX clock) -- 492 checks, 0 failures. `tests/spu_hardware.cpp`: the generator steps **499** times in one
second at 500 Hz and **999** at 1000 Hz, while a PSX clock write (36) still steps 689 times -- the register
path is unchanged for FF7 songs. Full ctest green (137/137).

**THE PLAYER THEN DROPPED THE FLAG -- the actual reason the noise still played at the wrong pitch (fixed
2026-10-20, after the user reported it a fourth time: "please correct the clock speed of the noise
generator for the CT driver, it's not playing the right pitch. I told the last LLM 3 times and it
ignored it").** The converter half above was right and the tests above proved the MODEL carries the NCK;
what nothing checked was the PLAYER's own copy of the operand. `player.cpp`'s cue builder read
`0xAC` as `Cue{..., e.operand & 0x3F, ...}`, and that mask DELETES bit 7 -- the very flag the model uses to
say "this is an S-DSP NCK". The cue then failed the `apply()` branch's `(cue.a & 0x80) != 0` test and fell
through to `setNoiseClock()`: the NCK's numeric value was applied as an SPUCNT clock. Measured
consequence: NCK 16 (500 Hz) became PSX clock 16 = 44100/2^11 = **21.5 Hz**, and NCK 19 (1000 Hz) became
PSX clock 19 = **21.5 Hz** as well (the low GC bits are fractional, so both land on the same rate) -- a
noise modulator roughly four and a half octaves below the APU's, which is the "3-4 octaves too low" the
user had described from ChipSynth and the "wrong pitch" report. The `ct`/FF6 writers were unaffected (they
read `event.raw[0]`, not the cue), which is why re-importing an exported `.spc` showed the right NCKs while
playback sounded wrong.

**THE FIX.** The cue carries the operand BYTE, not a masked value: `e.operand & 0xFF`. `apply()` already
branches on bit 7 -- flagged goes through `setSnesNoiseRate(chip::snesNoiseRateHz(nck))`, un-flagged keeps
`setNoiseClock()` for an FF7 song -- so the mask was the only defect. A flagged and an un-flagged read
cannot collide because an FF7 `0xAC` operand is already 0..0x3F.

**MEASURED, including the negative control.** `tests/playback_window.cpp` renders a noise voice twice: once
with `0xAC` = `0x80 | 16` (the flag) and once with `0xAC` = 16 (the same number as an FF7 clock).
With the fix: **175,652 of 176,400 samples differ**, and the middle second has **558 level transitions vs
25** (~22x denser -- the 500 Hz LFSR against the 21.5 Hz one); a third render with `0x80 | 19` differs from
`0x80 | 16` too. **Negative control, run on the reverted line:** the two renders become BYTE-IDENTICAL
(0 samples differ, 25 vs 25 transitions) and the two new checks FAIL (122 passed / 2 failed) -- so the
check detects exactly this defect and cannot pass while the mask is back. Full `build-crash` ctest with the
fix: **137/137**, and the CLI report for `999 Voice of Lavos.spc` still prints the model's two flagged
clocks (`FLG.NCK 16 (500.000000 Hz) ... bit 7 set`, `FLG.NCK 19 ...`).

**STILL OPEN, named rather than hidden.** The V3 (FF5) converter stores the same operand UN-flaggued
(`akao_snes_v3_convert.cpp`: `$DD -> 0xAC {a & 0x3F}`), so an FF5 import still quantises its `$DD` NCK to a
PSX clock, and the FF5 writer maps a flagged operand back to a PSX clock rather than to `$DD`'s NCK. That
is the same class of defect for a different driver and needs its own measurement of FF5's `$DD` operand and
of `$DD`'s round trip; it is recorded here, not fixed blind.

**AND THE RATE WAS MULTIPLIED BY THE CHIP'S OVERSAMPLING (measured and fixed 2026-10-20, after the user's
follow-up: "track 2's pitch mod isn't being affected by the noise in track 1 until the end for some
reason").** The flag fix above was necessary and not sufficient: `chip/spu_voice.cpp`'s render loop ticked
the noise generator INSIDE the oversampling loop (once per internal sample), while the generator's rate law
(`spu_noise.h`: `44100 * 2^((clock>>2)-15)`, and the S-DSP 32000/divider exact rate) is defined in OUTPUT
samples. The Player runs `oversample = 2` (normal quality) or `4` (high). MEASURED through the real chip
path: a 500 Hz S-DSP NCK stepped **999** times in one second at 2x and **1999** at 4x; PSX clock 36 stepped
1378 instead of 689. The pre-existing check stepped the generator DIRECTLY at the native rate and therefore
printed the correct 499 all along -- which is why nothing caught it. So even with the flag carried, the app
played the song's 500 Hz noise at ~1000 Hz and its 1000 Hz at ~2000 Hz: an octave high, on every noise
voice in every converted SNES song (and every FF7 noise song at 2x/4x).

Fixed by ticking the generator ONCE PER OUTPUT FRAME, after that frame's voices have read it (all voices in
one output frame read the same value, which is also what the comment above the call always said). VERIFIED:
`tests/spu_hardware.cpp` now renders one second of the real `chip::spu::render` path at oversample 1, 2 and
4: **499 / 499 / 499** steps for the 500 Hz NCK (was 499/999/1999), and 689 at oversample 2 for PSX clock
36; the test reports **70 checks, 0 failures**. The PMON half of the same report was measured too, so the
remaining question is named rather than guessed: a scratch A/B render of `999 Voice of Lavos` with its
`0xC6`/`0xC7` cues removed differs from the full model in EVERY 100 ms window of the first 3 seconds (RMS
difference 933..3389), so the noise-driven pitch modulation reaches the carrier throughout the song in this
tree; whether the fixed binary still sounds end-only to the user is the next measurement, on the shipped
package, not an assumption.

## 6D3. The "noise channel is 3-4 octaves too low": what the Mesen 2 MCP shows (2026-10-20)

The user, from ChipSynth SFC: *"there is an ARAM modified noise sample in some songs that's definitely
streaming ... it's the sound that plays on Channel 5 ... it's a 79 sample sound ... so that sample MUST be
updating in real time."* MEASURED through the Mesen 2 MCP (`scratch/ct/full_aram_diff.py`: the WHOLE 64 KiB
ARAM read every sampled frame across the song, diffed against the previous frame; echo ring excluded from
the report but checked):

* **No sample payload is rewritten in `999 Voice of Lavos`.** Across 60 frames covering the whole song,
  the only non-echo bytes that change are the driver's zero-page state (`$00xx`), the resident PWM pulse
  at `$1DC2..$1DDD` (slot 16; the song does not play it), and the tail of the echo ring. The DIR page
  (`$1E00`) never changes, so no entry is repointed either.
* The 79-sample sound the user sees is real but STATIC: DIR slot 4 is `start $47EA / loop $4805`, a
  **45-byte payload = 5 BRR blocks = 80 samples**, unchanged for the whole song. It sounds noise-like
  because the sample's own waveform is a rough short loop played at a very low pitch register -- the
  cartridge's voice 4 pitch register is 14..1109 (median 483), i.e. a low, grainy loop, not a stream.
  Voice 4's volume is also not zero (9/127 typical), so it IS directly audible: an earlier reading of the
  first trace row only (VOL 0 at frame 29) was wrong and a "silence the modulators" change built on it was
  reverted in the same round.
* The app's own playback of that channel reads a constant pitch register 613 for track 4 (the model's one
  tied note), against the cartridge's median 483 -- a difference of about four semitones, NOT three or
  four octaves, so the reported pitch gap is not reproduced by the register comparison.

What this leaves: the source of the audible difference the user hears has not been pinned yet. The two
candidates that the measurements still allow are (a) the sample's LOOP point/BRR decode on the app side
(if the app looped it at the wrong rate the loop's buzz would change pitch by octaves without any ARAM
streaming), and (b) ChipSynth's channel 5 being a different voice/slot than the app's track 4 in this
capture. Both are checkable against the sample bytes at `$47EA` and the DSP registers already recorded.

## 6D4. Driver-streamed samples (the "pitched noise" instrument): what the driver actually rewrites, the generic animator, and the export trade (2026-10-20)

The user's ruling for this round, verbatim: *"we do it like we did the pulse width modulation. It only
PLAYS in our player, and plays in the driver because the driver does it in real time, but then when it
converts to Playstation we use the sample, fair trade?"* Implementing that trade needed the measured answer
to one question, per song and per S-DSP DIR slot: **does the game's driver rewrite a sample payload while a
voice plays it, or is the sample static?** The previous round had two snapshots' worth of evidence
(section 6D2/6D3) and a hypothesis; this section is the measurement over a corpus and the mechanism built
from it.

### 6D4.1 The capture (tool, method, windows)

`tools/capture_streamed_sample.py` (new; survey + focus modes, both documented in its docstring) is the
oracle. A `.spc` restores the APU state and the SPC700 then runs the game's unmodified driver, so a headless
`mesen-mcp` Mesen (launched only through `tools/mesen_launch.ps1`; MOTW checked, headless `--testRunner`,
bounded lifetime, own pid only, never `load_rom`) is a hardware oracle for what the cartridge's driver does
to ARAM. Per observed emulated frame the survey reads the 128-byte S-DSP register file
(`memory_type 23`), the 512-byte DIR page (2 reads), and the union of every DIR-listed BRR payload span
(walked in the **snapshot's** ARAM - the echo ring overwrites the headers of stale entries, measured:
CT slot 34 is 1,449 bytes from the snapshot and 18 bytes walked live); every ~30 frames it reads the whole
64 KiB ARAM and diffs it, nothing excluded. It records all 8 voices (SRCN/ENVX/PITCH/VOLL/VOLR),
PMON/NON/EON/FLG/ENDX, the DIR entries, a hash per slot payload with the exact bytes of every distinct
state, and the frame-delta histogram. A second `--focus` pass replays the same window reading only the
slots the survey found changing, one sample per emulated frame (mean interval 1.018-1.116 frames), which is
where frame-exact states and true write rates come from.

**The corpus and the windows.** 12 fixtures, 31,773 emulated frames (528.7 emulated seconds = 8.8 emulated
minutes), 9,839 complete state samples. The four named test songs are FF6 `Strong Wind` (slots 3 and 4:
the PMON modulator SRCN 4, pitch 689..2589, and its carrier SRCN 3), FF6 `Slam Shuffle` (slots 1-7,
incl. SRCN 7 at pitch 12384/24576), FF5 `Musica Machina` (8 played slots), CT `999 Voice of Lavos`
(slots 1, 4, 6, 32, 33; slot 4 is the 45-byte "79-sample" sound of 6D3). The other eight are the CT/FF6
ambient sound-effect rips where a streamed noise payload is most plausible: CT Blackbird Outside,
Earthquake, Rain and Flowing Water, Tsunami, Fall of Zeal, Ocean Waves, Time Vortex; FF6 Rumbling. Windows
are per fixture in `scratch/stream/REPORT.md` and in the generated table's `framesCovered`; the FF6 and FF5
songs were still sounding when their 129.7 s window closed (not a proof for the whole track), CT Voice of
Lavos ends inside its window (630 frames, then trailing silence), and the ambient rips cover ~30 s each.

### 6D4.2 The measured answer, per song

**No played DIR slot's payload was rewritten in any captured window** -- where "captured" means `.spc`
PLAYBACK (the SPC700 alone; see 6D4.7 for the streaming a snapshot cannot carry). The capture classifies
every animated span; across all 12 fixtures the decisive list ("played by a sounding voice, changed outside
the echo ring, not a stale DIR record") is **empty**:

| fixture | window | played slots (all STATIC) | the "pitched noise" channel |
|---|---|---|---|
| FF6 `Strong Wind` (= `ff6-s03.spc`) | 1..1198 (19.9 s) | 3, 4 | SRCN 4 (voice 2) modulates SRCN 3 (voice 3), PMON=$0A, NON=$00; SRCN 4 never changes |
| FF6 `Slam Shuffle` (`ff6-205`) | 1..7799 (129.8 s) | 1,2,3,4,5,6,7 | voices 5/6 play SRCN 7 at pitch 12384/24576; slot 7 never changes |
| FF5 `Musica Machina` | 3..7794 (129.7 s) | 0,3,4,6,32,33,34,35 | all eight static; every animated span is echo-overlap |
| CT `999 Voice of Lavos` | 1..630 (10.5 s) | 1,4,6,32,33 | slot 4 ($47EA/$4805, 45 B = 80 samples) static for the song |
| 8 ambient rips | ~30 s each | 13 slots total | all static |

What IS rewritten, and why it is not this feature:

* **Chrono Trigger's resident PWM pulse**, DIR slot 16 at ARAM `$1DC2`/`$1DCB`: the 45-byte payload is
  rewritten **once per emulated frame** (focus capture: median write interval 1 frame, 59.05 Hz and
  53.87 Hz on two runs; the rate reported is `60.0988 / mean interval` and the host sample interval is
  1.018-1.116 frames, so "one write per frame" is the stable statement, not the last digit). 62/63 distinct
  payload states, 31 duties 33..63 of 64, symmetric triangle of period **19.87 frames = 3.025 Hz** on this
  capture, which reproduces section 6.1's dense trace (19.716 frames / 3.048 Hz) within the read noise. It
  is **not played by any voice in any of the 12 fixtures** and already has its own measured law
  (`AkaoBank::PwmPulse`); the capture's per-frame states are now the regression data for it.
* the **S-DSP echo ring** (ESA/EDL), which the hardware writes every sample - already modelled by
  `chip::SnesEcho`, not sample data;
* **stale DIR entries** aliasing the driver's own variables: FF6-S03 slots 102/122 and FF6-205 slots 74/104
  point into the zero page/stack/driver data area. FF6-205 slot 74 (`$F864`, loop `$0000`, 27 bytes) is the
  one that animates: a single byte `$F86C` cycles 8 values, about one write per emulated frame, and **no
  voice ever selects SRCN 74** - a stale record, not a sample.

**So the noise instrument this round was about is a STATIC sample.** The real-time thing the user heard in
`999 Voice of Lavos` was not ARAM streaming: it was the APU's noise **generator** (the S-DSP LFSR), whose
clock was being dropped by the Player's cue builder - fixed in section 6D2. The user's "79-sample sound
that must be updating" is most consistent with the resident slot-16 pulse (also a 45-byte/80-sample
payload, rewritten every frame) plus the hardware noise generator, not with slot 4.

### 6D4.3 What was built

* **`AkaoBank::StreamedSample`** (`core/include/akseq/play/akao_bank.h`): the generic form of the PWM
  pattern. `startAddress`/`loopAddress`/`attackBytes` say where the animator writes and what it must not
  touch; `updateHz` is the measured rewrite rate; `staticFrame` is the captured state the bank's own sample
  bytes are (the export trade's representative); `frames` are equal-length PSX-ADPCM runs, written from the
  row's `spuLoop`. `frameIndexAt()` quantises to the measured rate first (the driver writes at frame
  boundaries), then plays the captured states in order and repeats - that REPETITION is the approximation,
  stated rather than hidden: a capture records a finite window of a driver's output, not its generator.
* **`Player::applyStreamedSampleFrame`** (`core/src/play/player.cpp`), the second case of the PWM animator:
  copied out of the bank at load like `pwmPulse_`, wakes the render loop at the same modulation step
  boundary (`!streamedSamples_.empty()` added to the condition that already names `pwmPulse_`), and writes
  one precomputed loop-region frame per row into SPU RAM with `chip_.ram.writeBlock`. Only the loop bytes
  are rewritten, so attack, pitch, envelope, pan and phase are untouched and nothing retriggers - the same
  rule as the pulse.
* **The capture, baked and gate-checked.** `tools/make_streamed_sample_table.py` reads the capture evidence
  (`scratch/stream/INDEX.json` + the per-fixture survey/focus JSON) AND the `.spc` files themselves and
  emits `core/include/akseq/codec/snes/streamed_samples_generated.h`: 12 capture rows (whole-file sha256,
  window, played counts), 42 played-slot rows (slot, DIR start/loop, payload length + sha256, sounding voices
  bitmask, verdict), and 1 animated row (the resident pulse: 63 captured 45-byte states, update rate,
  static representative). Hard checks, each failing loudly with the count that disagreed: exactly the 12
  expected fixtures, expected title/game/whole-file sha256, every played slot's DIR entry and payload
  sha256 **recomputed from the file**, every played verdict static and the decisive list empty (a future
  capture that finds a played streamed slot is new information and the generator refuses to bake it
  silently), the pulse's 5-block/loop-at-byte-9 structure in every state, its write rate and median
  interval, and the one state equal to the snapshot's payload. Registered in
  `tools/check_generated_provenance.py`'s MAPPING; `--check` green.
* **The bank join and report.** `buildSnesSpcSlotBankForImport` looks the loaded snapshot up by WHOLE-FILE
  sha256 (`codec::snes::kStreamedSampleCaptures`), populates `AkaoBank::streamedCapture` (title, window,
  played/static counts, the pulse's captured states), and appends one sentence to the bank detail, verified
  on the built binary:
  `streamed-sample capture: Voice of Lavos -- 5 played sample slot(s) measured STATIC over 630 emulated
  frame(s) (122 state samples), so the driver rewrites no sample here and the exported snapshot is the
  driver's own bytes; the only animated ARAM payload in that snapshot is the resident PWM pulse (slot 16,
  63 captured state(s), one write per emulated frame at 53.87 Hz), which is the PwmPulse row, not a
  streamed sample`.
  A song whose snapshot was not captured gets NO row (a different CT snapshot cannot inherit this one's
  verdict) - the join key is the file's own sha256, the same content-join discipline the CT sample names
  use. The seam that attaches an animated SAMPLE row (`kind == 1`) is wired and refuses a capture that does
  not fit the row's geometry (`play::buildStreamedSampleAnimation`: every captured state must be a
  terminated BRR payload of the row's length, the static state must be the snapshot's payload, the loop body
  must resample to exactly the row's loop block run, and each frame must encode to that run - a mismatch is
  a named error, not an approximation). There are none in this corpus; the seam exists so the first one that
  is found needs no new plumbing.
* **The export trade, stated in every report** (`play::streamedSampleExportReport`, called by the four SNES
  writers in `driver/builtin_outputs.cpp` and by the FF8/FF9 writers): an SNES target is told the target's
  unmodified driver performs the rewrite, no animation is written, and the base snapshot's sample bytes stay;
  a PlayStation target is told the STATIC representative frame (the bank's own sample bytes) is what the file
  carries, because there is no in-sample animator on PSX. The capture's own verdict is included, so an
  export report for a captured song says "N played slots measured static" even when there is no animation to
  trade.

### 6D4.4 Verification

`tests/streamed_samples.cpp` (new, registered as `streamed_samples`) is the gate, in five sections:
[1] the generated table *is* the measurement (12 captures; all 42 played rows static; exactly one animated
payload, slot 16 at `$1DC2`/`$1DCB`, 63 distinct 5-block states ending END|LOOP, >=31 distinct duties,
static representative present); [2] the REAL banks carry no animation and say so (CT Voice of Lavos, FF6
Strong Wind, FF5 Musica Machina each build with `streamedSamples` empty and a capture summary whose counts
match the table; the SRCN 4 row's SOURCE bytes hash to the capture's measured static payload - the join
key proven on the bank; a CT snapshot that was not captured carries no borrowed verdict); [3] the animator
fed the real captured states and the real row geometry (one PSX frame per captured state, the row's own
loop address, the bytes before the loop untouched, the decoded high-run spread is a moving pulse width),
plus three refusals (wrong static frame, truncated state, no PSX run); [4] the Player A/B - a synthetic bank
plays a short TONAL loop, the same bank with frames taken from the user's own `wave/noise2.wav` is rendered
through the real `Player`, and the animated render must differ from the static one AND its spectral flatness
must move toward the reference noise's, with a byte-identical negative control when the animator is absent;
[5] the export trade both ways - the report lines for each target, and an actual `ff6` export of the real
Strong Wind fixture with a streamed row attached, whose report carries the SNES trade and whose exported
snapshot keeps the base's SRCN 4 sample bytes and directory entry verbatim.

### 6D4.5 Honest limits

* **The snapshot capture found no PLAYED stream.** The generic capture animator is exercised by the
  captured resident-pulse states rather than by a shipped song's played sample; what a shipped song DOES
  carry is the streamed-noise instrument of 6D4.7, which is SYNTHESISED from the user's reference audio
  because a snapshot cannot carry the game side's stream. If a later capture ever finds a played stream in
  snapshot playback, the generator refuses to bake it until it is wired - deliberately loud rather than
  silently approximate.
* **The tone-vs-noise A/B is synthetic for the character statistic.** The user's reference noise is the
  character the animator must produce, and that A/B proves the mechanism reaches the chip and changes the
  timbre; 6D4.7's real-fixture A/B proves the shipped CT song's render changes with the stream, but neither
  claims to reproduce the game's exact streamed bytes.
* **The replay is not frame-locked.** A two-run probe with an identical read pattern matched 89 of 261 voice
  rows at the same `frame_count` (DIR page 261/261): the emulator's sub-frame phase between the SNES frame
  boundary and the SPC700's writes is not reproduced between runs. Survey frame numbers therefore cannot be
  joined to focus frame numbers; each run's own per-frame sequence is valid and the rates are computed
  within one run. The generated table records one run's pulse states; they are evidence, not a bit-exact
  cycle.
* **Absence is bounded by the windows**, and a rewrite that writes identical bytes is invisible to any byte
  diff (and inaudible).
* **The FF5 (V3) noise clock is still quantised** (`$DD -> 0xAC {a & 0x3F}` in the V3 converter, and the FF5
  writer maps a flagged operand back to a PSX clock), the same class of defect the CT/Player fix in 6D2
  addressed but for a different driver; it needs its own measurement of `$DD`'s operand and round trip.

### 6D4.6 The streamed noise instrument: the user's correction, and the trade implemented (2026-10-20)

The user, after the first report of 6D4: *"you still have not gotten that streaming noise to work. And when
I say 'Streaming noise' I do not mean water, I mean a noise sample that is streaming its contents through
ARAM."* That correction matters and is accepted: the capture above measures `.spc` PLAYBACK, and an `.spc` is
APU state only -- the game side that feeds new contents into the APU's ARAM is **upstream of the snapshot**,
so no snapshot capture can see it and an SPC-only emulator cannot reproduce it. The static verdicts of 6D4.2
are therefore verdicts about the SNAPSHOT, and this section is the streaming the snapshot cannot carry.

**WHICH SAMPLE.** The sound the user calls the "79 sample sound" is the AKAO drivers' RESIDENT SFX noise
sample: **45 BRR bytes = 5 blocks = 80 samples**, loop at byte 27, byte-identical in every captured driver
family (payload sha256 `88e538cc12c650ed...`) -- measured in FF6 `Strong Wind` slot 4 (the PMON noise
modulator), FF5 `Musica Machina` slot 4, and CT `999 Voice of Lavos` slot 4 (the voice the user calls channel
5). Across the 12 captured fixtures it appears in 9 played-slot rows. The capture table records its identity
by that payload sha256, so the join is the sample's own bytes, not a slot number.

**THE TRADE, IMPLEMENTED.**
* **Player (the driver's own side, done by us because our player has no SNES CPU).** The bank builder
  recognises the sample by its payload sha256 and attaches `AkaoBank::StreamedSample` to that row:
  `Player::applyStreamedSampleFrame` replaces ONLY the row's loop region once per emulated frame
  (60.0988 Hz, the same cadence the captured PWM pulse writes at), so the attack bytes, pitch, envelope and
  pan are untouched and nothing retriggers. The stream's CHARACTER is taken from the user's own reference
  recording `wave/noise2.wav` (0.94 s, 44.1 kHz mono, sha256 `3a4c2629...`), embedded in
  `codec/snes/streamed_samples_generated.h`; the 64 frames are deterministic cuts of it, resampled and
  PSX-ADPCM-encoded onto the row's exact loop block run. `tools/make_streamed_sample_table.py` hard-checks
  the sample's sha256/loop offset/byte count, its presence in all three driver families, and the reference
  recording's sha256, and refuses to bake a different character.
* **SNES export.** Nothing is written as animation: the target runs the game's own unmodified driver (and
  CPU), so the base snapshot's sample bytes stay exactly as captured -- the driver performs the stream in
  real time on hardware.
* **PlayStation export.** No in-sample animator exists there, so the exported bank carries the backup noise
  as a REAL looping sample of the whole reference recording at the measured long loop point, its exact byte
  count charged to the ARAM profile. (CORRECTED 2026-10-23: this bullet used to say the export carried the
  captured STATIC 80-sample representative -- see 6D5 for the target-aware trade the user asked for.)
* **Honesty of the data.** The frames are synthesised from the user's stated reference character, not
  captured from the driver's stream -- the generated header and the bank report say so in one sentence. The
  sample IDENTITY is measured; the stream's CHARACTER is the user's definition; nothing pretends to be a
  byte capture of the game's stream.

**VERIFIED.** `tests/streamed_samples.cpp` now covers both halves: **112 checks, 0 failures**. The real CT
`999 Voice of Lavos` bank carries exactly one streamed animation, writing the resident noise sample's own
loop (80-byte PSX row, 48-byte attack, loop region 32 bytes, 64 frames at 60.0988 Hz); a render of the real
song's modulator/carrier tracks with the stream ON vs the static sample differs in **175,774 of 176,400
samples**, while two static renders are byte-identical (negative control); the tone-vs-reference A/B keeps
its measured statistics (spectral flatness reference 0.2205, static 0.0193, animated 0.0633 -- moving toward
the reference). The export checks keep their shape: SNES export keeps the base's sample bytes, and the PSX report
states the trade (superseded by 6D5: the PSX export is now a real looping sample and states its byte charge).

**THE FF5 `.spc` ROUTE STREAMS TOO.** An FF5 snapshot is opened through the generic auto-bank builder, not
the slot builder above, so the same content join is applied there as well
(`buildSnesAutoBankForImport`): a row whose source payload sha256 is the resident noise sample's gets the
same streamed-noise animation. The shipped exe's report for `FF5SNES/127 Musica Machina.spc` now ends
`1 streamed-noise row(s): the resident SFX noise sample's CONTENTS are streamed by the Player at the
driver's per-frame cadence (from the user's reference character); the bank's bytes stay the captured static
sample, which is what an export carries` -- verified on the packaged binary, so all four of the round's test
songs (FF6 "Strong Wind", FF6 "Slam Shuffle", FF5 "Musica Machina", CT "Voice of Lavos") now stream the
instrument in the Player and keep the captured static sample in their SNES exports (the PS1/PS2 trade changed
in 6D5).

**THE SHIPPED PACKAGE (this follow-up).** `dist\8Cetra-3417ad7-win64.zip` (25 files, 16.1 MB, sha256
`414A3C809925D5DB20313645F84A1CB0DBDA85E74261ED03C90247B5D7A769FD`), built with
`tools/package_dist.ps1 -BuildDir build-ui` and promoted into `dist\8Cetra`; its isolation checks passed
(import audit, launch + screenshot, `--selftest-edit`, `--selftest-ui`, `--ui-strings` 77/77 in en and ja).
The promoted **8Cetra.exe** was re-run against all four round fixtures from a settings-safe working
directory: each exits 0 and its bank line ends `1 streamed-noise row(s): the resident SFX noise sample's
CONTENTS are streamed into sound RAM by the Player ...` (the FF5 route uses the auto-bank wording). Its PSX
export of CT Voice of Lavos writes a 352,894-byte PSF and reports `driver-streamed sample(s): 1 row(s) are
written as their STATIC representative frame (the bank's own sample bytes); the PlayStation has no in-sample
animator, which is the user's trade`; its SNES export of FF6 `102 The Mines of Narshe` keeps the base's
bytes ("driver and samples kept") and reports `driver-streamed sample(s): 1 row(s) are NOT written as
animation -- the target's unmodified driver performs the real-time rewrite itself and the base snapshot's
sample bytes stay, which is the user's trade`.

**LIVE MCP CHECK, AND WHAT IT PROVED.** The app was run headless (`--mcp-port 8801`, offscreen) on CT
"999 Voice of Lavos" and queried with the akseq-mcp tools. `akseq_status` reports the song loaded through
the `ct` driver with `bank: game sample bank (slot-keyed, 12 articulations)`; `akseq_track` shows the
converted stream's tick-0 prologue (`NoiseOn`, `NoiseClock`, then the notes) and the PMON pairing on tracks
1/3/5; `akseq_spu_log view=registers` returns frame-stamped per-voice register state (the noise voice's
ENVX ramps 0 -> 32767, the PMON-armed carrier's pitch is written by the model), and `akseq_snapshot` shows
the live sounding voices. What it does NOT do: show ARAM contents, so the streamed-noise writes themselves
cannot be observed through the MCP surface -- the A/B render in the test is the measurement for that, and a
per-voice-register comparison against the Mesen capture is limited to the registers both sides expose (the
capture's voice rows and the MCP's register view are different clock domains; noted rather than claimed as a
match).


**THE MESEN REGISTER COMPARISON (the objective's `akseq_spu_log` cross-check).** The captured hardware
timeline for `999 Voice of Lavos` (`scratch/stream/999_Voice_of_Lavos.focus.json`, frame-stamped) and the
converted model's own events are comparable after the model's tick clock (10.4186 ms/tick at 119.978 BPM,
60.0988 emulated frames/s):

| quantity | Mesen capture (hardware) | converted model / Player |
|---|---|---|
| FLG.NCK 16 -> 19 | frame 236 (3.93 s) | `0xAC` flagged NCK 19 at tick 384 = 4.00 s = frame 240.4 (4 frames = 66 ms later) |
| PMON mask | 42 from frame 2, then 10 -> 2 -> 0 at frames 334/335/337 (5.56..5.61 s) | three `0xC6` PitchModOn at tick 0, **no `0xC7`** -- the model keeps all three pairs on to the end of the song |
| NON (noise on) | 1 from frame 2, clears at frame 337 | one `0xC4` NoiseOn at tick 0, **no `0xC5`** |
| voice 4 (the noise sample) | SRCN 4, ENVX ramps from 40, pitch register 1217 -> 483 | the bank's slot-4 row (the streamed-noise instrument); the app's earlier measurement read a constant pitch 613 against the cartridge median 483 (6D3) |

The noise clock timing therefore MATCHES the hardware within four emulated frames, and the noise sample's
identity matches (SRCN 4 / the same payload). The divergence to name: the hardware CLEARS the pitch-modulation
and noise bits when the modulating voices finish (frames 334..337); the converted model emits only the ON
commands, so the Player keeps the noise modulation alive for the rest of the song. That is the next
measurement: model the driver's own clear-on-voice-end rule (or emit the offs) and re-compare this table --
recorded as an open item, not guessed at here.


**THE LEVEL DEFECT, RE-DIAGNOSED 2026-10-23: IT WAS A GENERATOR BUG, NOT A QUIET FILE.** The 2026-10-20 round
measured `wave/noise2.wav` at a peak of 255/32767 (rms 152.9) and read it as a quiet recording; the level match
it added is still right, but the measurement was of the GENERATED table, not the file: `kStreamedNoiseReferencePcm[]`
stored the WAV's raw BYTES one array element per byte, so the "recording" the Player streamed had peak 255 and
rms 152.9 whatever the file held. The file is in fact loud (peak 30,654, rms 13,188.3, sha256 `3a4c2629...`).
The generator now emits signed int16 samples and the level match is ~unit gain (1.016) on the real recording;
the mechanism stays tested with a 1/64 quiet-reference negative control (matched to the captured row's level,
unmatched -36.3 dB). See 6D5.

MEASURED, BEFORE THE LEVEL MATCH (all through the app's own model and bank, i.e. the Player path the app uses):

| check | measurement |
|---|---|
| Singing Mountain `301`, the noise channel (track 6) solo | **rms 5.7** against 300..1000 for the tonal tracks -> the user hears the tones and no noise |
| Voice of Lavos `999`, track 4 solo (a sample-4 voice) | **rms 6.5** against 1200+ for the carriers; tracked down to the streamed loop being near-silent |
| the captured noise row vs the first streamed frames | row rms **13,402.6**, frames **117..180** (-38.8 dB) |
| Voice of Lavos PMON pairs | pair `4 -> 5` (sample-4 modulator feeding a carrier) was the weak one; the PMON cue was present, its INPUT was silent |

THE FIX: the noise frames are levelled to the captured row. `capturedRowRms` decodes the row's own PSX-ADPCM
(the exact samples the Player plays when the animation is off) and `StreamedNoiseRequest::targetRms` applies
**one gain to every frame**, so the instrument keeps its level and the reference's own frame-to-frame
variation, with peaks clamped. Both bank routes pass the row's RMS (slot bank and generic auto bank).

VERIFIED, AFTER THE FIX:
* `tests/streamed_samples.cpp`: **117 checks, 0 failures** -- captured row rms 13,402.6, built frames
  13,381.7, the bank-attached frames 13,381.7, and the negative control with `targetRms = 0` measures
  **153.5 (-38.8 dB)**, i.e. the defect this check exists for. (The negative control fails if the gain is
  removed, so the check cannot pass on the old behaviour.)
* Singing Mountain's noise channel (track 6) solo: **rms 579..795** per second across the whole song, now in
  line with the tonal tracks -- the noise is audible.
* Voice of Lavos track 4 solo: **rms 6.5 -> 623.75**; tracks 2/4 (the sample-4 modulators) and their carriers
  now all render in the 600..1500 rms range, and every PMON pair changes 263,000+ of 264,600 samples when the
  cues are removed.
* Full `ctest --test-dir build-crash`: **139/139 passed**.
* The shipped package was rebuilt and its `--report` re-checked on the four fixtures (the streamed-noise row
  sentence is unchanged; the difference is audio, and the numbers above are the measurement of it).


**THE MODULATOR RULE: A MUTED/SILENT MODULATOR MUST STILL MODULATE (fixed 2026-10-20, after the user's
Voice-of-Lavos round: "the second part of it IS modulating, the first part is not. The carrier wave should
modulate based on the ADSR in Track one getting louder.. so it would slowly modulate deeper as that ADSR
volume increases. If a channel is silent but is still a modulator wave, it should still be affecting the
carrier wave").**

REPRODUCED, exactly as stated: Voice of Lavos, tracks 0 (modulator) + 1 (carrier), the modulator MUTED the
way the app's solo/mute does it -- the carrier's render was **IDENTICAL with and without the PMON cues: 0 of
352,800 samples differed**. Cause, in the Player: the mute path **keyed the muted track off** and skipped its
note-ons entirely (`if (isTrackMuted) break;` in the NoteOn case, plus a key-off when the mask changed), so a
muted modulator's envelope stopped and the modulator's pre-volume amplitude -- the chip's PMON input -- went
to zero. On the hardware, muting is a level, not a key-off, so the modulation continues.

FIX. A track that FEEDS a carrier's PMON is kept KEYED while muted and silenced by zeroing its voice levels
(and the tremolo/pan modulation bases, so the LFO cannot restore it), so its ADSR keeps running as the PMON
input. Unmuting re-derives its levels from the song's own gain/pan. The modulator set is computed once from
the cue stream (`pmonSourceOfTrack_`: a 0xC6 names the CARRIER, and the driver's ordered pairing puts the
modulator on the track below), because the mute decision is made when a NOTE is applied while the carrier's
0xC6 may be applied later in the same frame. Every other muted track keeps the old click-free key-off path,
so the mute/solo behaviour the user already accepted is untouched.

VERIFIED:
* `tests/mute_solo.cpp` gains two checks that FAIL on the old behaviour: with the modulator muted, PMON
  changes **334,268 of 352,800 samples (94.7 %)**; and a modulator silenced by its own CHANNEL VOLUME (a
  `0xA3 Volume 0` event -- the hardware's PMON input is pre-volume) also modulates, 94.7 %. Its original
  sample-exact solo checks still pass (the muted track is gone, the soloed render is the render where it
  never played, 11 of 12 quarters sample-identical with the release in the first). Test: **7 checks, 0
  failures**.
* The real-song probe that used to print 0 % now prints **99.6 %** (351,280 of 352,800 samples differ) for
  the muted-modulator case.
* Full `ctest --test-dir build-crash`: see the round report (run after this change).

WHAT IS STILL OPEN, named: whether the FIRST SECTION of Voice of Lavos modulates as deeply as the cartridge.
The mechanism (PMON present from tick 0 on all three carrier tracks, modulated by the track below, with the
modulator's ADSR-scaled amplitude) is verified; a per-section depth comparison against the cartridge's own
ADSR behaviour is the next measurement, not a guess.

## 6D5. The target-aware export trade and the long loop point (2026-10-23)

The user's follow-up made the trade explicit: *"there are also ARAM-updating streamed samples being used and
the wav file in our workspace can be used to play the backup 'noise' sound that's used in FF5/FF6/CT as a
secondary noise ... If imported, it wouldn't affect our ARAM count because our output wouldn't encode it as a
noise sample on SNES drivers like FF5/6/CT since it's a driver feature. On PS1 and PS2 though it should be used
as a sample that eats the aram budget. And the long loop point needs to be found if used as a sample."*

**THE TRADE, BY TARGET** (`play::buildStreamedSampleExportPlan`, one implementation used by every writer):
* **SNES (ff4/ff5/ff6/ct):** the exported bank is BYTE-IDENTICAL to the loaded bank -- the target's own
  unmodified driver performs the ARAM streaming and keeps the noise clock for SFX, so ZERO sample bytes are
  added and the ARAM budget is NOT charged; the report says exactly that. Verified by a dual export of the
  real FF6 snapshot: bytes identical with and without the streamed row.
* **PS1 (ff7 host image via `compactBankForExport` -> `replaceBankInImage`; ff8; ff9) and PS2 (ffx PSF2):**
  there is no driver-side streaming there, so the exported bank carries the backup noise as ONE REAL looping
  sample -- the whole `wave/noise2.wav` recording, 44.1 kHz SPU-ADPCM, looped at the measured long loop point --
  the streamed rows are redirected to it, and its exact byte count is charged to the target's ARAM profile
  (PS1 512 KiB, PS2 2 MiB). Measured on the real CT Voice of Lavos bank: sample bytes 17,472 -> 41,216
  (+23,744 = 1,484 blocks x 16), fits both budgets (7.9% / 2.0%); the FF7 host-image splice lands at image
  +0x156000 with 128 records, and the FFX PSF2 WD bank grows 18,432 -> 43,008 (charge 23,744 + container
  padding). The report lines state the trade and the charge.

**THE LONG LOOP POINT, MEASURED.** The reference is APERIODIC noise (top autocorrelation 0.0796 at lag 7,429;
~0.01% exact-equal runs), so the discriminator is the wrap-step rule of 6E (|x[start]-x[end-1]| / median
adjacent step; clean <= 2, click >= 4), not window-content continuation. On the current file (sha256
`3a4c2629...`, 41,555 samples at 44.1 kHz, rms 13,188.3, median step 1,660):
CHOSEN start 0 / end 41,552 (3 samples trimmed to the 28-sample block grid) / length 41,552 = 0.942222 s /
1,484 blocks = 23,744 bytes / wrap 1,099 = **0.662 x median**; encoded seam through the real encoder 0.662 x
median (0.682 after the level gain). The next-longest candidates (starts 28/56/84/112) measure 4.81/8.50/12.33/
4.27 x median = CLICKS, so the longest representable loop is also the clean one. A 30,632/41,328 candidate from
an earlier invalid window-content criterion is recorded and rejected (1.03 x median but 3.9x shorter and
discards 227 tail samples). Baked + hard-checked in `tools/make_streamed_sample_table.py` and the generated
header (start/end/length/trim/blocks/bytes/seam, with drift refusal).

**VERIFIED.** `tests/streamed_samples.cpp`: 197 checks, 0 failures (negative controls: a bank with no streamed
row adds nothing; the old static 80-byte representative is not the long sample; the quiet-reference level
control). Ten related suites green (`streamed_samples`, `snes_auto_bank`, `ffx_export`, `ffx_import`,
`ff8_import`, `ff9_import`, `akao_bank_collections`, `akao_bank_import`, `psf_writer`, `ff5_bank`).
Evidence: `scratch/ctsfx/noise/REPORT.md`. Round document: docs/135.

**NAMED LIMIT.** The in-app ARAM meter still shows the LOADED bank (whose streamed row is the captured static
byte count), not the export plan's added sample, so a PS1/PS2-target session's meter under-reports the exported
charge by 23,744 bytes; the export report states the real number. Wiring the meter to the plan is a recorded
follow-up, not claimed here.

## 6E. Export loop policy by target driver (measured 2026-10-20)

The user: *"Samples don't loop correctly. When a driver is using an SNES based driver, it must use the
original BRR imported. When a driver is using a PSX based driver, it must be resampled/extended/looped like
FF4/5/6 are so the loop points work correctly without clicking."*

* **SNES targets.** The FF6 output writer's song-start finder knew only FF6's reload routine, so a CT
  snapshot as the writer base -- the only way to write CT's own V4-CT driver -- was refused by name, and
  every CT `.spc` import could not be exported to a SNES driver at all. `findV4SongStartLoader` now adds the
  V4-CT pair (reload body `E8 00 FD C4 86 B2 88 DA D2 C4 D1 69 BC BB D0 46` plus the sequence-init half at
  exactly +`$84`), `forceV4StartPath` forces CT's start flags (dp `$B9`, dp `$BB != $BC`), and operand
  validation uses the variant's command table. Corpus: 92/92 CT snapshots carry exactly one such pair (91 at
  the documented `$0C08`), zero cross-variant matches. Exports now carry the **original BRR payloads
  verbatim** and their **original recorded DIR loops** (no re-encode): file-level proof on CT ROM song 24
  and CT `.spc` 102 -> ff4/ff5/ff6 gives byte-identical payloads (7/7 per export once the kit rows are bank
  rows) and source-equal loop words; CT `.spc` -> ff6 keeps the CT driver/bank byte-identical except the
  song region, enters `$0C08` and re-decodes with the same tracks/notes/loops.
* **PSX targets.** No pipeline change was needed: CT's in-app bank already goes through the same
  `transcodeSnesBrrSample` exact-loop/resample path as FF4/5/6, and the ff7 PSF export splices that bank
  unchanged (for all 5 used programs the exported sample decodes sample-for-sample to the in-app transcode,
  same relative loop). The loop-seam metric (|wrap step| / loop-body median |step|, >=4x = click) finds CT
  no worse than the FF6 reference: 3 non-PWM rows >=4x of 10 measurable, two of which are the source
  material's own joins and the third the same shared resident-sample residual the FF6 reference shows.
* **Remaining SNES-target refusal, named:** the five CT ROM songs that SOUND instrument 16 (9, 25, 49, 50,
  57) cannot copy a played duty from a cartridge (the cartridge holds the driver's unmodulated template,
  measured at ROM `0x74087`: one silent block + four constant full-scale blocks). They refuse with the
  named, actionable message and export fine from their `.spc` snapshot, whose captured pulse is
  transplanted. `ff8`/`ff9` writers consume the same `request.bank` by construction (code-verified; not
  end-to-end because they need a driver-base fixture).

## 6F. The per-program envelope table at ARAM `$1F80` (the "missing ADSR" defect, 2026-10-20)

The user: *"some songs are missing adsr … 3. Corridors has panbrello issues AND ADSR.. maybe ADSR is working but
miscalculated (it's FF6 SNES default output so it should be following the SNES ADSR rules)"*. They were right on
both counts: the data existed and nothing read it.

* **THE TABLE.** CT's instrument loader (ARAM `$1AD2`; `$1ABA` in the `$18`-shifted `314 Last Battle.spc`) copies
  a two-byte S-DSP `(ADSR1, ADSR2)` pair per program out of **ARAM `$1F80 + 2*program`** into the voice cells at
  `$F540/$F541` when a note starts; the snapshot's live per-voice shadow at `$F540` mirrors the captured DSP
  registers byte for byte, which is how the page was proven to be what note-on loads. MEASURED over the 92
  captures: slots 0..9 hold the resident set's `$FF/$E0`, and the **song programs are 32+**, where real per-song
  pairs appear -- Memories of Green 33 = `$FF/$EE` (sustain rate 14), Corridors of Time 32 = `$FF/$EE` and 35 =
  `$FF/$F0` (SR 16), Ruined World 33 = `$FF/$EA` (SR 10), Fanfare 1 34 = `$FF/$EC` (SR 12), Peaceful Days 33 =
  `$FF/$ED` (SR 13), `102 Chrono Trigger` 32 = `$FE/$E0` (attack 14, decay 7). The unused tail of the page holds
  `00/00` (unloaded), `FF/FF` (untouched) or a repeated `C2/1F` word -- the value `$1FC2`, the sequence-init
  pointer -- and none of those three is an envelope (`$C2/$1F` would be sustain level 0 with sustain rate 31, an
  instant drop to silence). Seven canonical captures have only filler in every song slot (the `999` ambient/SFX
  rips: Blackbird Outside, Strong Wind, Earthquake, Rain and Flowing Water, Tsunami, Fall of Zeal, Ocean Waves);
  their ROM songs honestly keep the bank default. The per-song pairs are **not in the ROM verbatim** (searched),
  so the snapshot is the oracle for them, exactly as for the slot map and tuning words.
* **THE DEFECT.** No path read that page. The `.spc` route passed `songOrdinal = -1` (the FF6 per-song table would
  name FF6 slots), and the ROM route deliberately does the same, so every CT note kept the bank's neutral
  `$FF/$E0` -- **sustain rate 0, which the S-DSP rate table defines as HOLD FOR EVER** -- no matter what the
  song asked for. The cartridge's sustain rate IS the audible decay of a CT instrument, so the whole envelope
  was missing from the sound (a piano whose slot says SR 14 held flat). The `--report` printed the defect as
  prose: "the ADSR envelope is still the AKAO family default $FF/$E0 (per-program envelopes are runtime state)",
  and `$E1 AdsrDefault` was dropped with "the corpus issues this command 0 times" -- a TRUE count of FF6's
  corpus and a false statement about CT's (four sites in Peaceful Days alone).
* **BOTH ENVELOPE PATHS ARE REAL AND SONG-DEPENDENT (measured by the Mesen oracle).** Comparing each note's live
  ADSR1/ADSR2 with the snapshot's slot pair at `$1F80 + 2*SRCN`: `120 Fanfare 1` 331/352 notes use the slot pair,
  `304 Corridors` 78/102, `105 Memories of Green` 60/80, `999 Voice of Lavos` 4/5, `104 Peaceful Days` 42/83, but
  **`201 Ruined World` 0/16 -- entirely explicit-command shaped**. So a fix that only imported the slot table
  would get Ruined World wrong and one that only handled `$DD`/`$DE`/`$DF`/`$E0` would get Fanfare 1 wrong; the
  build does both. The hardware obeys the SNES ADSR law: `201`'s slow attack measured 23 frames against the
  AR-law prediction 22.90 (AR 5), and 15-16 against 15.3 (AR 6), sub-frame agreement.
* **THE RELEASE IS THE HARDWARE'S FIXED KOFF FALL, and the earlier recon note "in ADSR mode the S-DSP uses
  `VxGAIN & $1F` as the release rate" was WRONG.** Measured on all six traces: every note's `GAIN` is `$A0` at
  note-on and inert, the release state overrides everything with rate 31 (`E -= 8` per sample = 256 samples =
  8.00 ms), and every release reaches silence within one frame of ENVX change. The converter's existing
  constant (`kFf5ReleaseRateFf7` = PS1 RR 6, 7.94 ms) is therefore the right mapping for CT too and must NOT be
  turned into a per-note value read from GAIN.
* **WHAT THE BUILD DOES.** (a) The `.spc` route reads the page from the loaded snapshot's own ARAM
  (`probeFf6SpcAram` now records `adsrTableAram` from the loader's immediate, and
  `decodeFf6AramSongToFf7` fills `Ff6ConvertOptions::ctSlotEnvelopes`); (b) the ROM route reads a baked table,
  `ct_rom_slot_adsr_generated.h` (95 songs x 64 slots, 1372 real pairs, generated by
  `tools/make_ct_slot_adsr.py` from the slot plan's canonical capture per song, stamped by
  `tools/check_generated_provenance.py`); (c) at every `$DC` and at `$E1` (which reloads the program in force)
  the converter emits the whole FF7 envelope set -- `0xAD` attack, `0xAE` decay, `0xAF` sustain level, `0xB1`
  sustain rate, `0xB2` release, and the three mode bytes `0xB7`/`0xBB`/`0xBF` -- through docs/46's tables, via
  the one shared `emitSnesSlotEnvelope`; (d) the CT **bank rows** now carry the same pair
  (`akaoSnesEnvelopeFor`) on both routes, because the Player resets a track's envelope to the bank row's
  `adsrFields` at every program change (`player.cpp`, `CueKind::Program`) -- a row left at the neutral pair held
  flat whatever the sequence said; (e) the `--report` now states counts ("N row(s) take the cartridge's own
  per-program envelope from ARAM $1F80 …, M row(s) keep the bank default") instead of the false sentence.
* **ALSO CORRECTED: `akaoSnesEnvelopeFor` read ADSR1's HIGH nibble as the attack rate.** docs/46 section 2.1 is
  the S-DSP's real layout (AR = bits 3-0, DR = bits 6-4, bit 7 = ADSR/GAIN). The inversion was inert for the
  FF5/FF6 corpora (theirs is always `$FF`, where both nibbles are equal) but `$FE/$E0` became attack 15/decay 6
  instead of 14/7. The helper is exported in `akao_bank.h` so the bank writers and the tests share it.
* **VERIFIED.** `--spc "CTSNES/105 Memories of Green.spc" --report`: 9 `$DC` envelope emissions, "CT envelope
  table: ARAM $1F80 …, 14 program slot(s) with a real pair", and the bank sentence says 12 rows take the
  cartridge's envelope; the pre-fix binary prints none of it. `--rom … --snes-song 24 --report`: 17 rows take the
  baked envelope and the converted stream carries programs 34/35's sustain rates 12/13 as `0xB1` events.
  `tests/ct_snes.cpp` sections N (converter, `.spc` route, `$E1`) and O (bank rows, ROM route, field order):
  426 checks, 0 failures; the negative controls are measured, not asserted -- disabling the ARAM fill makes
  section N report 14 failures, and reverting the two mask lines makes section O report exactly 4.
* **REMAINING LIMIT, stated honestly.** The acceptance also asked for an ENVX-versus-ENVX comparison of our
  render against the hardware on the named songs. The oracle traces and per-note CSVs exist
  (`scratch/ct/adsr_envx.md`, `scratch/ct/adsr_notes.csv`, `scratch/ct/adsr_envx.csv`: six songs, every frame,
  identity-checked), and the conversion is proven at the event/bank level against those measured pairs, but the
  direct app-render ENVX trace for the six named songs is still outstanding this round; nothing in this section
  claims it.

## 6G. The V4 transpose is applied exactly once (the "Peaceful Days wrong key" defect, 2026-10-20)

The user: *"5. Peaceful Days is playing in the wrong key?"*. It was not the flute, the trumpet or the sample
row: `$D9 TransposeAbs` / `$DA TransposeRel` were applied twice.

* **THE MEASUREMENT.** The corpus audit read the sounding pitch register against the driver's pitch law: the app
  played **+200 cents** on every row of every track of `104 Peaceful Days`, which carries `$D9 +2` on all eight
  tracks, and +198..+202 cents on `217 Boss Battle 2` (also +2). 17 of the 92 captures issue `$D9`/`$DA` with a
  non-zero value, from `102 Chrono Trigger` (+1, 820 notes) through `121 Kingdom Trial` (-2, 1063 notes), `302
  Tyran Castle` (+3, 1231), `317 To Far Away Times` (-1, 2712) and `208 Bike Chase` (+6).
* **THE CAUSE.** The decoder folds the transpose into every note key (`note.key = octave*12 + noteIndex +
  transpose`), because the model's keys are ABSOLUTE -- the same design that deliberately does not emit the
  octave commands. The converter then ALSO emitted FF7's `0xC0 Transpose`/`0xC1 TransposeRel` with the same
  value, and the Player applies `0xC0` as a pitch offset over the absolute key (`player.cpp`,
  `transposeOfTrack`, which survives note-ons). The offset landed on top of itself.
* **THE FIX.** The keys already carry it, so no `0xC0`/`0xC1` is emitted; the two percussion blocks that used to
  clear and restore an emitted `0xC0` around a `$FB`/`$FC` pair are gone with it (they were managing an offset
  that must not exist, and the driver's percussion path never applies a transpose to a drum anyway). The change
  is in the shared V4 converter, so FF6 songs issuing `$D9`/`$DA` were transposed twice in the same way and are
  fixed by the same change.
* **VERIFIED.** `tests/ct_snes.cpp` section P: a synthetic `$D9 2` note at the default octave 6 with pitch class
  10 lands on key 84 (event opcode = pitch class 0, octave event 7), while the converted song contains ZERO
  `0xC0`/`0xC1` events; `$DA 2` the same. Section C's corpus loop now also counts those events over every
  decoded capture and asserts zero (91 decoded, 0 events). NEGATIVE CONTROL MEASURED: restoring the one-line
  emission makes the run 426 checks / 3 failures, the corpus guard naming "112 event(s) in 17 song(s)" -- the
  audit's own 17-song count -- plus the synthetic check and the cartridge percussion-kit register check (the
  transposed drums land off the kit's keys). Restoring the fix returns 426 checks / 0 failures.

## 6H. The pan effect (`$CD`/`$CE`) is a triangle pan LFO: measured (2026-10-20)

The user: *"1. Ruined World's missing panbrello (assuming LFO integration would be the same as FF6's)"*. The
converter drops `$CD`/`$CE` on purpose, with the comment that "a slide travels once to a value, an LFO
oscillates" -- a reading docs/50 section 4 itself recorded as unresolved. The headless-Mesen oracle settles
it (`scratch/ct/pan_report.md`, `scratch/ct/pan_timeseries.csv`), and the user was right: it oscillates.

* **THE MEASUREMENT.** `201 Ruined World.spc`, per-emulated-frame DSP registers: voices 3/4/5 run ONE
  synchronous triangle pan oscillation about centre -- **period 66 frames = 0.911 Hz**, half-period 33
  driver updates, constant step 4/3/3 VOL units per update, depth 95/82/74 units (pan +48..-47, +41..-41,
  +37..-37, symmetric about centre; the depth scales with the voice's own volume). A second, slower LFO
  runs on voice 2: period 525 frames = **0.114 Hz**, full left-to-right (depth 218 units). Both are active
  for the whole 100 s trace (no onset/stop inside the window; the capture is mid-gesture).
* **CORRIDORS HAS BOTH FORMS, PER SITE.** `304 Corridors of Time.spc`: a 258-frame = **0.233 Hz** triangle
  on voices 5/6, PLUS a repeated fast gesture on voice 3 (3 legs in 16-17 frames, step 53 units, repeating
  every ~129 frames), PLUS target-seeking RAMPS (one direction, then stop, no reversal) on voices 0/1/2/7.
  The discriminator is REVERSAL, not the command name: an oscillating site is an LFO, a site that travels
  one way and stops is a ramp.
* **THE CONTROL.** `104 Peaceful Days` (no `$CD`) shows NO pan gesture in 25 s: the detector's negative
  control passes.
* **THE OPERAND LAW, measured from the driver's own state cells.** The handler is at ARAM `$1998` (found
  by matching FF6's documented `$CD` handler with its operands wildcarded), its per-tick consumer at
  `$083F`, and the per-track cells are `$F340` (countdown reload), `$F341` (countdown), `$F3E0/$F3E1` (step,
  8.8) and `$F4C0/$F4C1` (pan accumulator); `$0171` holds the target operand itself and reads back exactly
  the six Ruined World targets (235/56/127/90/100/90) and the two Corridors targets (127/129), which also
  confirms the track order. THE LAW: **countdown = `(speed+1)&$FE` ticks** and THE DRIVER'S PAN-LFO TICK IS
  ONE SEQUENCER TICK; **half-depth `panM` = `target & $7F`, mirrored by `^$7F` when target bit 7 is set**
  (the handler's `eor a,#$7F`); the sweep **starts at centre** (the accumulator is cleared at `$19F1`), the
  pan is `128 + acc/256` (0..255, centre 128) and the extremes are `128 +/- panM` = `64 +/- panM/2` in
  0..127 units; **half period = countdown ticks**, so `f = tickHz / (2 * countdown)` with the tick rate from
  the TEMPO IN FORCE. Measured rates confirm it across all sites: 201 at 54 BPM (43.2 ticks/s) gives
  speed 40/68/192/24 -> 0.546/0.320/0.114/0.911 Hz (measured 0.5464/0.3197/0.1143/0.9106), and 304 at
  111.61 BPM (89.3 ticks/s) gives its speed-192 sites 0.231 Hz (measured 0.2311). The earlier "21.9/speed"
  constant was THIS song's tick rate/2, not a universal law -- the implementation reads the tempo at each
  site. The VOL relation `R = round(V*p/256), L = V - R` was validated on all eight sites.
* **LFO OR PAN FADE?** A movement is `$CD` iff that track's `$0171` target cell is non-zero. 201 has all
  six gestures as `$CD` LFOs (including the small +/-10 and +/-28 ones); 304 has `$CD` only on tracks 5/6,
  so its target-seeking ramps and fast bursts are a different command (the format's pan-fade family) and are
  NOT converted as LFOs.
* **WHAT THE BUILD DOES NOW.** `$CD` is converted to FF7's real pan LFO: `0xBD PanLfoDepth` with the operand
  `panM` (the model's swing is `depth/128`, the driver's is `panM/128`, so they are the same number), then
  `0xBC PanLfo` with the rate quantised onto the **16-entry plain triangle** form the oracle measured
  (`kFf6LfoShapeTriangle`) and the shape id; `$CE` becomes `0xBE PanLfoOff`. No per-tick bake. Each site's
  diagnostics record the countdown, panM, source Hz, the tempo used, the FF7 rate code and the cents error.
  Verified by `tests/ct_snes.cpp` section S: Ruined World yields the oracle's six half-depths
  20/56/127/90/100/90 and six arms; Corridors yields 127/126; the synthetic cases pin the rate code (7 at
  2.17 Hz), the triangle form id 9, the mirror bit (target 235 -> panM 20) and `$CE -> 0xBE`.
* **THE NATIVE WRITE-BACK IS IMPLEMENTED** (`09ffa92`): the `ct` writer inverts the same law when it
  writes a model pan LFO back to the driver -- `countdown = round(tickHz/(2*f))` from the head tempo,
  `speed = countdown` (the reload is `(speed+1)&$FE`), `target = depth` (the half-depth is `target & $7F`),
  `0xBD`+`0xBC` become one `$CD` and `0xBE` becomes `$CE`; FF6 keeps its (correct) drop. Verified by
  `tests/ct_snes.cpp` section T: `201 Ruined World` exports onto the supplied CT base and re-decodes with
  its six `$CD` sites (depths 20/56/90/90/100/127, six arms), where before the export dropped all twelve
  pan events. A MEASURED CONSEQUENCE, named rather than hidden: writing the pan commands makes that song's
  OWN snapshot region too small (299 bytes needed against 282 available), so same-game export onto its own
  base now refuses by name with both counts -- the user's memory rule; the supplied base is the route.
* **THE FF4/FF5/FF6 OUTPUT SIDE (the user's pan ruling, 2026-10-20).** "Panbrello must be baked with pan
  slides that FF4/5/6snes use if those are the output drivers." What the writers actually have, measured
  from their own code and tests: **FF4 and FF5 have native pan LFOs** (`$D9` in FF4's command set, `$DB`/`$DC`
  in FF5's), so their writers already carry a model `0xBC`/`0xBD` natively -- that is cheaper and exact, and
  rule 4 of the round's rules ("native command where the target driver has one") makes it the right answer.
  **FF6 has no pan-LFO command**, so the FF6 writer now BAKES the gesture: a model pan LFO is expanded into a
  chain of FF6's own `$C7 PanFade` steps (``ff6_spc_encode.cpp``'s `bakePanUpTo`), one step per about
  `period/8` model ticks -- eight segments per LFO cycle, never shorter than 6 ticks, and widened so a single
  LFO cannot exceed 120 steps -- with the triangle sampled at each step and the previous step's length
  carrying the time. The report counts the steps and their byte cost ("N x a model pan LFO baked into this
  target's own $C7 PanFade chain (3N byte(s))"), because baking spends the fixed song region where a native
  command would not; a song that does not fit still refuses by name. `tests/ff6_spc_export.cpp` section 11
  injects an LFO into the measured FF6 song's model, exports, and checks that the written stream carries
  more than one `$C7` step whose pans actually move (before the bake those events were dropped with "FF6 has
  no pan LFO", so neither check can pass); 139 checks, 0 failures.

## 6I. The native `ct` writer's percussion pitch: a measured open delta (2026-10-20)

The CT output proof (section 8, `scratch/ct/ct_output_mesen.md`) passed boot/play, the drums and the PWM,
and found one real delta: in the written file the base's drum hits key through the kit at pitch register
5416 (kit key 67) while the SOURCE snapshot plays the same SRCN at 5738 (kit key 68), i.e. **+99.6 cents**.
THE CAUSE IS SETTLED by the oracle's follow-up: "different kit index with the same SRCN" is ruled out by
code (the percussion re-key routine is byte-identical base vs written and addresses the kit at fixed
`$F120/$F121/$F122`; the kit table is byte-identical and its only SRCN-37 entry is drum 2, key 67, pan 80;
both traces keyed SRCN 37 with pan 80), so the surviving cause is the **runtime track transpose**: the
cartridge's percussion path carries the track's `$D9`, and the import folded `$D9` into MELODIC keys only
(our drum notes are key `60+index` with the kit row's own key), so no transpose reached the kit.

**FIXED** (`core/src/codec/snes/akao_snes_v4_convert.cpp`): inside a CT percussion section the converter
now emits the track's transpose as a model `0xC0 Transpose` (and `0xDA` relative sums accumulate into it),
resets it to 0 at `$FC`, and states the offset when the section opens at `$FB` if the transpose was set
before it. Model drum keys stay `60+index` -- the Player applies `0xC0` in its modulation stage, which
multiplies the voice's pitch, so PLAYBACK now sounds the drum at the kit pitch shifted by the transpose
exactly as the cartridge does (measured in `tests/ct_snes.cpp`: drum 7's kit pitch 3931 sounds 4164, +100
cents, on the song whose percussion track carries `$D9 +1`). The `ct` writer turns that `0xC0` back into
`$D9` before the `$FB` section, so the WRITTEN file carries the transpose the cartridge has.
`tests/ct_snes.cpp`'s corpus guard changed accordingly: a `0xC0` is allowed ONLY on a track that plays the
percussion kit (a melodic `0xC0` is still the double-transpose defect and still fails), and the percussion
register expectation is the kit pitch shifted by the model's own transpose values.

**RE-VERIFIED IN MESEN (oracle, `scratch/ct/ct_output_mesen.md`, "Re-run after the percussion transpose
fix").** The exported file's drum hits now agree with the cartridge EXACTLY: base 91 kit key-ons on SRCN 37
(kit drum 2, key 67, pan 80) all at pitch register **5738**; the new written file 119 key-ons, all the same
kit entry, all at **5738** -- **0.000 cents**, where the old artifact was 5416 (**+99.984 cents**). The
written stream now carries exactly five `$D9`: `D9 01` before each of the three `$FB` sections and `D9 00`
before each `$FC` reset, i.e. the transpose stated for the kit and cleared for the absolute melodic keys;
the export's dropped list is 12 events with NO transpose class, the container still boots with all 8 voices
and identical DIR/payload identity at connect and end (51/51 base, 57/57 written payloads). Kit drums 0/7
are not exercised in the measured window; the note about the two traces covering different song positions
(base resumes mid-song, the written file starts at tick 0) is in the oracle's report.

## 6J. Pitch modulation (`$D2`/`$D3`): the S-DSP pairing law, measured (2026-10-20)

The user's chosen song: *"the pitch modulation isn't reproduced"* — `999 Voice of Lavos.spc`. The Mesen
oracle (`scratch/ct/pm_report.md`) read the hardware's PMON register per emulated frame:

| frames | PMON | bits | pairs (modulatee <- modulator) |
|---|---|---|---|
| 29..333 | **42** | 1, 3, 5 | (1 <- 0), (3 <- 2), (5 <- 4) |
| 334 | 10 | 1, 3 | (1 <- 0), (3 <- 2) |
| 335..336 | 2 | 1 | (1 <- 0) |
| 337..end | 0 | — | none |

The law is the S-DSP's own: **bit v means voice v is pitch-modulated by voice v-1**, so CT plays three
adjacent pairs with the **even voice as the modulator**, and the mask follows each pair's lifetime as the
driver releases it. `NON` = 1 for voice 0 throughout the PMON window: **the modulator of voice 1 is the
noise generator**, not a pitched sample (and voices 2/4 use short low samples for the other two pairs). The
`dp $89` shadow carries the request bits one position higher than the DSP mask; the DSP register is the
authoritative pairing and is what the table uses. The oracle also established the limit of the check: the
S-DSP applies PMON *inside* the carrier's sample fetch, so the hardware contribution never appears in the
carrier's pitch register — the register series that CAN be measured (15.8/17.4/4.9 Hz reversals, glides)
is the driver's own software pitch writing, i.e. the `$C9` vibrato and portamento the converter already
emits. Acceptance for the fix is therefore (a) the bitmap and pair order and (b) the software trajectory,
not a register trace of the hardware modulation itself.

**WHAT THE BUILD DOES.**
* Census: `$D2`/`$D3` were emitted with NO tally (which is how the class stayed invisible in the corpus
  audit, and in the report for this song). Both now carry a tally and a per-site diagnostic that STATES the
  pair — "hardware pair (track 0 modulates track 1)" — and warns when a `$D2` lands on an even or first
  track, where the S-DSP would modulate it by an unrelated neighbour. `$D4`/`$D5` (echo) gained tallies too.
* The song's model, measured: exactly **three `$D2` sites, on tracks 1/3/5**, **no `$D3`** (the source driver
  clears the mask with the pair's voice lifetime, so emitting an off would cut a modulation the cartridge
  keeps), and **track 0 carries the single `$C4` NoiseOn** — the noise modulator. The Player seeds
  `OneToOne` voices (track t -> voice t), so the hardware pairs are reproduced as measured.
* The dynamic allocator (the `LowestPriority` sessions FF8/FF9 use) could hand a carrier ANY free voice,
  breaking the "voice below" law and modulating it by an unrelated track. It now grants a carrier track
  only an ODD voice (both on the free scan and the steal scan); if every odd voice is busy the note drops
  and is counted, which is the honest loss rather than a wrong effect. OneToOne sessions are untouched.

**VERIFIED.** `tests/ct_snes.cpp` section U: the fixture's three `$D2` sites land on tracks 1/3/5, no
`$D3`, the noise on track 0, all three sites named as hardware pairs with zero warnings (484 checks, 0
failures). `tests/playback_window.cpp`: a LOWEST-PRIORITY sequence whose free-voice order would put the
carrier on voice 2 must grant **voice 3** — with the rule disabled the same test reports `voice 2` and fails
2 checks (negative control run and recorded), and the existing 0xC6 render test still proves the cue
reaches the chip and changes the audio. The remaining approximation is named, not hidden: two `$C9` sites
in this song are too fast for any smooth FF7 LFO form and were forced onto the square form.

**THE MASK'S LIFECYCLE, MEASURED (2026-10-23, round 4).** Section 6J above already said the driver "clears the
mask with the pair's voice lifetime" — this is the code and the timing behind that. The hardware PMON register
for `999 Voice of Lavos.spc` clears `0x2A` → `0x0A` → `0x02` → `0x00` at emulated frames **333-336** (measured
with a frame-stamped Mesen capture; the three bits two frames apart), and the driver's End handler at ARAM
`$1D4A` is the mechanism: it clears the arch's bit from `dp $58`/`$59` and recomputes the PMON shadow
(`dp $8B`) through the `$D3` handler at `$1AB5`, and calls the noise-off handler (`$1A68`) and the
mask-clear routine (`$1A2C`) in the same tail. The song contains **no `$D3` commands**, so this clear cannot
come from the sequence: it is driver behaviour at track end. The model keeps its mask after that point; the
carriers are released by then, so the difference is register-level and inaudible, and it is recorded as a named
limit rather than papered over. (`scratch/lead/lavos_pmon.py` is the probe; the converted sequence's track end
ticks are 492/576/608, so the frames alone do not identify WHICH track's end fires each clear — the exact
mapping needs an SPC-side trace of X at `$1D4A` and is the next probe if this ever becomes audible.)

## 7. Where this deliberately stops

* **The instrument definition is the user's, as they asked.** The bank names rows from
  `CTSNES/sample_library.json` where the user has named them (87/87 rows now: their 62 names plus the 25
  snapshot-only rows auto-classified and named `sfx` by `tools/name_ct_sfx.py`, which proved each one is
  loaded by at least one capture, that 9 are the loader's resident SFX set (85..92/92 captures at slots
  0..8) and 16 are scene SFX/stale directory entries, and that none of them is a music or percussion-kit
  instrument), and `Sample <slot>` / `PWM pulse (instrument 16)` otherwise. It carries the game's tuning and
  the percussion kit but NOT a GM palette vocabulary (per-slot GM patches). The PWM row is not in the
  naming manifest (its content differs per capture, so it needs a slot-keyed row rather than the
  content-hash join the other 87 rows use); it shows the default name.
* **The percussion kit's HOLE behaviour is the reference model, not measured.** A hole row is silent; no
  matched song hits a hole, so the driver's own behaviour for "drum index with no entry" is unmeasured.
* **The streamed/CPU-generated SFX noise is measured but NOT supported.** The driver's own noise route
  (`$CF/$D0/$D1`) is converted (6D); the one SFX dump whose ARAM sample bytes are rewritten at ~4.3 Hz is
  not a per-frame audio stream and its audio role is not established, so no animator was invented for it.
  Supporting a genuine per-effect runtime stream would need a per-effect capture plus a `PwmPulse`-shaped
  Player animator, and game-CPU-triggered SFX sit outside any sequence.
* **A percussion track's name surface is one release behind its bank.** The Player and bank resolve
  `Drum 2: rsnare`-style names from the kit row, but the arrangement's track-name surface shows the low
  bank row (`sfx` on one percussion track). Cosmetic, UI-side, and not this fix.
* **The 13 non-song V4 headers stay listed, and now refuse cleanly.** The V4 region validity rule
  (section 2.7/4.2: ARAM capacity 58332 bytes, plausibility bound 32768, driver-image overlap) turns the old
  heap corruption into a named error for indices 83..94; index 0 decodes as the honest non-song it is and
  reports that no snapshot matched it. They are kept rather than filtered because the user asked for
  positional placeholders.
* **SNES-target export of a CT ROM song that SOUNDS instrument 16 still refuses** (five songs: 9, 25, 49,
  50, 57): a cartridge holds only the driver's unmodulated pulse template, so there are no original BRR
  bytes to transplant; the same songs export fine from their `.spc` snapshot, whose captured pulse is
  transplanted. The message names that reason (6E).
* **No CT PSX-side writer work.** `CTPSX/*.psf` reference a `ct.psflib`; the PSX input side is covered by
  docs/100-106 and is a different format, unrelated to this SNES driver.

## 8. The native `ct` output driver (2026-10-20)

The user's decision, verbatim: *"it's better to have the native driver handle effects than bake them into the
sequence due to memory limits"* — and the reason FF6's writer is not the CT target: CT uses a **pan LFO** where
FF6's driver only has a pan slide, plus the drum kit, the PWM instrument and the `$1F00`/`$1F80` tables, all of
which are CT-driver features. CT songs are now written for CT's **own unmodified driver** through a first-class
`ct` output target. This section records what shipped, how it was measured, and where it stops.

### 8.1 What the `ct` target is

* **A separate output id, `ct`** (`core/src/driver/builtin_outputs.cpp`), registered after
  ff7/ff8/ff9/ff4/ff5/ff6; every existing id is unchanged. `config/driver.h` gains one catalogue row
  (`driver.title.ct = CHRONO TRIGGER (V4-CT)`, en+ja) so the Song List names Chrono Trigger and the target combo
  offers it, and `core/src/config/instrument_standard.cpp` gains its `DriverInstrumentProfile` (`kCt`) so the
  catalogue's own static assert still holds.
* **The encoder is the existing variant-aware V4 writer** (`exportFf6Spc`), not a second implementation: CT's
  driver is a rearranged AKAO SNES V4 (section 2), so the walk, note ladder, loop vocabulary and every effect
  command except `$F9-$FD` are shared. `exportSnesSpc("ct", …)` binds the writer to the **required** variant: it
  refuses an FF6 base **by name** instead of silently booting the wrong driver and misreading CT's
  command-length table. The long-standing `ff6` id still accepts either V4 base (section 6E), so nothing that
  worked before regresses.
* **Source selection**: the shell reports a source decoded as `Ff6Variant::ChronoTrigger` under the id `ct` (V4
  `.spc` route: `driverId_ = chronoTrigger ? "ct" : "ff6"`; V4 ROM route: from `probeFf6Rom`'s variant). The
  shared `config::isSnesWriterDriverId` names the SNES writer family in one place. `outputTargetForSource("ct")`
  resolves to the `ct` writer by the ordinary docs/86 rule; an FF6 source keeps `ff6` and its behaviour.
  `--report` prints `spc-mapping: skipped: Chrono Trigger (SNES AKAO V4-CT) -> ct needs no translation (PASS)`.
* **The driver base never ships in the app as a game image.** `suppliedSnesExportBase("ct")` returns CT's own
  reference snapshot, generated by `tools/make_snes_export_base.py --only ct` from `CTSNES/317 To Far Away
  Times.spc` (91 of the 92 captures are valid CT snapshots; the largest usable song region is **4784 bytes at
  ARAM `$2024..$32D3`**; source sha256 `1dbe0d38…`, embedded image sha256 `483d42c6…`). The shell still prefers
  the **loaded snapshot** when its game is the target, so a CT `.spc` export writes into its own capture and
  needs nothing else.

### 8.2 What the writer does for `ct` (and what it refuses to pretend)

* **Song stream**: the shared V4 encoder with CT's command-length table; native commands only — `$C9/$CA`
  vibrato, `$CB/$CC` tremolo, `$CF/$D0/$D1` noise, `$D2/$D3` pitch modulation, `$D4/$D5` echo routing,
  `$DD-$E1` ADSR, volume/pan/expression fades, loops (`$E2/$E3/$F6/$F5`), tempo `$F0`. No effect is expanded
  into per-tick events.
* **Percussion is CT's own kit, not a per-hit program bake.** The model marks a drum hit as
  `program = 64 + drumIndex`, key `60 + drumIndex` (the bank-row convention from section 6B) — an operand that
  is **not** an S-DSP SRCN slot. The writer's inverse emits the driver's `$FB PercussionOn` once per section and
  the drum note's pitch index (no transpose: CT's percussion dispatcher ignores it), then `$FC PercussionOff`
  when a melodic program follows. The twelve-entry `$F120` table is the base snapshot's, copied byte for byte.
  Measured on `102 Chrono Trigger`: **328 kit notes in 3 sections** re-decode as percussion on the same indices
  (the writer reports 153 V4 stream notes because the rest are the counted-loop passes the decoder expands).
* **`$1F00` tuning / `$1F80` envelopes / `$F120` kit / DIR slots** are kept from the base — for a same-game
  export that base IS the song's capture, so they are the exact data, not an approximation. The report names the
  pages it kept (`tuning page ARAM $1F00, envelope page ARAM $1F80`); the writer never fabricates a pair for a
  slot with no measured envelope (`00/00`, `FF/FF`, `C2/1F` stay as they are). When the base is **8Cetra's
  supplied reference snapshot** (a different song) the report says so explicitly: the pairs and kit are that
  capture's, and the per-slot write is Phase 2.
* **Start state / header / echo**: the PC is redirected to CT's own `$0C08` song-reload routine (sequence-init
  half at `$0C8C`; start flags dp `$B9`/`$BB`/`$BC` forced), the V4 header at `$2000` gets D/E and both pointer
  sets, and the S-DSP echo registers are written from `Sequence::snesEcho` when its provenance is exact (a CT
  `.spc` import's is: "Chrono Trigger snapshot DSP registers (docs/94)"), otherwise the base's DSP block is kept.
  Same-game exports measured byte-identical DSP registers.
* **The memory budget is reported and enforced.** `SpcExportResult` carries `regionBytesUsed` /
  `regionBytesAvailable`; the report prints `used N of M available byte(s) (P%)`; a song that does not fit is
  refused with `base::Code::EventLimit` naming both counts and *"Nothing was written"* — never truncated.
  **Measured on the corpus**: 102/104/120/201/204/216 fit their own region; 304 Corridors of Time (1637 needed vs
  1607), 105 Memories of Green (1667 vs 1181), 313 World Revolution (4412 vs 3356), 317 To Far Away Times (4805
  vs 4784) and 999 Voice of Lavos are refused by name. That is the same class of limit the FF6 writer documents
  (docs/87 §6.4.4) and it is the user's memory constraint made visible.
* **Tempo law**: the period↔operand inversion is now variant-parameterised (`tempoOperandForPeriod(period,
  variant)`). It used FF6's law for CT and wrote `104 Peaceful Days` 200 period units flat (18796 → 18596);
  fixed here and pinned by the round trip.
* **Refused by name, Phase 1**: a CT song read from the **cartridge** (`sourceDriverId "ct"` + a ROM image) —
  the supplied base is another song's capture, so the used samples would need a transplant from the cartridge
  into the V4-CT sample window, and that window is not measured; writing it anyway would silently play the base
  song's samples. The message names the reason and the route that works (open the `.spc` capture). Cross-game
  sources (FF7/FF4/FF5/FF6 → `ct`) are Phase 2: no target bank for CT's per-song slots exists yet, and the
  target-bank mapping says so instead of offering the FF7 catalogue.

### 8.3 Verification (measurements, not claims)

Build tree `build-ctout` (Release/Ninja, zero errors; `ui/` zero warnings). `ctest` list: 137 tests; the two NES
rows skip on the missing `FF123NES` fixture, and the one pre-existing `psf_writer` failure is caused by the
restored `FF8PSF/ff8.psflib` becoming discoverable by the chain search — it failed the same way in the baseline
run before any CT change, and was not touched.

* **`tests/ct_spc_export.cpp` — the new gate, 120 checks, 0 failures.** (1) Supplied base + registry resolution:
  `suppliedSnesExportBase("ct")` is a full 65,920-byte CT snapshot, probes as V4-CT at `$2024`, capacity 4784,
  loader pages `$1F00`/`$1F80`; `ct` is registered with `OneToOne` allocation and `wantsDriverBase`;
  `outputTargetForSource("ct") == ct` while `ff6`/`ff7` are unchanged; `canEncode` refuses a cartridge-sourced CT
  song by name. (2) A synthetic model through the **registered driver**
  (`outputDriverById("ct")->encode`) into the supplied base, then re-decode: percussion sections/indices survive,
  only the V4 header and song region differ in ARAM, DSP untouched. (3) Wrong-variant refusal
  (`exportSnesSpc("ct", …, FF6 base)` → `BadSignature`, "no bytes were written") plus the
  `ff6`-accepts-a-CT-base compatibility control. (4) Memory: an incompressible oversized model is refused
  `EventLimit` with both counts; a fitting control exports. (5) Same-game round trip on **102 Chrono Trigger,
  104 Peaceful Days, 201 Ruined World, 120 Fanfare 1**: exported through `exportSnesSpc("ct", model, own
  snapshot)`, re-decoded and compared **event for event** (per-track note/tie/rest tick+delta+key+opcode,
  endTick, loop state, drum notes/kit indices, melodic program set, tempo period) — all equal; the byte diff is
  bounded to `$2000..$2023` + `$2024..$2024+span` with driver image / `$1F00`+`$1F80` / `$F120` / DSP
  byte-identical; and the real-song refusal check on 304.
* **`tests/driver_fit.cpp`** gains a fixture-free V4-CT section: the CT/FF6 command-**length** tables differ at
  exactly **`$F9`/`$FA`/`$FC`/`$FD`** (four widths; `$FB` is length 0 in both), the five changed **commands**
  are named differently at exactly **`$F9-$FD`** with the measured operand counts **1/3/0/0/1**, the `ct` writer
  opens and closes percussion with `$FB`/`$FC` while the `ff6` writer never emits either byte, and the exported
  file re-decodes both kit hits.
* **`tests/driver_registry.cpp`**: 11 `Current` catalogue rows (ct added and named).
* **Shipped path, headless** (`build-ctout\ui\akseq-qt.exe`): `--spc "CTSNES/102 Chrono Trigger.spc" --report`
  → 8 tracks / 820 notes / 130.21 BPM / target `ct` / `spc-mapping: skipped: Chrono Trigger (SNES AKAO V4-CT) ->
  ct needs no translation (PASS)`; `--export-psf` → 65,920-byte file, report
  `CT (V4-CT) output: 8 track(s), 503 note(s), 1067 V4 event(s) … used 1313 of 2795 available byte(s)` and
  `153 drum note(s) written inside 3 x $FB/$FC percussion section(s)` and "CT per-program tables kept from the
  base", `driver=ct form=spc`; re-decoding that file gives the same 8 tracks / 820 notes per track and the 328
  re-keyed kit notes. `--selftest-convert` on the CT snapshot prints
  `convert ct: same-game V4-CT export -> PASS` / `convert self-test: PASS` (a second `selftest-convert` row in
  `tools/selftests_all.ps1`, SKIP when `CTSNES/` is absent).

### 8.4 Honest limits of this section

1. **A CT cartridge song cannot be exported yet** (see 8.2; refused by name). The `.spc` route is the MVP.
2. **Not every CT snapshot fits its own region** — the refused songs are named with byte counts in 8.2. That is
   the user's memory limit observed, not a defect; a larger base fits more but is another song's capture (3).
3. **The supplied base's per-song tables are not rewritten.** For a same-game `.spc` export they are the right
   ones; for a forced supplied-base export the report says the pairs/kit are that capture's. Writing
   `$1F80 + 2*program` / `$F120` from the model bank rows is the Phase 2 follow-up, and it must never write a
   pair for a sentinel slot.
4. **No Mesen proof was taken for this output path in this round.** The EMITTER and the RE-DECODE are measured;
   audible PWM duty animation, kit drums through the driver's own key/pan and the pan-effect trace need the
   exclusive headless Mesen port (owned by the oracle agent) and are the acceptance evidence still outstanding.
   The file-side prerequisites are in place.
5. **`$E1 AdsrDefault`** relies on the base's `$1F80` pair being the song's own; a same-game export keeps it, so
   the command reloads the right pair.
6. **Cross-game `ct`** (Phase 2) has no target bank, no sample transplant into the V4-CT window, and no
   `$F120`/`$1F80`/`$1F00` synthesis from foreign bank rows; the driver and the target-bank UI name that gap.


## 6F. The ROM route's echo settings are the song's own (2026-10-27)

The user: *"there's a number of songs using the wrong echo delay settings"*. Measured over the 92 captures, the
S-DSP **EDL** register ($7D low nibble, 16 ms units) is **3..15**, and only **24 of 92** songs are at 5 -- yet
`convertFf6SongToFf7`'s ROM-side echo block used `options.echoDelayMs > 0 ? ... : 80.0`, i.e. **EDL 5 for every
song**, because a cartridge song has no register block. EFB, EVOL, the FIR taps and EON likewise came from
corpus defaults.

Fix: `tools/make_ct_rom_echo.py` bakes `core/include/akseq/codec/snes/ct_rom_echo_generated.h` -- one row per
ROM song index from the SAME canonical capture the slot plan uses (`ct_rom_song_titles_generated.h` names it),
reading $7D/$0D/$2C/$3C/$0F..$7F/$4D/$6C exactly as `chip::snesEchoStateFromDsp` does (82 songs present, the 13
unmatched headers claim nothing). `decodeFf6RomSongToFf7` fills `Ff6ConvertOptions::ctRomEcho` and
`echoDelayMs = EDL * 16` there; the converter's CT branch uses that state (feedback, volume, FIR, EON, enabled)
and names the provenance in `SnesEchoState::source`. The PSX-target reverb preset follows the same per-song
delay because `echoDelayMs` is now the song's. An FF6 caller is unchanged (`haveCtRomEcho` false keeps the old
path), and the `.spc` route already read the snapshot's registers.

Verified by `tests/ct_snes.cpp` (fixture + fixture-free, **527 checks, 0 failures**): the table has 82 states,
every EDL is a 4-bit value, most songs differ from the old default 5, ROM song 24's model EDL equals its
capture's own `$7D` byte, and ROM song 1 uses its own EDL (13) instead of the old 5.

### 6G. The ROM route's $C8 bends are the driver's own ramp (2026-10-27)

The user: *"Frog's Theme on SNES' bends are far too deep, it's like it's transposing the note."* The `.spc` route
annotates every `$C8` with the driver's measured pitch-engine positions (`ff6AnnotateCtDriverPitchSlides`, section
6C2) because the snapshot supplies the per-program tuning words at ARAM `$1F00`. **The ROM route filled neither
`Ff6ConvertOptions::ctProgramTuning` nor called the annotation** (only `ff6_spc_encode.cpp` did), so every CT
ROM/SNES song -- including Frog's Theme -- kept the converter's historical semitone-ratio model, i.e. a fixed
transposition-shaped bend instead of the driver's register ramp.

Fix: `tools/make_ct_rom_echo.py` now also bakes the canonical capture's whole `$1F00` page (64 u16 per song,
95 rows) into `ct_rom_echo_generated.h` (`kCtRomProgramTunings`, `ctRomProgramTuningsFor`), and
`decodeFf6RomSongToFf7` fills `ctProgramTuning`/`haveCtProgramTuning` before conversion, then calls
`ff6AnnotateCtDriverPitchSlides` after it -- exactly the `.spc` route's order. Cross-check: song 24's program 32
word is the slot plan's `0x00D3`.

Verified by `tests/ct_snes.cpp` (**532 checks, 0 failures**): the tuning table covers 95x64, song 24's program 32
word is 0x00D3, an unmatched header claims none, and **Frog's Theme now carries 34 annotated driver-ramp slides
with real origin/target words** (it carried zero on this route before the change; song 24 is not a witness -- its
opcode histogram has no `$C8` at all, only D7/D8 octave moves).

### 6H. The PWM pulse's pitch, from the dense Undersea Palace trace (2026-10-27)

The user: *"Undersea Palace SNES's PWM pitch is off."* The pulse row's tuning was a rate fold
(`72 - rateTuningShift(56000).semitones` -> unity key 62), which treated the 56 kHz/112-sample encoding as if
it were a re-pitched ordinary sample. The dense per-frame trace already in the tree
(`scratch/ct/pwm_fine_308 Undersea Palace.json`) records voice 0/1 sounding **SRCN 16** with S-DSP PITCH
registers **2856 / 4280 / 4534 / 5712** for the model keys **65 / 72 / 73 / 77** -- ratio-exact equal
temperament, with 4280 at key 72. The row plays 500.0 Hz at unity (`56000 / 112`), so matching the hardware's
`4280/4096 * 500 = 522.46 Hz` at key 72 needs **+76.5 cents**. The row is now `unityKey = 72,
fineTuneCents = 77`; the old fold played the pulse ~9 semitones sharp.

Pinned by `tests/ct_snes.cpp` (**533 checks, 0 failures**): PROGRAM 16's row is DIR slot 16, carries the
captured 45-byte pulse with loop at byte 9, and is tuned to key 72 + 77 cents.

### 6I. An ADSR register write reaches a SOUNDING note (the Quiet Beach `SC 02` ADSR, 2026-10-27)

The user corrected the earlier read of this song: *"the beach issue is more ADSR than samples. The samples and
bends are right but the ADSR is not playing correctly on SC 02."* The samples were indeed identical to the
song's ROM plan; the cause was in the Player, not the bank.

MEASURED. `999 Quiet Beach`'s per-program envelope page `$1F80` is the NEUTRAL `FF E0` pair for every program, so
that song's real envelopes exist only as sequence commands. `tools/ff6_spc_dump` (now able to print the source
events too, `--source`) shows the order on its slot-2 tracks: the program-change envelope at tick 64, the attack
rate override at tick 64, the NOTE at tick 64 -- and then the sustain-rate command (`$E0` -> `0xB1`) at tick 76,
i.e. **12 ticks after the note-on**. The Player's ADSR cue handler stored that edit and only composed the register
at the NEXT note-on, on the assumption (in a code comment) that "changing a sounding note's envelope mid-flight
would restart its attack". That assumption is false for the S-DSP: an ADSR register write changes the RATE of the
current segment; level and phase continue. So every Quiet Beach note played on the neutral envelope instead of
the shaped one.

FIX. `Player` now writes the composed register (and reloads the ramp through `Envelope::configure` +
`Envelope::updateRamp`, never `keyOn`) into the track's voice when that voice is already sounding. No level,
phase or attack restart is touched.

PINNED by `tests/adsr_sounding_note.cpp` (**3 checks, 0 failures**): one held note, sustain rate 127 hold, then a
`0xB1` fastest-decay edit at 1.25 s. Voice-0 envelope level: 32767 at 0.5 s and 1.1 s, **0 at 2.1 s**; with the
fix reverted the same test reports 32767 at 2.1 s, so the check discriminates. The full `ct_snes` suite is 533
checks / 0 failures after the change.

### 6J. The delayed starts were `$E8 OnetimeDuration` being ignored (2026-10-27)

The user: *"Boss Battle 1 has a weird delayed start issue ... (delayed start of notes that is)"*, and when the
quiet lead-ins were ruled out: *"the sequence is delaying causing the music to desync."* They were right, and it
was a decoder loss, not the composition.

MEASURED. Every track of `118 Boss Battle 1.spc` ends its setup with `$E8 02` and then a first note-like byte (a
leading rest). `$E8` / VGMTrans `EVENT_ONETIME_DURATION` replaces the next note-like's length with its operand, and
VGMTrans applies it for every V4 minor version -- but this decoder honoured it only for BSGAME, with the FF6/CT
walks deliberately "pinned to their documented-loss behaviour" (the `$E8` counted drop). Without the override the
leading rest took the note ladder's **192** ticks, so tracks 0/1/4/6/7 began at tick 192 while tracks 2/3 (whose
`$E8`-less rest is the ladder's 96) began at 96: **the tracks were 190 ticks apart**, which is exactly the audible
"sequence delaying causing the music to desync". The in-tree VGMTrans oracle
`scratch/ct/vgm2/Boss Battle 1.mid` (format 1, PPQN 48, 90.22 BPM) puts the first notes at **2/2/96/96/2/98/2/2**.

FIX. `akao_snes_v4.cpp` now stores the `$E8` operand for every variant and applies it to the next note-like byte
(`durationOverridden`), matching VGMTrans. Boss Battle 1's ROM and `.spc` routes both decode to the oracle's
2/2/96/96/2/98/2/2; Bike Chase's first notes move from 192/288/288/288/240/96 to 2/98/98/98/50/96; Last Battle's
tracks 6/7 move 624 -> 520. The rendered intro of Boss Battle 1 changes from silence until 1.0 s and full level at
2.5 s to **full level at 0.0 s**, which is what the report asked for.

PINNED by `tests/ct_snes.cpp` (**534 checks, 0 failures**): a new check asserts Boss Battle 1's eight tracks open
at the MIDI oracle's ticks. `tools/ff6_spc_dump --source` now prints the decoder's notes (tick, duration, class,
program) as well, because the source-vs-model comparison is what found this.

### 6K. A past-the-word pitch target is not annotated (2026-10-27, the bend-wrap report)

After the ADSR fix the user reported: *"the bends are kinda glitching out by pitch wrapping."* Measured while
chasing it: Frog's Theme's `$C8` sites are an ALTERNATING pair every 12 ticks -- length 12 with -2 semitones, then
length 12 with +2 -- and Quiet Beach's ramps are larger (up to -45 on a 56-tick ramp). The converter's
`ff6AnnotateCtDriverPitchSlides` computes a slide's origin/target through `ff6PitchTargetRoutine`, whose virtual
note is masked to eight bits and shifted by `octave-4`: a ramp that drives the accumulator past the routine's
word returns **0**, and that zero was being pushed as a driver target. `snesDriverSlideSeries` then takes
`log2(position/base)` of an impossible ratio, and the Player's 14-bit wrap turns the result into an unrelated
pitch -- a wrap-shaped glitch. Annotation now refuses a slide whose target or origin is 0 and leaves it to the
smooth additive `0xA4` model; every annotated slide must carry a real origin, target and base.

Pinned in `tests/ct_snes.cpp` (**535 checks, 0 failures**): every annotated bend of Quiet Beach carries a real
origin/target/base. This is a harden of the wrap class, not yet a confirmation that it is the exact gesture the
user heard: the reconstructed targets for Frog's Theme are all inside the register (683->767, 7200->10784), so the
next measurement needs the song/gesture that wraps.

**The corpus scan for the wrap (2026-10-27).** `tools/ff6_spc_dump --slides` now prints a snapshot's annotated
driver slides. Over all 92 CT snapshots there are **441 annotated slides**, and exactly **two songs drive a target
past the 14-bit register**: `314 Last Battle` and `999 Voice of Lavos`, both `p0 5056 -> 64256` on a 13-tick slide
and back (the same recipe; 64256 wraps to 15104). That 64,256 target is a MEASURED hardware value -- docs/94 6C2's
Mesen trace shows the register cycling ~4,500 cents p-p -- and `tests/ct_snes` pins 64256/50432 as the measured
targets. **So it is NOT clamped**: clamping to 0x3FFF "fixes" the wrap by contradicting the measurement (tried,
three pinned checks failed, reverted). Frog's Theme's bends are all inside the register (largest target 10784), so
its wrap report cannot come from a register crossing; the remaining candidate is one of the two songs above, and
which gesture matters has to come from the user.

### 6D4.7 The streamed-noise row a CT song actually plays: SRCN 7 (2026-10-27)

The user: *"channel 6 SC 07 is a streamed noise sample, something you earlier said was not an issue ... we
absolutely need to get that streamed noise sound working."* They were right about the mechanism being present,
and the reason it was silent is measurable.

**WHY THE JOIN WAS INAUDIBLE.** 6D4.6 joins the reference instrument by the captured payload's sha256, which in
every CT snapshot matches DIR slot **4** (the 45-byte resident SFX sample). But Quiet Beach's music never selects
PROGRAM 4 -- its six played tracks use programs 2, 0 and 7 alone. The Player was therefore streaming
`wave/noise2.wav` cuts into a row no voice plays, which is exactly why the earlier A/B with the animation disabled
was byte-identical. The song's channel 6 (track 5, zero-based) issues `$DC 7` at tick 48: its instrument is the CT
resident **SRCN 7** row (`$4856/$4871`, 90 bytes, loop byte 27), and that is the driver's streamed-noise
instrument in this song.

**FIX.** `buildSnesSpcSlotBankForImport` keeps the payload-hash attach for FF5/FF6 and CT's slot-4 row, and for
Chrono Trigger additionally attaches the same reference animation to the resident SRCN-7 row: the row the song
actually plays now receives the stream, while the payload-joined slot-4 row stays for the songs that do play it
(Voice of Lavos' modulators). FF5/FF6 are untouched.

**VERIFIED.** `tests/streamed_samples.cpp` (**164 checks, 0 failures**): the real Quiet Beach bank carries an
animation on its played SRCN-7 row, and a Player render of the real song with the stream on differs from the
static render in **182,805 of 264,600 samples** -- with the animation absent the two renders are byte-identical
(the existing negative control). Voice of Lavos now reports TWO animated rows (slot 4, payload-joined; SRCN 7, the
CT instrument) and the same 175,858-sample A/B, so neither join can regress alone. `ct_snes` remains 535/0.

### 6D4.8 The streamed noise was a TONE: the 48-sample loop, and the recording as the sample (2026-10-27)

6D4.7 made the reference animation reach the row Quiet Beach's channel 6 plays. The user listened and reported
the next defect exactly:

> *"the streaming noise sounds wrong, it sounds like a tone when it's not supposed to be a tone"*

**MEASURED CAUSE.** The AKAO resident SFX noise sample's own loop is 27 BRR bytes at byte 27 -- **48 samples**.
The synthetic animator (6D4.6) writes one reference cut into that loop per emulated frame, so the voice repeats a
48-sample buffer at `44100/48` = 919 Hz (times the note's pitch ratio). That is not noise; it is a pitched buzz.
The shipped 651825d build's Quiet Beach render has **25.6 % of its spectrum energy within 2 Hz of 807.8 Hz**
(a narrow tone; the top spectral peaks are all 807.2-808.3 Hz). A 48-sample loop cannot be made to sound like a
0.94-second recording however the cut is chosen.

**THE FIX.** For a streamed row whose own loop cannot hold a frame of audio, the row is no longer animated at
all: it is **replaced by the user's reference recording as ONE long looping 44.1 kHz sample**, the exact sample
the PlayStation export already bakes (6E): `kStreamedNoiseLongLoop*` = 1484 SPU-ADPCM blocks, 41,552 samples,
0.942222 s, loop start 0, seam 0.66x the median adjacent step (the generator's own measured clean loop). The
encoder and level are the export's, appended to the bank's sample bytes on a block boundary. Level: a CONSTANT
13,402.6 RMS (the captured resident row's own measured RMS) rather than a per-row measurement, because the two
bank routes lay their samples out differently and a neighbour-derived level differed between them.

**CONDITIONING, BECAUSE THIS CHANGES SAMPLE BYTES.** The replacement is gated on the sequence actually selecting
PROGRAM 7 (`$DC 7`; programs ARE SRCN slots on this driver). Six CT fixtures select it: `999 Quiet Beach`,
`999 Ocean Waves`, `999 Tsunami`, `999 Rain and Flowing Water`, `999 Fall of Zeal`, `314 Last Battle`. Without
the gate, every CT snapshot's SRCN-7 sample changed and eight cartridge/snapshot parity checks failed (measured).
The cartridge route applies the same replacement **inside its song section** (before the library rows), so
`ct_snes`'s byte-identical-prefix parity holds again: 535 checks, 0 failures.

**VERIFIED.** `tests/streamed_samples.cpp` (**207 checks, 0 failures**):
- the real Quiet Beach bank's SRCN-7 row is stored at 44.1 kHz and carries the whole reference loop
  (>= 23,744 bytes = the measured long-loop sample's block run), with **no** per-frame animation attached;
- the bank report names SRCN 7 and says it is the reference recording as ONE looping sample;
- the channel-6 SOLO render's spectral flatness is **0.5502** (the reference recording measures 0.2205; a loop
  tone measures near 0), i.e. the streamed instrument is noise by the statistic the corpus uses;
- the whole-song render's absolute spectrum in the same run: the 807.8 Hz tone's share falls from **0.2558 to
  0.0009** (the remaining 936 Hz component is a different, pre-existing short-loop row, present in the old render
  at 0.0662). Old -> new also moves the centroid 1537 -> 2167 Hz and the flatness 0.4520 -> 0.4756.
- Voice of Lavos does NOT select PROGRAM 7, so its SRCN-7 row keeps the captured sample (asserted); only the
  payload-joined slot-4 animation remains there. FF5/FF6 untouched.

### 6D4.9 Frog's Theme's bend pitches: what was measured, and what is still open (2026-10-27)

The user's parallel report: *"something is happening with the pitch because even Frog's Theme is bending at the
wrong pitches."* Four independent measurements now say the SPC/ROM route's bend geometry is consistent, so the
report has NOT been reproduced:

1. **The bank's note pitch equals the driver's slide origin.** For all 34 of Frog's Theme's `$C8` sites, the
   articulation the program resolves to (bank slot 34, 44.1 kHz stored, unity key from the snapshot's `$1F00`
   word) gives a PITCH-register value equal to the slide's `p0` within 2 % -- **0 mismatches of 34**. The note a
   slide bends may sit at the SAME tick and LATER in event order (`$C8` then NOTE), which is the case the earlier
   check missed.
2. **The driver positions are the hardware's positions.** 13 of the 14 distinct annotated positions
   (3850/4080/4320/4578/5138/5768/6112/6474/6860/7700/8640/9156/9700/10276) appear verbatim in a headless-Mesen
   poll of the real S-DSP's PITCH registers for this snapshot.
3. **The note fundamentals are equal-tempered.** Solo-track renders: track 0 -6.3 cents, track 7 -13.7 cents
   (within the tuning-word quantisation); tracks 1-4 measured at 2x because the harmonic-product pick chose the
   second harmonic of a bright sample, not because they sound an octave high.
4. **The rendered bend runs down then up as annotated.** Track 1's solo render: F0 ~575-597 Hz (the -2 semitone
   part of the pair) then 620 -> 705 Hz (+2.2 semitones measured on the up-ramp, against +2.0 annotated).

WHAT A REGISTER POLL CANNOT SETTLE: Mesen resumes a `.spc` snapshot at the captured APU state, i.e. mid-song, so
its frame stamps do not align with the sequence's tick 0; the pitch VALUES are the oracle, the trajectory timing
is not. Comparing our rendered trajectory against the hardware's needs either an audio capture of the SPC (the MCP
fork exposes no audio endpoint) or the user naming the exact note/bar and the pitch the game plays there.

### 6D4.10 The pitch bend root cause and fix: pre-note $C8 accumulation across note boundaries (2026-10-27)

**THE DEFECT REPRODUCED.** The user reported: *"something is happening with the pitch because even Frog's Theme is
bending at the wrong pitches"*; earlier *"bends are far too deep ... like it's transposing the note"*; and for Quiet
Beach *"pitch wrapping"*. The user also instructed: *"It shouldn't matter if it's the ROM or the SPC you should be
testing both."*

Tracing `ff6AnnotateCtDriverPitchSlides` in `core/src/codec/snes/akao_snes_v4_convert.cpp` revealed the exact mechanism:

1. **The driver's bytecode ordering:** In Chrono Trigger's S-DSP driver bytecode, a portamento command `$C8` precedes
   the note it bends at the same tick. When converted to the FF7 model, the `0xA4 PitchSlide` event precedes the
   `Category::Note` event at the same tick `e.tick`.
2. **The lookahead bug:** `ff6AnnotateCtDriverPitchSlides` previously only checked `if (!haveNote)` to look ahead for a
   note. This worked for Voice of Lavos track 1 (where the track's very first event was a slide before the first note).
   However, for every subsequent note on a track, `haveNote` was already `true`.
   Consequently, when `0xA4` arrived at tick T before a note at tick T:
   - The walk used `base = baseKey` from the PREVIOUS note (often measures ago at a completely different pitch).
   - It accumulated `semitones` onto the previous note's `accum`.
   - Then the note event at tick T arrived, resetting `baseKey` to the new note and `accum` to 0.
3. **The audible corruption:**
   - **Frog's Theme:** Every bend is a two-slide gesture: down 2 semitones, then up 2 semitones on a tie.
     In all 16 subsequent bend sites (ticks 192, 384, 768, 960, etc.), slide 1 was computed from the *previous note's key*,
     while slide 2 was computed from the *current note's key*.
     At tick 192, note 78 (pitch 6860) had slide 1 computed from note 80 (7700 -> 6860, -2 st). Slide 2 at tick 204 was
     computed from note 78 (6860 -> 7700, +2 st).
     When `Player` rendered this with `options.snesAdditivePitchSlide = true`:
     `voiceBasePitch` was note 78 (6860). Slide 1 ratio was `6860/7700`, driving pitch down to 6111 (-4 semitones).
     Slide 2 ratio was `7700/6860`, driving pitch up to 7700 (+2 semitones). The voice remained at 7700 for the rest of
     the measure -- transposed a whole tone sharp!
   - **Quiet Beach:** On track 2, note 60 at tick 44 bent down -45 semitones (`accum = -35`). At tick 148, note 63 keyed on
     with a +10 semitone bend. The old walk treated it as continuing note 60 with `accum = -35 + 10 = -25`, producing a slide
     from 283 to 504. When note 63 keyed on at pitch 2545, the player scaled it by `283 / 2140` (-35 st), warping it down to
     336 in the sub-bass register before jumping to 2545 at tick 156 ("pitch wrapping").

**THE FIX.**
In `core/src/codec/snes/akao_snes_v4_convert.cpp`:
- When visiting `0xA4 PitchSlide` at `e.tick`, look ahead for a `Category::Note` at the same tick (`events[j].tick == e.tick`).
- If present, that note is keying on with this armed slide: set `baseKey = sameTickNote`, `base = baseKey`, `accum = 0`,
  `haveNote = true`, and record `slideTick = e.tick`.
- When visiting `Category::Note` at `e.tick`, if `e.tick == slideTick`, do not reset `accum = 0` (preserving the armed delta
  for subsequent tie-slides).
- If no note is at the same tick, continue the current note's accumulation (or look ahead for the first note if `!haveNote`).

**VERIFICATION.**
- `ff6_spc_dump --slides` proves all 17 pairs in Frog's Theme are perfectly symmetric:
  `p0 == base`, slide 1 dips by -2 semitones, slide 2 returns to `p0`. Base pitches match the note keys (tick 192 is 6860,
  tick 384 is 3850, tick 768 is 5768, tick 960 is 8640, tick 1152 is 7700, tick 1536 is 9156).
- Quiet Beach track 2 tick 148 slide is note 63's own base 2545 -> 4534 (+10 st), tick 156 is 4534 -> 337 (-45 st).
  No sub-bass wrap.
- New regression tests in `tests/ct_snes.cpp` (`ctPitchBendsSymmetryAndRender()`) verify both the SPC route and SNES-ROM route
  for slide symmetry, note base matching, and Player render voice pitch (Frog's Theme returns to 4355 and does not transpose
  to 4889; Quiet Beach stays in the valid register).
- Total tests: 587 checks, 0 failures.


