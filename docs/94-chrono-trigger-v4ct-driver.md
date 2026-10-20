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

## 4. Verification (2026-10-19)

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

## 7. Where this deliberately stops

* **The instrument definition is the user's, as they asked.** The bank names rows `Sample <slot>` and
  carries the game's tuning; what it does NOT invent is the palette vocabulary (per-slot names, GM
  patches, drum table). The CT driver's percussion table is at ARAM `$F120` (found while locating the
  tuning table) and is recorded here as the next input for that definition.
* **Percussion tracks are flagged, not re-keyed.** A track whose `$FB`/`$FC` state ends "on" is
  `VoiceKind::Percussion`; until the percussion table is mapped, its notes are kept as written.
* **The LFO laws are assumed shared.** Vibrato/tremolo for CT go through the V4 laws measured on FF6's
  driver (`docs/82`); no CT specific LFO measurement was made. The conversion says so in its diagnostics.
* **No CT `.spc` writer.** The FF6 output driver requires FF6's own song-reload routine; a CT snapshot
  fails that probe by name, so an export of a CT import refuses rather than writing a wrong file.
* **The CT PSX set is not addressed.** `CTPSX/*.psf` reference `ct.psflib`, which is not in the folder;
  that is a missing-fixture issue in a different (PlayStation) format, unrelated to this driver.
