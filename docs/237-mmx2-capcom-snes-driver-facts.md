# 237 — Mega Man X2 (Capcom SNES V3) driver fact sheet

Filled 2026-12-07 from `docs/237-mmx2-capcom-snes-driver.md`; evidence tags per `library/drivers/fact-sheet.md`.
Every factual cell cites the research doc section or the census command that reproduces it.

## 0. Header

| field | value |
|---|---|
| Family / music system | Capcom SNES sound driver, VGMTrans generation V3 ("Mega Man X, etc.") |
| Driver id(s) | `mmx2` |
| Direction | input |
| Date and author | 2026-12-07, glm:mmx2 |
| Kit version | Driver Kit v1 (2026-11-12) |
| Proposed catalogue status | `Current` (census 32/32, receipts below) |
| Research document | `docs/237-mmx2-capcom-snes-driver.md` |
| This fact sheet | `docs/237-mmx2-capcom-snes-driver-facts.md` |

## 1. Identity and hardware

| field | value | evidence |
|---|---|---|
| Stable id | `mmx2` | 237.0 |
| Game/system name | "SFC/SNES" | 237.1 |
| Release date | 1994-12 (Rockman X2, Capcom) | 237.0 |
| `AkaoVersion` enumerator | new `CapcomSnesV3 = 48`, family `None` (like NinSpcSpc700/SuzukiSnes), but `isSdspHardwareVersion` = **true** | driver.h precedent |
| Channel allocation | `OneToOne` (8 track pointers = 8 voices; per-voice PC cells `$00+X`/`$08+X`) | 237.7 `[V]` |
| Hardware voices (`budget.channels`) | 8 | 237.2 `[V]` |
| Hardware sample RAM | 65536 (`$0200-$FFFF` in use; echo at `$F000+`) | 237.2 `[V]` |
| Track ceiling | 8 | 237.4 `[V]` |
| Reverb/echo unit | S-DSP echo, present (`ESA $F0`, `EVOL $B0/$50`) | 237.7 `[V]` |
| Other laws | no velocity events (fixed velocity); no multisample per program (1 region/row) | 237.4/237.6 |
| Chip label | "S-DSP (Capcom V3)" | derived |

## 2. Container, detection and input shape

