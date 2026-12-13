# 238 — Mega Man X (Capcom SNES V3) driver fact sheet

Filled 2026-12-12 from `docs/238-mmx1-capcom-snes-driver.md`; evidence tags per
`library/drivers/fact-sheet.md`. Every factual cell cites the research doc section or the gate
that reproduces it.

## 0. Header

| field | value |
|---|---|
| Family / music system | Capcom SNES sound driver, VGMTrans generation V3 ("Mega Man X, etc.") |
| Driver id | `mmx1` |
| Direction | input |
| Date and author | 2026-12-12, deepseek-flash:lead |
| Kit version | Driver Kit v1 (2026-11-12) |
| Proposed catalogue status | `Current` (35/35 snapshots, 33/33 ROM parity) |
| Research document | `docs/238-mmx1-capcom-snes-driver.md` |
| This fact sheet | `docs/238-mmx1-capcom-snes-driver-facts.md` |

## 1. Identity and hardware

| field | value | evidence |
|---|---|---|
| Stable id | `mmx1` | 238.0 |
| Game/system | Mega Man X (Rockman X), SFC/SNES, 1993-12-17 | 238.0 |
| `AkaoVersion` enumerator | `CapcomSnesV3 = 48`, family `None`, `isSdspHardwareVersion` true | driver.h |
| Channel allocation | `OneToOne` (8 track pointers = 8 voices) | 238.2 |
| Hardware voices | 8 | 238.2 |
| Hardware sample RAM | 65536 (`$0200-$FFFF`; echo at `$E8` page) | 238.2 |
| Track ceiling | 8 | 238.2 |
| Reverb/echo | S-DSP echo (`$0D` EFB, `$7D` EDL, `$6D` ESA, FIR sets at `$0B20`) | 238.6 |
| Other laws | no velocity events; one region per program | 238.1/238.6 |

## 2. Container, detection and input shape

| field | value | evidence |
|---|---|---|
| `InputKind` | `RomImage` (primary) / `SpcSnapshot` (same parser) | 238.3 |
| `canRead` | ROM: scan banks `$8A-$8B` for 8-pointer headers with first `$0DC0`, validate by decoding every track; SPC: anchors `$0DAF` (`$059F`), DSP init `$0451`, instrument table `$47AC`, DIR `$47` | 238.2/238.3 |
| Detection order | before the generic FF4/FF5 probes; MMX2's `$0DCF` anchor and MMX1's `$0DAF` anchor do not overlap | 238.2 |
| Load address / VMA | sequence block at ARAM `$0DB0`; bank at `$4700/$47AC/$48AE` | 238.2 |
| Companion needs | none — one self-contained ROM image, or one snapshot | 238.3 |
| One document | one validated sequence block (+ shared bank) | 238.3 |
| Truncated container | named refusal from the track decoder (`never reached end or loop`) | gate |

## 3. Evidence ledger

| # | fact | tag | source |
|---|---|---|---|
| 1 | header = 8 × u16 BE track pointers at `$0DB0`, 0 = absent | `[V]` | 238.2 |
| 2 | opcode/note laws are MMX2's, byte-identical tables at shifted addresses | `[V]` | 238.1 |
| 3 | instrument table `$47AC`, 43 rows; DIR page `$47`; BRR `$48AE` | `[V]` | 238.2 |
| 4 | BPM = 78.125×(tempo/256), PPQN 48 | `[V]` | 238.6 |
| 5 | 33 song blocks in `$8A-$8B`; all 8 tracks end or loop | `[V]` | 238.3 |
| 6 | packed bank at `0x4B652/0x4B6FE/0x4B800`; BRR 0x7980 bytes | `[V]` | 238.3 |
| 7 | DIR is non-monotonic (entries 37-41 alias, 42 one-shot) | `[V]` | 238.2 |
| 8 | resident SFX table `$1C02`, 164 BE pointers, 162 shaped blocks | `[V]` | 238.4 |
| 9 | SFX block = `[priority][8 BE pointers]`, unused at `$17` bytes | `[V]` | 238.4 |
| 10 | programs 0-36 used by the corpus; no per-song row tail | `[V]` | 238.2 |
| 11 | every one of 33 headers matches an SPC snapshot header | `[V]` | 238.5 |
| 12 | echo from the snapshot's DSP registers; boot constants on the ROM route | `[V]`/`[?]` preset layout | 238.6 |

## 4. Model mapping

