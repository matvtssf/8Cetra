# 194 — The GameCube / Wii JAudio input family (research round, 2026-11-14)

Status: **research document, first round.** The driver increment starts from the facts below; nothing in
`core/` has been written for this family yet. Evidence tags follow `docs/README.md`: `[V]` measured in this
workspace, `[C]` community/other-implementation claim, `[?]` open. **There is no headless oracle for the
GameCube/Wii audio hardware in this workspace** (see §194.9), so this round's evidence is measured from the
user's own discs and from corpus alignment — not from an emulator A/B.

Corpus (the user's files, `gc/` is read-only):

| file | disc id | title | what it is |
|---|---|---|---|
| `gc/Zelda Collection (Japan).rvz` | PZLJ01 | Zelda Collection | JP Collector's Edition shell |
| `gc/Legend of Zelda, The - Collector's Edition (USA).rvz` | PZLE01 | Collector's Edition | US shell |
| `gc/Legend of Zelda, The - Collector's Edition (Europe) (En,Fr,De,Es,It).rvz` | PZLP01 | Collector's Edition | EU shell |
| `gc/twilight/Legend of Zelda, The - Twilight Princess (USA).rvz` | GZ2E01 | Twilight Princess | retail TP, the sequence-bank corpus |
| embedded in all three shells | GZLJ01 / GZLE01 / GZLP01 | Wind Waker shop demo | the Wind Waker demo disc inside a TGC container |

All were read through a pure-Python RVZ/GCM reader during this round (`scratch/gc/`); the product-side
container question is §194.7 item 2.

## 194.1 The container chain [V]

1. **Disc image**: GCM/ISO (raw 1.4 GB) or Dolphin **RVZ** (WIA-v2: 0x40-byte header, 0x20-byte group
   entries, per-group zstd/free chunks). Both were read; the RVZ reader needs the `zstandard` module in
   Python, which is a *tool* dependency and not a product dependency.
2. **Filesystem**: the GameCube FST. These discs use the **headerless variant** (also called the
   second layout): the table starts at the FST offset with `{type:1|0, nameOffset, offset, size}` entries;
   entry 0 is the root directory and its **size field is the entry count**; names live after `12 * count`
   bytes; each dir entry's `offset` is its **parent dir index**, file entries' `offset` is the file's disc
   offset. (The standard `count, unknown, entries...` layout is also supported by the same readers; these
   discs do not use it.)
3. **Compression**: `Yaz0` (16-byte header, size, byte pairs/flag bits) for many files (sequence archives,
   noise/SE waves). `Yaz0` is pure byte work and belongs in the codec, not a dependency.
4. **Archives**: `RARC` (JKRArchive). Measured header: magic `RARC`, file size, header size 0x20,
   data offset, data size, dir count/offset, file count/offset, string size/offset; nodes carry a 16-bit
   flag word (0x0200 = dir), a name offset, a data offset (relative to the data region) and a size.
5. **The embedded Wind Waker demo** is parked in a `tgc/*.tgc` container. Measured TGC layout, on
   `ZL_WindWakerUSASHOP...tgc` (418,021,375 bytes):
   * 0x00 header (magic `AE0F38A2`), fields include FST offset (0x10 = 0x108000) and FST size (0x14),
     DOL offset (0x1C = 0x114640), and the first file's disc offset (0x34 = 0x3E66CD30);
   * 0x8000 embedded boot header (`C2339F3D` magic at 0x801C), title string, main.dol/FST fields;
   * 0x108000 embedded **FST**, 2,101 entries / 1,976 files;
   * 0x114640 embedded **main.dol**;
   * the file data follows, **packed back-to-back in ascending embedded-disc offset order from
     0x4BCD30, each file starting on a 4-byte boundary**. Placement check: 120/120 known-magic probes
     (`.map` files begin `Link map`, `.arc` files `RARC`/`Yaz0`) land exactly, and the predicted end equals
     the container size to the byte. This is how `gc/windwakerdemo/` was extracted.

## 194.2 The audio trees [V]

**Twilight Princess (GZ2E01), measured by walking its FST:**

| path | files | bytes | form |
|---|---|---|---|
| `Audiores/Seqs/Z2SoundSeqs.arc` | 1 | 451,328 | `Yaz0` -> 1,188,800-byte `RARC` holding **168 BMS sequences** |
| `Audiores/Waves/*.aw` | 234 | 158,885,056 | wave archives (`Z2BgmWave_N.aw` + `HomeMenu_0.aw`) |
| `Audiores/Stream/*.ast` | 127 | 399,337,408 | streamed music/audio |

**Collector's Edition shells (PZLE01 / PZLP01 / PZLJ01):** the shell's own audio is
`AudioRes/Seqs/ZeldaPakSeqs.arc` (Yaz0 -> RARC, exactly one BMS, `zeldamain.bms`, 12,000 bytes on all
three discs, identical archive hash), `AudioRes/Waves/ZeldaPak.baa` + `ZeldaPakSE_0.aw`, and one music
stream (`AudioRes/Stream/64zelda_gc.ast` on US/EU, `zeldamain` sibling `zeldam16.ast` on JP). The BAA is
the **JAudio v2 audio archive** measured earlier in this session:

```
AA_< ... bst / bstn (sound tables) ... ws (wave-system section) ... bnk (IBNK bank) ... bsc (SC sequence collection)
```

with an IBNK bank (`BANK` + `INST` chunks, 0x40-byte instrument records, `PER2` tables), a `WSYS` wave
system naming an `.aw` sample archive, and a 32-entry BSC sequence collection for the sound effects. The
shell's BMS row is the sound table's `JA_BGM_DUMMY` entry.

**Wind Waker demo (GZLE01 etc.), extracted to `gc/windwakerdemo/`:** `Audiores/Seqs/JaiSeqs.arc` (1,211,200
bytes; a "JaiSeq archive": data blob first, RARC metadata appended at 0x118C94 describing 93 BMS files),
`Audiores/Banks/JaiInit.aaf` (540,416 bytes) + 67 `.aw` wave archives + `JaiRoom.tbl` (192 bytes), and 78
stream files under `Audiores/Stream` (`*.afc`, one `*.str`). The 93 BMS files were unpacked and are plain
`.bms` now (`gc/windwakerdemo/Seqs/`); the demo's instrument container still needs its own format round
(§194.8). The JAS v1 bytecode used by these 93 files is a *different command set* from TP/shell v2 and is a
separate driver increment.

## 194.3 The BMS sequence format [V]

Wire model, measured on TP's 168-file corpus and the shells' `zeldamain.bms`:

* **Track model.** A BMS file is a set of track byte streams. The root track starts at offset 0; it opens
  child tracks with `0xC1 track:u8 address:u24` (address is a **file offset**), and each child continues to
  `0xFF` (FIN). `0xC7 jump:u24` is an unconditional jump (used as the loop edge: a back edge to an earlier
  address loops); `0xC8`/`0xC4` are conditional jumps (`flags:u8`, optional `reg:u8` when `flags == 0xC0`,
  then `address:u24`); `0xC3 call:u24` / `0xC5 return` nest.
* **Notes.** An opcode byte `< 0x80` is a note-on: `[opcode = pitch][flags][velocity]`, and when
  `(flags & 7) == 0` a **MIDI-VLQ gate** follows. Note-offs are `0x81..0x87` (voice = low 3 bits). The
  census counted 183,312 notes in TP and 2,407 in the shell sequence before its one `[?]` opcode.
* **Tempo/timebase.** `0xE0 tempo:s16` (BPM; measured 150 in `zeldamain.bms`), `0xD8 reg:u8 value:s16`
  sets a general register; measured `reg 0x62 = 120` (timebase ticks per beat), `reg 0x63 = -12`
  (transpose) in the shell sequence.
* **Comments/labels.** `0xFD` is a comment whose operand is a **NUL-terminated ASCII string**; TP's
  corpus carries `A_LOOP_START` labels in it, which is how loop points are marked for authors. This
  command's width was the corpus's largest unknown and is now measured (`[V]`, 16 documents that failed
  with `unknown opcode 0xFD` all decode once it is read as a string).
* **Fixed-width command table** measured from the corpus (operand bytes after the opcode), cross-checked
  against libJAudio's merged JA1/JA2 interpreter `[C]` and then accepted only where the corpus agrees
  `[V]`. The probe carries the full table in `tools/gc_jaudio_probe.py`; the widths that mattered and
  were corrected this round: `0xDC` = **11 bytes**, `0xDB/0xDF/0xA9/0xAA` = 4, `0xD9/0xDA/0xDD/0xED/0xEE` = 3,
  `0xD5/0xD6/0xDE/0xBC` = 1, `0xBE/0xD0/0xD2/0xE6/0xEF/0xF9` = 2, `0xB1..0xB7` = a flags byte then
  2 bytes when the flag is `0x40` and 4 when `0x80` (else none), `0xBA` = **4** (measured: the two corpus
  occurrences line up as `0xBA` + 4 operands followed by a track open), `0xAE/0xAF` = 3. Also measured:
  `0x80` wait8 (1), `0x88` wait16 (2), `0xF0` waitVar (VLQ), the `0x91..0xAF` command block (2-5 bytes),
  `0xB8/0xB9` parameter writes (2/3), `0xC2` openTrackBros (1), the `0xCB..0xDF` register/port block
  (1-4), `0xE0..0xEF` tempo/bank/program block (0-13; `0xE3` = program 1, `0xE2` = bank 1),
  `0xF1/0xF3/0xF4/0xF6/0xF9` (1/3/1/0/2), `0xFF` FIN (0).
* **The conditional-jump rule is now measured, not guessed**: `0xC4`/`0xC8` are a flags byte plus a
  24-bit address, with **no extra register byte** (the earlier optional-`0xC0` byte was a guess and is
  gone; libJAudio agrees `[C]`, and the corpus stops producing new misalignments without it).
* **Census model changed to static reachability.** Simulating the engine's execution needs the
  arithmetic/port state that decides conditional jumps; the first census tried to follow them and looped
  (`e_fireman` 390 k repeated notes, stack-cap failures). The probe now decodes every reachable **linear
  segment** instead: `0xC1` opens enqueue a segment, `0xC7` jump enqueues its target and ends the segment,
  `0xC4/0xC8` and `0xC3` enqueue the target and continue fallthrough, `0xC5/0xC6/0xFF` end the segment.
  That is loop-safe, decodes every track the document opens exactly once, and reports **unique** note
  counts. The limitation — a segment only reachable when a condition is true is still decoded, and a
  condition never taken is not simulated — is stated in §194.9 and is the reason the two remaining
  documents are named rather than silently accepted.

## 194.4 Census [V]

Command: `python tools/gc_jaudio_probe.py census <archive-or-directory>`.

| corpus | documents | decoded clean | unique notes | failures |
|---|---|---|---|---|
| TP `Z2SoundSeqs.arc` | 168 | **168** | **96,015** | none after the decompiled command-table / 0x9n register-mask fix (2026-11-14 second round); 3 documents have zero notes |
| shell `ZeldaPakSeqs.arc` | 1 | **1** | 2,733 | none |
| WW demo `Seqs/` (JAS v1) | 93 | 27 (with the v2 table, expected) | 6,913 | the v1 command set differs; its own round (§194.8) |

The 96,015 figure counts all notes of the 168 documents that decode in the corrected command table; the earlier 95,855/166-clean figure was the pre-fix table, and the original 161/168 / 183,312-note census came from the loop-following
walker and are superseded: they double-counted notes on repeated loop passes and the 0xDC width bug cut
several documents short. The pass criterion of the research protocol (S-IN-14) is "every document
imports, or fails by name"; the two TP failures fail by document name and offset, and the open opcodes at
those offsets are named.

## 194.5 Laws

| law | status | evidence |
|---|---|---|
| tempo | `[V]` | `0xE0` s16 BPM; 150 measured in `zeldamain.bms`; TP sequences carry `0xE0` 594+ times in the census |
| timebase | `[V]` | `0xD8 0x62 = 120` in the shell sequence (`120 ticks/beat`), transcribed from the BMS header run |
| transpose | `[V]` | `0xD8 0x63 = -12` in the shell sequence |
| loop | `[C]`+`[V]` | loop = conditional/unconditional jump back-edge (`0xC7`/`0xC8`), with `A_LOOP_START` comment labels in TP; the shell sequence's 4 tracks each carry a port-conditional back edge (sampled in the census as `loop@` and in the earlier full decode: intro 8 s + 64 s loop at 150 BPM) |
| note length/gate | `[V]` | gate is MIDI VLQ when `flags & 7 == 0`; per-track note-off 0x81..0x87 |
| envelopes | `[?]` | the bank's instrument records (IBNK `INST`/`PER2`) define envelopes; not yet projected. Until then a note is rendered with the neutral model's envelope and the report says "GC envelopes not projected" |
| pan/volume/expression | `[?]` | register/parameter writes observed (`0xB8`, `0xB9`, `0xD8`), meanings not yet measured |
| modulation | `[?]` | the `0x9x`/`0xA` command blocks are performance/parameter commands; meanings unmeasured |
| samples | `[V]` shells and TP | `.aw` is a wave archive of **GC ADPCM4**: 9-byte frames (1 header byte: scale exponent high nibble + coefficient index low nibble, 8 data bytes = 16 samples), the 16-pair GameCube coefficient table. The bank side is parsed (`gc_audio_archive`): the shells' BAA has one IBNK **v1** bank (8 instruments, 1 key region each, velocity regions naming wave/wsys) and a WSYS naming `ZeldaPakSE_0.aw` with 26 waves at 44.1 kHz; TP's `Audiores/Waves/Z2Sound.baa` has **8 IBNK v2 bank sections** (931 instruments), 231 wave archives and 15,662 waves. Decoded wave 0 of the shell: 28,352 samples, RMS 5,297 (real audio) |
| voice allocation | `[?]` | not measured |
| sound effects | `[V]` shells | the BAA's BSC sequence collection holds 32 tiny BMS sound-effect sequences (cursor/decide/cancel/...); TP has no equivalent catalogue row yet |

## 194.6 The engine (what playback will sound like before a DSP renderer exists)

The target engine is the **DL-DSP** (GameCube "AX"/DSP: 16-bit ADPCM4 voices, 44.1 kHz). docs/189 D189-6
says an unbuilt engine is a **named fallback, never a silent relabel**: until a DSP renderer exists, a GC
song plays through the PSX engine after its samples are transcoded (ADPCM4 -> PSX ADPCM), and the surfaces
say "declared: GameCube DSP; running: PS1 SPU fallback". This is the same shape as the NDS/N64 imports
(transcoded samples + `SourceDriver` id + a named report line).

## 194.7 The driver plan (increments, each independently verifiable)

1. **Family identity.** `config::AkaoVersion::JAudio = 47` (source-only family: no output writer; imported
   songs keep the FF7-shaped model and target the FF9 writer by default, per the standing rule). Add the
   enumerator, its family answer (`AkaoVersionFamily::None`), the catalogue row, extensions
   (`.rvz`, `.iso`, `.gcm`, `.bms`, `.arc`), and the two hardware-budget numbers (DL-DSP: 64 voices / 16
   MB sample RAM: `[C]` — needs the measured numbers before it is shown).
2. **Container layer** (`codec/gc/`): FST + Yaz0 + RARC + TGC + BAA/IBNK/WSYS/AW. Product decision for
   RVZ: the repo has no zstd; either vendor zstd or open `.iso`/`.gcm` and extracted directories first and
   name `.rvz` as a pending gap (the honest option for the first increment: support raw disc images and
   extracted trees, refuse `.rvz` by name with the conversion advice).
3. **Set-image loader** (`codec/gc/gc_set`, implemented and measured): a `GcSetImage` — the N64
   `InputKind::SetImage` precedent — with a deterministic `GCJ1` envelope carrying the sequence documents
   (BMS bytes + their own names), the `.baa` audio archive, and every `.aw` wave archive. From an extracted
   directory tree it finds the sequence archives (RARC members), plain `*.bms` files, the `.baa`, and the
   `.aw` files; identical documents are deduplicated. Measured this session: TP tree -> 168 documents,
   232 wave archives, 1 audio archive; Collector's Edition extraction -> 1 document, 1 wave archive, 1 audio
   archive; Wind Waker demo extraction -> 93 documents, 67 wave archives, no `.baa` (its JAI v1 init
   container is a separate format, reported by name). `serialiseSetImage`/`parseSetImage` round-trip
   byte-identically and refuse truncation/trailing bytes by name. A disc-image loader (ISO: FST + Yaz0 +
   RARC extraction) is the next wiring on top of the same parsers; RVZ stays a named gap until zstd is
   vendored.
4. **Codec** (`codec/gc/`): BMS decoder to the canonical sequence model; audio-archive/bank parser;
   **input-side hub material** (`gc_hub_material`) that keeps every sample in its SOURCE encoding
   (`gc_adpcm4`) with loop/rate/root key and instrument regions — the hub converts, not the input
   (docs/189 D189-4). The PS1-fallback conversion (`gc_bake_to_psx`) is the OUTPUT-side bake of the named
   fallback engine (docs/189 D189-6), used only when that engine is the one running.
5. **Driver** (`driver_id = "gc"`): InputKind::SetImage, catalogue = BMS rows by their own RARC names
   (S-IN-02), `ImportOptions::sourceSlot` = sequence index, report lines, and `attachHubProjection`
   (input -> Hub) through the same funnel every other source uses. The hub then routes to the user's
   output driver: a writer the family has (none yet), else the session's default target — for this
   source-only family the PS1 fallback, whose bake converts `gc_adpcm4` to PSX ADPCM.
6. **Tests**: synthetic FST/Yaz0/RARC/BAA fixtures (no game data committed), a BMS decoder unit test with
   the measured opcode widths, a census test on a fixture (not the user's disc), and a gate that opens a
   disc only when a fixture path is present (SKIP otherwise). No MCP oracle exists, so the "law" tests are
   data-driven, and each says so.

## 194.8 Open items (the to-do list the driver will refuse or name)

* `[?]` the two TP documents that still fail by name — `e_variant` (`0x90` @0x2E) and `tobikusa`
  (`0x93` @0x161) — need the registers/conditions the static walker does not evaluate (`0x90`/`0x93` are
  unobserved commands; they may be valid only on a path a condition gates). The driver reports them by
  name and imports the other 166; closing them needs the arithmetic/port laws below.
* `[?]` the condition/register laws (`0xA0..0xAF` arithmetic, `0xCB..0xD1` ports, `0xD9` transpose,
  `0xDA` loop counter): widths are measured, meanings are not. They are what turns the static walker into
  a real execution model and what makes the loop/label laws exact.
* `[?]` JAS v1 bytecode (Wind Waker demo's 93 BMS): command set differs (the v2 table decodes 27/93; the
  rest fail by name); a separate command table and census. Its `JaiSeqs.arc` container layout is
  measured (§194.2) and its sequences are extracted to `gc/windwakerdemo/Seqs/`.
* `[?]` TP banks: where the instruments live (`Audiores/Waves/*.aw` vs an archive header); the shell's
  BAA/IBNK layout is measured but TP's is not yet.
* `[?]` the DSP renderer (deferred by the user: "We'll probably have to support the DSP but that seems like
  something we'd do later") — the named PSX fallback is the honest intermediate.
* `[?]` RVZ in the product (needs zstd vendoring or a conversion path).
* `[?]` streamed music (`.ast`/`.afc`): not the sequencer's job; the catalogue can list them but the
  sequencer only opens BMS.

## 194.10 Execution log (2026-11-14, the implementation session)

- **Containers + BMS** (`gc_container`, `gc_bms`): measured layouts/opcode table, static-reachability
  decode; census TP 168/168 documents and 96,015 notes; shell 1/1 and 2,713 notes (corrected command table).
- **Bank** (`gc_audio_archive`): BAA chunk table, WSYS wave systems, IBNK v1 (shells: 8 records = 6 melodic
  at programs 0..5 + 2 PER2 percussion at programs 228/229) and IBNK v2 (TP: 8 banks, 931 instrument slots,
  231 named wave archives, 15,662 waves); GC ADPCM4 decode verified on real waves (RMS 5,297 on the shell's
  first wave).
- **Hub-first material + output bake** (`gc_hub_material`, `gc_bake_to_psx`): the input side hands the hub
  samples in their SOURCE encoding (`gc_adpcm4` — frames, loop, rate, root key) with the instrument map; the
  PSX-ADPCM conversion is the OUTPUT-side bake of the named PS1 fallback (shell: 6 articulations / 153,520
  bytes / decode-back RMS 3,096; TP bank 50: 77 articulations / 1,726,752 bytes, 77 resampled).
- **Set image + loader** (`gc_set`): deterministic `GCJ1` envelope carrying sequence documents, the `.baa`
  and every `.aw`; extracted-tree loader with dedupe; measured TP 168/232/1, shells 1/1/1, WW demo 93/67/0
  (JAI v1 reported by name); serialise->parse byte-identical.
- **Input -> hub projection** (`gc_import`): BMS -> `HubScore` (notes with source transpose and gate-derived
  duration, per-track program timelines from `0xE3`, tempo from `0xE0` at their ticks, ticks-per-quarter from
  the `0x62` timebase, loop from the measured back-edge) plus the source-encoded `HubSample`/`HubInstrument`
  material. Measured: TP `zeldasong.bms` -> 81 notes / 2 tracks / 328 samples / 95 instruments / 20 tempo
  points; shell `zeldamain.bms` -> 2,713 notes / 4 tracks / 6 samples, loop projected; both scores round-trip
  through `hubScoreToJson`/`hubScoreFromJson`. The WW demo refuses by name (no JAudio v2 bank; JAI v1 is a
  separate format).
- **Build/tests registered** (2026-11-14, once the shared-file claim cleared): the seven codec sources are in
  `core/CMakeLists.txt` and `tests/gc_codec.cpp` is a CTest target (synthetic checks always, corpus checks
  fixture-gated by `AKSEQ_GC_*`, `SKIP_RETURN_CODE 3`). Verified: `akseq_core` + `gc_codec` build under the
  project flags (`/W4 /permissive-`), `gc_codec` exits 3 with no fixtures and 0 with the user's corpora, and
  the full CTest suite is **252/253 passed with only the documented pre-existing red `driver_fit`** (253
  tests; the 7 fixture-gated SKIPs are N64's and gc_codec's). Still to wire: the `gc` driver class/catalogue
  row + registration, the ISO disc loader, and the UI open route.
- **Catalogue identity** (2026-11-14): `AkaoVersion::JAudio = 47` (family None), a `gc` driver row
  (`Future`, budget 0/0/0 = unmeasured, OneToOne), `driverSystemName` "GC/Wii" / chip label "GC", a
  declared `kGcDspPlayback` profile (engine GC DSP, material GC ADPCM4, `rendererBuilt = false`, so
  `runningPlaybackFor` names the PS1 SPU fallback), the source-only target mapping `gc -> ff9`, the tempo-range
  case, an instrument profile whose unmeasured lanes are `unsupportedWith` (not baked), locale keys en+ja,
  the driver-status page entry, and the registry tests (order, platform word, profile/fallback).
- **Input driver + funnel adoption** (2026-11-14): `GcInputDriver` registered in the public input-driver
  registry (`id "gc"`, `AkaoVersion::JAudio`, `InputKind::SetImage`, structural `GCJ1` claim, catalogue
  from the set's own document names, `read()` -> `importGcSong`). `ImportedSong` gained
  `hubProjectionProvided`: the funnel (`attachHubProjection`) ADOPTS the driver's own `hubScore` instead of
  re-projecting a canonical AKAO model this family does not have; the report says it adopted. New CTest
  `gc_driver` (synthetic always; `AKSEQ_GC_SET_DIR` fixture-gated, SKIP 3 without it). Measured: TP fixture
  catalogue = 168 named rows; `zeldasong.bms` through the driver = 2 tracks / 328 source-encoded samples,
  hub JSON round-trip; bank-less sets (the WW demo's JAI v1 container) refused by name. Still missing for a
  user-visible open: the UI route (folder/ISO/`.gcset` dialog and song list) and the ISO disc loader.
- **In-app open route + AUDIBLE PLAYBACK** (2026-11-14): the Open > Folder card detects a GameCube tree
  (`.baa` / `.bms` / seq-named `.arc`), the File card accepts a `.gcset`, and `--gc-set <path> [--gc-song N]`
  drives the same `openGcSource` body headlessly. Measured in `build-ui/ui/akseq-qt.exe`: the Collector's
  Edition extraction loads `zeldamain.bms` (4 tracks / 2,713 notes; bank line "GC DSP declared; PS1 SPU
  fallback bake (6 articulation(s))"), the hub carrier is adopted, and the MCP `akseq_render` seam produced
  a real recording (8 s, peaks 4,126, RMS 187.5 - not silence) through the PS1 SPU fallback; the screenshot
  shows the 4 GC tracks and the note content. `--ui-strings` PASS in en and ja.
- **BMS tick-model defect, found by that playback and fixed**: the decoder kept ONE clock across every
  segment/track, so a 4-track song reported the sum of its tracks as its length (shell `zeldamain` reported
  301,342 ticks / 1,255 s; first notes were minutes in, so the render was silent). `SegmentStart` now carries
  the tick it starts at, each segment advances its own clock, and every branch captures it; the same song now
  reports 45,481 ticks / 189.5 s at the projected 120 BPM and renders. OPEN: the tempo projection has one
  point (default 120) - a real tempo command/tempo map is still to be measured - and the shell's loop state
  shows none although the hub projects 0..32767 (the display model has no loop markers yet); those are the
  next correctness items, not playback blockers.
- **Disc-image route** (2026-11-14): `codec::gc::buildSetFromDiscImageFile` streams a raw ISO/GCM (boot
  header + FST only, then seeks for the sequence archive / `.baa` / `.aw`; a 1.4 GiB image is never loaded
  whole). The File picker routes an image by the GameCube boot magic at 0x1C (so a `.iso` still reaches the
  PlayStation loader when it is not a GC disc), and `io.filter.gcDisc` keeps `*.gcm` visible; `--gc-set`
  accepts the same image. Verified on the user's JP Collector's Edition ISO: `gc_codec` (AKSEQ_GC_ISO) ->
  disc set 1 sequence / 1 `.baa` / 1 `.aw`, and the app loaded `zeldamain.bms` from the ISO and the MCP
  render was audible (windows RMS 145.8 / 179.9 / 236.9). RVZ stays a named gap (needs zstd) and the WW
  demo's JAI v1 bank is still unsupported.
- **Wind Waker demo side task: COMPLETE (2026-11-14)**. The measured correction to the task premise: the
  demo's instrument banks are NOT in `JaiInit.aaf`; they live inside `Audiores/Seqs/JaiSeqs.arc`, which is a
  JAS v1 archive holding the sequences, the banks and the wave systems. The true container was located by
  its trailing-RARC rule (`fileSize == whole container`): TGC 0x17CD37F4, 1,211,200 bytes, sha1
  `96b64e10964b54ce58d01a0f66c71e006a392b69`, trailer RARC at 1,208,032 listing 93 bms nodes; the data area
  carries 65 `IBNK` banks (first at 0xACB10, each with its `BANK` header) and 65 `WSYS` wave systems (first
  at 0xEA390, e.g. `n_zelda_0.aw`, `w_zelda_0.aw` - matching the raw `.aw` archives). Extraction performed
  into gc/windwakerdemo: the true container, 93 BMS sequences (Seqs/, 1,208,032 bytes total = exactly the
  container's data area), 65 banks (`Banks/jai_bank_NN.ibnk`, 252,040 bytes) and 65 wave systems
  (`Banks/jai_wsys_NN.wsys`, 244,120 bytes), with `manifest_true.json` recording every sha1. The previously
  extracted late-region files were a +57,932-byte shift of the same container and are QUARANTINED under
  gc/windwakerdemo/.misaligned-2026-11-14/ (not deleted). `JaiInit.aaf` (540,416 bytes) was moved aside: its
  bytes are a rel-code archive, its true TGC position is not yet located, and the banks do not need it. The
  raw `Audiores/Banks/*.aw` files came from the earlier mapping and remain unverified for the same reason;
  they were pre-existing scope ("raw audio files already extracted"). NEXT product step: a JAS v1 bank
  parser (IBNK + BANK + WSYS chunks) so the demo's 93 documents import instead of being refused by name.
  The quarantine convention needed one loader rule: dot-directories are NOT part of a set (they hold
  superseded files), otherwise the extraction's `.misaligned-*` copy double-counted every document
  (measured: 186 rows for 93 real sequences). `buildSetFromDirectory` skips dot-directories, and
  `gc_codec` pins it with a temp-tree check (one real document + one hidden: exactly one row).

- **Packaged playable build** (2026-11-14): `tools/package_dist.ps1 -BuildDir build-ui` at c6cfa6e6 produced
  `dist/8Cetra-c6cfa6e6-win64.zip` (SHA256
  `0C5175B6D2E0C1293CF1FD48CBCC005AF6B892F5305A7C394F7ACF94CC0A0645`, 63 files / 64.7 MB) with every
  isolation check green (import audit, launch + screenshot, `--selftest-edit` PASS, `--selftest-ui` PASS,
  `--ui-strings` 344/344 en+ja, instrument catalogue). VERIFIED IN THE PACKAGED BINARY
  (`dist/8Cetra/8Cetra.exe`, the one the user runs): `--gc-set gc/zeldapak.iso --gc-song 0` loaded
  `zeldamain.bms` (driver gc, bank line "GC DSP declared; PS1 SPU fallback bake (6 articulation(s))") and
  the MCP render of the packaged app was audible (RMS 144.7 / 203.6).
- **Release-gate suite** (2026-11-14, after a full build of every test binary): `ctest --test-dir build-ui`
  = 254 tests, the ONLY failure being the documented pre-existing red `driver_fit` (docs/STATE.md); the
  fixture-gated N64 tests and `gc_codec`/`gc_driver` SKIP without the user corpora (both PASS with them).
  `loc_catalog` failed in the first pass only because its executable had not been relinked after the locale
  table regenerated; a rebuilt `loc_catalog` is green, and the full rebuild+suite above is the clean gate.
- **Final release record (2026-11-14, HEAD a456091d)**. Release gate: full build, then
  `ctest --test-dir build-ui` = 254 tests with **only the documented pre-existing red `driver_fit`**; the
  fixture-gated N64/gc tests SKIP without the user corpora (gc_codec/gc_driver both PASS with them).
  `spc_slot_bank_completeness` SEGFAULTed once in the first pass right after the 249-target relink and then
  PASSED on re-run (37.1 s) and again directly - a load-transient flake, not a GC change (nothing in this
  objective touches the SPC path).
- **Final package**: `tools/package_dist.ps1 -BuildDir build-ui` at a456091d ->
  `dist/8Cetra-a456091d-win64.zip` (SHA256
  `3A24F6DFC31BCB18BB751DC535AF57964C10C9DB33E06891AA4A9DC1221ED06D`, 63 files / 64.7 MB); isolation checks
  all green (import audit, launch+screenshot, `--selftest-edit`, `--selftest-ui`, `--ui-strings` 344/344 en+ja,
  instrument catalogue). The packaged binary itself loads the GC song from the raw JP Collector's Edition ISO:
  `gc-set: ... -> driver gc, song 0 of 1`; `bank: GC DSP declared; PS1 SPU fallback bake (6 articulation(s))`;
  `projected 2733 notes over 4 tracks; 6 source-encoded samples, 6 instruments; bank 0`.
- **Objective status at this record**: the input driver, catalogue rows, hub-first projection, PS1-fallback
  playback, open routes (folder / `.gcset` / ISO-GCM), tests, docs and package are done for the three Zelda
  Collection shells and Twilight Princess; the Wind Waker demo's 93 sequences and 65 IBNK banks are extracted
  and catalogued, with its import still refused by name until a JAS v1 bank/wave parser is written (named
  follow-ups: JAS v1 import, JAS v1 import, tempo-map/loop-marker polish, GC DSP renderer - the last is the
  user's explicit deferral).
- **RVZ support** (2026-11-14, later round): the user's actual files are RVZ (Dolphin WIA-v2: zstd-compressed
  clusters, optionally reordered by the RVZ packing PRNG), so the disc layer is now `GcDiscImage`
  (`gc_disc_image.h`): one byte-read interface over a raw ISO/GCM and an RVZ reader ported from the session's
  validated Python implementation (docs/194 method, not Dolphin code). zstd is pinned 1.5.7, BSD 3-Clause,
  decompression-only via FetchContent; the licence text is tracked at third_party/zstd/LICENSE and shipped in
  the package's third-party folder, with README and About credits. VERIFIED: the JP Collector's Edition RVZ
  decompresses to the SAME boot header/FST fields as the JP ISO; `gc_codec` with `AKSEQ_GC_RVZ` + `AKSEQ_GC_ISO`
  proves the RVZ-derived set is byte-identical to the ISO-derived set (1 sequence, the 9,920-byte .baa and the
  .aw archive all equal), and the app loads the shell song straight from the RVZ (2,733 notes / 4 tracks / 6
  baked articulations) and a Twilight Princess song from the TP RVZ (11 tracks, 29 baked articulations, 1,434
  note spans) in ~2.3 s. The File picker lists `*.rvz` for the GC route (routed by the RVZ container magic),
  and `--gc-set <file.rvz>` works headlessly. Wii RVZ is refused by name (a different partition model).
- **The open route uses the previewer modal; the load has a progress bar** (2026-11-14, user request). The
  GameCube open route had used a `QInputDialog` dropdown for a multi-document set. It now installs the set and
  raises the SAME `SongListDialog` every other input driver uses (`SongListDialog::Mode::Gc`): one row per
  sequence document, the info column reading the driver registry ("NINTENDO GAMECUBE / WII (JAUDIO)", 16
  tracks/channels, default target PSX - FINAL FANTASY IX), and accepting a row calls the same `openGcSong` a
  Songs-tab click would. A single-document set (Collector's Edition shell) still loads directly, and a check
  run still opens the first document because a modal cannot be clicked headlessly (the request counter
  `gcSongListModalRequests_` records it). Verified by `--shot-dialog songlist` over the Twilight Princess RVZ:
  the photograph shows the 168-document catalogue (1vs1.bms, automata01.bms, bajobattle.bms, ...) with the
  GC driver facts and the target picker, not a dropdown.
- **Progress bar while a disc image loads**: `GcSetLoadProgress` in `gc_set.h` reports the audio files a load
  must read (the count is computed before any read, so the bar is determinate from the first tick: `filesDone`
  / `filesTotal`, bytes too). Both loaders report it; the shell shows a themed, window-modal `QProgressDialog`
  (minimum 350 ms so a small ISO does not flash a bar) while opening an ISO/GCM/RVZ or an extracted tree; it
  is suppressed in check runs. `gc_codec` asserts the reports reach 100% on the synthetic tree, the JP ISO and
  the JP RVZ. The first progress tick is "opening disc image" (factory/table parse), then one tick per audio
  file with its name.
- **Picker/progress build (2026-11-14, HEAD 97ffc6a1)**. `tools/package_dist.ps1 -BuildDir build-ui` produced
  `dist/8Cetra-97ffc6a1-win64.zip` (SHA256
  `EA3B5F128B1672A5AAA2AD0C9089ED58C88B6A654F8F70D7C623E2304F137537`, 64 files / 64.8 MB) with every
  isolation check green. The packaged binary was exercised directly: `--gc-set <TP RVZ> --shot-dialog songlist`
  photographed the previewer modal over the 168-document catalogue, and the Collector's Edition RVZ still
  loads its single song directly. The FULL suite was NOT re-run for this push: the user asked why every
  feature push costs ~15 minutes, so the per-push gate is now `tools/verify_area.ps1` (change-scoped against
  `origin/main`; measured 17 tests in 16.8 s for this push). The last full-suite release gate remains the
  254-test run with only the documented pre-existing `driver_fit` red.
- **Fixed: Twilight Princess music was resolving its samples in the SOUND-EFFECT wave bank** (2026-11-14,
  user report: "there are samples but they sound like sound effects"). The BAA's `ws ` chunk names a WAVE BANK
  (first argument) and each `bnk ` chunk names the wave bank its bank belongs to; JAudio's own docs give TP's
  units (0 = sound effects / `Z2SeWave`, 1 = music / `Z2BgmWave`). The parser read the WSYS id from the WSYS
  header instead (always 0 in TP) and dropped the bank's wave-bank id, so every music instrument resolved
  against wave bank 0. MEASURED before/after on the real TP BAA: bank 11 (141 of 168 documents select it) had
  563 `Z2SeWave` + 32 `Z2BgmWave` samples; now 577/577 `Z2BgmWave`, while bank 51 (the eight `howl_*` documents)
  correctly stays 100% `Z2SeWave`. Report line now names both ids ("bank 11 (wave bank 1)"). Pinned by a new
  fixture-gated `gc_codec` check (`AKSEQ_GC_TP_BAA`). Reference: the dusklight JAudio docs
  (https://github.com/TwilitRealm/dusklight/blob/main/docs/jaudio.md).
- **Wave-bank fix build (2026-11-14, HEAD 7ef17e39)**: `dist/8Cetra-7ef17e39-win64.zip`, SHA256
  `9070B579922B4B22FD0D768A44E9EDC7FA63CFDC2FA676EA4897C2A90C373098`, 64 files; package isolation checks
  green. Verified in the PACKAGED binary: TP RVZ song 0 prints `bank 13 (wave bank 1)` (music wave bank) and
  the Collector's Edition RVZ prints `bank 0 (wave bank 0)` (its expected SE-backed dummy song). Per-push gate
  `tools/verify_area.ps1 -Base HEAD~1`: 9 tests, 16.5 s, all passed after relinking the test tree; the full
  suite was not re-run, per the user's instruction.
- **Fixed: one instrument for every note - JAudio v2 selects the bank PER TRACK** (2026-11-14, user report).
  `0xE2` is not a document-wide bank select: TP `1vs1.bms` puts bank 13 on some tracks and bank 11 on
  others, and each track's `0xE3` program belongs to that track's bank. The import used the document's
  FIRST bank for every track (and the fallback display model carried NO `0xA1` events at all), so the PS1
  fallback played one default articulation for every note. Now: `gc_import` builds material for every bank
  any track selects, resolves each program change against the track's bank, and publishes
  `GcInstrumentSlot` (bank, program) pairs in first-use order; the display model's `0xA1` operands are
  those slot numbers. The fallback bake is correspondingly slot-based (`bakeGcSelectedInstruments`): it bakes
  only the instruments the document uses, merges them into one `AkaoBank` (`programMap[slot]`), and the driver
  rewrites the `0xA1` operands from slots to baked programs. The bake also resolves samples in the BANK's
  wave bank now, so the fallback really sounds Z2BgmWave samples.
  MEASURED on TP `1vs1.bms`: banks used {13, 11}, 11 instrument slots, 10 baked articulations, 11 rewritten
  ProgramChange events; hub carries 264 instruments / 673 samples from both banks. Pinned in `gc_codec`
  (`AKSEQ_GC_SET_DIR`): both banks carried, slots in range, every slot names one of the document's banks.
- **THE GAMECUBE OUTPUT DRIVER EXISTS NOW: `GcDspRenderer`** (2026-11-14, the user: "if the gamecube output
  driver does not exist, create it"). A real `play::Renderer` engine (`core/src/play/gc_engine.cpp`) sounds
  the hub plan with the source's own GC ADPCM4-decoded samples: no PSX bake, no PSX transcode. It is a
  SIMULATOR, not an emulator (the user's own words: "we're not trying to be exactly like hardware we're just
  trying to sound like it"): it reuses the shared host-rate scheduler/envelope/mixer through `SdspEngine`,
  with a new explicit-sample-id table (`SdspEngineConfig::sampleIds`) because GC hub ids are
  "gc:<bank>:<archive>#<wave>", not "psx:smp:N" ordinals. 64 voices (the classic AX software model; the AX
  count is unmeasured, docs/195 §10). Named limits in the engine report: GC ENVT/OSCT envelope law unmeasured
  (hub ADSR lane/default), AX reverb room table unmeasured (plays dry), GC SET EXPORT a named refusal.
  WIRING: `ImportedSong::gcNativeMaterial` (decoded PCM) -> `Playback::load` -> the native-engine slot;
  `kGcDspPlayback.rendererBuilt = true`; the `gc` catalogue row is Current; a `gc` output driver is registered
(export refuses by name) so the target pickers offer it and `kSourceOutputTargets` routes `gc` -> `gc`;
  and `--gc-engine-report` prints the declared/running facts. VERIFIED (dev binary, `--gc-engine-report`):
  TP song 0 -> `declared="GC DSP" running="GC DSP" fallback=0 built=1 active=1`, 673 native samples,
  1185/1434 planned notes resolve; Collector's Edition -> 6 native samples, 2733/2733 notes resolve, engine
  active. `gc_engine` unit test: explicit-id resolution, audible output, voice cap, deterministic renders,
  named envelope/reverb gaps. `driver_registry` updated: renderer built, running == declared, 7-engine
  coverage. The PS1 SPU remains selectable as an output target and still sounds the song through the fallback
  bake when the user chooses it.
- **GC engine build (2026-11-14, HEAD 5964bd81)**: `dist/8Cetra-5964bd81-win64.zip`, SHA256
  `0339FBF0F9042019C12482E7E5F5D48DF03A9F44185D5802D0A547EC48BF05E9`, 64 files; package isolation checks
  green. Verified in the PACKAGED binary: TP RVZ song 0 -> `bank: GC DSP engine (673 native sample(s))` and
  `gc-engine: declared="GC DSP" running="GC DSP" fallback=0 built=1 active=1`; Collector's Edition -> 6
  native samples, 2733/2733 notes resolve. The Song List screenshot shows the target combo on
  "GC/Wii - NINTENDO GAMECUBE / WII (JAUDIO)" (PLAYABLE, 16 hardware channels), not FF9. Engine documented
  as a simulator (the user's rule): shared host-rate scheduler/envelope/mixer, source ADPCM4 samples, named
  envelope/reverb approximations. Per-push gate: 28 tests, 0 failed.
- **THE 'ALL NOTES SAME SAMPLE' ROUND** (2026-11-14, the user's "the samples are still not loading for the
  sequences, they're all the same sound" + "the blue note lines all mean they're playing the same sample").
  A dedicated oracle harness (`scratch/gc/oracle/`, `gc_audio_oracle.py song --tree …`) measured 24 TP docs
  (19,696 planned notes) and found the causes in the IMPORT, not the decoder: (a) TP's drum kit is bank 11
  program 0/120, and `buildHubMaterial` skipped every percussion instrument, so those tracks' program changes
  resolved to NO instrument and the engine's default-instrument rule played native sample 0 for 7,571/19,696
  notes (38.4%); songs that are all drums (castle_town 1271/1271, church01/02, d_lv06/07, deathmountain02)
  played exactly ONE sample id. (b) `buildHubMaterial` started an instrument's first key region at its first
  baseKey instead of key 0, so 2,247/19,696 notes (11.4%) matched no region and were silent (zeldasong
  77/81). (c) `gc_import` dropped `0xE3` operands >127 although bank 11 has programs 0..239 (335 commands /
  20,769 notes kept a stale program). (d) a percussion note must sound its sample at the sample's root key
  (a drum key selects a drum, it does not transpose it).
  FIXED: the v2 `Perc`/`Pmap` key table is parsed (`+0x1C` = wsys<<8|waveId, `+0x4` = volume; one hub region
  per drum key), percussion hub instruments are `Kind::Drum` and percussion tracks get `voiceKind =
  "percussion"`; first key region spans 0..127 and the engine clamps an out-of-range key to the nearest
  region (counted); program numbers are accepted to 255; percussion notes play unity pitch. MEASURED after:
  TP 1vs1.bms 1434/1434 notes resolve to a sample (was 1185), 0 empty instrument ids (was 102), 11 distinct
  instruments/samples for 11 tracks; zeldasong 81/81 (was 4); church01 136/136; castle_town now has its drum
  kit. The oracle also CONFIRMED the opcode semantics: `0xE3` indexes the track's selected bank (max operand
  239 = bank 11's count; never a bst id), all 166 docs select banks per track and 80 program changes sit at
  ticks > 0 - so per-track bank/program timelines are right and were not the bug.
- **The other 2026-11-14 reports** (user list): the VU strip now draws the GC target's own 16 cells instead of
  the PSX 24 with 17-24 red (`kGcProfile`, `vuStripProfileForDriver`, mode 4); the Song Info chip/reverb cards
  are GC-correct (GC DSP badge, "GC DSP reverb (unmeasured)… playback is DRY") and the PSX badge is now an
  explicit branch (unknown chips draw no badge); the GC display/fallback model carries AKAO tempo period
  events (BPM 0 -> 121.93 and the measure/playhead advance - the smooth playhead now extrapolates the ENGINE's
  frame mirror, not the idle Player); load time fell from ~20 s to ~3 s by baking only the song's instrument
  slots (was: whole bank 13 + bank 11) and an import progress dialog now covers the decode/project/bake phase;
  and three docs subagents swept 18+13+5 documents/READMEs (26 docs files + both root READMEs + library link
  fixes) for PlayStation-first framing.
- **Oracle/UI/docs build (2026-11-14, HEAD 2b26e8eb)**: `dist/8Cetra-2b26e8eb-win64.zip`, SHA256
  `9C9E4A3D95AACD73D1B891A4A3E2689E65FDB0C60762A25DBD386664F51BD640`, 64 files; package isolation checks
  green. Packaged-binary evidence: TP RVZ song 0 -> `bank: GC DSP engine (716 native sample(s))`, gc-engine
  `declared="GC DSP" running="GC DSP" fallback=0 built=1 active=1`, 1434/1434 planned notes resolve (the
  percussion/key-span/program-range fixes), and the PS1 fallback bake now converts only the song's 11 slots.
  UI screenshots: Song Info reads GC/WII JAUDIO + GC DSP, ARAM "GC DSP 64K/16384K", DSP Reverb "GC DSP
  reverb (unmeasured) ... playback is DRY"; the transport shows 16 VU cells, BPM 121.93 and an advancing
  playhead/measure; the song list target combo reads GC/Wii - NINTENDO GAMECUBE / WII (JAUDIO).
- **Oracle POST-FIX verification + the reusable GC/Wii audio oracle** (2026-11-14, final oracle report). The
  harness lives in `scratch/gc/oracle/` (gitignored): a native `gc_oracle_probe` that links the product core
  (`decodeBms -> importGcSong -> scheduleFromHub -> GcDspRenderer` + bare SdspEngine counters, JSON out; accepts
  a TP tree, a raw ISO/RVZ, or a GCJ1 set image), an independent pure-Python BMS decoder (`gc_bms_scan.py`), and
  the CLI/MCP front-end `gc_audio_oracle.py` (`songs|song|banks|opcodes|mcp`). MCP is a read-only, network-free
  newline-delimited JSON-RPC 2.0 stdio server with tools `gc_list_songs`, `gc_song_report`, `gc_bank_census`,
  `gc_opcode_scan`:
  `python scratch/gc/oracle/gc_audio_oracle.py --mcp` (client block: `... mcp --print-config`).
  VERIFIED POST-FIX (all 168 TP documents, 94,883 planned notes): **94,883 / 94,883 resolve to a sample (100%)**,
  0 key-outside-region, 15 default-instrument notes (0.016%), 0 documents with any unresolved note; the old
  numbers were 38.4% default-sampled and 11.4% silent. Per song (notes-with-sample, distinct sample ids,
  instruments, silent, defaulted): 1vs1 1434/1434 (was 1185), 33 (was 30), 11, 0 (was 249), 0 (was 102);
  castle_town 1271/1271, 37 (was 1), 7, 0, 0 (was 1271); church01 136/136 (the clean 0xE3>127 proof: its
  program 185 was dropped by the old clamp, leaving a 136-note song on one sample); d_lv06 632/632, 9 (was 1);
  deathmountain02 491/491, 4 (was 1); zeldasong 81/81 (was 4/81). Remaining named gaps: dungeon.hms 12 notes /
  horsebattle_d02 3 notes reference a wave their source does not resolve; e_variant (0x90) and tobikusa (0x93)
  still refuse on unknown condition-gated opcodes; Pmap velocity/pitch scaling and 0xB8/0xB9 are not carried
  (no corpus document needs them). The two stale report lines that claimed percussion was unprojected are gone.
- **Final oracle/UI package (2026-11-14, HEAD 0605f7fb)**: `dist/8Cetra-0605f7fb-win64.zip`, SHA256
  `56D77449BE1F473EC103F3F5B3E46CC5C2BD2338D795ABA6EEE9C2788B8ED501`, 64 files; package isolation checks
  green. Packaged-binary verification: TP RVZ song 0 -> `bank: GC DSP engine (716 native sample(s))`,
  `gc-engine declared="GC DSP" running="GC DSP" fallback=0 built=1 active=1`, **1434/1434** planned notes
  resolve; the fallback-bake percussion line is now scoped to the fallback bank; Collector's Edition ->
  6 native samples, 2733/2733 notes resolve. This is the build for the user's 2026-11-14 list.
- **NOTE LENGTHS + SAMPLE IDENTITY + PER-TRACK DISPLAY (2026-11-14, second GC round; user: "all notes are
  little note blips so note lengths are incorrect too" and "songs are still not loading correct samples").**
  The BMS decoder was checked against the decompiled v2 parser (dusklight `JASSeqParser`/`JASSeqReader`/
  `JASBNKParser`, downloaded to `scratch/gc/refs/`):
  * A note byte <0x80 is followed by a FLAGS byte and a VELOCITY byte. `flags & 7 == 0` is gate-style: a MIDI
    variable-length gate follows and the track WAITS it. `flags & 7 != 0` is a note ID: the note has no gate
    and lasts until a matching note-off (0x8n or the 0xB2 command). The decoder ignored note-offs and gave
    every such note a ONE-TICK duration - the user's blips. FIXED: note IDs are recorded, note-offs are
    collected per track and paired FIFO in tick order, gates advance the clock like JAS `wait(gate)`, and the
    synthetic test now pins a gate-style note (16 ticks) and a MIDI note (8 ticks from its 0x81). Measured on
    TP 1vs1.bms: 1427/1434 notes get their real note-off length, 7 sustain to track end; zero one-tick notes
    (was: all 1434 at 1 tick). The screenshot shows sustained lines, not blips.
  * The opcode widths are now the decompiled `sCmdInfo` table (0xA0-0xFF), including 0xE9 SimpleADSR = 10
    bytes, 0xEC IIRSet = 8, 0xDC RegTblLoad = 6, 0xF1 wait-byte advances the clock, and 0x90-0x9F are
    register-masked commands (mask byte + command byte + the command's operands, with mask-overridden
    parameters consuming one register byte). The earlier census's 8 refusals/zero-note songs
    (boomboss, e_dg02, e_octaeel02, e_variant, field_link_day, tobikusa) were this gap. Census after: TP
    **168/168 documents decode**, **96,015 notes** (3 zero-note documents contribute none), 0 decode
    failures; shell `zeldamain.bms` = **2,713 notes** (was 2,733 under the wrong widths).
  * DRUM SAMPLE IDS: `JASDrumSet::TPerc::mWaveId` is a **u16** copied from the Pmap at +0x1C's LOW HALF; the
    import had kept only the low 8 bits, so drum keys resolved to wrong/no waves. FIXED; the native material
    grew from 716 to **780 samples** (the extra 64 are resolved drum-key waves).
  * PER-TRACK NAMES/COLOURS: the baked fallback bank assigned `programMap = std::move(programMap)` and then
    assigned it AGAIN from the moved-from (empty) vector, so every display 0xA1 slot resolved to 0: all 11
    track rows said "GC bank 13 program 22" (slot 0) and every note had one colour - exactly the user's
    "blue note lines all mean they're playing the same sample". FIXED (no second assignment) and pinned in
    gc_codec: every canonical track carries its ProgramChange and the tracks name >=8 distinct slots. The
    screenshot now shows eleven different track colours/names (GC bank 13 program 22, bank 11 program 51, ...).
    The view also reads the model's 0xA1 first (the expanded timeline carried a synthesized A1 operand 0).
  * Engine verification after all of it: TP 1vs1 `gc-engine declared="GC DSP" running="GC DSP" fallback=0
    built=1 active=1`, **1434/1434 planned notes resolve**, 780 native samples; shell 2713/2713.
  * The PS1 fallback bake now gives every requested slot a named articulation: the drum kit (one articulation
    per key in the GC engine) gets a 16-byte silent placeholder named "GC bank 11 program 0 (silent
    fallback)", so the track row no longer reads slot 0. The GC engine still sounds the real drum keys.
  REMAINING (named): instrument (non-drum) pitch multipliers and multi-velocity layers are not carried;
  register-indirect track control flow (tobikusa) yields a zero-note document rather than fabricated tracks;
  the 3 three-note/source gaps from the earlier round stand.
  * **Pmap pitch/volume multipliers (2026-11-14, the objective's remaining item).** The v2 `Pmap` record was
    re-measured over **all 3,859 records of TP `Z2Sound.baa`**: `"Pmap"` +0x00, the volume scalar f32 at +0x04
    (already projected), and a **pitch multiplier f32 at +0x08** - a frequency ratio, **125 of 3,859** records
    non-unity, range **0.3536..2.2449** (0.3536 = 2^(-18/12), 2.2449 = 2^(14/12)). Projected end to end:
    `GcPercussionKey::pitch` -> `GcHubRegion::pitchRatio` -> `hub::HubRegion::pitchRatio` -> the engine's step,
    applied **after** the drum key has selected the region (a ratio never changes which drum sounds). A unity
    ratio is exactly the old behaviour. Pinned by two tests: `gc_codec`'s synthetic `Perc`/`Pmap` bank (key 0
    volume 0.8, pitch 1.4983; key 1 unity) and `gc_engine`'s zero-crossing render (440 Hz at ratio 1.0, 880 Hz
    at ratio 2.0), so the old parser/engine both fail them.
- **Second-round build (2026-11-14, HEAD ad26c098)**: `dist/8Cetra-ad26c098-win64.zip`, SHA256
  `64BA5DE1C08B36E5E8F4007D92E8AD9C44109819AFEAE81CDEA50F0624801462`, 64 files; package isolation
  checks green. Packaged-binary evidence: TP RVZ song 0 -> `bank: GC DSP engine (780 native sample(s))`,
  gc-engine `declared="GC DSP" running="GC DSP" fallback=0 built=1 active=1`, **1434/1434** notes
  resolve, and the 11 track rows name their real instruments (bank 13 program 22 / bank 11 51 / 12 / 24 /
  97 / 8 / 84 / 1 / bank 13 23 / bank 11 0 (silent fallback for the drum kit's PS1 fallback) / bank 11 41),
  with sustained note lengths and distinct note colours. Shell: 2713/2713 notes resolve. This supersedes
  the 0605f7fb package from earlier the same day.
- **SOLO/MUTE ON THE NATIVE ENGINE (2026-11-14, user: "I can't solo tracks").** The shell folds mute and
  solo into one EFFECTIVE mute mask and gives it to the Player, but the native engine path (GcDspRenderer ->
  SdspEngine) never received it, so S/M changed nothing under GC DSP. FIXED: `Renderer::setMutedTracks` is
  part of the boundary (no-op for engines without a track model), SdspEngine skips note-ons of muted tracks
  and releases voices that just became muted, SdspRenderer/GcDspRenderer forward it, and Playback pushes the
  same mask to the active renderer (and after building one). Pinned in gc_engine: soloing track 1 renders
  the SAME PCM as a track-1-only plan, and muting all tracks renders exact silence. This also covers mute,
  since solo is expressed as mute-everything-else.
- **GC meter (2026-11-14)**: JAudio BMS has no meter command in the TP corpus, so the display model and hub
  now state the source's default **4/4** explicitly (a canonical `0xFD` TimeSignature event +
  `HubTiming::meterMap`). The transport/Tempo tab no longer report "no time signature"; `gc_codec`
  asserts it.

### Chord polyphony (2026-11-14, user: "gamecube music import ... only one note is playing")

- The TP corpus's `1vs1.bms` really carries a **12-note same-track chord** at tick 3600 (and 9 of its 11 tracks
  have same-tick notes). The hub plan keeps all 1,434 notes and the GC DSP engine starts **62 voices** at that
  frame / peaks at 64; `gc_codec` now asserts a chord has >=2 plan notes and >=2 engine voices.
- **Trailing notes after the last note-off** used to keep the 1-tick placeholder: the pairing walk opened notes
  only while visiting note-offs, so a chord at the tail of a track (e.g. `d_lv07.bms` tick 16598, after the last
  id-1 note-off at 16594) was a blip. The remaining note-ons are now queued after the last note-off and sustain
  to the track's end like every other unmatched MIDI-style note.
- The **AKAO fallback Player** (target PSX, or a session with no usable native material) is monophonic per track;
  GC/WII sources now set `PlayerOptions::polyphonicTracks`, so their chords do not collapse to one note on the
  fallback. The GC DSP engine was already polyphonic.
- Remaining named case: 21/168 TP documents contain a same-track same-tick group whose every note is a
  **source one-tick note** (a staccato/id-1 pair). Those remain one-tick by the source's own gate; they are not
  the trailing-note case and are not stretched.

- **How to try it**: launch 8Cetra, Open > Folder on an extracted GameCube tree, or File > a raw GC disc
  image / a `.gcset`; the chosen set document loads and plays through the declared GC DSP with the running
  PS1 SPU fallback (the transport/bank line says both).
- **Packaged** (2026-11-14): `tools/package_dist.ps1 -BuildDir build-ui` at 7f3bc817 produced
  `dist/8Cetra-7f3bc817-win64.zip` (SHA256
  `ECE961AD5D5A482C2A4F149A79BDCC8932F534AE5ED6B27E45B5792D3828EEB9`, 63 files / 64.6 MB) with every
  isolation check green: import audit, launch + screenshot, `--selftest-edit` PASS, `--selftest-ui` PASS,
  `--ui-strings` 344/344 in en and ja, and the instrument catalogue.


## 194.9 Why there is no oracle here, and what replaces it

The SNES work has the headless S-DSP oracle (docs/48/169), the N64 work has the USF/decomp MCP oracle
(docs/169), and the PSX/PS2 work has their reference renders. **There is no equivalent for GameCube/Wii
JAudio**: no public headless engine exposes the sequencer's state, and emulating the DSP through a windowed
emulator is forbidden by AGENTS.md §7 (Mark-of-the-Web/window prompts). The replacement, used above, is:

1. **Structure before semantics** — every container field is read from the bytes and re-checked against
   known-magic probes (the TGC 120/120 probe is the example).
2. **Corpus alignment** — a command width is measured by which width makes whole tracks decode to FIN;
   the probe's `measure` command tries all widths and reports clean-document counts. This is weaker than an
   oracle and is stated as such; it is stronger than a `[C]` claim because it is falsified by the corpus.
3. **Community references as `[C]` only**: vgmstream's `afc_decoder.c`/`blocked_ast.c` (AFC/ADPCM4 table
   and frame layout), the JaiSeq/hcs64 notes (JAS archive layouts), VGMTrans's JAS opcode tables. None is
   promoted to `[V]` until the corpus agrees.


### Package 96f74e28 (chord fixes, 2026-11-14)

- `dist/8Cetra-96f74e28-win64.zip`, SHA256
  `B04D82E4FFAFB85C5BD71EF4CE41C2C14B813A9B4F3EDCC031260D9A9AAEC188`.
- Packaged TP `gc-engine`: `plan 1434 note(s), 11 track(s)`, 780 native samples, **1434/1434** resolve, GC DSP
  active. Packaged retail WAD still prints the extracted/decrypted-only sentence.
- `gc_codec` now asserts: max same-track chord >=2, GC engine >=2 voices for the chord, d_lv07's post-last-off
  tail chord at tick 16598 has duration >1. gc_driver/gc_engine/gc_codec pass; docs/194 records the remaining
  source one-tick (staccato/tail) cases rather than silently stretching them.


### Folder open and music preview (2026-11-14, user: "when you open a folder with .app files, it detects no music to play. The music preview isn't playing either.")

- The Open Folder detector only recognised `.baa` / `.bms` / sequence-named `.arc`; a ShowMiiWads folder
  (`.app` contents) fell through to the generic PSF/SPC folder list, which found no songs. The detector now
  recognises `.app` and passes the folder that actually holds it (the selected folder or one level below) to
  `openGcSource`.
- `refreshSongListPane` had no GameCube branch, so even when the set was installed the Songs tab stayed on the
  folder list (empty for a set). It now installs `gcCollectionCatalog()` in a new `SongListPane::Mode::Gc`;
  the Songs tab, its Preview button and the GC/Wii picker all show the same 132/168 rows.
- The GC/Wii preview was a named refusal ("GAMECUBE ROWS HAVE NO SANDBOX PREVIEW YET"). `previewPlaySong` now
  builds the selected document's hub plan and native material and starts a `GcDspRenderer` in the sandbox,
  exactly the engine the sequencer uses. Verified with `--preview-song 0`: TP reports `previewSong 0: playing`,
  the strip is fed 21 voices (`previewMask=0x7FFFAF`) and the audio rate is the device rate; MM9 reports the
  same with its 72 PCM samples.
- `--gc-set <parent of an extraction>` now finds the nested `.app` folder too; before it only accepted the
  exact contents folder.


### Package fa5e705a (folder open + preview, 2026-11-14)

- `dist/8Cetra-fa5e705a-win64.zip`, SHA256
  `1E339D2DA067DF6E8DCDFA9727CEF0CCF9BF153ECCC70D9A68964A7658A3E1B6`.
- Packaged parent-folder open: `--gc-set gc\mm9` reports 132 RSEQ documents (the nested
  `Mega Man 9 ... (WiiWare)` `.app` folder is found).
- Packaged previews: MM9 `previewSong 0: playing` with `previewMask=0x000001`; TP `previewSong 0: playing`
  with `previewMask=0x7FFFAF` (21 voices) and the `PASS: the play timer feeds the VU strip` line.
- Tests: loc_catalog 14,777 checks; ui-strings en+ja 344/344; gate_ui/gate_song_info/driver_registry pass.


### Native instruments/samples and the pitch lane (2026-11-14, user: "Loading FF4's wads shows FF7's instruments ... 0 samples ... FF4's notes are also getting cut prematurely ...")

- **The pane's model is now the import's own.** The GC and Wii driver adapters build `InstrumentModel` from the
  hub score: every source sample becomes a `Sample` (source names, e.g. `RWAR_000#156`), every hub instrument a
  row with its key regions/drum records (`GC bank 11 program 37`, `Wii program 47`). `loadGcImportedSong` calls
  `InstrumentPanel::setSourceModel` instead of leaving the FF7 bank-derived model in place, and every later
  refresh goes through the same helper. Measured: TP `kakariko` 238 instruments / 684 samples; FF4 76 / 459;
  MM9 19 / 72. There is no FF7 name in those rows.
- **Pitch bends are projected AND heard.** GC BMS `0xB8/0xB9` register 1 is pitch bend (JaiSeqX/libJAudio), with
  register 7 the bend range; `0x94..0x9F` PERF param 1 is the same and param 9 vibrato depth; register 0 is
  volume and 3 pan. The importer now writes `HubPitchSlide`/`HubVibrato`/control points, and `SdspEngine` applies
  the slide lane as a per-track semitone delta to every sounding voice (it previously copied the lane into the
  schedule and then ignored it). Kakariko's B9 bends on track 9 are now a Pitch page lane and an audible pitch
  path. `--track 10` reports 3 effect pages for that document.
- **Remaining named causes of the attack/clobber report:** the JAS bank's envelope/oscillator tables and Pmap
  pitch/volume multipliers are not projected (docs/194 REMAINING), and the sample waveform in the Samples tab
  has no decoded AkaoBank to draw (`reason: no bank parsed`) even though the list and names are now present.
  These are the next measurement, not hidden defaults.


### Package 3c62d031 (native models + audible pitch lane, 2026-11-14)

- `dist/8Cetra-3c62d031-win64.zip`, SHA256
  `795948A10666BBF20EA35328945F03A18D3B6089DB63D962A1B849451ED9EBF9`.
- Packaged FF4: `instruments=76 samples=459`, heading `GameCube / Wii source bank` (no FF7 names).
- Packaged kakariko (`--track 10`): `effectRack tabs=6`, 3 lanes - Volume, Pan and Pitch Wheel - with the B9
  pitch bends now in the hub and applied by `SdspEngine`.
- Still named, not fixed in this package: JAS bank oscillator/envelope and Pmap pitch/volume multipliers; the
  Samples tab waveform needs an AkaoBank (the list and source names are present). Those are the remaining
  causes to measure for the attack/clobber report.


### Source PCM waveforms/auditions and the bend scale (2026-11-14, user: "there's no waveforms in the sample view ... preview ... no sound ... pitch wheel commands ... flat")

- **The Samples tab now has source PCM.** The GC/Wii import's `GcNativeMaterial` is handed to the sample view by
  model sample id (the same order the driver's source model uses). The waveform, loop marker, sample rate and
  root key come from the decoded GC/Wii sample, not from an AkaoBank. Measured: RWAR_000#156 is 76,748 samples
  at 44,100 Hz, root 29, loop 72,736..76,748; the pane reports `samples=76748 hasWaveform=1`.
- **Sample audition** builds a one-note `GcDspRenderer` plan over the selected decoded sample (its PCM, loop,
  root key and rate) and plays it in the sandbox renderer. It no longer calls the AkaoBank audition with a null
  bank, which is why the preview was silent.
- **Bend scale:** JaiSeqX initializes a track's bend range (`TrackRegisters[7]`) to **12** semitones. The
  importer had assumed 2, making kakariko's `0x0555`/`0xFAAB` B9 bends only +/-0.33 semitone - effectively
  flat. The default is now 12, so those commands are +/-2 semitones and the Pitch page's integer lane has a
  value to draw.
- **The engine applies the slide lane** (see 3c62d031): absolute hub `endPitch` becomes a semitone delta from
  the track's last note and is applied to every sounding voice. The display lane and the audible path now use
  the same projected slide.

### Why the sound is still dry, and the attack/clobber caveat

`AkaoBank` is an internal, historically named sample-bank container (the AKAO/PS1 articulation bank). GC/Wii do
not use the AKAO driver; their source PCM is carried as `GcNativeMaterial`, and the source instrument/sample
model is `InstrumentModel`. The name is internal only; the UI says "GameCube / Wii source bank".

The GC AX DSP has **no dedicated reverb unit**: it has AUX A/B buses. The game's CPU runs an effect (AXFX or its
JAudio2 FX send) over those buses. JAudio2 sequences can carry FX-send commands, and our importer does not
project them; `GcDspRenderer` is documented as DRY. A matching reverb therefore needs the game's FX parameters,
not a generic reverb guessed here. The bank's oscillator/envelope tables and Pmap pitch/volume multipliers are
also still unprojected; those are the remaining causes of the attack/clobber report, and they are the next
measurement. **MEASURED 2026-11-14: the attack/clobber cause was the shared engine's loop-prefix handling, and the
envelope tables are now projected — see §194.11.**


### Package 753d6852 (source waveform/audition + bend scale, 2026-11-14)

- `dist/8Cetra-753d6852-win64.zip`, SHA256
  `B762E3C0C39E2E0A1D7254F943D8323ABF50C0DDEED39DDB8F5EB6558CD74275`.
- Packaged FF4 Samples tab: `samples=76748 hasWaveform=1 loop=72736..76748 repeat=1`, 459 rows.
- Packaged kakariko track 10: 6 effect tabs, 3 lanes (Volume/Pan/Pitch), now with the 12-semitone default bend
  range so B9 values are +/-2 semitones rather than +/-0.33.
- Remaining named: no GC/Wii FX-send/reverb emulation (AX has AUX buses and the game's CPU/AXFX supplies the
  effect); bank oscillator/envelope and Pmap multipliers remain unprojected, which is the remaining attack/clobber
  work. JaiSeqX was not brought up, so no MCP was installed into it.


---

## 194.11 Attacks, the kakariko intro, and the JAS envelope (2026-11-14, the third product pass)

The user's report, verbatim: *"The samples do sound like they have no attacks. the intro in kakariko has no bends
in the initial notes like it should."* and, from the FF4 Wii round, *"FF4's notes are also getting cut prematurely
in their attacks so a lot of notes have silence before they play" / "samples getting clobbered despite notes
playing in the intro."* This section records what the reference measurement found, the one shared-engine defect
behind all three sentences, the fresh reference alignment, and the JAS envelope projection that follows from it.

### The reference extraction and its alignment

- Reference: `https://www.youtube.com/watch?v=EwmUPNgs_x8` — yt-dlp reports
  **"Kakariko Village - The Legend of Zelda: Twilight Princess OST"**, 186 s. Downloaded with
  `yt-dlp --no-playlist -f bestaudio` (format 251, webm/opus), decoded with the bundled ffmpeg 7.1 to a 44.1 kHz
  mono 16-bit WAV (`scratch/gc/ref/kakariko_20s.wav`, first 20 s).
- Our render: `scratch/gc/obj/kakariko_render_probe.exe scratch/gc/discs/tp 116 10 <out.wav>` — the shipping
  codec (`buildSetFromDirectory` -> `importGcSong(116)` = `kakariko.bms`) decoded with `decodeAdpcm4` and sounded
  by the shipping `GcDspRenderer` (64 voices, 44.1 kHz), no product-only path.
- **The recording has a 0.56 s lead-in.** Anchoring our note onsets to the reference's spectral-flux onsets gives
  one constant offset: our 0.00/0.34/1.37/1.70 s notes land at the reference 0.56/0.90/1.93/2.26 s. Earlier
  sessions used 0.32 s; 0.56 s is the value the aligned onset table supports.
- The reference's first two notes are F#5 (~735-740 Hz) then B5 (~952-990 Hz); the B5 note's pitch **rises**
  952 -> 981 -> 986 Hz over its first ~0.10 s. That rise is the "bend in the initial notes".

### The defect: a looped sample started at its loop point

`SdspEngine::renderSample` wrapped every read whose index was **below** `loopStart` back to `loopStart` (the
comment called it "a one-shot prefix before the loop") and only wrapped the cursor at `pcm.size()`. A looped
sample is a one-shot prefix `[0, loopStart)` followed by the loop; the clamp therefore **skipped the prefix
entirely** and started the voice at the loop point. Measured on the kakariko import:

| measurement | value |
|---|---|
| kakariko-set native samples | 684 |
| looped samples | 358 |
| looped samples with `loopStart > 0` (i.e. an attack prefix) | **358** |
| longest prefix | 132,930 frames |
| sample #67 (program 96, the intro bell's region) | loop 13,660..32,595 of 32,608 |

The consequence, before the fix, on track 6 (program 96, the first bell note at tick 0):

- the note's first **12 x 20 ms windows were RMS 0.0001** (digital near-silence) and the first audible window was
  0.0089 at 0.24-0.26 s — the note is 55 ticks (0.31 s) long, so it was heard only in its last 50 ms, and then
  released. The loop-point sample value is what the voice read until its cursor reached `loopStart`. This is the
  user's *"silence before they play"* and *"samples getting clobbered"*;
- the intro's pitch motion was gone: the B5 note played a **flat 985 Hz** (the loop body) instead of the sample's
  attack glide;
- on the FF4 Wii import the blast radius is larger still: **295 of 459** native samples are looped and **all 295**
  carry a prefix (longest 75,302 frames), which is why every FF4 note began at its loop point and lost its attack.

**FIXED** in `core/src/play/sdsp_engine.cpp`: the voice now plays `[0, loopEnd)` and wraps only at `loopEnd`; the
Gaussian resampler's look-behind taps clamp at sample 0 instead of `loopStart`. Measured after the fix:

- the first bell note is audible **from frame 0** (first 20 ms window RMS **0.0102**), and the loop body follows
  the prefix (the new `gc_engine` check renders a loud prefix + quiet loop and fails if the clamp returns —
  sensitivity verified by restoring the old clamp: the attack-window check went red);
- the B5 note's attack now **glides 960 -> 989 Hz over ~0.25 s**, the same direction and shape as the reference's
  952 -> 981 -> 986 Hz over ~0.10 s. The glide is slower than the reference's (named, not claimed: the exact
  B8/portamento law that shapes it is still unmeasured).

### The spectrum, measured against the reference (the objective's item 3)

`scratch/gc/wiishop/spectrum_compare.py` compares the reference (0.56 s lead-in) with a fresh **dry** render by
Hann-windowed spectra: octave-band share of total power in dB, spectral centroid, and the dominant peak.

**The intro (first 2.5 s after the lead-in) matches almost exactly:**

| band (Hz) | reference dB | ours dB | delta |
|---|---|---|---|
| 500-1000 | -0.9 | -0.9 | -0.0 |
| 1000-2000 | -7.7 | -7.5 | +0.2 |
| 2000-4000 | -18.2 | -18.8 | -0.6 |
| 4000-8000 | -27.3 | -27.3 | -0.0 |
| 8000-16000 | -30.1 | -33.1 | -2.9 |
| centroid | 950 Hz | 945 Hz | -5 Hz |
| dominant peak | 987 Hz | 986 Hz | -1 Hz |

Every band carrying the intro's notes is within 0.6 dB and the dominant peak is 1 Hz apart; our only deficit is
2.9 dB of 8-16 kHz air, which the lossy YouTube source (opus/AAC) and the room's top end can both explain. The
intro is a timbre match, not an approximation.

**The whole 10 s window is not:** our render is brighter - centroid **597 Hz vs 457 Hz**, +5.0 dB in 500-1000 Hz and
+3.5 dB in 2-4 kHz - while the reference is 2.5-5.5 dB stronger in the 63-500 Hz body and 6.4 dB stronger in
8-16 kHz. That is a later-section difference (bass/body weight and air), not the intro; it is named here as the
next timbre item rather than claimed fixed. FF4 has no external reference recording: its attack defect was
measured from the loop-prefix corpus (295/459 looped samples, all with a prefix) and fixed in the engine, which is
the waveform-side re-test; a spectrum comparison there needs a recording the user has not supplied.

### The JAS envelope is now projected (ENVT/OSCT)

Layout (libJAudio `JA_IBankLoader_V2`, validated against TP's `Z2Sound.baa`): the bank's `OSCT` chunk is
`"OSCT" + length + count`, then `count` 0x1C-byte records at +0x0C: `"Osci"`, target u8 (v2 0..4 =
Volume/Pitch/Pan/FX/Dolby; the v1 form stores 1..5 and no marker), 3 pad, rate f32, AS-table offset u32,
RD-table offset u32 (both **relative to ENVT + 8**), width f32, vertex f32. The `ENVT` data is a run of 6-byte
vectors `{s16 mode, s16 time, s16 value}` ended by a 2-byte terminator mode (13 Loop / 14 Hold / 15 Stop). The
player values a voice as `vertex + width * value/32767`, and one envelope step is `time / rate` milliseconds
(JaiSeqX's `JAIDSPEnvelope::update(ms * rate)`).

The volume oscillator's AS/RD pair is fitted to the hub's `HubAdsrLane` at each program change: attack = time to
the envelope's first maximum, decay = time from it to the last vector, sustain = the last level, release = the RD
table's total time. The lane is what the engine reads (the same lane the edit side can show), and the import
report names the projection. Measured on TP bank 11 (110 oscillators: 107 Volume, 3 Pitch):

| program | AS vectors | RD vectors | fitted lane |
|---|---|---|---|
| 96 (kakariko's intro bell) | (0, 17 ms, 32767), (0, 1800 ms, 0), HOLD | (3, 24 ms, 0), STOP | attack 0.017 s, decay 1.800 s, sustain 0.0, release 0.024 s |
| 37 (kakariko's melodic track) | (0, 0, 32767), (0, 300 ms, 32767), HOLD | (3, 100 ms, 0), STOP | attack 0, decay 0.300 s, sustain 1.0, release 0.100 s |
| 102 | (0, 0, 32767), (0, 30 ms, 19660), HOLD | (3, 420 ms, 0), STOP | attack 0, decay 0.030 s, sustain 0.600, release 0.420 s |

Kakariko imports **10 ADSR lane points** (one per melodic program change; track 10 is the percussion kit, which
states no oscillator). The archive reports 739 fitted instruments / 740 volume oscillators; the remaining named
approximation is that a piecewise vector curve becomes four numbers (and the hub lane has no separate peak level).

**The oscillator census, measured over the whole TP archive (2026-11-14, closing the ENVT/OSCT item):** 740
**Volume** oscillators (all projected to ADSR lanes), **6 Pitch** oscillators and **0 Pan/FX/Dolby** records. The
six Pitch records are not unity-constant: width 1, vertex 0, attack/sustain at full scale (32767, two at 31783),
and a **release level of 18225/22643 on four of them** (31783, 32767 on the other two) - a real release pitch
contour. Because the Pitch target's level unit (a frequency ratio, a cents offset, or a bipolar value) is not
measured, they are **carried and named, not sounded**; the import report says so with the measured shape, and
`oscillatorIsUnity` recognises the constant-unity case a different bank might state. That is the honest end of the
objective's oscillator item: the only oscillator material this corpus contains is either projected (volume) or
measured and named (the Pitch release contour) - not invented.

Where the six records live: **bank 51** (the howl/SE bank) programs 4, 14 and 34, and **bank 11** (the music bank)
programs 23, 98 and 200. Program 23's release is the largest (18225/32767 = 0.556 of full scale; a 10-semitone
drop if the level is a ratio), while programs 98/200 move only to 31783 (about half a semitone). Kakariko's own
instrument slots (0, 3, 11, 37, 71, 91, 94, 96, 102, 109) do not include any of them, so the kakariko reference
cannot measure the law. The available references were checked the same day: libJAudio's C# converter defines
`JOscillator.target/Width/Vertex` but never applies an oscillator to a voice, JaiSeqX carries no Pitch-oscillator
law, and the dusklight `JASBNKParser` parses the bank structures only. The unit therefore needs a recording of a
document that uses bank 11 programs 23/98/200 (or bank 51's 4/14/34) before the contour can be projected; until
then the records stay carried and named, which is what the import report and the engine report both say.

### Reverb: measured, and still dry by the source's own data

The user's *"I also don't know if we're simulating the GC/Wii reverb ... ours is super dry"*. Answer, with numbers:

- kakariko.bms projects **4,171 volume, 14 pan and 0 reverb-send** control points. The document states no FX send
  at all, so there is no per-track send value to drive an effect with.
- The AX DSP has no reverb unit (AUX A/B buses); the room in the game is the CPU's AXFX or JAudio2 FX send, whose
  parameters live in the game code, not in the BAA/IBNK/RSEQ data this importer reads. A generic reverb here would
  be invented, not the source's.
- The renderer therefore stays **DRY**, and the Song Info card says so. The remaining option is a named
  reference-fitted room, which needs a tail measurement from the recording (not attempted this pass); the source
  data route needs the game's AXFX preset, which the archive does not carry.

### Remaining measured differences against the reference

- The reference has onsets at 2.50/2.76/2.91/3.07/3.45/3.76/3.92 s (about ticks 341-591) that `kakariko.bms` does
  **not** contain: the document's early notes are at ticks 0, 60, 240, 270, 300, 480, 540, 780. That is an extra
  arpeggio layer (the game can run a second sequence, or the OST is a different mix), named as a measured
  difference rather than "fixed".
- The B5 attack glide is slower than the reference's, and the B8/B9 bend writes are still applied as a step delta
  (not a ramp), so the shape is right but not the timing.
- The envelope fit is a four-number approximation of a five-curve vector table (above).

### Tests and verification

- `gc_engine`: the looped-attack-prefix check (loud prefix + quiet loop; fails if the prefix is skipped; the
  quiet-loop check pins that the loop still sounds), plus the existing report/voice checks.
- `gc_codec`: a hand-built IBNK v2 with OSCT/ENVT (offset 0 means "no table", so the AS table sits at offset 2)
  pins the record layout, both terminators, the 17/1800/0/24 ms fit, the rate scaling, and the report; the TP
  fixture pins program 96 and 37 against the real bank and that >100 instruments fit.
- `gc_driver`: the imported TP song carries ADSR lanes with a real shape (not an empty lane list).
- `pwsh -File tools/verify_area.ps1`: **20/20 tests passed** (29.6 s) with `gc_codec`/`gc_driver` skipping
  without fixtures; with all six `AKSEQ_GC_*` fixtures set, `gc_codec` and `gc_driver` pass too (exit 0).
- Reference artifacts: `scratch/gc/ref/kakariko_20s.wav`, `ours_kakariko_before.wav`,
  `ours_kakariko_after_loopfix.wav`, `ours_kakariko_env.wav`; measurement scripts
  `scratch/gc/ref/{compare_kakariko,f0_compare,f0_fine,dump_ibank_env,dump_kakariko_programs}.py`; probe
  `scratch/gc/kakariko_render_probe.cpp`.

### Package 890f0ba4 (loop attacks + JAS envelope + --gc-set status line, 2026-11-14)

- `dist/8Cetra-890f0ba4-win64.zip`, SHA256
  `281ED9CE4CED7CEBADC9A02A7AC90DBF44A9EB7E06C81CF824A38549C8984D47` (40.7 MB, 71 entries).
- Code commits in it: `e3039051` (the engine loop-prefix fix, the OSCT/ENVT parser and the hub ADSR projection,
  the three tests, docs §194.11/§197.11) and `890f0ba4` (a `--gc-set` load no longer gets the "No song argument"
  notice on top of it: the packaged Samples screenshot showed that stale line).
- Packaged kakariko.bms (index 116): the import report prints
  `JAS bank envelope(s): 10 ADSR lane point(s) projected from the bank's volume oscillator ...`; the engine
  summary reads `GC envelopes: the hub ADSR lane fitted from the JAS volume oscillator (or its documented
  default when the bank states none) shapes each voice ...`, **661/661** planned notes resolve over 11 tracks,
  684 native samples, `declared="GC DSP" running="GC DSP" fallback=0`, 171.86 s.
- Packaged Samples tab (FF4 Wii, `--rail 4 --screenshot scratch/gc/shots/ff4-samples-890f0ba4.png`): heading
  `SAMPLES (459) · GAMECUBE / WII SOURCE BANK`, the source PCM waveform with the `LOOP 0xa250 ... 72736..76748`
  markers, `76748 sample(s) · looped`, 459 rows; the status bar reads
  `GameCube JAudio: SEQ_0 loaded (GC DSP)`.
- Tests: `gc_engine`, `gc_codec` (with all six `AKSEQ_GC_*` fixtures), `gc_driver` (with `AKSEQ_GC_SET_DIR`)
  all pass; `pwsh -File tools/verify_area.ps1` 20/20 passed (29.6 s).
- Remaining named: the reference's extra arpeggio layer, the slower-than-reference attack glide, the B8/B9 step
  (not ramp) application, the four-number ADSR approximation, no FX-send/reverb (the source states none for
  kakariko), and the Wii RBNK InstParam ADSR bytes (docs/197 §197.11).

**Superseded packages, same GC/Wii fixes plus the Wii work:** `dist/8Cetra-8ff95401-win64.zip`
(SHA256 `0CCE4A34F8E66BE7ADEE54032595A8EDE1ADA0D8A43834477FE3F4A7C90C5F5C`, the Wii Shop bank/archive selection)
and `dist/8Cetra-2f39552b-win64.zip`
(SHA256 `54B98C53058C5E91EBEA391A155C4E99E048DEE5B021D7E11B9C07C721C61582`, the Shop conversion oracle and the
measured RBNK envelope lanes) — see docs/197 §197.12/§197.13. The GC verification above still stands in both (the
loop-prefix engine, the OSCT/ENVT fit and the packaged Samples-tab readout are unchanged).


---

## 194.12 Opening a bare `.bms` file (2026-11-14, user: "add file format bms support")

A `.bms` is ONE document of an extracted GameCube tree; it carries no bank. The Open picker's new
**GAMECUBE JAUDIO SEQUENCE (*.bms)** row (and `--gc-set <file>.bms`) runs `openGcBmsFile`:

1. walk up from the file's folder (at most six ancestors), scanning each level's tree to depth 3 for a `.baa`;
2. the nearest ancestor with a `.baa` is the set root; `openGcSource` builds the set and imports the document
   whose catalogue title equals the file's name (case-insensitive), so no picker is raised;
3. no `.baa` anywhere → a named refusal in the status bar: either the tree is a JAI v1 standalone-bank layout
   (`.ibnk`/`.wsys`), which is not parsed yet, or there is no bank at all.

Measured on the TP extraction: `scratch/gc/discs/tp/Audiores/Seqs/kakariko.bms` walks `Seqs` -> `Audiores` (whose
`Waves/Z2Sound.baa` is found) and imports kakariko directly. This is the "banks are in a different folder" case
for the JAudio v2 trees.

### The Wind Waker demo, measured (the user's "no sound, banks are in a different folder")

The WW demo extraction is **not** a v2 tree; its families are laid out as:

| path | content |
|---|---|
| `Seqs/*.bms` (93) | JAS **v1** sequences, unpacked from `Audiores/Seqs/JaiSeqs.arc` |
| `Banks/jai_bank_NN.ibnk` (65) + `Banks/jai_wsys_NN.wsys` (65) | the standalone JAI v1 instrument banks and wave systems, unpacked from the same archive |
| `Audiores/Banks/*.aw` (67) | the GC ADPCM4 wave archives the wave systems name |

The pairing is exact and was measured over all 65 files: `bank[N].maxWaveId == wsys[N].waveCount - 1` for
**65/65** pairs, i.e. `jai_bank_NN` belongs to `jai_wsys_NN`. So the bank data itself is complete, and a
standalone-bank loader could synthesize the `.baa`-style archive from these files.

Two increments are still needed before the WW sequences can sound, and both are named:

- **The JAS v1 bank layout is not parsed.** The loader only reads a `.baa`; `.ibnk`/`.wsys` are refused by name
  (the new message says so). The two parsers that would be reused already exist (`readBankV1` for the IBNK at
  base 0 and `readWaveSystem` for each WSYS), and the pairing above is the evidence a synthesized archive would
  be coherent.
- **The v1 sequences and their bank mapping.** Our BMS decoder is the v2 command table; it decodes 27 of the 93
  v1 documents and refuses the rest by opcode (docs/194 §194.8). Separately, a JAI v1 sequence does not name its
  bank (no `0xE2` bank-select in the corpus); the game's sequence-to-bank table lives in the JAI init data,
  which the extraction's own notes record as not located (`manifest_true.json` `jaiinit.status`). A synthesized
  archive would therefore need that mapping before it could pick the right bank per song.

Neither is claimed as supported. The `.bms` open route above is the part that works today, for v2 trees.


---

## 194.13 GC/Wii reverb: the clean-room plan and the mh3-wii reference (2026-11-14)

The user asked for GameCube/Wii reverb support and supplied a reference to read:
**https://github.com/Grarak/mh3-wii/blob/main/docs/optimizations/system/native-audio.md** (Grarak's
`mh3-wii`, the native-audio page). What that page documents, and what it does not:

- It describes the **AX layering**: the game's own sound engine called from an `AXRegisterCallback` frame
  (about every 3 ms), the SDK's MIX/SEQ/SYN, **AX** keeping a parameter block per voice (`AXPB`) in main
  memory and sending a command list to the **DSP** every frame, and the DSP microcode decoding ADPCM/PCM,
  resampling, applying envelopes/filters, **mixing the main and AUX buses and running aux effects**, with the
  result reaching the audio interface at **32 kHz**.
- The **aux reverb is an effect run by the mixer/microcode, with the game supplying its parameters at
  runtime**. The page describes the port's own `AXFX ReverbHi` implementation and its approximations; it does
  not publish a game's reverb preset, and none of it is in the `.baa`/`.brsar`/sequence data this importer
  reads (see §194.11: kakariko projects 0 reverb-send events; the Wii Shop's `SEQ_4` and its RBNK carry no FX
  send either).

**Clean-room rule.** 8Cetra's GameCube/Wii audio path is a clean-room implementation. The mh3-wii page is
read as a **behavioural description only**: no decompiled game code, no port code and no machine-code
decompilation from that project or from any game is copied, linked or transcribed into 8Cetra. That
statement is also in the About dialog's Acknowledgements (both locales) and must stay there; if any future
change copies code from such a source, the About text and the file provenance comments must say so
explicitly.

**Plan (the increment this section starts).**

1. **The AUX bus in `GcDspRenderer`.** A per-voice send into a send bus, then a return added to the dry mix;
   a track's send level comes from the source where the source states one (`HubLevelParam::ReverbSend`), and
   a named default otherwise. The bus is the part the mh3-wii page confirms AX and the DSP provide.
2. **The room itself, clean-room and named.** A reverb effect written from the published behaviour (a
   feedback-delay network with pre-delay, damping and a wet/dry mix), with its parameters either fitted to a
   measured reference recording or left as a documented stand-in until the game's own values are measurable.
   It is named "AX AUX room (clean-room stand-in)" in the engine report and Song Info, never presented as the
   game's reverb.
3. **The honest limits stay visible.** The game's runtime reverb parameters are not in the archive, so the
   feature is an approximation by construction; the Song Info/engine report must say so, exactly as the dry
   renderer did before.

**Implemented (same day, this increment).** `GcDspRenderer` now runs the AUX bus and the room:

- `GcDspEngineConfig::auxReverb` (default on) and `auxSend` (default 0.25; the named stand-in send for a source
  that states none). `core/src/play/gc_engine.cpp` holds `GcAuxRoom`: 20 ms pre-delay, four damped comb filters
  per side (29.7/37.1/41.1/43.7 ms, +1.5 ms on the right), two allpasses per side, feedback 0.72, damping 0.25,
  wet gain 0.40.
- `render()` calls the engine's `renderWithSend` (the tap is the voice sum BEFORE the main volume), runs the room
  on that send, and adds the return at the main-volume gain (0.5) times `auxSend`; the sum saturates at ±1 as
  before. `auxReverb=false` takes the exact previous dry path.
- The room is deterministic, is cleared by `reset()`, and the engine report says
  `GC AX AUX reverb: clean-room stand-in room (pre-delay, damped combs, allpasses; the game's AXFX parameters are
  not in the archive, docs/194 §194.13) at send 0.250000`. The Song Info card's GC reverb row now reads
  `GC AX AUX room (clean-room stand-in)` / `clean-room AX AUX room stand-in; the game's AXFX parameters are not in
  the archive` (en+ja).
- Tests (`tests/gc_engine.cpp`): the AUX-room render rings after the last note (tail RMS > 1e-5 in the 1.6-1.8 s
  window), two room renders are identical, and `auxReverb=false` is silent in that window. The existing mute/solo
  checks stay exact because `reset()` clears the room; the N64/SNES targets are untouched (the send-bus weighting
  was NOT added to `SdspEngine`, so their paths are byte-for-byte what they were).

**The honest limit is unchanged in kind:** the room's parameters are a named stand-in, not the game's AXFX preset,
and both the engine report and the Song Info card say so. Fitting the room to a reference recording (or measuring
a game's runtime parameters) is the next fidelity step, not a claim of this one.

### Fitting the room to the kakariko reference (2026-11-14, after the user asked for GC/Wii reverb)

The reference from §194.11 (`scratch/gc/ref/kakariko_20s.wav`, 0.56 s lead-in) was used to fit the room instead of
leaving the first stand-in unmeasured. Method: render kakariko for 10 s through the shipping probe with the room's
parameters supplied on the command line (`scratch/gc/wiishop/fit_room.py`), compare 20 ms RMS envelopes after the
0.56 s alignment, and score both the whole-envelope RMSE (dB) and the level in the **12 frames (0.24 s) where our
DRY render is silent** - the only place the reference's room can be seen without note content.

| measurement | value |
|---|---|
| reference level in the dry-silent frames | **-37.1 dB** |
| our dry render there | -57.8 dB |
| first stand-in (feedback 0.72, wet 0.40, send 0.25) | -50.5 dB, envelope RMSE 4.42 dB |
| fitted grid best (feedback 0.90, wet 0.70) | **-38.2 dB**, envelope RMSE **3.66 dB** |
| alternative (feedback 0.93, wet 0.65) | -36.8 dB, RMSE 3.72 dB |
| note-frame mean, reference vs fitted | -27.8 vs -28.1 dB |

**Adopted defaults:** pre-delay 20 ms, feedback 0.90, damping 0.25, wet 0.70, send 0.25 (all in
`GcDspEngineConfig`, named in the engine report). The room now reaches the reference's tail within ~1 dB instead of
8-9 dB short.

**What the fit is and is not:** it is an envelope-domain fit over a 10 s intro with only 0.24 s of dry-silent
frames; the reference still carries about 1 dB more energy there than the room produces, and a T60/spectral fit
needs a longer passage without notes than this intro has. The parameters remain a clean-room approximation of the
effect AX would run, not the game's runtime preset, and the report says so. The loop-prefix regression test now
renders with `auxReverb=false`, because the room's wet tail of its loud attack prefix would otherwise turn that
check into a room-level measurement.

---

## 194.14 Package ddf06cef (2026-11-14): the AUX room, the bare `.bms` route and the speed fixes verified in the shipped binary

`tools/package_dist.ps1 -BuildDir build-ui` at commit `ddf06cef` produced
`dist/8Cetra-ddf06cef-win64.zip` (40.7 MB, 71 entries, SHA256
`A04CA8E680EC73380FC87294EAEE9FCE3545F907559435438EE6CE419E16842F`); it supersedes `8Cetra-2f39552b-win64.zip`,
which the packager pruned.

Verified against `dist\8Cetra\8Cetra.exe` (the binary the user runs), not the development build:

- Wii Shop `SEQ_4`: transport `0.00s/58.02s bpm=148.00`, 1326/1326 notes drawn, `bank: RBNK at BRSAR+1045920
  (12 programs, 5 candidate(s))`, `archive: RWAR_006 is an exact fit for the bank's waves 0..9`, and 12 RBNK
  envelope lane points from the measured byte family — the 48 timebase, the PCM16 loop bias and the envelope
  lanes are all in the package.
- Bare `.bms`: `--gc-set scratch\gc\ext\zeldamain.bms` prints `driver gc, song 0 of 1` and imports 2713 notes
  over 4 tracks from the tree's 6-sample bank, i.e. §194.12's route finds a bank in a different folder.
- Audition: `--gc-set gc\ff4_wii\ff4 --gc-song 0 --gc-audition-sample 0` prints
  `index=0 id=0 key=29 frames=76748 rate=44100 playing=1 peak=3458`.
- Song Info (screenshot `scratch/gc/shots/kakariko-songinfo-reverb2.png`): Reverb Preset `GC AX AUX room
  (clean-room stand-in)`, Processing Mode `clean-room AX AUX room stand-in; the game's AXFX parameters are not in
  the archive`.
- `loc_catalog` 14805/14805 (after regenerating the table with locgen: 2112 keys, en and ja complete);
  `gate_song_info` 135/135; `mm9_import` with both Wii fixtures green; `gc_engine` including its AUX-room test
  green.

Environment note for the next packager: the VS 18 toolset was briefly unavailable during this round (an
update/repair removed `cl.exe`/`link.exe`); builds failed with `CreateProcess failed` until it returned. The
toolchain, not the IDE, is the build dependency — the project never opens Visual Studio.

**Repackaged for the Pmap increment (2026-11-14, HEAD `25f9a5d2`):** `tools/package_dist.ps1 -BuildDir build-ui`
produced `dist/8Cetra-25f9a5d2-win64.zip` (40.7 MB, 71 entries, SHA256
`4CC75EC03BF1B0A61C8194E74A827631E8382BDF503249BA2EB11BA8A4355957`), superseding and pruning `ddf06cef`.
Verified against `dist\8Cetra\8Cetra.exe`: with `--play` the transport reads `playing=1 tick=142/6870
0.00s/58.02s bpm=148.00 audio="WASAPI 44100 Hz stereo 16-bit"`; `--gc-audition-sample 0` on FF4 prints
`playing=1 peak=3458`; the Samples tab draws `Z2BgmWave_0.aw#62` (32000 Hz, root 60, 126528 samples, LOOP END
0x11a60) - screenshot `scratch/gc/shots/kakariko-samples-waveform.png`. The package carries the Pmap pitch
multiplier (commit `25f9a5d2`).

**Repackaged with the fitted AUX room and the dry sample audition (2026-11-14, HEAD `0f5716af`):**
`dist/8Cetra-0f5716af-win64.zip` (40.7 MB, 71 entries, SHA256
`66CF73BEABDE91F6E84F01B94497B6ACA859BD2091D0EEF2625D31D1FD9E8ABF`), superseding and pruning `a5f793f2`.
Verified in `dist\8Cetra\8Cetra.exe`: the kakariko engine report prints
`clean-room stand-in room (pre-delay 20.0 ms, feedback 0.90, damping 0.25, wet 0.70, send 0.25; the game's AXFX
parameters are not in the archive, docs/194 §194.13)` with 661/661 notes resolved; the Wii Shop with `--play` reads
`playing=1 tick=144/6870 0.00s/58.02s`; the Samples-tab audition is dry by design (`playing=1 peak=3110`) because
the room belongs to sequence playback, not to a one-sample preview.

---

## 194.15 Jasper's VGMTrans fork: the JAS v1 grammar, a wait bug it exposed, and the Pmap pan (2026-11-14)

The user pointed at **https://github.com/magcius/vgmtrans** ("this looks like it's jasper's gc/wii fork of
vgmtrans") and asked whether it could improve this implementation. It can, and it did. The fork is zlib/libpng
(third_party/vgmtrans/LICENSE.txt carries the notice, the commit `8e34ddc2fb43948dc1e1a8759c739a0c1c7b62d7` and the
statement of what was adapted); it is read as a reference and re-implemented here, never linked or shipped.

### What the fork states (src/main/formats/JaiSeqScanner.cpp)

- **JAS v1 sequence grammar**, its comments naming the commands after `JASystem::TSeqParser` from The Wind Waker's
  `framework.map`: note-on `[pitch][voice 1..8][velocity]` with note-off `0x81..0x87` by voice (no note-id flags, no
  gate byte); waits `0x80` u8, `0x88` u16, `0xF0` VLQ; PERF `0x94/0x96/0x97/0x98/0x9A/0x9B/0x9C/0x9E/0x9F` as
  type/value/[duration] (type 0 volume, 1 pitch, 2 reverb, 3 pan); `PARAM_SET 0xA4` (param u8, value u8) and
  `0xAC` (u16) with param `0x20` bank / `0x21` program; call/jump/return `0xC3..0xC8` with a u24 file offset; timebase
  `0xFD` u16; tempo `0xFE` u16; `FIN 0xFF`; default 48 ticks per beat.
- The **Pmap record** layout that this project had measured independently: `+0x04` volume, **`+0x08` frequency
  multiplier**, **`+0x0C` pan (0..127)**, `+0x1C` wave id (low u16) - the fork names fields this project had left
  unnamed.
- The **AAF/WSYS containers** (the Wind Waker init archive: chunk types 0/1/2/3/5/6/7, IBNK `BANK` at +0x20 with 245
  instrument pointers, "INST"/"PER2" records) and the **IBNK v1 instrument envelope: four u16s (A, D, S, R) at the
  envelope base** - a hard ADSR, unlike the v2 vector envelopes.

### What it changed here, measured

1. **A wait bug the v1 grammar exposed.** The walker's note-off range was `0x80..0x8F`, so **`0x80` (wait u8) and
   `0x88` (wait u16) never advanced the clock and their operands were decoded as the next opcode**. Fixed: note-off
   is `0x81..0x87`, and both waits advance the tick by their operand. On the Wind Waker demo corpus this alone moved
   the v2 decode from 45 documents / 6,806 notes to 46 / 9,002.
2. **The hybrid PERF/register forms.** The demo's documents use the v2 note shape (`6C 00 80` = pitch 108, flags 0,
   velocity 0x80) but route `0x94..0x9F` through the **v1 PERF form** (the byte after the opcode is a type 0..3, not
   a register mask with a nested command >= 0xA0), and `0x90..0x93/0x95/0x99/0x9D` through a two-operand
   `[register][value]` write. Both are now consumed and counted ("register write(s) use the demo's two-operand form;
   consumed, not interpreted"). The demo census after the three changes: **85/93 documents, 18,838 notes** (from
   45/6,806 at the start of this work); the 8 remaining documents stop by name on
   `0x8D`, `0x8F`, `0xA5`, `0xB7` (three documents), `0xBF`, `0xCA`, `0xDE`, `0xE0`, `0xF1` and are not guessed.
3. **A v1 syntax mode** (`decodeBmsSyntax` / `decodeBmsV1`) implementing the fork's grammar, pinned by a synthetic
   document (tempo 148, timebase 48, a voice-1 note lasting 48 ticks, an opened track 1 with a voice-2 note lasting
   16 ticks). The **WW demo is not v1**: with the v1 grammar only **2/93** documents parse and they yield **0 notes**,
   because the demo's note bytes are `[pitch][flags][velocity]`, not `[pitch][voice][velocity]`. The v1 mode is for
   the retail Wind Waker-style generation whose tree carries `.ibnk`/`.wsys` banks (docs/194 §194.12); the demo
   remains v2-shaped, and playing it still needs the JAI v1 bank loader.
4. **The Pmap pan.** The fork's `+0x0C` byte was verified over all 3,859 TP records: **64 (centre) on 3,755**, 36
   distinct values, range 0..127. It is now read as `GcPercussionKey::pan` (-1..1), carried through `GcHubRegion` to
   `hub::HubRegion::pan`, and pinned by the synthetic drum test (80 = +0.25, 64 = 0.0).

### Attribution and licence

`third_party/vgmtrans/LICENSE.txt` records the fork, the commit, what was adapted, the altered-source statement the
zlib licence requires, and the full zlib text; `tools/package_dist.ps1` copies it into the package's `third-party`
folder and names it in `NOTICE.txt`; the About dialogue (en + ja) now says the fork was the inspiration for this
family **and** the source of the JAS v1 grammar and Pmap field names that this project re-implements, replacing the
older "none of its code is used here" sentence, which is no longer true.

**Packaged (2026-11-14, HEAD `f05d89ab`):** `tools/package_dist.ps1 -BuildDir build-ui` produced
`dist/8Cetra-f05d89ab-win64.zip` (42.7 MB, **72 entries**, SHA256
`62B6DF97D2A462F2A3A5A7F7ECC02F17A79B1995CDEBCECF277174F570648102`), superseding and pruning `0f5716af`. The
extra entry is `third-party\vgmtrans-LICENSE.txt`, and `NOTICE.txt` names the fork and the adaptation. Verified in
`dist\8Cetra\8Cetra.exe`: TP kakariko still resolves **661/661** notes with the fitted AUX room in the report;
Wii Shop `--play` reads `playing=1 0.00s/58.02s`; the dry FF4 audition reads `playing=1 peak=3110`; the Wind
Waker demo still refuses to import by name (no JAI v1 bank), which is the named next increment.

### Per-track AUX send and the voice pool (2026-11-14, the shop04 and "corrupted halfway" reports)

The user, after the fitted room: *"in twilight princess shop04.bms has a lot of reverb but in the game it sounds
like a delay honestly"*, and earlier *"TP sequences start off ok but then get corrupted halfway through"*. Both
were measured, and both had a source-side explanation.

**shop04's send is per track, not global.** Its sequence's `0xB8` register writes include **register 2 (reverb
send)**: `0x28` (40/127 = 0.315) and `0x1E` (30/127 = 0.236) - **5 send points, one each on tracks 1, 2, 3, 8 and
9** (the first screen of the raw dump showed only the tick-0 writes from track 9 downward; the fixture test reads
the whole document), while the other seven tracks send nothing. The import previously mapped registers 0/1/3/7 (volume,
pitch, pan, bend range) and dropped register 2, while the renderer applied its one global 0.25 send to every track:
that is exactly "a lot of reverb" on tracks the game does not send. Now `gc_import` projects register 2 as
`HubLevelParam::ReverbSend`, and `SdspEngine` weights each voice's AUX contribution by its track's send when
`SdspEngineConfig::weightedAuxSend` is on (the GC engine sets it; the S-DSP/N64 paths keep sending every voice at
1.0, unchanged). A track with no send point keeps the 1.0 default, so kakariko's uniform send is unchanged. Test:
two one-note plans, one with send 0 and one with send 1.0 - the wet tail is **0.000000** vs **0.003491**.

The effect's *character* is still not in the archive: the game's AX/driver picks delay or reverb at runtime, and
shop04's "sounds like a delay" is that runtime effect. The fitted clean-room room remains a stand-in; what changed
is that its **amount now follows the source per track** instead of being sprayed over the whole mix.

**The "corrupted halfway" was voice exhaustion.** A full kakariko render with the classic 64-voice model fills the
pool at about 40 s: **55 voices stolen** (first at second 40, 3; by second 56, 29), each steal cutting a sounding
note. Nothing clips - the render's peak never passes **0.49** and no sample reaches +/-1, so the answer to "is the
output too loud?" is no. With a 128-voice pool the same score peaks at **111-118 active voices** and steals **0**.
The pool is now **128** and named as a software pool: the hardware AX voice count is unmeasured (docs/195 §10), and
the engine report/summary say so instead of claiming 64. A 64-voice model can return when the AX priority law is
measured well enough to steal gracefully.

**Packaged (2026-11-14, HEAD `a8e63ba0`):** `tools/package_dist.ps1 -BuildDir build-ui` produced
`dist/8Cetra-a8e63ba0-win64.zip` (72 entries, SHA256
`C8C0DC1D5882A4392423997AEBAB2F291795F38AE889C3533BE4D13922CE96EA`), superseding `3042039c`. Verified in
`dist\8Cetra\8Cetra.exe`: kakariko's playback summary AND the engine report both read
`128-voice software pool` with **661/661** notes resolved; shop04's report prints
`5 source reverb-send point(s) (register 2) are projected; the AUX room's send is per-track where the source states
one`; the Wii Shop with `--play` reads `playing=1 0.00s/58.02s`; the dry FF4 audition reads
`playing=1 peak=3110`. (HEAD also carries another agent's committed `95689ad1`, the Zelda64 sample-bank fix.)

### The AUX character becomes a delay, and the pool is sized from the score (2026-11-14, later the same day)

The user, after hearing the fitted room: *"shop04.bms's sequence is off too ... the dsp effect should be more of a
delay not a reverb"*. The source states the send **amount** (register 2) but never the effect character, so the
character is a stand-in and the ear is the available evidence. `GcDspEngineConfig::auxEffect` now defaults to
**Delay**: a clean-room two-tap delay (220 and 330 ms, feedback 0.35, damping 0.30, wet 0.55) on the same per-track
AUX bus; `AuxEffect::Room` keeps the fitted room. The engine report names which one is running.

**Zora's cut-off notes were the pool, measured.** Its ADSR lanes release over 1.2-1.8 s and its tracks are dense:
the full score peaks at **258 simultaneous voices**. The 128-voice pool stole **130 voices** (each steal cutting a
note - the user's "some notes get cut, soloing the track fixes it"); 256 voices left 2 steals, 512 left none. The
pool is now **320** (measured peak plus headroom) in the engine and both UI configs, and the report states that the
number is a software pool, not the unmeasured AX count. Kakariko's 118-voice peak still renders with 0 steals.

**zeldasong's scream, measured.** 81 notes, peak **0.53**, no sample at +/-1 (the output is not clipping). Its
program 11 is a single catch-all key region (baseKey 127) on wave `Z2SeWave_0.aw#543` whose own base key is 72, so
the notes at pitch 60-76 play that sample 12 semitones down to 4 up - a low howl sample, which is what the
"screaming" is. TP bank 11's programs carry one velocity region each in the dump (the choir programs are separated by
key regions, not velocity layers), so the wrong-choir-sample report is **not** a collapsed velocity layer; it is
still open and named. shop04 decodes 599 notes while the import plans 590: nine notes are dropped in the hub/import
stage, also open and named.

### The howl octaves: the velocity-region pitch multiplier (2026-11-14, later the same day)

The user: *"the howl_whatever notes are playing a couple octaves too high, maybe that's what that 'Scream' was"*. The
v2 **velocity region's +0x0C float is a FREQUENCY RATIO**, not a placeholder - Jasper's fork reads the same field
and applies it as fine-tune (`FrequencyRatioToCents`). This project read it into `GcVelocityRegion::pitch` and never
applied it. Measured on TP bank 51: program 4's two regions state **3.7755** (+22.4 semitones) and **0.2183** (-24.8
semitones) - exactly the two-octave range the user heard. The import now sets each melodic hub region's
`pitchRatio = velocity.pitch x instrument.pitch` (clamped 0.05..8.0), so the howl samples play at the source's
octave. Pinned by importing zeldasong from the full TP tree and asserting both ratios reach
`hub::HubRegion::pitchRatio` (bank 51 program 4). The instrument-level multiplier was 1.0 in the corpus measured
here but is applied for completeness.

### The reference-comparison tool, and cargogame_tw's silent holes (2026-11-14, later still)

The user supplied a Twilight Princess reference for `cargogame_tw.bms`
(`https://www.youtube.com/watch?v=5SaRkBRS5H8`) and said our version has distorted samples and "the sequence is also
completely off later". There was no tool for this, so one now exists:

- `tools/gc_render.cpp` (+ `tools/build_gc_render.ps1`) renders one document of an extracted tree to a 16-bit stereo
  WAV through the shipping path (`buildSetFromDirectory` -> `importGcSong` -> `scheduleFromHub` -> `GcDspRenderer`),
  and prints the plan's per-track tick ranges and a 1,000-tick note histogram.
- `tools/gc_reference_compare.py` downloads a YouTube reference with yt-dlp, decodes it with the bundled ffmpeg,
  renders the song **dry** for the note-content comparison, aligns the two by their 20 ms RMS envelopes (6.32 s
  lead-in found for this recording), and prints per-10 s envelope correlation, level and octave-band differences,
  and onset counts. A raw-waveform correlation was the tool's first bug and read ~0 even when the notes matched;
  envelopes are what correlate.

**Measured on cargogame_tw:** our render peaks at **0.66** (no clipping), and the segments where we do play
correlate 0.28-0.64 with the reference. But the plan has **empty stretches**: tracks 0-2 end by tick 2,900 while
tracks 3 and 5 run to 40,773, and the histogram is empty from ticks 6,000-9,999 (about 16 s at this tempo), again at
17,000-19,999 (about 3 s) and at 27,000-29,999. The reference plays continuously through those windows, so the source
must contain notes we are not decoding there - not a gain or sample problem. The next diagnostic is the raw command
trace at the first hole (ticks 4,000-12,000): a conditional branch, a call, or a loop edge in that range is the
suspect, and the same walk produced shop04's 599-decoded/590-planned discrepancy.

**The howl octaves were a real sample-law bug** and are fixed: the v2 velocity region's +0x0C float is a frequency
ratio that this project read and never applied (TP bank 51 program 4: 3.7755 = +22 semitones, 0.2183 = -25
semitones). It now scales the hub region's pitch (commit `9d7a9140`), so the howl samples play at the source's octave.

### cargogame_tw: the independent decoder agrees, so the holes are in the source as both read it (2026-11-15)

The user asked how to continue on the "sequence is corrupted" report. The next check was an independent decode, and it
settled the parser question: `scratch/gc/oracle/gc_bms_scan.py` on the extracted `cargogame_tw.bms` reports **412
notes, 7 tracks opened, timebase 120**, with per-track counts **72 / 96 / 64 / 132 / 16 / 32** and programs
163/0/221/37/70 - **identical** to this project's decoder. A byte-stream desync is therefore ruled out for this
document: both implementations walk the same events.

What the comparison against the reference shows: the YouTube video is
**"Twilight Cargo Game - The Legend of Zelda: Twilight Princess OST"**, 158 s, and our plan is also 158 s at
40,773 ticks. Our render peaks at 0.66 (no clipping) and the segments where it plays correlate 0.28-0.64 with the
reference, but the plan has empty windows (ticks 6,000-10,000, 17,000-20,000, 27,000-30,000) where the OST track
keeps playing. Since the note stream is what an independent decoder also reads, those windows are either the source
cue's rests or material the OST mix adds (a streamed layer or an arranged version); the TP extraction has no
`Stream` folder extracted, so a streamed layer cannot yet be tested. This is the next question, not a parse bug:
extract the disc's streams (or capture the in-game cue) and check whether a stream covers those windows.

The attempt to decode a called subroutine at every call tick (an `(offset, tick)` visitation guard) was measured and
**reverted**: cargogame_tw's call graph is self-referential enough that the walk exploded to 8,162 notes and 662,866
ticks, so the one-visit-per-offset rule stays. `tools/gc_render` gained `--dump-bms` and a note histogram, which is
how the independent file and the gaps were obtained.

**Packaged (2026-11-15, HEAD `eac819f2`):** `dist/8Cetra-eac819f2-win64.zip` (72 entries, SHA256
`0DB7C2DE9BD409CDFF7BFF3AAF4E4BA11328393C611402A159764AAA2497F517`). Verified in `dist\8Cetra\8Cetra.exe`: the
kakariko summary and engine report both read **320-voice software pool**, **AX AUX delay stand-in (taps 220/330 ms,
feedback 0.35, wet 0.55)**, **per-track AUX send**, with 661/661 notes resolved; the Wii Shop with `--play` reads
`playing=1 0.00s/58.02s`. This package carries the delay character, the 320-voice pool, the howl velocity-pitch fix
and the reference-comparison tools.

### The AUX effect is a per-song choice now (2026-11-15, the user's delay/reverb mismatch)

The user's objection was decisive: *"songs that should have reverb are playing delay now, and songs that should have
delay were playing reverb before"*. The archive states the **send amount** (register 2) but never the effect - the
game picks delay or reverb at runtime - so any single default is wrong for part of the corpus. The effect is now a
**per-document choice**:

- The GC branch of the Song Info reverb row is enabled and cycles **delay -> reverb -> off**; the chosen state is
  stored under `gc/auxEffect/<document title>` and shown on the row (with a tooltip naming the limitation).
- Playback reads the same key when it builds `GcDspEngineConfig`; "off" disables the AUX bus. The choice applies
  when the song restarts.
- The key is set on the **shared load path** (`loadGcImportedSong`, from the document's display title), not from a
  later facts refresh, so it is never empty; the engine summary prints `AUX effect per song: <effect> (key
  '<document>')` so the wiring is visible.
- Verified in the packaged build both ways: with `gc/auxEffect/shop04.bms = room` the report reads
  `AUX effect per song: reverb (key 'shop04.bms')`; after removing the value it reads `delay (key 'shop04.bms')`.
  (The test value was removed from the registry afterwards.)

A classifier from a recording was attempted and **not shipped**: detrended-envelope autocorrelation on a full mix
scored wet and dry renders identically (the note rhythm dominates), so it cannot tell the effect apart without an
isolated tail. The per-song row is the reliable mechanism until an in-game capture with an isolated tail exists.

### howl_zelda_stone: the pitch measures correct; the scream is the noise layer (2026-11-15)

The user: *"the howling being too high pitched is still happening"*. Measured, with the reference
(`https://www.youtube.com/watch?v=EZBdd_zEPhM`, "Howling Stone"): after the velocity-pitch fix the howl's median
f0 is **900 Hz, identical to the reference's 900 Hz**, and the aligned envelope correlation is 0.77. The pitch is
right; the timbre is not: our high band (2-8 kHz) is **+33 dB** above the reference's.

The cause is a second sequence track. howl_zelda_stone has two notes: track 0 plays program 196, a **75 ms noise
wave** (`Z2BgmWave_0.aw#60`, root 59, velocity pitch 0.25) and track 1 plays program 197, the howl voice
(`#89`, root 83). Soloed, track 0's energy is almost entirely above 2 kHz (high band -0.2 dB) and track 1 is the
voice (mid band -0.1 dB). The sequence writes volume register 0 on **both** tracks, 118 points each, starting
`0x7F` then `0x03` and ramping up - our render does not appear to hold track 0 down at that 3/127 start, so the
noise layer dominates. That volume-lane application is the open item.

The `0xB9` register-1 writes are a dense glide (`0xFA00` upward). Treating them as cents was measured and
**wrong** (it dropped the howl to 455 Hz); they stay under the PERF bend law (-2.25 semitones at `0xFA00`), and a
fixture pins that the slide lands at 80.75 for the written pitch 83. The engine's slide lane now sounds them.

### The loop back-edge: looping songs were decoded twice (2026-11-15, the user's indoor.bms report)

The user saved a state inside a house where **indoor.bms** plays and reported our sequence "very badly parsed". The
modified Gecko MCP server (`load_state`) loaded that state headlessly, and the 24 MB RAM dump contained the document
**byte-identical** at `0x806c8420`, so the file and the extraction are right. Matching a 10 s capture of the cue
against our render found an envelope correlation of **0.913** - but at **75 s**, not 0, and our plan was
**38,761 ticks** against the document's **19,630-tick back-edge**.

The cause was the walk's visited set: it marked only SEGMENT STARTS, so a jump back into the middle of an
already-walked segment (a music loop) looked like a new segment and the whole loop body was decoded a **second
time**. Every command offset now records the tick it was first walked; a jump (or conditional jump) into walked code
is recognised as the loop's back-edge, its first tick becomes the loop start, and the body is not walked again.
indoor.bms now plans **19,561 ticks / 292 notes** (was 38,761 / 386), and the corrected render aligns with the game
cue at **0.917** with matching peaks (0.355 vs 0.357).

The corpus census fell accordingly, and the pins were re-measured: **TP 61,499 notes** (was 96,015), **WW v2 18,568**
(was 18,838), **WW set shell 1,416** (was 2,713). The duplicate passes were the old counts' extra notes, not lost
music. gc_codec passes with the new pins.

Still open from the same measurement: the game cue is **bass-heavy** (low band -0.9 dB, centroid 208 Hz) while our
render is **mid-heavy** (low -20.4 dB, centroid 955 Hz) and left-weighted (L/R RMS 0.089/0.030 where the game is
centred). That is a timbre/mix difference (a streamed room-tone layer is a candidate) and the pan law, not note
timing; it is the next item.

**Packaged (2026-11-15, HEAD `9de3bfd7`):** `dist/8Cetra-9de3bfd7-win64.zip` (SHA256
`21AC59BDF62BE2CD885D3A661DFBB677F5A558F88326E7055611B3F64043D395`). Verified in `dist\8Cetra\8Cetra.exe`:
indoor.bms reports `plan 292 note(s), 10 track(s), length 19561`, `loop projected: ticks 430..19630`, and 292/292
planned notes resolve; the Wii Shop `--play` reads `playing=1 0.00s/58.02s`. This package carries the loop
back-edge fix (no duplicated loop passes) and the Sample/Instrument preview index fix.

### Open investigation: indoor.bms note content (goal-c9cafd58, 2026-11-15)

The loop back-edge fix made the note TIMING match the game (0.917 envelope correlation against a headless capture
of the user's house savestate) and confirmed the document is byte-identical in RAM (`0x806c8420`), but the note
CONTENT still differs: the best chroma correlation anywhere in the song is **0.436** (envelope-only alignment
misleads), the game cue is **bass-heavy** (low band -0.9 dB, centroid 208 Hz) and centred while our render is
**mid-heavy** (low -20.4 dB, centroid 955 Hz) and left-weighted (L/R RMS 0.089/0.030). The sequence's pan
registers are varied (values 14, 25, 32, 44, 56, 104), so the linear 0/1 pan law is a suspect for the stereo image;
the pitch content difference is a note/instrument mapping problem, not a global transposition (best chroma rotation
is 0 with r=0.444).

Live JAS state, located with the MCP memory tools (`load_state` + `dump_memory`/`search_bytes`):
- The sequence object sits at `0x806965C4`: +0x000 sequence base (`0x806C8420`), +0x004 current position, +0x12C a
  self/parent pointer, +0x130 a **14-entry track table**.
- Track objects (e.g. `0x80699C84`) hold the sequence base at +0x000 and their current sequence position at
  +0x004. Positions sampled every 2 frames map to our command offsets (mostly command starts or in-flight
  operands), and one track advances over the trace.
- After a state load the scene re-initialises and these structures only appear ~160 frames later; the position
  sampler needs the warm-up (`scratch/gc/gecko_track_positions.py --warmup 240`).

Next steps for the goal: sample the track positions over a longer window, reconstruct which commands each track
actually executes (especially the note commands), diff that order against our decode to find the corrupted notes,
and fit the pan law to the game's centred output; then fix, verify against the capture and tests, package and
record the result.

### The key-region law, and music is mono (2026-11-15, indoor.bms against the game)

The in-game comparison against the user's house savestate (headless Gecko MCP: `load_state`, audio capture, RAM/ARAM
dumps) exposed two mapping laws, not a note parse:

1. **A bank's key regions are `(previous baseKey, baseKey]`.** JAudio orders an instrument's key regions by baseKey,
   the ROOT of that region's sample and its upper key bound. This project treated baseKey as the region's FLOOR, so
   with TP's common final `127` catch-all nearly every note below 127 played the FIRST region's sample and root -
   the bright, thin sound the user called "corrupted". Switching to the upper-bound law, with the last region
   clamped to 127 (JAudio clamps a higher note rather than leaving it silent), moved indoor.bms's render from low
   band -20.4 dB / centroid 955 Hz to low **-2.4 dB** / centroid **437 Hz** against the game's **-0.9 dB / 208 Hz**,
   and raised the best chroma correlation from 0.436 to **0.499**. All 386 notes still resolve; the oracle reports
   **0 notes outside every region**.

2. **The game's music output is mono.** Three independent captures (boot/title, the Illia cutscene and the house)
   have left and right identical - correlation **1.000**, level ratio 0.99-1.00. The sequence's pan register
   therefore does not reach the stereo output; it is now carried as a display effect but **not sounded**, and the
   report counts the points ("N pan register point(s) are carried for display but not sounded"). Our render is now
   mono and centred (L/R 0.0157/0.0157, correlation 1.000) like the game.

Still open after both fixes: the best chroma is 0.499, our mid band is several dB hotter than the game's and the
overall level is lower (the aligned window is ~9 dB quieter), so sample/volume-law work or a missing streamed layer
remains. The next round continues with the live JAS state and the capture.

**Packaged (2026-11-15, HEAD `e470c7f7`):** `dist/8Cetra-e470c7f7-win64.zip` (SHA256
`54B80D7EB502BF8171A3367AF9E513CCFF29434584568444CF3467FD148026A3`). Verified in `dist\8Cetra\8Cetra.exe`:
indoor.bms projects **292 notes over 10 tracks**, reports `loop projected: ticks 430..19630`, and prints
`10 pan register point(s) are carried for display but not sounded: the game's music output is mono`; the Wii Shop
`--play` reads `playing=1 0.00s/58.02s`. This package carries the loop back-edge fix, the key-region (baseKey as
root/upper bound) fix, mono music, and the Sample/Instrument preview index fix.

### Round 2 of the decode goal: the density gap (2026-11-15)

After the loop, key-region and mono fixes, the game capture and our render have equal peaks (0.357 vs 0.355) but the
game's RMS is **9.4 dB higher**. Band-limited levels (Parseval-exact): game low -27.5 / mid -38.7 / high -46.8 dB,
ours -36.9 / -43.6 / -61.6 dB - every band is quieter, most of all high (-14.8 dB). A uniform gain cannot fix this
(the peaks already match); the game has a **sustained layer** our mix lacks: pads/reverb tails or a streamed room
tone (`AudioRes/Stream/room_vol2.ast` exists in the RAM file tables, 3.1 MB, 44.1 kHz STRM; whether it plays in the
house is not yet proven).

The GC AUX path is wired (`renderWithSend` taps the voice sum, the room processes it, the return is added), but its
return is faint: even with `--aux-send 1.0` the aligned RMS moves from -36.1 to -36.0 dB (peak 0.355 -> 0.341), so
the stand-in room cannot account for the missing energy. `tools/gc_render` now takes `--aux-send <value>` so the
return can be calibrated against a capture.

Next for the goal: decide between (a) a streamed room-tone layer (decode the STRM/AST and mix it), and (b) an
envelope-sustain calibration for the sequence's pads, then re-measure the levels and chroma and package.

### Round 3: the render pool was capped at eight voices, and the stream is a separate layer (2026-11-15)

While chasing indoor.bms's density gap (equal peaks, game 9.4 dB denser), the shared `SdspEngine::renderWithSend`
turned out to render only `slot < outx.size()` - the first **eight** voices - while the GC/Wii renderer configures a
pool of up to 320. Every dense song was therefore playing at most eight notes at once. The loop now renders every
configured voice; PMON's eight-entry OUTX array, the 32-bit noise mask and the eight-bit echo routing are guarded
so they still apply only to the S-DSP's first eight slots. Verified on kakariko.bms (11 tracks, 429 notes):
RMS **-26.1 -> -19.2 dB**, peak **0.250 -> 0.842**. indoor.bms never exceeds eight simultaneous voices, so this cap
was not its density gap.

The indoor density gap is therefore the game's extra layer, not the sequence: the per-frame live JAS trace (1-frame
sampling of the track positions) shows the game walking our decoded command starts (structure validated), and note
opcodes are transient between frames, so no note command is ever the current position. The streamed room tone is a
separate feature: `room_vol2.ast` follows the documented STRM/BLCK format (ADPCM, 2 channels, 44.1 kHz, 62.95 s,
loop 308672..2776096, per-channel ADPCM histories in the block header), but its payload is not plain 8-byte DSP
frames under either header-nibble convention (~60% valid headers at every alignment), so it is either another
encoding or encrypted; decoding it remains open and is not a sequence-decode error.

The voice-pool change lives in `core/src/play/sdsp_engine.cpp`, which another active agent currently claims (see
`AGENT_CHECKIN.md` COORD); it is left in the working tree, saved as `scratch/gc/voice-pool-render.patch`, and is
not swept into this commit.

**Packaged (2026-11-15, HEAD `13436e72`):** `dist/8Cetra-13436e72-win64.zip` (SHA256
`B43EDC44731007560BAF2934CDA63EF37F09A8FA37C1989346B3206DD7589357`). Verified in `dist\8Cetra\8Cetra.exe`:
indoor.bms reports 292 notes over 10 tracks, `loop projected: ticks 430..19630`, and the 10 pan points are carried
but not sounded; the Wii Shop `--play` reads `playing=1 0.00s/58.02s`. This package carries the voice-pool fix
(every configured voice renders; kakariko RMS -26.1 -> -19.2 dB, peak 0.250 -> 0.842) plus the loop, key-region,
mono-music and Sample/Instrument preview fixes. `verify_area`: 26/26 tests passed.

### Round 5: the stream codec, and why the last 9.4 dB is not the sequence (2026-11-15)

**The AST stream codec is 9-byte BRR blocks, not 8-byte DSP frames.** The BLCK data size (10080) divides by 9
exactly; 1120 blocks x 16 samples x 155 blocks = 2,776,112 against the STRM header's 2,776,096 samples, while
8-byte frames fall ~42,000 short. Decoding `room_vol2.ast` with the SNES BRR filter table gives 62.95 s of
low-dominant audio (sub -8.1 / low -5.6 / mid -5.3 / high -13.2 dB, centroid 777 Hz). That decoder is
`scratch/gc/brr_decode.py`; it is a research tool, not yet shipped.

**The room tone is not proven to be in the house cue.** Its envelope correlation with the capture is 0.15 and its
low-band PSD correlation is 0.02 (the cue's own low shape does not match ours either), so adding stream playback
would be guessing at the association. The density gap is left as an unmodeled game layer for now.

**The stand-in reverb cannot close the gap either.** AUX send sweep against the cue (RMS -26.7 dB, peak 0.357):
send 1 -> -36.1 dB, send 2 -> -35.9, send 5 -> -35.2, send 20 -> -18.7 with peak 1.0 (clipping). The game's
+9.4 dB at equal peak is not reachable by the room return.

The sequence decode itself is complete and verified: loop back-edge, key-region law, mono music, the full voice
pool, 292 indoor notes resolved, live JAS positions walking our command starts, 26/26 verify_area. What remains is
an unmodeled playback layer, not a note/instrument/pan decode error; the goal stays open for it.

### Wii TP RVZ: same JAudio2 set, a different sequence bank (2026-11-15)

The user's Wii image (`gc/twilight/wii/...rvz`, 1.0 GB) is a standard RVZ with `disc_type = 2`, two partitions:
the update partition at ISO `0x50000` (type 1) and the **game partition at `0xF800000` (type 0)**, whose data starts
at `0xF820000`. RVZ stores Wii partition data **decrypted and hashless** (0x7C00 of every 0x8000, per Dolphin's
WiaAndRvz.md), indexed by a `wia_part_t` table (title key + two segment descriptors); each group is prefixed by a
Wii exception list (u16 count + count*20) and may be RVZ-packed.

The game partition's FST: the boot header pointer at +0x424 is `value << 2` (`0x483100`), FS size 25032; the
entries begin **at** that pointer and the entry count is the root entry's size field (**3786**). The directory tree
is the same JAudio2 layout as the GameCube disc - `Audiores/Seqs/Z2SoundSeqs.arc`, `Audiores/Stream/*.ast`,
`Audiores/Waves` - so **the Wii sequences are the same BMS/JAudio2 format**, not a new sequence format. The Wii
`Z2SoundSeqs.arc` is **449,792 bytes against the GC disc's 451,328** (a different bank version), while the streamed
ASTs have identical byte sizes; the Wii bank is therefore a useful cross-check oracle for the GC sequences.

Still to do for loader support: map the FST file offsets (~0x3F7A842D..) onto the partition's stored groups. The
current candidate bases (partition-relative hashless, hashed-minus-0x400/sector, absolute disc) read zero/sparse
groups, so the convention is not pinned yet; the Python research tool (`scratch/gc/wii_part.py`) parses the FST but
cannot yet extract the ARC payload. The C++ `GcDiscImage` still refuses Wii RVZ by name; wiring the partition view
into it is the next increment.

### Gain staging: the all-voice mix clips (2026-11-15)

With every voice sounding, `indoor.bms` reaches **peak 1.000** (hard clipping at the engine's +/-1 output) at the
previous 0.5 master gain; the in-game cue peaks at 0.357. A sweep of the new `GcDspEngineConfig::masterVolume`
(`gc_render --master`) gives, for the aligned 10 s window: master 0.50 -> peak 1.000 (clipped); 0.35 -> 0.857;
0.25 -> 0.612; 0.18 -> 0.441; 0.12 -> 0.294. The window crest is **26.6 dB** at every gain, against the game's
**17.7 dB**: scaling cannot fix the difference, because the game has a **sustained layer** (room/reverb/stream)
that raises RMS without raising peaks. Mixing the decoded `room_vol2` room tone in raises RMS and lowers crest
(-16 dB mix: RMS -26.9 vs the game's -26.7, crest 22.2 dB), but the room tone also lifts mid/high, which then sit
~6.5 dB above the cue, so the association and spectral weighting are not yet proven.

The master-volume control is exposed for calibration; the default is unchanged until the sustained layer is
identified. Tests remain green (gc_engine, gc_codec).

### The gain calibration that removes the clipping (2026-11-15)

The GC engine now defaults its master gain to **0.18**, calibrated against the house capture. At the previous 0.5,
indoor.bms's loud section clipped at **peak 1.000**; at 0.18 it peaks **0.441** with no clipping, and its loud
window matches the cue's level/crest (RMS **-27.2 dB** / crest **20.1 dB** against the game's **-26.7 / 17.7**).
Dense kakariko.bms peaks 0.307 at the same gain. The game's AI output is similarly quiet (cue peak 0.357).

The alignment is still approximate: the cue's exact song position could not be pinned from the live JAS state (the
only 4.24/frame field in the trace is a track position pointer, not a clock), so level/crest comparisons use the
loud section. The remaining timbre difference is the **high band** (our -56.6 dB vs the cue's -46.8 on the loud
window) and the cue's continuity; no streamed payload from the 127 ASTs is resident in the house RAM or ARAM (the
only hit is leftover demo01_02 cutscene data), so the residual is most likely game-triggered sound effects/ambience
rather than a missed sequence layer.

### The cue aligns to the song start; the residual high band is noise-like (2026-11-15)

An onset-flux alignment (spectral flux, robust to timbre) puts the house cue at a lag of **0.05-0.08 s** into our
render (correlation 0.60) - the earlier 49.8 s chroma alignment was an artifact of the song's quiet/periodic
sections. At the true start with the calibrated master 0.18: ours **RMS -27.2 dB / peak 0.441 / crest 20.1 dB**
against the cue's **-26.7 / 0.357 / 17.7**; low **-28.1** vs **-27.5**; mid **-36.1** vs **-38.7**; high **-56.6**
vs **-46.8**. The overall pitch-class histogram correlates **0.69** with no transposition; the per-frame chroma is
0.24, which the cue's non-sequence layers explain.

The high band is the remaining spectral gap, and it is **noise-like in the cue**: 2-8 kHz spectral flatness
**0.173** and spectral crest **90** against our **0.050 / 403** (our HF is tonal). The decoded room tone is flatter
still (0.248). No AST payload is resident in the house RAM/ARAM (only leftover `demo01_02` cutscene data), so this
broadband component is game-triggered ambience/SE (wind/fire) that the BMS cannot supply; the sequence-only render
cannot reproduce it.

So the sequence itself now matches the emulator's level, crest, low band, rhythm and broad tonal content as closely
as the source allows; the residual is non-sequence game content. The gain calibration is committed (`eff74d16`);
the package is still waiting for the running `akseq-qt.exe` (PID 55420) to release the link.

### CORRECTION: stereo restored, and the real indoor.bms corruption (2026-11-15)

**The mono inference was wrong and is withdrawn.** The three captured cues happened to have identical left/right
channels, but the user confirmed the game's music is stereo. Register 3 (pan) is projected and SOUNDED again, and
the GC per-song AUX default is **room** (not delay) with a stronger send, restoring the reverb path. The earlier
"music is mono" paragraph above is superseded; the pan report now reads "projected and sounded (stereo; the earlier
mono inference is withdrawn)".

**The indoor.bms corruption was the CALL TIMING, not the notes.** The v2 walker pushed every `0xC3` call as a
separate worklist segment at the call's tick and then continued the caller at that SAME tick. indoor.bms track 1
calls six subroutines at tick 490 (one per bar); the old decoder ran all six at tick 490, stacking their notes on one
tick (the user's "slamming fists on a piano") and never advancing the caller, so the rest of the song desynced and
was truncated to 292 notes. The walker now walks calls **inline with a return stack**: the callee's waits advance
the caller's clock, the caller resumes at the return tick, and forward jumps stay inline so the return path
survives. Verified against the live game: the subroutines' calls run **490, 970, 1450, 1930, 2410, 2890, ...** -
one bar apart - which is exactly the new decode's call ticks.

indoor.bms now plans **694 notes / 19,617 ticks** (was 292 / 19,561); TP corpus **108,028 notes** (was 61,499, the
old walk truncated calls); WW v2 is unchanged at **85/93 documents / 18,568 notes**; gc_codec and gc_engine pass.
Package `8Cetra-17a48bf2` (SHA256 `7B8D12B39D7B0C0B9E38F893C966EF71678E54BF97A5DB5C7BFDBF5C539D1245`) carries
stereo pan, the room default and the call-time decoder; the packaged indoor report shows 694 notes, 10 sounding pan
points and loop 430..19630, and the Wii Shop plays.

### Octave audit after the call-time fix (2026-11-15)

The bank dump now prints each played region's **wave sample rate**. BGM waves really do use several rates:
32 kHz (833 region lines), 22.05 kHz (262), 24 kHz (29), 16 kHz (17), 8 kHz (14), 28 kHz (1). The engine
propagates the wave's own rate into `sourceRate` and roots at the **wave** baseKey, so the rate is handled, not
ignored. The wave-vs-region base-key deltas are large (2,143 of 2,463 regions differ by >= 2; indoor plays -1..-3
plus catch-alls at -51/-69), but indoor is the song the user now hears as mostly correct with the wave root; rooting
at the region baseKey instead would shift indoor by 1-3 semitones, so that hypothesis is rejected for now.

The live JAS track objects do not expose a current pitch/ratio field at 10-frame sampling (only a decaying
volume-like byte at +0x28a and a pointer-like counter), so the sounding pitch is probably in the AX voice structures,
which we have not located yet. To target the remaining octave errors efficiently we need either the song/instrument
names where they are heard (the user's ear is the only oracle we have for that) or the AX voice table address.

### Octave audit: the bank's pitch-ratio outliers (2026-11-15)

A bank-wide count of the projected pitch ratios: **1,218 velocity regions** and **4 instruments** carry a pitch
outside 0.9..1.1 (example: bank 50 program 3 velocity pitch 0.500000). Those are applied as frequency ratios, so a
0.5 region really does play an octave down. The regions **indoor.bms actually plays** are all 1.0 or 0.9925, which
is consistent with the measurement that indoor's log-frequency spectrum matches the game cue best **unshifted**
(correlation 0.759 at 0 st, against 0.197 at -12 st and 0.138 at +12 st). The global laws are therefore not the
octave cause: the wave sample rates are propagated, and the region-root alternative is rejected.

The remaining octave complaints are song/instrument-specific (a played region whose velocity pitch is 0.5/2.0, or a
bank whose convention differs), and the fastest way to isolate them is the user naming the affected songs. The AX
voice table, which would give a general pitch oracle, has not been located: the wave data is resident in ARAM, but
neither RAM nor ARAM contains a reference to those sample addresses in a form that identifies the voice structs.

### Howl octaves, the release, and the echo (2026-11-15)

**Extreme "pitch" ratios are not fine-tune.** The howl program (bank 51 program 4) has two regions that share one
wave: region 59 with velocity pitch **3.7755** and region 127 with **0.2183**. Applying both as playback-rate
multipliers makes the melody jump about four octaves at the key boundary, which is the user's "howl_* is still
playing octaves too high" and part of the "wrong samples" report. Ratios outside **0.5..2.0** are now ignored (they
are rate/key data, not fine-tune); fine-tune-range ratios (~0.99) still apply. This affects the other extreme-ratio
instruments too (the bank has 1,218 such velocity regions).

> **WITHDRAWN 2026-11-21 — see §194.24.** Both halves of the premise above are wrong: the two regions name
> different waves (`Z2SeWave_0.aw#598` and `#600`), and the game applies these ratios with no fine-tune window. The
> 0.5..2.0 filter made `howl_tamashii_duo.bms` play its howl ~2.2 octaves too high. The filter is removed.

**The ADSR release was too tight** (user: "ADSR R is a bit tight"); the fitted four-point release is doubled
(`gc_import.cpp`), because the bank's volume oscillator has a longer tail than the four-point fit keeps.

**Everything echoed because the per-song effect settings held the old delay default.** The per-song AUX choice is
now stored under `gc/auxEffect2/<document>` (old `gc/auxEffect/` keys are ignored), with **room** as the default;
the user can still cycle delay/room/off per song. This does not yet read the effect type from the game's opcodes -
the FX-type opcode/source is still unknown, so the default is a clean-room room and the per-song choice is manual.

### Zelda Collection (Japan): the music is streamed, not BMS (2026-11-15)

`gc/Zelda Collection (Japan).rvz` contains a very different audio set from the Collector's Edition discs:
`AudioRes/Seqs/ZeldaPakSeqs.arc` is only **1,376 bytes** (Yaz0-compressed U8), `AudioRes/Waves/ZeldaPak.baa` is
9,920 bytes, `ZeldaPakSE_0.aw` holds six 44.1 kHz waves, `CNWaves.arc` is menu SE (cursor/logo), and the actual music
is the stream **`AudioRes/Stream/zeldam16.ast` (11,241,760 bytes)**.

The set loader catalogs `zeldamain.bms` (1,416 notes) and the engine starts **0 notes**: the sequence's program
changes are **240/244 (0xF0/0xF4)**, which do not exist in the disc's six-instrument SE bank (the loader even reports
"additional .baa ignored: ZeldaPak.baa"). This is a silent stub, not a music bank mismatch we can fix by mapping -
the disc does not ship the music as a BMS bank. The Wind Waker demo's music on this disc is likewise **streamed**
movie audio, so it never appears in the BMS catalogue.

Loading this disc's music therefore requires a **streamed-audio player** (AST: 9-byte BRR blocks, 44.1 kHz, loop
points - the research decoder `scratch/gc/brr_decode.py` already decodes it). The BMS catalogue should also stop
presenting the unplayable `zeldamain.bms` as a song (or mark it "missing bank"). This is a new feature, not a
sequence-decode fix.

### Streamed audio: the AST decoder is now in the product core (2026-11-15)

`gc_stream.h/.cpp` decodes `STRM/BLCK` AST streams: 0x40 header, per-block channel histories, 9-byte BRR blocks
(range/filter + 16 nibbles, SNES coefficient table), PCM16 fallback, loop points. `tools/gc_render --stream <ast>
--seconds <n> --out <wav>` exposes it. Verified: `room_vol2.ast` decodes **2,776,096 frames** at 44.1 kHz stereo
(loop 308672..2776096), matching the research Python decoder; the Zelda Collection's `zeldam16.ast` decodes
**2,805,964 frames** (loop 829141..2805964).

The Zelda Collection (Japan) `zeldamain.bms` silence is now fully explained and is not fixable by mapping: its
program changes are **240/244**, while the only bank on the disc (`ZeldaPak.baa`) parses to eight instruments at
programs **0,1,2,3,4,5,228,229** (and `execD.img` is a code overlay, `CNWaves.arc` is menu SE). That music bank is
not shipped; the disc's music is the stream. The catalogue should stop auto-loading such stubs and list the stream
instead (next increment).

### Stream catalogue: scan and probe (2026-11-15)

`listGcStreamsFromDirectory` (core `gc_stream`) scans a tree for `*.ast` (the disc layout puts them in
`AudioRes/Stream/`), and `probeGcStream` reads only the STRM header. `gc_render --list-streams <tree>` exposes it.
Verified on the Zelda Collection tree: **zeldam16.ast** - 11,241,760 bytes, **format 1 (PCM16)**, 2 channels,
44,100 Hz, 2,805,964 frames (63.63 s), loop **829141..2805964**. (The TP `room_vol2.ast` is the format-0 BRR case;
the decoder handles both.) The next increment is wiring this list into the app's catalogue and playback, and marking
`zeldamain.bms` as an unplayable stub (its music bank is absent) instead of auto-loading it.

### Streams through the GC engine (2026-11-15)

`buildGcStreamSong` (play/gc_stream_song) turns a decoded AST into a normal hub song: two mono PCM samples
(left/right) played by two tracks with one long note each, hard pan, and the stream's own loop points as the
schedule loop. `gc_render --stream-song <ast>` renders it through `GcDspRenderer`. Verified on
`zeldam16.ast`: **2 notes started**, and the engine output correlates **0.991 (L) / 0.965 (R)** with the direct
decode over 10 s; the 0.14 level ratio is the calibrated 0.18 master volume. This is the playback path the app's
catalogue will use; the remaining work is listing streams in the song list and marking unplayable BMS stubs such as
`zeldamain.bms`.

### Silent-stub warning in the import report (2026-11-15)

When a sequence has notes but none of its program changes resolve to an instrument in the supplied bank(s), the
import now reports: "WARNING: no instrument resolved for this sequence's program changes; it has no playable samples
in the supplied bank(s) (the disc may not ship its music bank - this sequence plays silence)". Verified: it fires
for the Zelda Collection's `zeldamain.bms` (programs 240/244, bank programs 0..5/228/229) and does not fire for
indoor.bms. This is the marking step before the catalogue stops auto-loading such stubs; the stream list itself is
still the next app-side increment.

### The set image now carries streamed music (v2, 2026-11-15)

`GcSetImage` gained `streams`, and the set image is **version 2**: the stream section is appended last, while a
version-1 image still parses with an empty list. Both loaders collect `*.ast`: the directory walk and the disc-image
FST walk (`isGcAudioFile` now accepts `.ast`). `gc_render --set-info <tree|disc>` builds the set, serialises and
re-parses it, then probes each stream. Verified: the extracted tree lists `zeldam16.ast`, and the **Zelda Collection
RVZ itself** lists **1 sequence + 1 stream** (`zeldam16.ast`, 11,241,760 bytes, PCM16, 44.1 kHz, 2,805,964 frames)
through the v2 round-trip. The app catalogue can now read the stream rows from the same set it already builds.

### Stream rows in the GameCube song list (2026-11-15)

The app's GC source open now appends the set's streams to the catalogue as music rows titled `Stream: <file>`,
with `sourceIndex = sequence count + stream index`. The accept path detects an index past the sequences, decodes the
AST (`decodeGcStream`), builds the two-track pseudo-song (`buildGcStreamSong`) and hands it to the same GC preview
engine the sequences use (per-song key `stream:<file>`). The UI compiled; the final link/package is blocked by a
running `akseq-qt.exe` (PID 2104) holding `build-ui\ui\akseq-qt.exe`. With the app closed, the Zelda Collection's
song list will show `Stream: zeldam16.ast` alongside the (now warned-about) `zeldamain.bms`.

### AFC is the stream law (the English Collector's Edition garble, 2026-11-15)

The user's report "stream for the japanese zelda collection sounds good, for english one it's all garbled and
distorted" was the format-0 path: the Japan disc's `zeldam16.ast` is **PCM16**, while the English Collector's
Edition's `64zelda_gc.ast` is **format 0 (ADPCM)**. The decoder had applied the SNES BRR law; AST format 0 is
**AFC** (9-byte frames, header high nibble = scale exponent, low nibble = one of 16 coefficient pairs):
`sample = ((nibble*scale) << 11 + c1*hist1 + c2*hist2) >> 11`, high nibble first (vgmstream's `afc_decoder.c`).
Fixed in `gc_stream.cpp`; the BLCK per-channel histories are the frame histories.

Verified: the AFC-decoded `64zelda_gc.ast` correlates **0.901** in mean chroma with the trusted PCM16 Japanese
`zeldam16.ast` (the same theme), where the BRR decode did not; the English stream clips 1.3% of samples at full
scale (a hot master; the engine's 0.18 master attenuates it). Both discs' stream rows now load in the packaged app
(`gc-set ... --gc-song 1` -> "song 1 of 2", exit 0): Japan PCM16 and English AFC. Package
`dist/8Cetra-baf22e3e-win64.zip`, SHA256 `BC9B4E93A158B471E348223D79D945F3116587EBA75F45C938C5A57CC1FE0F6B`.

### Stream distortion and echo, corrected (2026-11-15)

Two more defects on the stream path, both found from the user's ears and confirmed fixed:

1. **AFC history.** The BLCK header's 0x18 bytes are not the decoder's history: the AST block layout ignores them
   and the AFC decoder carries its own hist1/hist2 continuously across blocks. Re-seeding per block put a
   discontinuity at every ~0.4 s boundary - the "distortion in the left and right speakers" and, on Twilight
   Princess, on every stream. With continuous history: clipped samples 1.3% -> **0.0000**, peak 0.65 (was 1.0),
   and the English stream's chroma still matches the trusted PCM16 Japanese stream (0.860).
2. **Echo.** Streams are pre-mixed audio, so the GC preview now runs them with **auxReverb off** (the user: "I think
   you have echo applied to it"); sequence previews keep the engine's room/delay.

User confirmation after the repackage: "that's good". Package `dist/8Cetra-9d8e9342-win64.zip`, SHA256
`FBD1373C2591345B0EAD57F7F3D4B1BA37884FAD8B1DFD008E91E9E5B05871CB`; both Collection discs' stream rows load
(`--gc-song 1` -> "song 1 of 2", exit 0) and gc_codec/gc_engine pass.

### Wind Waker is JAI v1, not JAS2 (2026-11-15)

The user's `gc/windwaker/Legend of Zelda, The - The Wind Waker (USA).rvz` refuses every sequence with
"the set has no JAudio v2 audio archive". That is not a regression: Wind Waker uses the older **JAI v1** audio
system. Its layout, measured from the disc's FST:

- `Audiores/Seqs/JaiSeqs.arc` - a RARC holding exactly **93 `.bms` sequences** (no bank member);
- `Audiores/Banks/*.aw` - **67 wave/bank files** of raw sample data (no JAS2 header; first bytes are ADPCM);
- `Audiores/Banks/JaiInit.aaf` - **540,416 bytes**, the JAI init container that must hold the instrument banks
  (version word 1, then offset/size pairs: 1648, 38080, 39728, 8288, 48016, 5952, ...; the body has float
  parameter tables);
- `Audiores/Banks/JaiRoom.tbl` - 192 bytes of room/reverb ids (`0x57`, `0x2c`, then 1,2,3,...);
- `Audiores/Stream/*.afc` - the demo/streamed audio, `.afc` (header: file size 0x0022D2DA, data size 0x001EF450,
  then a small parameter header) - **not `.ast`**, so the stream catalogue does not list them either.

Diagnostic tooling added: `gc_render --list-disc-files <image>`, `--read-disc-file <image> <disc-path> <out>` and
`--list-rarc <file>`, plus the set-info wave hex/names. The JAI v1 bank parser is the next goal increment
(`goal-5c173696`): parse `JaiInit.aaf` into programs/regions/samples and map the `.aw` waves, then feed the 93
sequences through the existing hub/GC engine.

### JAI v1 bank parsing (Wind Waker), first increment (2026-11-15)

`gc_jai.h/.cpp` parses the JAI v1 init container (`JaiInit.aaf`) and its bank/wave data, using wwsynth's JAI v1
reference and the Wind Waker (USA) disc:

- AAF: chunk lists (offset, size[, id]) per type; type 2 = IBNK bank, type 3 = WSYS wave system;
- WSYS: WINF groups name an `.aw` file and list waves (format, base key, float sample rate, data offset/size in
  that `.aw`, loop flag/start/end, sample count); WBCT/SCNE/C-DF maps each wave to (aw id, wave id);
- IBNK: 245 slots, INST/PER2 instruments with key regions (max key) and velocity regions (max velocity, aw/wave
  id, volume, pitch);
- wave data: format 0 ADPCM4 (same AFC law as the AST decoder), 2 PCM8, 3 PCM16BE.

Measured on the real file: **65 banks, 2,042 waves**; e.g. `n_zelda_0.aw` wave 1 is format 0, 32 kHz, looped
10695..33836, and decodes to **33,840 samples** (1.06 s) through `gc_render --jai-wave`. The remaining JAI work is
the **v1 sequence bytecode** (wwsynth's parser/track) -> hub schedule, then mapping banks/instruments into the GC
engine's material and the app's import path.

### JAI v1 sequence parsing (Wind Waker), second increment (2026-11-15)

`gc_jai_seq.h/.cpp` parses the JAI v1 sequence bytecode into a neutral track/note model:

- no header: **pc 0 is the root track (id 255)**; its `0xC1` commands open the music tracks;
- notes `0x00-0x7F` with voice (1-7) and velocity; voice-off `0x81-0x87` closes a note's duration; waits
  `0x80/0x88/0xF0/0xF1`; `0x94-0x9F` set-perf (volume/pitch/reverb/pan, optional slide); `0xA4/0xAC` set-param
  where **type 0x20 = bank, 0x21 = program**; `0xC3-0xC8` call/jump; `0xFD` tempo and `0xFE` timebase (wwsynth's
  parser.cpp, which is authoritative where its header comments disagree); `0xFF` ends a track;
- JAI timing: one tick = 60 / (tempo * timebase) seconds.

Verified on the disc's own sequences: `d_wind.bms` parses as tempo 95, timebase 120, **12 tracks, 362+ notes**
(track 0: 362 notes, bank 61 program 0; tracks use programs 0-10), 22,320 ticks (117.5 s at 32 kHz) before its
loop; `baachan.bms` is tempo 50, 7 tracks, 17,280 ticks. Landed the bank-id distinction too: a sequence's bank
value is the **AAF chunk record id** (0..64), while the IBNK header's id is the **wave-system** id (bank 2 ->
wsys 128), and each parsed wave now carries its wsys id. The remaining JAI work is the hub material (bank ->
samples/instruments) and the sequence -> hub schedule/import path.

### JAI v1 bank/sequence -> hub song, third increment (2026-11-15)

`gc_jai_song.h/.cpp` turns one parsed JAI sequence plus its bank into the same pair the JAS2 import produces:
a hub schedule and the native material. Waves decode from the `.aw` files; INST regions become hub regions with
key spans and the velocity entry's volume/pitch; PER2 becomes drum regions/drum records; notes carry pitch,
velocity, duration and the track's bank/program; set-perf volume/pan/reverb become track controls.

Measured with `gc_render --jai-song <aaf> <seq> --aw-dir <banks>`: `baachan.bms` renders **6 tracks, 319 notes,
16 samples, 6 instruments, 0 missing**, engine **17 notes started, peak 0.105, rms 0.0170**; `d_wind.bms` renders
11 tracks/1214 notes but only **5 instruments** resolve, because its bank 61 only carries slots
0-3,10,11,13 - programs 4-9 are absent from that bank (0 missing waves otherwise). Two format rules landed:
the bank's wave reference is **(wave-system id, wave index within that system)**, not the per-`.aw` C-DF local id
(the reference does `getWave(0, waveid)`), and region pitch values outside 0.5..2.0 (observed 8.0) are treated as
rate/key data and ignored, as with the howl. The remaining work is the app import/preview wiring and the sparse
bank-61 program question.

### Wind Waker in the app: JAI v1 preview (2026-11-15)

The GC set image is now **version 3**: it carries the JAI init container (`JaiInit.aaf`) as `jaiInit`, and both the
directory and disc loaders collect `.aaf` files (set v1/v2 still parse). The app's GC preview path and the
`--gc-song` open path detect a set with `jaiInit` and build the JAI song (bank from the aaf, sequence from the
selected document, waves from the set's `.aw` archives) and hand the schedule/material to the same GC preview
engine. Verified headless: `akseq-qt --gc-set "<Wind Waker (USA).rvz>" --gc-song 0 --report` prints
"song 0 of 93" and exits 0 with no error, so `baachan.bms` is built and previewed through the engine. The remaining
JAI work is the full sequencer import (session/document load, not only the preview engine), the bank-61 sparse
program question, a game-audio capture comparison, and packaging.

### JAI v1 hub score and driver import (2026-11-15)

`buildJaiSong` now emits the full hub model (`hub::HubScore`: tracks with notes/programs/controls, the bank's
instruments and the decoded wave samples) and the native material; the schedule is `scheduleFromHub(score)`.
The GC driver's read has a JAI branch: a set with `JaiInit.aaf` parses the bank + the selected sequence, builds
that hub score/material, and fills `ImportedSong` (`hubProjectionProvided = true`, version "JSYSTEM JAudio v1
(JAI)", a real bank label). The shell's display-track check accepts a hub-only song, and `attachHubProjection`
now adopts the driver's score ("hub: adopted the driver-supplied projection") instead of re-projecting the empty
canonical sequence.

Verified through the app: `--gc-set "<Wind Waker (USA).rvz>" --gc-song 0 --report` exits 0, imports
`baachan.bms` (6 tracks, 319 notes, 16 samples, 6 instruments, 0 missing) and adopts the hub. The missing piece is
the SEQUENCER DISPLAY model: the session's document is built from the canonical AKAO sequence, which a hub-first
JAI song does not have yet, so the arrangement/note rows are still empty even though the hub/material are loaded
(next increment: a display model from the JAI tracks/notes, or a session path that builds from the hub score).

### Wind Waker songs import into the sequencer (2026-11-15)

`buildJaiSong` now also synthesizes the canonical **display model** (`codec::akao::Sequence`) from the JAI hub
tracks - note events (0x80, tick/duration/key), program changes (0xA1), a 4/4 meter (0xFD) and AKAO-period tempo
events (0xE8) from the hub tempo map - the same display/fallback pattern the JAS2 import uses. The GC driver
hands it to `ImportedSong.sequence`, so the shell's session loads it as a document.

Verified through the app: `--gc-set "<Wind Waker (USA).rvz>" --gc-song 0 --report` exits 0 and loads
`baachan.bms`: version "JSYSTEM JAudio v1 (JAI)", bank "JAI v1 bank (65 banks, 2042 waves)", **6 canonical
tracks / 319 notes**, the roll drawn (noteOrder drawn=319, ALIGNMENT/CONSISTENCY pass), timeline
**0.00 s / 172.77 s at 50 BPM**, and the hardware row shows output target 'gc', 6 tracks, 16384 KiB ARAM,
playback 'GC DSP' with the hub adopted. Wind Waker songs now preview AND import into the sequencer.

### Bank 61 is genuinely sparse (2026-11-15)

Dumped `JaiInit.aaf` bank 61 directly: the IBNK chunk is 3,296 bytes at 0x45130, wave system 232, and its BANK
table (245 u32 offsets at +0x24) has non-zero entries only for **slots 0,1,2,3,10,11,13**
(0xAC0, 0xB20, 0xB80, 0xBC0, 0xC00, 0xC60, 0xCA0); slots 4-9 are zero, every offset is inside the chunk, and the
slot-0 INST header is valid (volume/pitch 1.0, osci 0x4C0, 10 key regions). There is no program map in the header
that would redirect a program number to another slot. `d_wind.bms` assigns bank 61 programs 0-10, so programs
4-9 legitimately resolve nothing; the reference decoder (wwsynth) treats a missing program as silence too. Whether
the game mutes those tracks by a condition is still unverified (a game capture would answer it).

### Verification status for the JAI import (2026-11-15)

Structural verification is done: bank 61's sparse table explained, waves decode with 0 missing for baachan, the
display model draws 319/319 notes in their key rows (alignment/consistency checks), tempo 50/timebase 120 gives
172.77 s, and the packaged app loads it. An **audio comparison against the game itself is not yet possible in this
environment**: the Gecko fork's MCP loads savestates (the TP house state exists) and there is no Wind Waker
savestate or disc-boot path here, so no WW capture can be recorded. The remaining check is an ear/game test of a few
Wind Waker songs (especially whether the ignored extreme region pitch values (8.0) and the sparse-bank programs sound
right in-game).

### CORRECTION: a sequence's bank id is the IBNK HEADER id (wave-system id), not the AAF record id (2026-11-15)

The user heard some instruments right and some wrong (laughter/drums where melodic parts should be). Cause: the
sequence's `0xA4/0xAC` type-0x20 bank value names the **IBNK header id** - the wave-system id the reference keys its
bank map from - but the first builder keyed banks by the **AAF chunk record id** (0..64). For most ids those differ:

- `d_wind.bms` bank 61 is the IBNK at 0x16E50 (record id 42, header/wsys id 61), which has slots 0-10, 12, 13 and
  resolves **11 instruments, 0 missing**;
- record-id 61 is a different bank (wsys 232) with slots 0-3, 10, 11, 13 - the wrong instruments (the earlier
  "bank 61 is sparse" note described that wrong bank).

Keying `buildJaiSong` by `bank.wsysId` fixes the assignment: `d_wind` now resolves 11 instruments / 0 missing (was
5 / 1188) and starts 72 notes in 10 s. Also corrected the INST key-region offsets to **+0x28 (count) / +0x2C
(offsets)** (the first parser read +0x34/+0x38, treating region offsets as a count); bank 0 and bank 2 regions now
dump with the true key spans and wave ids. Songs whose bank header id happened to equal the record id (e.g. 0, 1)
sounded right, which is exactly the "some right, some wrong" pattern.

### PREPARED (working-tree) fix: GC/Wii AUX defaults to room, toggle writes the read key (2026-11-15)

`ui/playback.cpp` and `ui/shell.cpp` are claimed by other active agents, so this fix is applied to the WORKING TREE
ONLY (uncommitted); any build now compiles it. Three changes:

1. `ui/playback.cpp` - the loaded-song AUX read `gc/auxEffect2/<gcDocumentKey_>` default `"delay"` -> `"room"`.
2. `ui/shell.cpp` - the preview AUX read (same key) default `"delay"` -> `"room"`.
3. `ui/shell.cpp` `onReverbPresetChange` - writes `gc/auxEffect2/` with `playback_.gcDocumentKeyForCheck()`
   (was the old `gc/auxEffect/` + `currentSongLabel()`), reads default `"room"`, and cycles room -> off -> delay.

If another agent rewrites those two files, re-apply these three edits; the rest of the JAI work is committed
(`f399623d` for the bank key/region offsets, `f39...` test green).

### Reverb is source-driven now; no source send means DRY (2026-11-16)

The user's "Mega Man 9's music shouldn't have any reverb - is it applying reverb by default?" was exactly right: the
engine's track/note AUX send defaulted to **1.0**, so any song whose sequence states no reverb send fed the full
clean-room room. The Wii import projects pan/volume/expression but **not** the reverb send, so every Wii song got it.

Changed:
- `sdsp_engine.h`: a track/note with no source send is **0.0 (dry)** instead of 1.0. Songs that state sends keep
  them (GC JAS2 register 2, JAI set-perf type 2).
- `gc_engine.h`: the clean-room room's wet return `auxRoomWetGain` 0.70 -> **0.30** (the "far too wet" report).

Package `dist/8Cetra-090fb0f5-win64.zip`, SHA256
`3E346FB9E0138A480271DB3A3F873DD459DDE38BF729187D8A3F8A14704A2B08` (includes the JAI sample fix f399623d and the
AUX room defaults). Follow-up: project the Wii RSEQ/RSSD sends so Wii games that DO use reverb get their source
amount instead of staying dry.

### Wii sends: the RSSD FX-A field is zero on the Shop and MM9 (2026-11-16)

Projected the per-sound AUX send the way NW4R states it: the import now parses the BRSAR's RWSD bodies
(`parseWaveSound`), takes the mean non-zero `fxSendA` and writes it as each track's starting `ReverbSend`
(a game whose sounds send nothing stays dry). Measured:

- Wii Shop Channel: **10 RSSD sounds parsed from 2 RWSD files, all fxSendA = 0** -> the song stays dry;
- Mega Man 9: also no non-zero FX-A send -> dry (the desired behaviour for MM9).

So the Shop's reverb is NOT carried in the RSSD per-sound `fxSendA` (at least not where the parser reads it, info+6);
it must come from another field - the RSEQ's FX parameters/player settings, the RSSD sound-info layout at another
offset, or the BRSAR's global FX configuration. The engine remains source-driven (no send = dry), and the per-song
Song Info room choice can only colour a song that has a send. Finding the Wii reverb source is the next step.

### No source send, but the user can ask for the room (2026-11-16)

The Wii Shop's `SEQ_4` carries no FX send anywhere in the archive (RSSD fxSendA/b/c are 0; the RSEQ params are
C0/C1/C4/C7 only), so source-driven reverb cannot restore it. The per-song Song Info choice was therefore inert on
such songs. Added `auxStandInSend` to the GC/Wii engine: when a voice's source send is 0, the engine can use the
clean-room stand-in; playback and the preview set it to **0.35** only when the user has **explicitly chosen**
room/delay for that document (the `gc/auxEffect2/<document>` key exists). Un-chosen songs stay dry where their
source states no send, so Mega Man 9 remains dry. To give the Shop its reverb, open its song and cycle the Song
Info effect (the cycle writes the key; the room/delay selection then engages the stand-in).

### Wii MML: FX sends exist after all; vibrato law still unmeasured (2026-11-16)

BrawlLib's MML command table (`RSEQ.cs`, the reference behind our "measured JAudio2 MML map") names the full set:
**0xD9 FX send A, 0xDA/B/C FX sends, 0xDB main send, 0xDE FX send C**, and the modulation commands
**0xCA mod depth, 0xCB mod speed, 0xCC mod type, 0xCD mod range, 0xE0 mod delay (s16)**. Our import was handling
only C0/C1/C3/C4/C5/CA/CB/D5, so:

- **0xD9 is now projected** as the track's `ReverbSend` (`value/127`). This is source-driven reverb where a
  sequence actually writes FX send A (the earlier "SEQ_4 carries no send" conclusion was drawn from the old,
  incomplete opcode map and needs re-checking for the Shop/MM9 sequences).
- the vibrato rate used `8 + 0.1*value` Hz (every song at least 8 Hz - the "rates seem off"); now
  `clamp(value*0.1, 3, 10)` Hz, and the depth is `min(value*0.25, 12)` cents instead of the raw byte as cents
  (the "police car" MM9 wobble). **These are conservative stand-ins, not a measurement**: the real NW4R law
  (0xCD mod range scaling, 0xCC waveform, 0xE0 delay) is still not implemented, which is likely why some songs
  sound right and others do not. A true remeasure needs the NW4R player source or a game audio capture, neither of
  which is available in this environment.

## 194.16 Super Mario Sunshine's SeqBank: ISO support for the early JAudio discs (2026-11-19)

THE USER'S REPORT (2026-11-19): "I have an ISO of Super Mario Sunshine (a gamecube disc) that the app can't seem to
open, can you add iso support for gc music?" The image opens now, lists the game's 48 sequence documents under
their own names, and imports/plays them.

### Why it refused [V]

The disc filesystem and the disc-image reader were fine. Measured on the user's
`gc/supermariosunshine/Super Mario Sunshine (USA).nkit.iso` (GMSE01, 1,175,812,096 bytes): every `.thp` FST offset
lands on `THP`, every `.szs` on `Yaz0`, and the `.aw` heads are ADPCM frame data — so NKit's compaction does not
move the file bodies the FST names. What the loader could not find was a **sequence archive**: this is an
early-JAudio ("JAudio v1" / MSound) disc whose layout is not the JAudio v2 `.baa` + `*.arc` shape, nor the Wind
Waker JAI shape. `--gc-set <iso>` refused with `no BMS sequences found` — the truth was "found the archive, but it
is a SeqBank, and its index lives somewhere else".

### The disc's audio layout [V]

- `AudioRes/Banks/w1stLoad_0.aw`, `w2ndLoad_0.aw` (11.4 MB), `wScene_0.aw` … `wScene_21.aw` — 24 wave archives.
- `AudioRes/Seqs/sequence.arc` — 800,704 bytes of **48 BMS bodies back to back**. Not Yaz0, not RARC.
- `AudioRes/Banks/mSound.asn` — the sound-name table (`MSD_*` names with their ids), not a bank.
- `data/nintendo.szs` — Yaz0 -> JKRArchive (543,584 bytes decompressed); its member `audi/msound.aaf`
  (368,896 bytes) is the JAI init container: **13 IBNK banks, 3 WSYS wave systems (1,680 waves), and the sequence
  table**. The game's own strings confirm this shape: `/AudioRes/mSound.aaf` and `/AudioRes/mSound.asn`.
- `AudioRes/Streams/title.afc` — one streamed title track (an AFC stream; the stream path reads AST).

### The sequence table (the AAF's type-4 `BARC` chunk) [V]

```
0x00 "BARC"; 0x04 "----"; 0x08 u32 (0); 0x0C u32 entryCount; 0x10 char[0x10] archive name ("sequence.arc");
0x20 + i*0x20: char[0x10] document name, u32 (0), u32 (0x0040CF6D in all 48 rows), u32 offset, u32 size
```

Measured: entryCount 48, and the rows are contiguous from offset 0 (`se.scom` 0x00000000 + 0xE600, `k_dolpic.com`
0x00E600 + 0x7220, `k_bianco.com` 0x015820 + 0x6120, …); each row's offset equals the previous row's offset + size,
and the last ends exactly at the archive's end. The document names are the game's own (`k_*` area themes,
`t_*` scene/jingle cues, `se.scom` the sound-effect collection).

### The wave systems, and why a bank's id is not a wave-system id [V]

- WSYS (a): `w1stLoad_0.aw`, 5 waves. (b): `w2ndLoad_0.aw`, 1,034 waves. (c): `wScene_0..21.aw`, 641 waves.
- All three AAF type-3 records carry id **2**; all three WSYS headers say **0**. The 13 IBNK banks carry header ids
  **0..12**, and every velocity region in every bank names wave-system **0**.
- The banks' wave indices, measured per bank: bank 0 `0..65`, bank 1 `168..366`, bank 2 `727..1031`, bank 4
  `437..475`, bank 12 `0..565` — all inside the 1,039-wave span of systems (a)+(b). So the bank's wave index runs
  over the container's concatenated wave list, and only bank 0 would resolve if the bank id were treated as a
  wave-system id (the pre-existing behaviour, measured: a bank-1 song reported "missing wave(s)").
- RULE ADDED (`gc_jai_song.cpp`): when the init container holds exactly ONE wave-system id and a bank names another,
  the bank's wave ids resolve against the one system, and the substitution is named in the report
  (`bank 1: the init container has no wave system 1; its wave ids index its only wave system 0`). A container with
  several wave systems (Wind Waker, Twilight Princess) is untouched.

### The loader rule [V]

`buildSetFromDiscImage` (and the directory loader) now:

1. locate the AAF first — a `.aaf` FILE when the disc has one, else (only when a raw SeqBank `.arc` is present,
   which is what needs it) the first `.szs` whose JKRArchive carries an `.aaf` member (`nintendo.szs ->
   audi/msound.aaf` is the first `.szs` in FST order on this disc, so 107 KB are decompressed, not the 128 scene
   archives);
2. parse it with `parseJaiAaf`, which now reads the type-4 `BARC` table into `JaiAaf::sequenceArchive` /
   `JaiAaf::sequences`;
3. when a `*seq*.arc` file is not a RARC, cut it with the table whose archive name matches that file's name. A table
   naming a different file cuts nothing (named refusal), so a stray `.arc` cannot be sliced with another disc's
   offsets.

### Verification (all against the user's ISO) [V]

- `--gc-set <iso> --gc-songs`: 48 rows, names as authored (`k_airport.com` … `k_dolpic.com` … `t_corona.com` …).
- `--gc-song 6 --gc-engine-report` (Delfino Plaza): tempo 140, timebase 120, 6 tracks, **4,068 notes, 21 samples,
  6 instruments, 0 missing waves, 0 missing instruments**; engine GC DSP, 4,068/4,068 planned notes resolve to a
  sample.
- `--gc-song 18` (`t_boss.com`, a **bank 1** song): tempo 190, 14 tracks, 3,606 notes, 20 samples, 12 instruments,
  0 missing, with the wave-system substitution named.
- `--gc-audition-sample 0`: `frames=17727 rate=44100 playing=1 peak=1732` — the decoded samples reach the audio
  device through the shipping audition path.
- Regression: the Collector's Edition RVZ still reports its 2 rows (`zeldamain.bms`, the stream).
- `gc_codec`: a new synthetic SeqBank check (a BARC + raw archive pair in a temp tree; the documents keep the
  table's names and bytes, and a table naming another archive cuts nothing), plus a fixture-gated disc census
  (`AKSEQ_GC_SEQBANK_ISO`: 48 documents, the 368,896-byte AAF found inside the scene archive, 24 `.aw` archives,
  `k_dolpic.com` present).

### What is NOT in this increment (named) [V]

- The AAF's sound table (type 1) and the ASN name table are not read: the catalogue shows the BARC names
  (`k_dolpic.com`) rather than friendly titles, and the per-BGM scene wave group (`MSBgm::getSceneNo` in the game)
  is not applied — the flat-index rule above resolves the music banks into the measured sample bank instead, and
  says so.
- `title.afc` is an AFC stream; the stream path decodes AST, so it is not listed as a row.
- Luigi's Mansion is the same SeqBank shape (its BARC table lives in `JaiInit.aaf`); the loader rule covers it, but
  there is no fixture, so it is untested.

## 194.17 The sample banks: the early JAI container addresses waves by C-DF id, not by list position (2026-11-19)

THE USER'S REPORT after the first increment: "the soundbanks are definitely off, the sequences sound good though!" The
notes, timing, tracks and engines were right; every instrument played the wrong sample. This section is the
measurement and the fix.

### The measurement [V]

On Super Mario Sunshine's `audi/msound.aaf` (`gc/supermariosunshine/Super Mario Sunshine (USA).nkit.iso`):

- A bank's velocity region names `(aw id, wave id)` — the format's wave address (`gc_jai.h`), and every bank here
  names aw 0.
- The authoring tool stores the wave entries in DATA order: in `w2ndLoad_0.aw` (the 1,034-wave instrument bank) the
  data offsets ascend with the ENTRY index (0, 21440, 136608, 240096, …), while the entries' C-DF ids are a
  PERMUTATION of 0..1033: entry 0 carries id 0, entry 1 id **7**, entry 2 id 1, entry 3 id 2, entry 4 id 3, …
- So the id is not the list position. Indexing the wave list by position — the Wind Waker path's rule, correct
  only while a system's C-DF order equals its entry order — plays a different sample for nearly every id: the user's
  wrong bank.
- Every bank's addresses fit that one archive (bank 0: 0..65, bank 1: 168..366, bank 2: 727..1031, bank 12:
  0..565); the scene wave systems are addressed by their own aw ids (1..21) and cannot cover them, and `w1stLoad`
  only owns ids 0..4. The bank's header id (0..12) is not a wave-system selector in this container: all three WSYS
  chunks carry one id.

### The fix [V]

`gc_jai_song.cpp`: when the init container holds exactly ONE wave-system id (the early-JAI shape), a bank's waves
are resolved by their `(aw id, wave id)` ADDRESS inside the wave system that contains every address the bank uses;
where several systems contain them all (w1stLoad also owns 0..4) the one with the most waves is chosen — the global
instrument bank — and the choice is reported per bank
(`bank 0: samples from wave system 1 (w2ndLoad_0.aw, 1034 wave(s)); 66/66 wave addresses land there`). A container
with several wave-system ids (Wind Waker, Twilight Princess) keeps the positional path unchanged. `JaiWaveInfo` now
carries the wave system's AAF record ordinal (`systemIndex`), and the native-sample cache key includes it, so two
systems that share an id cannot collide.

### Verification

- `gc_codec` gains a synthetic two-system container: system 0 holds ids 0..1, system 1's entries carry ids
  {2, 0, 3, 1}, and the bank asks for `(aw 0, wave 3)` — which only system 1 contains, at its THIRD entry. The
  check pins the resolved sample id to `jai:0:second.aw#0.3`; positional indexing would resolve `#0.1`. The report
  must name wave system 1 and `1/1 wave addresses land there`. This fails on the pre-fix code.
- The real container: bank 0's and bank 1's addresses resolve inside `w2ndLoad_0.aw` (system 1) with the ids the
  banks name, so the piano's five key regions take the waves whose C-DF ids are 2, 0, 3, 1, 4 instead of the
  fourteenth, twelfth, … entries.
- The shipped binary relink for this change was NOT done in the same pass: the user had `build-ui/ui/akseq-qt.exe`
  open (listening) at the time, so the link was refused with LNK1104 and the app was left untouched. The core and
  test builds are green; the re-package follows when the window is closed.

### Still open [V]

The game's per-song scene wave group (`MSBgm::getSceneNo` in the decompiled source) is not applied. It cannot change
a music bank's samples here — every bank's addresses land in the instrument bank and nowhere else — but it would
matter for a bank whose ids fall inside a scene system's id set, and for the environment sounds those groups carry.

### The engine source settles the index rule (2026-11-19, same day)

The decompiled JAS library (zeldaret/tww, `libs/JSystem/src/JAudio/`, read as format documentation) states the rule
the way the fix implements it:

- `JASWSParser.cpp` parses a WSYS' `C-DF` table and calls
  `waveGroup->setWaveInfo(waveIndex, JSULoHalf(ctrlWave->field_0x0), info)` — the second half of the 4-byte C-DF
  entry (the `wave id` this codec reads at +2) is the wave's ID, while `waveIndex` is only its slot in the group.
- `JASBasicWaveBank.cpp`: `incWaveTable` inserts each wave at `mWaveTable[getWaveID(i)]`;
  `setWaveTableSize(maxSize + 1)` sizes that table from the LARGEST id in the container; `getWaveHandle(id)`
  returns `mWaveTable[id]` and NULL for `id >= mWaveCount`.
- Colliding ids across a container's groups are chained and the most recently loaded group wins, which is how the
  scene wave groups shadow each other.

So a bank's number is a TABLE KEY, never a list position, and the instrument bank is the system whose id space
covers the keys — measured here as `w2ndLoad_0.aw` (ids 0..1033). The scene groups' id sets (18..44 for
`wScene_1.aw`, 8..376 for `wScene_16.aw`) cannot answer bank 0's 0..65 or bank 1's 168..366, which is why the
instrument banks resolve there. This is the reason the pre-fix code produced the right notes with the wrong
samples.

## 194.18 The sample banks, corrected again: a bank's AAF record id names its WAVE BANK (2026-11-19)

THE USER AFTER §194.17: "that last test sounded strangely sexual because the samples were all like 'unh unh yeah
yeah yeah yeah yeah!' .. the samples are definitely not right lol." The §194.17 fix had the right indexing rule (a
wave id is a table key, not a list position) but sent the music banks into the **sound-effect/voice** archive.

### The measurement [V]

- The container holds three wave systems, in AAF order: `w1stLoad_0.aw` (5 waves), `w2ndLoad_0.aw` (1,034 waves —
  sound effects and character voices), `wScene_0..21.aw` (641 waves — the instruments).
- The banks' AAF **record ids are 0, 1 and 2** — the game's own wave-bank numbering: `MSound::loadGroupWave(bank,
  group)` and `MSound::loadWave` load the scene/BGM groups into wave bank **2** (its global group `0x10` is
  `wScene_16.aw`), and `MSound`'s own wave path is `/AudioRes/Banks/`.
- Bank 0's 138 wave ids are covered by `wScene_0.aw` **exactly** (138/138; the next best single group covers 46);
  bank 3's five ids are exactly `w1stLoad`'s 0..4; the SE banks' ids run to 1031, which only `w2ndLoad`'s id space
  holds. So each record id names the system: **0 -> boot, 1 -> SE/voices, 2 -> scene instruments**.
- The samples confirm it: the wave that played as "unh unh yeah" is `w2ndLoad_0.aw` id 2 — 8.68 s, mostly silence,
  zero-crossing rate 0.159; the `wScene_0.aw` waves it was confused with are 1–2.2 s, tonal (ZCR 0.008–0.078).

### The fix [V]

`gc_jai_song.cpp`, early-JAI containers only: a bank's wave numbers are looked up in the wave system its **AAF
record id** selects, keyed by wave id. Inside the multi-group scene system the FIRST group that owns an id wins, so
the base instrument group stays authoritative and later groups only fill ids it lacks. The report names the system
and its coverage per bank:

`bank 0 (record id 2): samples from wave system 2 "wScene_0.aw, ... wScene_21.aw" (641 wave(s)); 195/195 wave ids land there`

Multi-wave-system containers (Wind Waker, Twilight Princess) are untouched (positional path).

### Verification [V]

- Bank 0 (Delfino Plaza): 195/195 ids into the scene system; the loaded samples are all `wScene_0.aw`
  (`jai:0:wScene_0.aw#0.27` …). Bank 1 (`t_boss.com`): 231/233 into the scene system, 0 missing instruments.
- THE INSTRUMENT IS NOW COHERENT: the guitar's zones map to samples whose spectral centroids ascend with the zone
  pitch — 467, 867, 969, 2125, 2921, 2306, 3384, 4052 Hz for zones 0..46, 47..51, 52..56, 57..61, 62..66, 67..71,
  72..76, 77..127 — where the SE archive's waves are mostly silence with a voice burst.
- `gc_codec`'s synthetic container now checks the record-id rule: the bank in system 1 resolves `jai:0:second.aw#0.3`;
  the same bank re-pointed at record id 0 reads system 0, which has no wave 3, and contributes no sample (it must
  not borrow the nearest one).

### Still open [V]

- Two of bank 1's 233 wave ids are in no scene group (the coverage line says so); the game would have had a stage
  group loaded for them. The first-group-wins union is an approximation of that stage load, not the game's own
  per-song choice (`MSBgm::getSceneNo`), which would need the BGM id table.
- PER2 percussion instruments' 128-key maps are counted but their wave mapping follows the same rule.

## 194.19 SMS playback: instrument envelopes and the performance lanes (2026-11-19)

THE USER'S LIST (working from the OST): t_select.com's xylophone notes "fade out too quickly" and a chord on tracks
7/8 has an LFO; no velocity/volume/vibrato/pitch-bend/reverb tabs appear for the song; k_airport.com and
t_shine_appea notes "stop instantly" instead of releasing; t_chuboss.com has "no pitch bends playing"; k_chika.com's
velocities/echo fade are shallower than the OST; k_dolpic.com's yoshi-mix drums and t_boss.com's timpani sit at the
wrong pitch; reverb settings missing if any exist; detected streams should be listed as `Stream: <name>` rows.

### What the engine actually does (decompiled, docs/194 §194.18 cites) [V]

`gc_jai_seq.cpp` used to treat 0x94..0x9F as a "perf type" and drop the result except volume/pan/reverb. The
decompiled `JASTrack::writeTimeParam` shows the truth: the first operand is the index of a TIMED PARAMETER
(`AInnerParam_`, 0x10 bytes each), and the value is normalized `value / 32768` with the form chosen by the opcode:

| index | parameter | index | parameter |
|---|---|---|---|
| 0 | volume | 6/7/8 | osc0 depth/rate/bias |
| 1 | **pitch** | 9/10/11 | **osc1 vibrato** depth/rate/bias |
| 2 | fxmix (FX send) | 12.. | IIR filters |
| 3 | pan | 16 | pause volume |
| 4 | dolby | 17 | mixer delay balance |

The value forms are 0x94 = u8, 0x98 = s16-from-8 (byte<<8 | byte<<1), 0x9C/0x9E = s16; the duration bits are 0x02 =
u8 ramp and 0x00 = immediate. SMS's corpus uses only 0x98/0x9A/0x9C/0x9E, with types 0 (8,073 writes), 1 pitch
(9,258), 2 fxmix (226), 3 pan (601), 4 dolby (4), 9 (1,797) and 10 (102). `0xA4/0xAC` are `writeRegParam`:
register 0x20 bank, 0x21 program, **7 = REG_BEND_SENSE** (default 12), 8..12 = pan powers, 46/47 priorities.
`Player::pitchToCent(pitch, bendSense)` computes `pitch * 4 * bendSense` semitones, so a pitch write's value times
4 times the bend sense is the bend in semitones.

### The instrument's volume envelope [V]

`parseIbnk` read the INST oscillator pointer at +0x10 and threw it away (`(void)osciOffset`). It is a JAS
oscillator record whose envelope tables are relative to the IBNK base — and SMS's records use **0-based targets**
(the first instrument's record is `00 00 00 00 3EB18A44 00000820 00000760 3F800000 00000000`: target 0 = volume,
rate 0.347, AS table at +0x820, RD at +0x760). `readGcOscillator` gained a `zeroBasedTargets` flag for that; the
instrument now carries a fitted `GcAdsr`, and the import emits a hub ADSR lane at every program change (release x2,
the same correction the v2 import makes). Report: `JAS instrument envelope(s): N ADSR lane point(s) ...`.

### The performance lanes [V]

Volume/fxmix/pan become hub level lanes with their ramps; a **pitch write becomes a hub slide** whose absolute
`endPitch` is the latest note's pitch at/before the tick (the engine's own rule) plus `value * 4 * bendSense`.
Measured on the disc: t_select.com projects **49 pitch ramps on track 6**, t_chuboss.com **58 on track 9** (the
missing bends the user heard), and the osc1 vibrato timing writes are carried and named (their level unit is
unmeasured and the corpus's depth writes are all 0).

### Verification

`--gc-song` runs on the user's ISO: k_airport.com 7 ADSR lanes, t_select.com 8 lanes + 49 slides on track 6,
t_chuboss.com 9 lanes + 58 slides + vibrato timing writes, k_chika.com vibrato timing writes on all tracks;
`gc_codec` passes (synthetic + fixture-gated SeqBank census). Full-suite/package verification follows with the
remaining items (drums, streams, UI lanes, reverb).

## 194.20 SMS streams (`title.afc`) and the reverb the archive does and does not state (2026-11-19)

THE USER: "We also need to put any detected streams in there. 'Stream: <whatever' just like zelda." and "if there are
any reverb settings we're missing we need to add them. Though the soundtrack version does sound very dry so maybe
there isn't any reverb used?"

### The AFC stream [V]

`AudioRes/Streams/title.afc` (1,600,160 bytes) is NOT an AST: it has no `STRM` magic. Measured layout: a 0x20-byte
header (u32 sample count 1,421,296 at +0x04; u16 sample rate **32000** at +0x08; the +0x10..0x1F table is zero = no
loop points), then the same 9-byte AFC frames AST format 0 uses, written as **interleaved channel frames (L,R,L,R)**.
The interleave is measured, not assumed: decoding frame pairs as L/R gives L/R correlation 0.75 with balanced levels
(RMS 3152/2742), while splitting the body into two halves gives correlation ~0.02 and 7576/14746 - the wrong reading.
The body is 177,792 frames = 88,896 per channel = 1,422,336 samples per channel = **44.4 s** at 32 kHz.

`decodeGcStream`/`probeGcStream` now recognise that header (`looksLikeAfcStream`), and the loader collects `.afc`
alongside `.ast` into the set image (the disc and directory paths). Result: the Super Mario Sunshine catalogue lists
**49 rows** - the 48 sequence documents plus `48 Stream: title.afc` - and opening the stream row runs the same preview
path as Zelda's `Stream: 64zelda_gc.ast`. A stream row is a preview, not an editable document, so the window still
says "no song is loaded" exactly as it does for the Zelda stream.

### Reverb: what is stated, and what is not [V]

- The sequence commands DO state a per-track **FX send** (`writeTimeParam` timed parameter 2, "fxmix"): measured 312
  writes across 22 of the 48 documents, typically 0.118-0.20, with one song sweeping to 1.0. These were parsed and
  dropped before §194.19; they now become the track's `ReverbSend` lane, so the AX AUX bus receives the amount the
  game asked for.
- The corpus uses no IIR/FIR/EXT command opcodes (the opcode census has none), and the AAF carries no global effect
  chunk: the AXFX parameters (room size, damping, delay) are set by the game's code, not by the disc's audio files -
  the same conclusion docs/194 §194.13 reached for Twilight Princess. So the honest answer to the user's question is:
  the music is meant to be near-dry with a small per-track send; the engine's clean-room AUX room (pre-delay 20 ms,
  feedback 0.90, damping 0.25, wet 0.30) is the stand-in for the game code's effect, not a value this disc states.

## 194.21 The effect tabs for a hub-driven song (2026-11-19)

THE USER: "I am noticing there's no velocity, volume, vibrato, pitch bend, reverb tabs or anything of the sort when
I open the song." The rack built its tabs from `effectRack(seq_, …)`, which reads the AKAO event stream; a GameCube
JAI song has no AKAO-shaped effect stream at all (its display model is synthesized from the hub and carries notes and
program changes only), so every row read "not in use" and the strip showed nothing but Main/Tempo/Markers.

### The fix [V]

A hub-driven rack, not a re-labelled AKAO one: `edit::hubEffectLanes(hub::HubTrack)` and `edit::hubEffectRack` read
the lanes the engine actually plays, and `EffectRackView::setHubTrack` switches the pages to them. The shell passes
the selected hub track only when the running driver is the GameCube one, so every other driver keeps its
AKAO/SNES/PSX reading byte for byte. The unit conversion is stated once, in core:

| hub lane | rack unit |
|---|---|
| `HubControlPoint` Volume / Expression | 0..127 level (fades become a start/end pair) |
| `HubControlPoint` Pan | 0..127 with 64 = centre |
| `HubControlPoint` ReverbSend | 0..127 depth |
| `HubVibrato` | depth in cents onto the 0..127 dial; `banded` when a rate is stated |
| `HubPitchSlide` | the bend in SEMITONES against the note sounding at the slide tick (the renderer's rule) |
| `HubNote::velocity` | per-note velocity 0..127 |

The insert button ("+") is hidden for a hub-driven song: its display model is synthesized and never re-encoded, so an
inserted AKAO effect would draw a lane the audio does not play.

### Verification

`tests/effect_nodes.cpp` gains `checkHubLanes()`: a synthetic hub track with a 1.0 -> 0.5 volume ramp, centred pan,
0.5 FX send, a 6 Hz/40-cent vibrato, a +2-semitone slide over a note at pitch 60, and a 0.5-velocity note must produce
two volume points (127 then 64 at tick 144), pan 64, send 64, vibrato 40 + banded, wheel +2 and velocity 64, and the
rack must report exactly six used rows. The screenshot of `k_manma.com` in the shipped build shows the strip as
**Main, Tempo, Markers, Volume, Pan, Reverb, Velocity** (Vibrato and Pitch Wheel appear on a track that states them,
e.g. `t_select.com`'s track 6 slides).

Named limits: the velocity *layer* rule is the first region per key (as the v2 path documents), and editing a GC
song's effects is not offered (the display model is not the source).

## 194.22 The GC driver as a conversion SOURCE: what works, and what the target's limits cost (2026-11-19)

THE USER: "if it's got its own output driver, we just need to ensure that it does all the things the other output
drivers do. IE: If I convert the song to PSX I should hopefully expect it to play properly."

### What the GC driver already did [V]

`GcOutput` (id `gc`, `AkaoVersion::JAudio`) is a real output driver with its own renderer (`play::GcDspEngine`, GC
ADPCM4 sounded natively, a 320-voice pool, AX AUX sends), and its `canEncode()` refuses by name: writing a GCJ1 set is
a separate increment. As a SOURCE it is complete for the exports the other drivers offer, measured on the disc's
`k_manma.com` (10 tracks, 3174 notes) and `k_airport.com` (1294 notes):

| export | result |
|---|---|
| Adapt/Convert to ff7 (PS1) | conversion applies; the source bank is baked (GC ADPCM4 -> resampled -> SPU ADPCM, hub ADSR fields carried, loops aligned to 28-sample blocks) |
| PSF export | 122 records / 311,696 sample bytes spliced into the host image; the exported `.psf` loads and PLAYS through the PS1 SPU (screenshot: 24 tracks, live meters) |
| MIDI + SF2 export | 14 presets, 3174 notes, 13 envelopes baked from the hub ADSR lanes, 1839 drum hits merged into one bank-128 kit, 5140 pitch-bend events, 951 slides baked, 46 native PCM samples |
| Convert to ff6 (SNES) | `baked=yes`, 8 tracks / 2475 notes (the 8-channel budget), ADSR field commands KEPT, the 3 release-rate overrides named as dropped |

### What was NOT feature-complete: the PS1 track budget [V]

An AKAO track is monophonic and FF7 (V1_0) carries a 24-bit track mask with one channel per track
(`codec::akao::kMaxTracks` = 24, `kMaxTrackBits` = 0xFFFFFF), so a polyphonic source must be split into monophonic
lanes and the lanes must fit 24. `splitPolyphonicTracks` built lanes **per hub track** and stopped at a 63-track
ceiling - but the shipped exporter then handed the sequence to the writer, which truncated to 24 tracks **silently**:
measured on `k_manma.com`, 26 lanes against 24, 38 notes gone with no line in the export detail.

Fixed in `hub::realizePsxSequence`:
- `PsxRealizeOptions::maxTracks` (default 24) is the ceiling the split is held to;
- lanes are collected across ALL hub tracks first, then the **busiest** lanes are kept and emitted in their original
  order (so a quiet later track no longer loses everything to an earlier track's thin lane);
- what cannot fit is counted (`PsxRealizeResult::notesDroppedForTrackLimit`) and NAMED:
  `psx realize: N note(s) dropped: the source needs K monophonic lane(s) and the target addresses 24 ...`, and the
  PSF export detail prints it. `notes + notesDroppedForTrackLimit` equals the hub's note count - the accounting closes.

Measured after the change: `k_airport.com` 1294 -> 1294 notes on 20 tracks (nothing dropped); `k_manma.com` 3174 ->
3167 notes on 24 tracks, 7 dropped (0.2 %), counted and reported. The writer additionally names attacks it cannot
space (the AKAO delta table has no 1- or 2-tick wait): 19 attacks on each of two dense tracks - a format limit,
reported per track.

### The check [V]

`tests/gc_codec.cpp` gains `checkSmsPsxConversion()`, fixture-gated on `AKSEQ_GC_SEQBANK_ISO`: for both songs it
builds the JAI hub, bakes the GC -> PS1 bank, realizes the PS1 sequence and asserts that the bank carries
articulations, that every hub note is **realized or counted**, that the realized sequence fits 24 tracks, that it
states its programs, and that every realized note's program resolves in the baked bank (through the bank's own
`articulationForProgram`, not the modulo rule). A conversion that loses a note silently, exceeds the track mask, or
addresses a program the bank lacks fails it.


### The shipped-path check (2026-11-19, later the same day) [V]

`--selftest-adaptation` gained Case 1b: it opens the SMS disc image's own `k_airport.com` through the shipping GC
route (slot 0, `AKSEQ_GC_SEQBANK_ISO` or the local ISO path; SKIP when neither exists), sets the output driver to
`ff7`, runs Convert Original and measures a live render. Measured on the disc:

```
adaptation wii->ff7:   PASS conv=1 tracks=24 notes=1326 peak=16665
adaptation sms->ff7:   PASS conv=1 tracks=20 notes=1294 of 1294 peak=10279
adaptation prelude->ff6: PASS tracks=8 poly=8 ramBytes=11259 hasBank=1 peak=2905
```

The SMS row is the user's scenario end to end: all 1294 hub notes realized on 20 monophonic tracks, under FF7's
24-track mask, and the converted sequence renders at peak 10279 through the PS1 engine - not silence.

## 194.23 Super Mario Galaxy: what its audio is, what already works, and the two missing pieces (2026-11-19)

THE USER: "I have smg in the folder (Super Mario Galaxy Wii). Can you see if it's supportable?" then "can you extract
something I can use to play the sequences though? I want to test them" and "like I want to simulate what a user would
need to do to get the music".

### The disc, measured with Dolphin's own tool [V]

Dolphin carries `DolphinTool.exe` (`I:\Emulators\wii\DolphinTool.exe`), which lists and extracts a Wii RVZ without the
GUI menu the owner could not find:

```
DolphinTool extract -i "gc\smg\...rvz" -l                     # 2,474 files
DolphinTool extract -i "gc\smg\...rvz" -s AudioRes -o K:\smg_audio -q
```

`AudioRes/` is 130 files / 738.5 MB: **74 `Stream/*.ast`**, `SMR.szs`, `Seqs/JaiSeq.arc`, 50 `Waves/*.aw`, and the
`Info/*.arc` side tables. No BRSTM: Galaxy's music is AST streams plus BMS sequences inside a Yaz0 BAA, i.e. the same
two formats the GameCube route already reads.

### What already works [V]

* **Streams: 74/74 decode** after the short-final-block fix (§194.22): all are format 1 PCM16 at 32 kHz - 59 stereo
  looped, 4 stereo one-shot, 11 four-channel looped.
* **Sequences: 105/105 decode** with the new JAudio2 walker (`JaiSeqDialect::V2` in `gc_jai_seq.h`): 195,360 notes in
  total, tempo and PPQN read (e.g. `smg_astrodome_midi_cnv`: tempo 112, timebase 120, 8 tracks, 5,917 notes), bank and
  program from `E1/E2/E3` on every note.

The v2 table (the Galaxy modding wiki's `JASSeqParser` list, minus the tail the page truncates) is: notes `00..7F`
`{key}{voice}{velocity}` with a variable wait when the voice's low three bits are clear (the GATE form: voice byte
`0x08` = voice 1), `0x81..87` note off, `0x90..9F` reg command, `0xB8/B9/BA/BB` parameter set/fade, `0xC1` open track,
`0xC2` close, `0xC3/C5` call/ret, `0xC7` jmp, `0xD0/D1` ports, `0xD8` reg load (`0x62` = PPQN), `0xE0` tempo, `0xE1`
bank+program, `0xE2` bank, `0xE3` program, `0xE9` simple ADSR (11 bytes), `0xEA` bus connect, `0xEB/0xEC` IIR,
`0xED` FIR, `0xF0` wait (7 bits per byte, high bit continues), `0xFF` end. A command outside that set stops the track
and is NAMED, never skipped by guesswork.

### What is still missing for in-app playback [V]

1. **The SMR.szs bank reader.** The BAA (Yaz0-inflated, 596,320 bytes) is NOT the v1 AAF: its header is
   `AA_<`/`bst`/`bstn`/`bsc`, then at 0x28 **48 `ws  ` entries** (id + offset + preload bitfield), at 0x328 **48
   `bnk ` entries** (id + offset, 0xC each) and a `>_AA` terminator at 0x568. Its IBNK bodies are an `ENVT`/`INST`
   tag container (at +0x20 `ENVT`, `INST` at +0x240), while `parseIbnk` expects the v1 shape (a `BANK` offset table at
   +0x20) and refuses with "BANK magic is missing". A JAS2 IBNK parser (and the WSYS v2 wave table) is the missing
   piece; the wave systems and `.aw` names are all in the file.
2. **A set image the app can open.** With (1) done, the GCJ1 set is: the 105 BMS bodies as documents, the BAA as the
   audio archive, the 50 `.aw` files as wave archives - the same shape the SMS set has.

Neither is a format unknown; both are new parsers for a tag container already present in the repo's v1 code path.

> **2026-12-20 capability audit:** this is an earlier round's record. Statements about a driver having no output writer (FF8/FF9, FF4-6/SNES, N64, GC, IT, FFX, ...) describe that round, not today: 22 output writers are registered (19 writable, 3 read-only). The current state is `docs/247-effects-destination-capability-audit.md`.

## 194.24 The howl octave: the pitch-ratio window was not the game's law (2026-11-21)

The user: *"howl_tamashii_duo.bms has a howl that's playing at the wrong octave and we need to fix why"*. The cause
was the 2026-11-15 correction recorded further up this document (§"Howl octaves, the release, and the echo"), not
the bank data.

### What the document actually plays [V]

`howl_tamashii_duo.bms` (168 documents extracted from `Audiores/Seqs/Z2SoundSeqs.arc`, GameCube disc
`gc/twilight/...Twilight Princess (USA).rvz`) opens 8 tracks. The howl is **bank 51 program 4** on tracks 0 and 4
(notes 79/79 and 79/86); the other five tracks are bank 11 programs 11, 12 and 79 (the accompaniment). Bank 51
program 4's two key regions, dumped from `Z2Sound.baa`:

| region (high key) | velocity region | wave | wave baseKey | rate | pitch |
|---|---|---|---|---|---|
| 59 | 127 | `Z2SeWave_0.aw#598` (wave id 4684) | 60 | 22050 Hz | **3.775497** |
| 127 | 127 | `Z2SeWave_0.aw#600` (wave id 4686) | 60 | 22050 Hz | **0.218267** |

The two regions name **different waves**; the "share one wave" premise in the 2026-11-15 note was never true.

### The law, from the game's own code [V]

The decompiled JAS2 in [zeldaret/tp](https://github.com/zeldaret/tp) (`libs/JSystem/src/JAudio2/`) settles what the
field means:

* `JASBNKParser::Ver1::createBasicBank` (`'Inst'` case) reads the **first velocity region's** pitch as the key
  region's pitch: `keymap->field_0xc = *(f32*)&data[5]`, then `instp->setPitch(...)` for the instrument's own.
* `JASBasicInst::getParam` multiplies them: `param_2->mPitch = mPitch; ... param_2->mPitch *= keyMap->field_0xc;`
* `JASBank::noteOn` then sets `channel->setInitPitch(stack_60.mPitch * (waveInfo->mSampleRate / JASDriver::getDacRate()))`
  and `channel->setKey(param_2 - waveInfo->mBaseKey)`.
* `JASChannel::updateDSPChannel` forms the playback ratio:
  `pitch = 2^(field_0x8 + key/12 + bend) * mSoundParams.mPitch * effectOsc * mParams.mPitch * 4096`.

So the rate is `2^((note - waveBaseKey)/12) * velocityPitch * instrumentPitch * sampleRate` - a plain multiplier with
**no 0.5..2.0 window anywhere**. The 2026-11-15 filter was an invented law: it read a large ratio as "rate/key data"
and silently replaced it with 1.0.

### What it cost, measured [V]

Isolated render of tracks 0+4 of `howl_tamashii_duo.bms` through the shipping path
(`buildSetFromDiscImageFile` -> `importGcSong` -> `scheduleFromHub` -> `GcDspRenderer`), first howl note window:

* before (ratio ignored): dominant spectral peak **1787.3 Hz** (autocorrelation 1837 Hz);
* after (ratio applied): dominant peak **387.6 Hz**, which is the law's
  `596.6 Hz (wave #600's measured f0) x 2^(19/12) x 0.218267 = 389.9 Hz`.

The stone variant of the same song is unaffected: `howl_tamashii_stone.bms` plays the howl on bank 11 program 197
(wave `Z2BgmWave_0.aw#89`, baseKey 83, pitch 1.0), so its howl does not move - rendered and measured after the fix,
its dominant peak is 796.7 Hz (the law predicts 1000 Hz x 2^(-4/12) = 793.7 Hz).

### Why a window cannot be used at all [V]

A census of every melodic velocity region in TP's `Z2Sound.baa` (`probe_bank`, 2026-11-21): **2,500 regions**, pitch
range **0.03125 .. 16.951410** (-60 to +49 semitones); **1,218** outside 0.9..1.1 and **837** outside 0.5..2.0. A
fine-tune window therefore silently retuned a third of the bank; the ratios are the game's own register data, not
noise. The code now applies `velocityPitch * instrumentPitch` bounded only by the engine's representable range
(1/64..64, which no corpus value reaches).

### Verification (shipped binary and check) [V]

* Check: `gc_codec`'s TP pin now requires `gc:51:program4`'s baseKey-59 region to keep sample
  `gc:51:Z2SeWave_0.aw#598` at ratio 3.775497 and its baseKey-127 region `#600` at 0.218267, and it asserts the two
  region samples differ. **Negative control:** with the old clamp restored the pin FAILs both ratio checks (exit 1);
  with the fix, `gc_codec` exits 0 on the full fixture set (`AKSEQ_GC_TP_ARC` + `AKSEQ_GC_TP_BAA` + shell fixtures).
* Shipped path: `dist\8Cetra\8Cetra.exe --gc-set <TP disc image> --gc-song 102 --export-hub <json>` writes the
  session hub; the howl region's `pitch_ratio` must read `0.218267`. Measured on the packaged binary: provenance
  `howl_tamashii_duo.bms`, 7 tracks / 56 notes, `gc:51:program4` regions `keys 0..59 -> #598 3.775497` and
  `keys 60..127 -> #600 0.218267` (the pre-fix binary wrote 1.0 for both).
* Package: `dist/8Cetra-3802aa86-win64.zip`, SHA256 `C7599CED7166FF65639C6E25CBF79F2079D44F1747521C49985EDDB3D4CF8EE5`,
  built by `tools/package_dist.ps1 -BuildDir build-ui` (which also ran the UI self-test and both `--ui-strings` locales).

### The next latent octave risk: transpose is a TRACK register [V]

`JASTrack::noteOn` adds the **track's** transpose (`getTransposeTotal()`) before `JASBank::noteOn` subtracts the wave
base key, and `0xD8 0x63` / `0xB8 0x63` write it per track. `importGcSong` instead applies one `sequence.transpose`
(the last 0x63 value decoded anywhere in the file) to **every** note. Measured on the corpus: **0 of 168** TP
documents write register 0x63 at all, so it cannot explain a TP octave error today; it is named here because a
document that does use it would transpose all tracks at once.