| field | value | evidence |
|---|---|---|
| `InputKind` | `RomImage` (primary) / `SpcSnapshot` (same parser) | 237.10 |
| `canRead` | ROM: LoROM, scan `$89:8000-$8B:FFFF` for 16-byte headers whose 8 BE pointers ≥ `$0200` and decode to end/revisit; SPC: anchors of §237.3 (bgm `$0DCF`, DSP init `$0451`, instr table `$39C8`) | 237.3/237.8 |
| Detection order | SNES family rows before it (FF4/FF5/FF6 AKAO, N-SPC, Suzuki, Lufia); MMX2's scan window does not overlap theirs | 237.8 |
| Load address / VMA | sequence block loads at ARAM `$0DD0` (the format's native VMA) | 237.2 `[V]` |
| Companion needs | none — one self-contained ROM image | 237.8 |
| One document | one validated sequence block (+ the shared bank) | 237.8 |
| Truncated container | named refusal `truncated track stream` (decode out of block) | S-IN-13 |

## 3. Evidence ledger

| # | fact | tag | source |
|---|---|---|---|
| 1 | header = 8 × u16 BE track pointers @ `$0DD0`, 0 = absent | `[V]` | 237.4 |
| 2 | opcode table §237.4 (24 command bytes + notes `$20-$FF`) | `[C-vgmtrans, receipt]` | 237.4/237.5 |
| 3 | notes: key/b>>5 length law, fixed velocity, gate = len×rate | `[C-vgmtrans, receipt]` | 237.4 |
| 4 | BPM = 78.125×(tempo/256); PPQN 48; T0 = 32768/tempo | `[V]` | 237.6 |
| 5 | slur = full length; duration rate 8.8 fixed | `[C-vgmtrans, receipt]` | 237.4 |
| 6 | loop = backward `$16` goto (25/32 songs); `$0E-$11` times=0 unobserved | `[V]` | 237.5 |
| 7 | raw S-DSP ADSR1/2/GAIN per instrument row | `[V]` | 237.6 |
| 8 | 17-pt volume / 22-pt pan curves, verbatim at `$0C6C`/`$0C7D` | `[V]` | 237.6 |
| 9 | LFO types 0/1/2/3; rate step 1000/16384 Hz | `[C-vgmtrans, receipt]` | 237.7 |
| 10 | 8 voices, 1:1 with tracks | `[V]` | 237.7 |
| 11 | instrument table @ `$39C8` (rows 0-41 shared; 42-47 per-song tail, blanks possible; Title carries 47 valid, corpus programs 0..47); DIR `$39`; pitch law `pitch = instrPitch × semTab[s] >> 12` (`$0D85`, C=`$10BE`) | `[V]` | 237.6/237.10a |
| 12 | SFX = ROM `$89:8C34+` cluster, same format, 27 one-shots — deferred | `[V]` decode | 237.5/237.9 |
| 13 | no name tables in the driver/ROM (evidence-based naming only) | `[V]` absence | 237.8 |

## 4. Model mapping

| model field | how it is filled | confidence |
|---|---|---|
| `Sequence` events | opcode + raw operands per tick, cover-once unfold | measured |
| `duration`/`key` | per §237.4 note law | receipt |
| tracks | 8 rows, absent pointers reported | measured |
| hub material | `HubSample` BRR (source encoding) + 42-row instrument map | D189-4 |
| `bankLabel` | "MMX2 shared bank ($39C8)" | structural |
| loop | backward-goto address → hub loop lane; none → report | measured |
| tempo points | `$05` fields → tick-keyed map | measured |
| effect lanes | volume/pan/echo on-off/modulation from the command stream | receipt |
| hub projection | `attachHubProjection`, BRR samples kept, echo-preset + SFX rows named "not projected" | D189-6 |
| model extensions | no per-note velocity (constant 127, reported); `instrumentModel` rows from the 42 | measured |

## 5. Capability obligations

| IF the source carries… | does it? | what the driver will do | standard |
|---|---|---|---|
| name/tag table | no | structural names ("MMX2 BGM nn"), reported | S-IN-02 |
| song list (ROM) | yes (scan) | rows in ROM order | S-IN-05/06 |
| SFX bank | yes (deferred) | empty tab + reported reason this round | S-IN-03 |
| instruments/samples identity | yes | 42-row map with SRCN/pitch/ADSR | S-IN-04 |
| loop point | yes | hub loop lane | S-IN-07 |
| measured timing laws | yes | §237.7 table | S-IN-08 |
| per-note velocity | no | constant, reported once | S-IN-12 |
| effects in use | yes | echo/vibrato/tremolo families | S-IN-11 |
| hardware identity | yes | S-DSP row | S-IN-10 |
| companion/library | no | — | S-01 |

## 6. Output side

Not a writer this round. Playback = existing S-DSP engine path (`isSdspHardwareVersion` true);
no `OutputForm`; the report states the session default target applies.

## 7. Target policy

| question | answer |
|---|---|
| same-id writer | none |
| default target | session default (per `kSourceOutputTargets`); report names it |
| what is lost re-targeting | per docs/77 family lines (SNES echo/pitch laws degrade on non-S-DSP targets) |
| source-native only | echo-preset values (`[?]`), SFX rows — both named in the report |

## 8. Fixtures and tests plan

| item | plan |
|---|---|
| User corpus | `MMX2SNES/` (gitignored): 32 `.spc` + `.sfc`; census 32/32 |
| Synthetic fixture | committed: a minimal hand-built V3 sequence (header + one track: tempo, program, note, pan, goto-loop, end) + 2 instrument rows + BRR sample; reader must decode it identically |
| Refusal fixtures | truncated track stream; null header; bad SRCN |
| Determinism | read twice, byte-equal events |
| Catalogue test | fixture-gated corpus census via `tools/mmx2_spc_census.py` output count |
| ctest target | `gate_mmx2` (`tests/mmx2_spc.cpp`), `SKIP_RETURN_CODE` when `MMX2SNES/` absent |

## 9. Status decision

`Current`: the whole 32-song corpus imports with 0 unknown events, the tables the laws depend on are
verbatim in the driver (`[V]`), and every `[C]` cell carries its receipt (VGMTrans transplant +
corpus decode). `[GATE]`: census + synthetic-fixture gate. `[RECEIPT]`: opcode-table transplant,
note/gate law, LFO units, instrument pitch model. `[REVIEW]`: echo presets, SFX cluster.

## 10. Open facts

| # | open item | blocks `Current`? | plan |
|---|---|---|---|
| 1 | echoParam preset table | no (named refusal) | locate via emulator once a snapshot runs or the `$FF` page is reconstructed |
| 2 | repeat-slot runtime semantics | no (reader is cover-once) | needed only for exact nested-slot replay |
| 3 | SFX cluster rows | no (reported empty) | second increment: decode 27 one-shots as `SongKind::SoundEffect` |
| 4 | 65816 upload table | no | only if the game's own song ordering matters |
| 5 | owner's decomp link | no | fold labels in when supplied |

## 11. Write scope

| path | why |
|---|---|
| `core/include/akseq/codec/snes/mmx2_spc.h`, `core/src/codec/snes/mmx2_spc.cpp` | codec (ARAM + ROM reader, V3 parser) |
| `core/include/akseq/config/driver.h` | `CapcomSnesV3 = 48` + catalogue row |
| `core/src/driver/builtin_inputs.cpp` | adapter registration |
| `locales/en.txt`, `locales/ja.txt` | title key |
| `core/CMakeLists.txt`, `tests/CMakeLists.txt` | registration |
| `tests/mmx2_spc.cpp` | the gate |
| `docs/237-*.md`, `docs/README.md`, `docs/driver-status.md` | documentation |
| `tools/mmx2_spc_census.py` | census tool (R3) |