| model field | how it is filled | confidence |
|---|---|---|
| `Sequence` events | shared Capcom decoder (opcodes, notes, jumps) | measured |
| `duration`/`key` | MMX2 note laws | receipt |
| tracks | 8 rows, absent pointers reported | measured |
| hub material | BRR + 43-row instrument map | D189-4 |
| `bankLabel` | "MMX1 sample bank (43 rows)" | structural |
| loop | backward goto → hub loop lane | measured |
| tempo points | `$05` fields → tick-keyed map | measured |
| effect lanes | volume/pan/echo/LFO from the command stream | receipt |
| names | SPC rip header → title; "Song N" / "SFX N" fallback | 238.5 |
| model extensions | constant velocity 127, reported | 238.6 |

## 5. Capability obligations

| IF the source carries… | does it? | what the driver will do | standard |
|---|---|---|---|
| name/tag table | via the SPC rip | named rows; structural fallback | S-IN-02 |
| song list (ROM) | yes (scan) | 33 named rows in ROM order | S-IN-05/06 |
| SFX bank | yes | 162 rows, same decode path | S-IN-03 |
| instruments/samples identity | yes | 43-row map with SRCN/pitch/ADSR | S-IN-04 |
| loop point | yes | hub loop lane | S-IN-07 |
| measured timing laws | yes | shared MMX2 laws | S-IN-08 |
| per-note velocity | no | constant 127, reported once | S-IN-12 |
| effects in use | yes | echo/vibrato/tremolo + the shared LFO rate and `$0D` portamento/pitch tabs | S-IN-11 |
| hardware identity | yes | S-DSP row | S-IN-10 |
| companion/library | no | — | S-01 |

## 6. Output side

Not a writer. Playback = the existing S-DSP engine path; ONE pending stub, `capcomv3`, is the
family's target for MMX1/MMX2/MMX3 (never ff7). No `OutputForm`.

## 7. Target policy

| question | answer |
|---|---|
| same-id writer | none (one `capcomv3` pending stub for the family) |
| default target | `capcomv3` via `kSourceOutputTargets` for `mmx1`/`mmx2` |
| what is lost re-targeting | SNES echo/pitch laws degrade on non-S-DSP targets |
| source-native only | echo preset details, SFX event names |
| per-game targets | none; the X1/X2 stubs were removed 2026-12-12 |

## 8. Fixtures and tests plan

| item | plan |
|---|---|
| User corpus | `MMX1SNES/` (gitignored): 35 `.spc` + `.sfc`; 35/35 |
| Synthetic fixture | committed: minimal V3 image with anchor/tables/bank/loop; reader decodes identically |
| Determinism | decode twice, equal notes/length/loop |
| Catalogue test | `tests/mmx1_spc.cpp` (`gate_mmx1`), `SKIP_RETURN_CODE` when the folder is absent |
| ROM parity | every distinct block's synthesised snapshot decodes identically to its SPC |

## 9. Status decision

`Current`: 35/35 snapshots probe and decode, 35/35 headers map to ROM blocks, 33/33 distinct
blocks pass ROM-vs-SPC parity (note count, length, loop), the cartridge bank and 162 SFX
blocks are located structurally, and the app opens SPC, ROM music and SFX rows. `[REVIEW]`:
echo preset record layout, SFX event names, the two filtered table entries.

## 10. Open facts

| # | open item | blocks `Current`? | plan |
|---|---|---|---|
| 1 | echo preset record layout at `$0DA0` | no (DSP state is exact) | disassemble the `$1B` handler |
| 2 | SFX event names | no (structural names) | ROM 65816 trigger table |
| 3 | two filtered SFX entries | no | inspect the 164 pointers |
| 4 | ROM echo without a snapshot | no (boot constants) | execute the song's `$1B` setup |

## 11. Write scope

| path | why |
|---|---|
| `core/include/akseq/codec/snes/mmx1_spc.h`, `core/src/codec/snes/mmx1_spc.cpp` | codec |
| `core/src/codec/snes/capcom_track_decoder.h`, `mmx2_spc.cpp` | shared decoder |
| `core/include/akseq/config/driver.h`, `core/src/config/instrument_standard.cpp` | catalogue/profile |
| `core/src/driver/builtin_outputs.cpp` | pending output stub |
| `core/src/play/sdsp_engine.cpp` | Capcom engine laws |
| `ui/shell.cpp`, `ui/shell.h` | probe/open/preview/list |
| `tests/mmx1_spc.cpp`, `tests/CMakeLists.txt`, `core/CMakeLists.txt` | gate |
| `locales/en.txt`, `locales/ja.txt` | title |
| `docs/238-*.md`, `docs/README.md`, `docs/driver-status.md` | documentation |
