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

Song 24 is the measured example: 17 rows, SRCN slots 0..39, span 2793, 13 recorded interior loops (12
sample rows + the PWM row's loop at byte 9), 17/17 rows tuned, 9 resident rows, 1 PWM row -- 18
articulations, exactly the `.spc` route's 18. `play::buildSnesRomSlotBankForImport(rom, songIndex)` builds
the bank from the plan (the per-row transcode is the SAME `transcodeSnesBrrSample` the `.spc` slot bank
calls, with the recorded loop start kept), applies `snesTuningKeyForWord`, names rows like the `.spc` route
and appends the shared PWM row. `programMap[slot] = row` and `programMapIsPerSong = false`. The plan's
`trackSpan` is an integrity gate: a different or patched dump falls back to the auto bank with a named
reason rather than reading the wrong ROM bytes as samples. `ui/shell.cpp` passes the ROM song index at all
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
`tools/selftests_all.ps1` **13/13**; `--locale en|ja --ui-strings` **73/73** both.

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
  `$1DC2` changes every ~13 emulated frames while it plays. Reading the loop nibbles of every captured
  payload gives a duty series oscillating between **0.516 and 0.984** with a dominant lag-4 recurrence --
  a software PWM LFO at roughly **1.15 Hz** at 60.0988 Hz. The other voices keep playing the ordinary
  chain samples (SRCN 32..40), so this is one instrument, not the whole bank.

### 6.2 What the build does with it

* **The import includes it.** `buildSnesSpcSlotBankForImport` recognises the resident entry (CT variant only:
  start in the driver page, `loop == start + 9`, END|LOOP on the last block) and appends it as DIR slot 16
  with `PROGRAM 16` mapped to that row. Songs using instrument 16 therefore play a real pulse row instead of
  falling through the program map. The row keeps the **captured** BRR payload as its source, so an SFC SPC
  export transplants exactly the bytes the snapshot held -- one duty frame -- and a PSX target uses the same
  static sample. That is the user's export rule for this round, stated in the code and here; no PWM is
  synthesised into any exported file.
* **The Player synthesises the duty.** The bank carries 33 precomputed PSX-ADPCM frames of the pulse
  (duty 0.50..0.99, all five blocks long, loop at block 1). `Player::applyPwmFrame` runs at every
  64-frame modulation step and copies the frame selected by a 1.15 Hz sine LFO into sound RAM at the
  row's loop address. Only the loop blocks are rewritten, so the voice keeps its phase, pitch, envelope and
  pan: nothing retriggers and the sample's attack block is untouched. This is the "synthesize a PWM in our
  player" half of the request, and it exists in exactly one place -- the Player.
* **Where the law is an approximation.** The measured duty series is aliased by the MCP polling (13 frames
  per update is the observed cadence, not necessarily the driver's), so the build reproduces the measured
  range and rate with a sine LFO rather than claiming the driver's exact table. The comment in
  `snes_auto_bank.cpp` and the bank field say "measured range/rate, sinusoidal"; a future round with a
  denser trace can replace the shape without touching the bank layout.
* **One construction for both routes (2026-10-20).** The 33-frame row moved into
  `appendCtPwmPulseRow` when the cartridge route gained the recorded slot map, so the `.spc` slot bank and
  `buildSnesRomSlotBankForImport` cannot produce different PWM rows: the frames, the tuning (`56000` Hz
  folded into the key/cents), the envelope, the name and the stored first frame are one code path. The
  only difference is the source location -- the `.spc` route names the captured pulse's file offset so an
  SFC export can transplant its bytes; a cartridge has no such offset, so the ROM route's row carries
  `sourceBrrOffset = 0` and `sourceBrrBytes = 45` (the driver-resident pulse's length), which is honest
  about what an export could copy there. CT has no SPC writer yet (section 7), so nothing does. The ROM
  bank and the snapshot bank's PWM rows are compared byte for byte in section F of `tests/ct_snes.cpp`.

### 6.3 Evidence and checks

* `tests/ct_snes.cpp` (158 checks): 18 rows for 102's chain + PWM row; `PROGRAM 16` resolves to DIR slot 16;
  the row is 45 BRR bytes with loop at byte 9; 33 frames, each exactly 5 PSX blocks; loop address is
  `spuStart + 16` (one silent attack block); the row's sample bytes are the first frame; the converted song
  is rendered through a real `Player` for 4096 frames and produces sound (the frame-writing path runs).
* **The cartridge route's PWM row** is the same row through the same builder: section F of the test builds
  the ROM slot bank for song 24 and the `.spc` slot bank for `102 Chrono Trigger.spc` and compares the
  whole PWM row -- frames, loop offset from the row start, and the 33 frame bytes -- with equality; the
  ROM report's line reads `1 PWM row(s): instrument 16's driver-resident pulse is row 16 with 33
  synthesis frame(s) for the Player`.
* `--report` on `313 World Revolution.spc`: `slot bank: 20 articulation(s) ... 1 PWM row(s): instrument 16's
  driver-resident pulse is row 16 with 33 synthesis frame(s) for the Player (exports keep the captured
  pulse)`.
* Mesen 2 was only launched headless from the trusted `F:\InfinityTester` path; `tools/mesen_ct_probe.py`
  prints the DIR/payload/SRCN evidence and `tools/ct_spc_corpus_probe.py` the corpus-level ARAM deltas.

## 7. Where this deliberately stops

* **The instrument definition is the user's, as they asked.** The bank names rows from
  `CTSNES/sample_library.json` where the user has named them, and `Sample <slot>` / `PWM pulse
  (instrument 16)` otherwise; it carries the game's tuning but NOT a palette vocabulary (per-slot names,
  GM patches, drum table). The CT driver's percussion table is at ARAM `$F120` (found while locating the
  tuning table) and is recorded here as the next input for that definition. The PWM row is not in the
  naming manifest yet (its content differs per capture, so it needs a slot-keyed row rather than the
  content-hash join the other 87 rows use); it shows the default name.
* **Percussion tracks are flagged, not re-keyed.** A track whose `$FB`/`$FC` state ends "on" is
  `VoiceKind::Percussion`; until the percussion table is mapped, its notes are kept as written.
* **The LFO laws are assumed shared.** Vibrato/tremolo for CT go through the V4 laws measured on FF6's
  driver (`docs/82`); no CT specific LFO measurement was made. The conversion says so in its diagnostics.
* **The 13 non-song V4 headers stay listed, and some still fault on open -- a PRE-EXISTING decoder limit,
  not a title/bank one.** The scan's predicate accepts index 0 (a stray 2977-byte candidate, which decodes
  as 4 tracks and honestly reports that no snapshot matched it) and indices 83..94 (spans of ~64 KiB from
  end/region wraparounds: not songs). Opening one of the 83..94 rows still hits the V4 walk's missing bounds
  guard on a malformed span (heap corruption, exit `0xC0000374`); this was reproduced with the pre-round
  binary and is unchanged by this work. They are kept rather than filtered because the user asked for
  honest placeholders, and the fix is the decoder's malformed-span guard -- a separate job from the
  sample/title tables this round added.
* **No CT `.spc` writer.** The FF6 output driver requires FF6's own song-reload routine; a CT snapshot
  fails that probe by name, so an export of a CT import refuses rather than writing a wrong file.
* **The CT PSX set is not addressed.** `CTPSX/*.psf` reference `ct.psflib`, which is not in the folder;
  that is a missing-fixture issue in a different (PlayStation) format, unrelated to this driver.
