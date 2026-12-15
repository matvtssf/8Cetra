# 238 — Mega Man X (Capcom SNES "V3") driver

Status: `Current` (2026-12-12). Reader, bridge, bank builder, ROM route and the resident SFX
bank are landed; the fact sheet is `docs/238-mmx1-capcom-snes-driver-facts.md`.

The task was the Mega Man X2 driver's twin for Mega Man X: the same Capcom V3 SPC700 engine,
at the earlier game's addresses and with the sound effects that MMX2 landed separately. The
driver's own byte tables are the receipt; the 35-snapshot rip and the cartridge are the
corpus.

## 238.0 Identity

| field | value | evidence |
|---|---|---|
| game | Mega Man X (Rockman X), Capcom, 1993-12-17 (JP) | `[V]` header |
| cartridge | `Mega Man X (USA) (Rev 1).sfc`, LoROM, 1.5 MiB, version 1 | `[V]` header |
| family | Capcom SNES V3 (VGMTrans `CAPCOMSNES_V3`) — the MMX2 engine | `[C]` + `[V]` |
| driver id | `mmx1`, `AkaoVersion::CapcomSnesV3`, `SourceDriver::CapcomSnes` | this round |
| corpus | 35 `.spc` snapshots (33 songs + Capcom Logo + Test Track) + the ROM | `[V]` |

## 238.1 The engine is MMX2's (and the laws are shared)

The note/attribute/command decoder was extracted from `mmx2_spc.cpp` into
`core/src/codec/snes/capcom_track_decoder.h` and is now used by both codecs, so the two
drivers cannot drift. The comparison that established this:

| law | MMX1 address | MMX2 address | bytes |
|---|---|---|---|
| plain note lengths | `$089D` | `$08A0` | `03 06 0C 18 30 60 C0` identical `[V]` |
| triplet lengths | `$0896` | `$0899` | `02 04 08 10 20 40 80` identical `[V]` |
| dotted lengths | `$08A4` | `$08A7` | `00 09 12 24 48 90 00 00` identical `[V]` |
| key-offset table | `$08B3` | `$08B6` | `18 24 30 3C 48 54 60 6C` identical `[V]` |
| 17-point volume curve | `$0C51` | `$0C6C` | 17 bytes identical `[V]` |
| 22-point pan curve | `$0C62` | `$0C7D` | 22 bytes identical `[V]` |
| 13-entry semitone table | `$0D6B` (LE) | `$0D85` (LE) | `085F 08DE … 10BE` identical `[V]` |
| pitch code | `$0D6C` | `$0D86` | `DEC Y` / semitone table / `$0CF0` quantization `[C]` |

The static offset between the two images is 0x1A–0x1B in the table region; the *values* are
byte-identical, which is why the shared decoder is not a lookalike. `decodeMmx1Aram` still
keeps the MMX1-specific addresses below (they are the only differences).

## 238.2 ARAM map (measured from the boot dump and all 35 snapshots)

| ARAM | contents | evidence |
|---|---|---|
| `$0463` | DSP-init table: regs `$0A/$2D/$3D/$5D`, values `$5D/00/00/$47` → **DIR page $47** | `[V]` |
| `$059F` | the BGM loader anchor; `MOV $A1,#$0D` / `MOV $A0,#$AF` → **header $0DB0** | `[V]` |
| `$0DB0` | sequence header: 8 × u16 BE track pointers (0 = absent) | `[V]` |
| `$0B20` | FIR coefficient sets (canonical sets at `$0B25`/`$0B2D`) | `[V]` |
| `$0DA0` | per-song echo parameter records (layout differs from MMX2; open item 238.8.1) | `[V]` |
| `$1C02` | **resident SFX pointer table**: big-endian u16, entry 0 null, 164 entries | `[V]` |
| `$1C00–$46FF` | the resident SFX bank: blocks `[priority][8 BE track pointers]` | `[V]` |
| `$4700` | sample directory, 43 × 4 little-endian (start, loop) | `[V]` |
| `$47AC` | instrument table, **43** × 6 (`SRCN ADSR1 ADSR2 GAIN pitchHi pitchLo`) | `[V]` |
| `$48AE` | first BRR byte (DIR entry 0 start); max loop `$B817` | `[V]` |

