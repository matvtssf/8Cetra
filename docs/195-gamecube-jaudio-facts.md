# 195 — GameCube / Wii JAudio input driver — fact sheet (2026-11-14)

> **2026-12-20 capability audit:** this is an earlier round's record. Statements about a driver having no output writer (FF8/FF9, FF4-6/SNES, N64, GC, IT, FFX, ...) describe that round, not today: 22 output writers are registered (19 writable, 3 read-only). The current state is `docs/247-effects-destination-capability-audit.md`.

Copied from `library/drivers/fact-sheet.md`; the design of record for the catalogue row, the report lines
and the tests. Research: `docs/194-gamecube-jaudio-driver.md`. Evidence tags: `[V]` measured in this
workspace, `[C]` community/other-implementation claim, `[?]` open. Nothing in the driver may default a
`[?]` cell (S-13); a `[?]` in a **CB** row becomes a named refusal or a report line, and the catalogue row
lands `Future`.

## 0. Header

| field | value |
|---|---|
| Family / music system | Nintendo GameCube / Wii JAudio (JAS / JAI): JKRArchive resources, BMS sequences, IBNK banks, WSYS wave systems, `.aw` ADPCM4 wave archives |
| Driver id(s) | `gc` (input only) |
| Direction | input |
| Date and author | 2026-11-14, deepseek-flash:lead |
| Kit version | Driver Kit v1 (2026-11-12) |
| Catalogue status | **`Current`** (2026-11-14: the GC DSP output engine `play::GcDspRenderer` is built and `rendererBuilt = true`; the PS1 SPU remains a selectable output target/fallback but is no longer the GC session's engine) |
| Research document | `docs/194-gamecube-jaudio-driver.md` |
| This fact sheet | `docs/195-gamecube-jaudio-facts.md` |

## 1. Identity and hardware

| field | value | evidence |
|---|---|---|
| Stable id(s) | `gc` | `[V]` choice, mirrors the `n64`/`nds` precedent |
| Game/system name | "GC" (the panes' short label); `driverSystemName` "GC/Wii JAudio" | `[V]` family measured on GZ2E01/PZLE01/PZLJ01/PZLP01/GZLE01 |
| Release date (registry order) | 2001-09-14 (GameCube launch) | `[C]` |
| `AkaoVersion` enumerator | new `AkaoVersion::JAudio = 47`, family `None` (not an AKAO version in either series) | `[V]` measured: it is Nintendo's own engine |
| Channel allocation policy | `OneToOneWithReleaseAlternation` (JAS tracks are fixed-voice tracks; a re-triggered note on the same track supersedes; implementation claim `[C]`) | `[C]` libJAudio interpreter |
| Hardware voices (`budget.channels`) | **[?]** (AX has a 16-voice mixing stage `[C]`; not measured). Until measured: the driver reports "GC voice budget not measured" and the playback profile falls back to the PSX engine's 24 | `[?]` |
| Hardware sample RAM bytes (`budget.aramBytes`) | **[?]** (GameCube has no fixed sample ARAM; samples live in a main-RAM pool the driver sizes at boot) | `[?]` |
| Track ceiling (`budget.maxTracks`) | **[?]** (BMS `openTrack` takes a byte track id; the engine's real track count was not measured; TP corpus uses far fewer than 16) | `[?]` |
| Reverb/echo unit | **[?]** — JAS has a DSP reverb (`JaiRoom.tbl`/room table suggests presets); the law is not measured | `[?]` |
| Legato mode / multisample instruments | multisample: yes (IBNK instruments have key-split `INST`/`PER2` tables) `[V]` shell bank measured; legato law `[?]` | `[V]`/`[?]` |
| Chip label derivation | from the family (`AkaoVersion::JAudio`) → "GC" | `[V]` |

## 2. Container, detection and input shape

| field | value | evidence |
|---|---|---|
| `InputKind` | **`SetImage`** (a loader assembles the multi-file set; the N64 precedent) | `[V]` |
| `canRead` predicate | the envelope's magic (`GCJ1`) at offset 0; NO decode in `canRead` | `[V]` (`GcInputDriver` registered; structural magic verified in `gc_driver`) |
| Detection order | after `n64` (different magic; no overlap) | `[V]` |
| Load address / VMA | 0 (no load address; bytes are already the set) | `[V]` |
| Companion needs | the whole set image: sequence documents + `.baa` audio archive + `.aw` wave archives. The loader (`buildSetFromDirectory`) reads an extracted tree and assembles the `GCJ1` envelope; measured: TP 168 docs/232 waves/1 baa, shells 1/1/1, WW demo 93/67/0 (JAI v1 reported) | `[V]` |
| "One document" | one BMS sequence (a catalogue row; `sourceSlot` = row index, `sourceSlotKind` = Music) | `[V]` |
| Truncated/unresolved | named errors: `BadSignature`, `CorruptHeader` with byte offset; a sequence index out of range refuses by name (never falls back to row 0) | `[V]` |

## 3. The evidence ledger (format facts)

| # | fact | tag | source / offset / command |
|---|---|---|---|
| 1 | sequence header layout | `[V]` | a BMS file is pure bytecode: root track at offset 0, no file header (docs/194 §194.3; `tools/gc_jaudio_probe.py census`) |
| 2 | opcode table (all opcodes with operand widths) | `[V]` | measured per docs/194 §194.3 + `tools/gc_jaudio_probe.py opcodes`; cross-checked `[C]` against libJAudio `Inter/JAISeq_*.cs`, accepted only where the corpus agrees |
| 3 | note encoding (pitch/flags/velocity, gate) | `[V]` | opcode `< 0x80` = pitch; then flags, velocity; gate is MIDI VLQ when `flags & 7 == 0`; note-off `0x81..0x87` |
| 4 | tempo law | `[V]` | `0xE0` s16 BPM; timebase register `0xD8 0x62` = 120 ticks/beat; transpose `0xD8 0x63`; measured 150 BPM in the shells' `zeldamain.bms` |
| 5 | note sounding length / gate | `[V]` | the VLQ gate is the note length in ticks; note-off releases the track's voice. Tie/legato `[?]` |
| 6 | loop encoding | `[V]`+`[C]` | a jump back-edge: unconditional `0xC7` or conditional `0xC4/0xC8` (`flags & 15` = condition, address = u24); TP sequences carry `A_LOOP_START` comment labels (`0xFD`); loop start = the back-edge target, loop end = the jump |
| 7 | envelope/ADSR encoding | `[?]` | IBNK `INST`/`PER2` records hold envelopes; the seconds law is not measured → "GC envelopes not projected" report line |
| 8 | pan/volume/expression | `[?]` | registers `0xB8`(u8)/`0xB9`(s16)/`0xD8`; parameter ids unmeasured → not projected |
| 9 | modulation (vibrato/tremolo) | `[?]` | `0x94..0x9F` perf commands measured as widths only → not projected |
| 10 | voice allocation | `[?]` | track/voice relation unmeasured (policy claim `[C]`) |
| 11 | bank/sample layout, tuning, drums | `[V]` | BAA chunk table (`AA_<`, `bst`/`bstn`/`ws`/`bnk`/`bsc`/`bms`/`bsft`/`bfca`/`baac`, footer `>_AA`); WSYS wave systems (groups naming `.aw` archives, 0x20-byte wave entries: format 0 = GC ADPCM4, baseKey, float rate, start/length, loop flag/points); IBNK **v1** (`BANK` + 0xF0 pointers, `INST` with pointer key/velocity regions, `PER2`) on the shells — 8 instruments, 26 waves, 44.1 kHz; IBNK **v2** (`LIST`/`Inst`/`Perc`) on TP — 8 banks, 931 instruments, 231 archives, 15,662 waves; velocities name (wsysId, waveId), resolved by game id then group index |
| 12 | sound-effect bank/table | `[V]` shells | BAA `bsc` (BSC `SC`) sequence collection: 32 tiny BMS SE sequences |
| 13 | the game's own names | `[V]` shells/TP | BAA `bst`/`bstn` rows name sequences/streams (`JA_BGM_DUMMY`, `JA_STRM_TITLE`); TP names come from the RARC file names (`zeldasong.bms`, `dungeon.bms`, …) |

## 4. Model mapping

| model field | how it is filled | confidence |
|---|---|---|
| `Sequence` events | decoded BMS command stream converted to the canonical event model (tracks with tick-stamped events) | `[V]` for notes/waits/tempo/timebase/jumps; `[?]` for the `0xA0..0xAF` register family |
| `duration` and `key` | pitch from the note opcode; duration from the VLQ gate; rest = wait with no note | `[V]` |
| tracks | each `0xC1` openTrack becomes a model track (track id byte) | `[V]` |
| hub material | `HubSample`-style material in SOURCE encoding `gc_adpcm4` (frames, loop, rate, root key) + instrument regions from IBNK + WSYS; NO conversion at import (docs/189 D189-4). The GC engine sounds those frames directly (decoded once in the driver read); the `play::AkaoBank` PSX form is only the OUTPUT-side bake of the PS1 fallback target (`gc_bake_to_psx`), not the input's destination | `[V]` format, hub material `[V]` (harness: 6 shell melodic instruments, 6 wave samples in source encoding) |
| `bankLabel` | "GC JAudio bank (IBNK, N samples)" | `[V]` |
| loop | from the measured back-edge; the label comment names it when present | `[V]` |
| tempo points | `0xE0` events + `0xD8 0x62` timebase | `[V]` |
| effect lanes | none projected in this increment; the driver reports which source commands it did not project | `[?]` |
| hub projection | implemented in `gc_import` (`importGcSong`): notes with source transpose and gate durations, per-track program timelines, tempo map, ticks-per-quarter, loop from the back-edge, and `HubSample`s in `gc_adpcm4` encoding with the instrument map; measured scores round-trip through hub JSON (TP `zeldasong.bms` 81 notes/2 tracks/328 samples; shell `zeldamain.bms` 2,713 notes/4 tracks/6 samples + loop) | `[V]` (harness, this session) |
| model extensions | `instrumentModel` from IBNK instruments with their names; `velocities` = the note's velocity byte (per-note velocity state) | `[V]` |

## 5. Capability obligations (Part D)

| IF the source carries… | does it? | what the driver does | standard |
|---|---|---|---|
| a name/tag table | yes (BAA sound table; RARC sequence names) | rows titled from the source's names; structural labels when absent | S-IN-02 |
| a list of songs (disc) | yes | catalogue: every BMS in the sequence archive; SFX catalogue from the BSC collection when present | S-IN-05/06 |
| a sound-effect bank | yes on the shells | `SongKind::SoundEffect` rows from BSC; TP has none exposed yet | S-IN-03 |
| instruments/samples with identity | yes | `instrumentModel` from IBNK + `.aw`; names from the sound table/audio archive | S-IN-04 |
| a loop point | yes | loop from the measured back-edge; none + report when absent | S-IN-07 |
| measured timing/effect laws | partly | tempo/timebase measured; envelopes/pan/vibrato `[?]` → named "not projected" lines | S-IN-08 |
| per-note velocity | yes (velocity byte) | `edit::NoteVelocities` filled | S-IN-12 |
| effects in use | yes | report lines name the unprojected command families (current increment) | S-IN-11 |
| hardware identity | yes | `AkaoVersion::JAudio`, system name "GC/Wii JAudio", chip label "GC" | S-IN-10 |
| a companion/library reference | yes (bank + wave archive + sequence archive) | the set image carries all of them; a missing one is a named refusal | S-01/S-IN-13 |

## 6. Output side

Input-only family: **no writer**. `OutputForm` n/a. Same-id rule answers "no writer exists", so a loaded
song defaults to the FF9 writer (the standing rule for source-only systems) and the report says what the
GameCube-only facts (envelopes, modulation, reverb) are not carried by that conversion.

## 7. Target policy

| question | answer |
|---|---|
| Writer under the same id? | no (input-only) |
| Default output target | `ff9` (the default writer for source-only families; same rule as NDS/N64/SMD) |
| What is lost re-targeted to each other family | named as "not projected": GC envelopes, modulation commands, reverb/room table; the note/tempo/loop/bank samples survive |
| Source-native-only parts | the `0xA0..0xAF` register arithmetic, `0xB1..0xB7` flag commands, `0xCB..0xD1` ports, print/labels, and the DSP's own mixer — reported per import, never silently dropped |

## 8. Fixtures and tests plan

| item | plan |
|---|---|
| User's corpus | `gc/*.rvz` (never committed): shells' `zeldamain.bms` (1 doc), TP `Z2SoundSeqs.arc` (168 docs), WW demo `Seqs/` (93 docs, JAS v1 — separately) |
| Synthetic fixture | a hand-built BMS byte array (notes, waits, tempo, a jump, a track open) + a hand-built Yaz0/RARC + a minimal BAA envelope, in `tests/gc_codec.cpp` — no game data |
| Refusal fixtures | wrong magic, truncated FST/RARC, out-of-range sequence slot, unknown opcode → named errors |
| Determinism | decode twice, compare sequence events + bank bytes |
| Catalogue test | shell sequence set lists 1 music row + 32 SFX; TP lists 168; names from the archive (the loader's document names). `gc_driver` asserts the catalogue row carries the document's own name and slot |
| Corpus census | `python tools/gc_jaudio_probe.py census <archive-or-directory>`; pass criterion = every document decodes or fails by document name and offset (docs/194 §194.4: TP 168/168, shells 1/1) |
| Adapter equivalence | n/a (no direct non-plugin path yet) |
| ctest targets | `gc_codec` (registered 2026-11-14: synthetic always, corpus fixture-gated, `SKIP_RETURN_CODE 3`); `/W4 /permissive-`. Fixtures: `AKSEQ_GC_SET_DIR` (extracted tree), `AKSEQ_GC_SHELL_ARC`/`AKSEQ_GC_TP_ARC` (sequence archives), `AKSEQ_GC_SHELL_BAA`/`AKSEQ_GC_SHELL_AW` (bank) |

## 9. Status decision

**Why `Current` (2026-11-14, the user's "if the gamecube output driver does not exist, create it"):** the format
facts are measured (census: 168/168 TP documents and 1/1 shell decode clean, 96,015 TP notes / 2,713 shell notes; the import promotes the
tracks, program timeouts, per-track bank selection and tempo map), and the OUTPUT engine now exists:
`play::GcDspRenderer` sounds the hub plan with the source's own ADPCM4-decoded samples through a 64-voice
simulator of the GC's music system (the user's rule: "not creating an emulator ... just trying to sound like it").
It is wired as the `gc` catalogue row's `rendererBuilt` engine and as a registered output target; the PS1 SPU is
still selectable but is no longer a GC session's running engine. NAMED LIMITS, reported by the engine and the
Song Info card rather than faked: GC envelopes/oscillator law unmeasured (hub ADSR lane/default), AX reverb room
table unmeasured (plays dry), GC SET EXPORT a named refusal; two TP documents still fail on condition-gated
opcodes, the WW demo JAI v1 bank is unsupported, and streamed BGM/streams are not decoded. Tempo: the display/
fallback model now carries AKAO period events (BPM/measure advance); the RVZ/GCM disc loader is shipped.

`[GATE]` planned: `gc_codec`/`gc_container` synthetic tests; catalogue-row decode test. `[RECEIPT]`:
census numbers above. `[REVIEW]`: report lines naming unprojected facts.

## 10. Open facts and open work

| # | open item | blocks `Current`? | plan |
|---|---|---|---|
| 1 | GC envelopes / pan / modulation / reverb laws | no (named limits: hub ADSR/default, dry) | measure from IBNK records + DSP renderer round |
| 2 | condition-gated opcodes (`0x90`, `0x93` in two TP docs) | no | condition/register laws (§194.8) |
| 3 | GC envelope/oscillator laws (OSCT/ENVT; the v1 oscillator tables) | no (named limit: hub ADSR/default) | measure vectors and project envelopes; bank regions are already parsed |
| 4 | GC DSP renderer | DONE 2026-11-14: `play::GcDspRenderer` (64-voice simulator, source ADPCM4 material, shared scheduler/envelope/mixer); named limits: envelope/reverb laws unmeasured | shipped |
| 5 | RVZ in the product (zstd dependency) | DONE: pinned zstd 1.5.7 (BSD 3-Clause, decompression only), `GcDiscImage` reader; RVZ==ISO byte equality verified | shipped |
| 6 | JAS v1 command set (WW demo 93 BMS) | no | second command table, §194.8 |
| 7 | voices/ARAM/track ceiling budgets | no (report unknown) | measure from the engine/DSP docs |
| 8 | percussion Perc/Pmap projection, key-span clamp, program range >127, drum unity pitch, u16 drum wave ids, note-off/gate lengths, decompiled command table, per-track display program map | DONE 2026-11-14 (oracle: 38.4% notes default-sampled, 11.4% silent, 335 program commands dropped; second round: all notes were one-tick blips, every track row read slot 0) | pinned in gc_codec |
| 9 | Pmap/instrument pitch+volume multipliers, multi-velocity layers, register-indirect track control flow | no (first value used; tobikusa yields a zero-note document) | next oracle increment |

## 11. Write scope

| path | why |
|---|---|
| `core/include/akseq/codec/gc/…`, `core/src/codec/gc/…` | codec |
| `core/include/akseq/config/driver.h` | `AkaoVersion::JAudio = 47` + catalogue row |
| `core/src/driver/…` | adapter + registration |
| `locales/en.txt`, `locales/ja.txt` | title key + sentences |
| `core/CMakeLists.txt`, `tests/CMakeLists.txt` | registration (deferred while another claim holds them) |
| `tests/gc_*.cpp` | synthetic fixtures + gate |
| `docs/194-…`, `docs/195-…`, `docs/README.md`, `docs/STATE.md`, `docs/driver-status.md` | documentation and status |


## Wave banks select the samples, not the bank's own wsysId field

Measured 2026-11-14 on Twilight Princess' `Z2Sound.baa` (and documented by the dusklight JAudio docs): the BAA
`ws ` chunk's first argument is a WAVE BANK id, and each `bnk ` chunk names the wave bank its IBNK bank belongs
to. TP uses 0 = sound effects (`Z2SeWave_*.aw`) and 1 = music (`Z2BgmWave_*.aw`). The banks split exactly:
ids 11/12/13 belong to wave bank 1 (music), ids 50..54 to wave bank 0 (sound effects). Instrument velocity
regions carry a local `wsysId` of 0 in every TP region - it is NOT a global wave-system id, so resolution must
use the BANK's wave-bank id (`GcBank::waveBankId`). Using the region field made music instruments play the
sound-effect samples; the fix moved resolution to the bank's wave bank and pinned it in `gc_codec`.