The directory is **not monotonic**: entries 37–41 alias earlier samples (start `$48AE`,
`$4911`, …) and entry 42 is a one-shot at `$B817`. The bank finder therefore validates each
entry on its own and only requires entry 0 at `$48AE`; the MMX2-style non-decreasing check
rejected the real bank. Programs used by the corpus are 0–36, all within the shared 43 rows,
so MMX1 needs no per-song row tail.

## 238.3 The cartridge route

| ROM offset | contents | evidence |
|---|---|---|
| `$8A:8000–$8B:FFFF` (`0x050000–0x05FFFF`) | the 33 song blocks; first pointer exactly `$0DC0` | `[V]` scan |
| `0x53189` … `0x5C073` | the 33 headers, validated by decoding every track | `[V]` |
| `0x4B652` | packed bank: 172-byte DIR window (43 entries) | `[V]` |
| `0x4B6FE` | the 43 × 6 instrument rows | `[V]` |
| `0x4B800` | BRR data, 0x7980 bytes (30,592) | `[V]` |
| `0x48BC7` | the resident SFX table (ARAM `$1C02`) | `[V]` |

`scanMmx1RomSongs` walks the bank window, requires all eight track pointers non-zero,
non-decreasing and inside `[$0DC0,$1C00)`, then decodes every track and requires 20+ notes.
The decoy header at `$8B:C6B3` (pointers `$0DC0..$0DC7`) fails the note count. `locateMmx1RomBank`
finds the packed bank structurally: 43 valid rows, the 172-byte DIR immediately before them,
entry 0 at `$48AE`, loop-flagged BRR after them, and a sample span of at least 16 KiB (the
truncated lookalike later in the image has only a few hundred bytes and is rejected).

`buildMmx1RomSongSpc` assembles the snapshot the app opens: the bank at `$4700/$47AC/$48AE`, the
song at `$0DB0`, the resident SFX bank at `$1C00`, the probe anchors, and the measured boot DSP
state. `openSpcBytes` then takes the ordinary snapshot path (decode → bank → bridge → engine).

## 238.4 Sound effects (the round's second half)

The effects are **resident**, not ROM blocks: the cartridge uploads one bank and the table at
`$1C02` indexes it. Measured shape:

* entry 0 is null; entries 1..164 are big-endian pointers in `[$1D64,$44AA]`;
* each block is `[priority][8 × BE track pointer]`; unused tracks point at `$17` END bytes in
  the bank (the same idiom MMX2 uses, but the bytes are at real ARAM addresses, not `$1717`);
* active tracks are standard Capcom V3 streams and decode with the shared decoder;
* the scan lists **162** shaped blocks (two table entries are filtered).

`buildMmx1RomSfxSpc` writes the resident bank at `$1C00`, synthesises an eight-pointer header at
`$0DB0` from the chosen block, and the ordinary decode reads it. The app's Effects tab uses the
same `addressIsAram` row handle as MMX2, so no second effect path exists.

## 238.5 Song names

The 35 SPCs beside the cartridge are the name table. Every one of the 33 scanned blocks matches
exactly one snapshot's 16-byte header, so `mmx1SongNameForHeader` returns the rip's title
("Title Screen", "Intro Stage", "Armored Armadillo", …). Two snapshots alias an existing block
("Dr. Light" = Chill Penguin's block, "Test Track" = Title Screen's), so alphabetical-first
wins. A revised image with a different block order falls back to "Song N".

## 238.6 Tempo, pitch and echo

* BPM = 78.125 × (tempo / 256), PPQN 48 — the MMX2 law, verified here through the 35 snapshots.
* The pitch law is the shared one: `rootKey = 193 − 12·log2(2143/2048) − 12·log2(rowPitch)`;
  the MMX2 bank builder applies it unchanged.
* Echo comes from the snapshot's DSP registers (EDL/EFB/ESA/FIR/EVOL/MVOL/EON), with the
  measured boot constants as the ROM-route starting point. The per-song `$1B` preset record
  layout at `$0DA0` is **not** the MMX2 10-byte record (its first bytes are ESA/EDL/EFB), so the
  reader projects the DSP state and reports the preset count instead of guessing.

## 238.7 Verification

| check | result |
|---|---|
| `mmx1_spc` gate, synthetic V3 image | probe/decode/bank/laws pass |
| `mmx1_spc` gate, cartridge | 33 blocks, bank `0x4B652`, 162 SFX, song 1 107 notes, SFX 1 5 notes |
| `mmx1_spc` gate, 35-SPC corpus | 35/35 probe, 35/35 decode, 35/35 header-matched, 33/33 ROM parity (note count, length, loop) |
| app, `--spc "01 Title Screen.spc"` | `mmx1` route, 8 tracks, 43 bank rows, 750 notes |
| app, `--rom --snes-song 1` | 195 rows listed; Intro Stage 8 tracks / 1704 notes |
| app, `--rom --snes-song 33` | SFX 1, 5 notes, `MMX1 bank: 43 row(s)`, engine material 43/43 |

The MMX2 gate (`mmx2_spc`) still runs over its 32 snapshots after the decoder extraction; the
shared header is the only change on that side.

## 238.8 Open facts

1. **Echo preset record layout at `$0DA0`.** The DSP state is exact for snapshots; the ROM
   route starts from the boot registers. The record's field order is measured only at its head
   (ESA, EDL, EFB) — the FIR-set byte and the later fields are open. Not a `Current` blocker:
   every song's echo is carried from the snapshot's own registers.
2. **SFX names.** The resident bank has no name table, so the rows are "SFX 1..162" in table
   order. The mapping from game events to table entries is not located.
3. **The 2 filtered SFX table entries.** 164 pointers, 162 blocks with the 8-pointer shape; the
   two skipped entries are not yet attributed.
4. **Per-song ROM echo without a snapshot.** The ROM route has no DSP capture; a future
   improvement is to execute the song's `$1B` setup against the measured record table.

## 238.9 Write scope

| path | why |
|---|---|
| `core/include/akseq/codec/snes/mmx1_spc.h`, `core/src/codec/snes/mmx1_spc.cpp` | the reader, scan, bank, SFX and synthesis |
| `core/src/codec/snes/capcom_track_decoder.h`, `mmx2_spc.cpp` | the shared decoder extraction |
| `core/include/akseq/config/driver.h`, `core/src/config/instrument_standard.cpp` | catalogue row / profile |
| `core/src/driver/builtin_outputs.cpp` | the same-id pending stub |
| `core/src/play/sdsp_engine.cpp` | Capcom laws apply to `mmx1` too |
| `ui/shell.cpp`, `ui/shell.h` | SPC probe/open/preview, ROM listing/open/preview, SFX handle, LFO-track default |
| `core/include/akseq/edit/effect_lanes.h`, `core/src/edit/effect_lanes.cpp` | the Capcom lane walker, `LfoRate`/`Portamento` kinds, value ranges |
| `ui/effect_names.h`, `ui/effect_rack_view.cpp`, `core/src/view/score_effects.cpp` | tab labels, lane scale, score annotation cases |
| `tests/mmx1_spc.cpp`, `tests/CMakeLists.txt`, `core/CMakeLists.txt` | the gate |
| `locales/en.txt`, `locales/ja.txt` | driver title, LFO/Portamento labels |
| `docs/238-*.md`, `docs/README.md`, `docs/driver-status.md` | documentation |

## 238.10 The Capcom V3 effect tabs and one output target (2026-12-12)

**The LFO tab.** The Capcom LFO is one command, `$1A type amount`: type 0 vibrato depth, type 1
tremolo depth, type 2 the SHARED RATE, type 3 reset-on-note. MMX1 and MMX2 (and MMX3) use the same
command; the previous rack only offered Vibrato/Tremolo for the depth types, so a type-2 rate event
had no tab, and the Capcom lane walker returned no points at all. The fix:

- `EffectKind::LfoRate` — the shared rate, 0..255, from `$1A 02`.
- `EffectKind::Portamento` — `$0D PortamentoTime`, 0..255 (the glide rate for slurred notes).
- `EffectKind::PitchWheel` is now offered for `$0A/$0B/$0C` (global/standing transpose, tuning).
- `deriveCapcomLanes` reads the Capcom mnemonics (`Volume`, `Pan`, `Lfo`, `PortamentoTime`,
  `Transpose`, `GlobalTranspose`, `Tuning`, `EchoOnOff/EchoParam`) and fills the lanes; `effectRack`
  uses the same state for its rows, so a row cannot disagree with a lane.
- `effectValueMax(kind)` gives `LfoRate`/`Portamento` the full 0..255 scale; the rack view uses it
  for normalization and write-back instead of the AKAO 0..127 constant.

Measured: 51 of the 162 MMX1 SFX carry an LFO (104 type-0, 27 type-1, 93 type-2, 3 type-3 events).
The gate pins SFX 2's track 8 (LFO row and lane), and Title's Portamento/Pitch rows and lanes. The
app now opens a ROM SFX on its LFO track (or its first note track), so the LFO tab is visible
without hunting through eight tracks: SFX 2 shows Main/Tempo/Markers/Volume/Vibrato/LFO/Pitch
Wheel/Echo.

**One Capcom V3 output target.** `kCapcomV3Output` (`capcomv3`) replaces the per-game `mmx1`/
`mmx2` pending stubs. `kSourceOutputTargets` maps both source ids to it, the catalogue has one
`capcomv3` row (`Current`), and `instrument_standard.cpp` has its `DriverInstrumentProfile`.
`snesImportNeedsInstrumentMapping` treats `mmx1`/`mmx2` -> `capcomv3` as the same engine, so the
instrument-mapping modal does not open on a Mega Man X load. Observed: the session target line reads
`target=capcomv3 source=mmx1` (and `source=mmx2` for an MMX3 SPC), not `ff7` and not the per-game id.

**Mega Man X3.** `MMX3SNES/` (31 `.spc` + the ROM) is already the same engine: its snapshots carry
the MMX2 anchors (`$0DCF` -> header `$0DD0`), table `$39C8`, DIR `$39`, and a 45-row bank. The
existing `mmx2` reader opens them ("Introduction" 8 tracks/278 notes, 45 rows) and the consolidated
target applies. The app shows 10 tabs for the X3 Introduction (Main/Tempo/Markers/Volume/Pan/
Vibrato/Tremolo/LFO/Pitch Wheel/Echo), confirming the same lane walker. No separate X3 reader or
output is needed; if a future X3-specific command appears, it goes into the shared Capcom walker.

## 238.11 Impulse Tracker export fixes (2026-12-14, shared Capcom V3 bridge)

Three listening reports on Mega Man X conversions to Impulse Tracker, all fixed in the shared
paths and verified on the `build-ui` app and the MMX gates:

1. **Everything panned right.** The `$18` pan operand is signed (VGMTrans: `readByte() + 0x80;
   // signed -> unsigned`). The bridge's `0xAA` conversion used the unsigned byte, so every
   negative operand became a value above 127 and clamped to 127. It now casts to `int8` before
   `(op + 128) >> 1`. Measured on Armored Armadillo: exported IT header pans changed from
   `[32,63,32,63,33,44,49,63]` to `[32,19,32,30,33,44,49,27]`, matching the hub's
   `[-0.392, -0.039, +0.039, +0.392, +0.549, -0.157]` values.
2. **Missing snare tails.** The rows are present in the IT export (MMX1 program 22 and MMX2
   program 47 are the noise/snare samples, with all notes written), but the writer built their
   volume envelopes from the PSX-field approximation, whose release is the 7.94 ms FF5 KOFF
   constant. The driver switches to GAIN on key-off: default rate 24 (boot `$B8`, about 553 ms),
   overridden by `$1D ReleaseRate`. For Capcom V3 rows the IT writer now reads the hub's envelope
   lane (S-DSP ADSR simulation plus the GAIN key-off release). Program 47 in `02 Plot of the
   X-Hunters` now carries a 40-tick release tail instead of `(0,64)->(1,0)`; Armored Armadillo
   program 22 gets a 28-tick release with a sustain point.
3. **Self-terminating rows (SR > 0).** A row that fades while the key is held (e.g. Weather
   Wizard program 47, ADSR2 `$F0`) has no sustain point for `===`; its per-length "short" copy
   now follows the held fade to the note end and then runs the hub's GAIN release tail
   (`(0,64),(1,63),(2,63),(43,0)`) instead of cutting to zero at the boundary.

Gate: `tests/mmx2_spc.cpp` `testCapcomItPanAndEnvelopes` pins the signed pan bridge and the
Plot/Weather Wizard program-47 release envelopes.
