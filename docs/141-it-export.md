# 141 — Impulse Tracker (.it) export: the output writer

**Status:** landed 2026-10-24 with the `.it` input+output round; corrected the same day after the Lead's
`ittool --roundtrip` found the velocity/volume conflation and the loop-padding note duplicates (both fixed and
regression-tested, §3.4/§3.6/§7.4). `core/include/akseq/codec/it/it_write.h`,
`core/src/codec/it/it_write.cpp`, `tests/it_write.cpp`. Acceptance: `pwsh -File tools\devbuild.ps1 -Target
it_write -Test "^it_write$"` is green (**444 checks**; parser round-trip, import→export→import regressions and
the 5-module `I:/music work` corpus pass-through). This is the implementation record and the encode law; the
container FORMAT is docs/139, the canonical import is docs/140, the sample/instrument direction is docs/142.

**CORRECTED 2026-12-01 (AGENTS.md §16):** §4.1, §5.2, §5.3 and §6.3 were revised against the code as of this
date — the export takes the bank's native PCM rows where the source published them (not the PSX row), one IT
instrument per the bank's DECLARED grouping, and each instrument's volume envelope from the bank's ADSR
register or, where that register is the bake's transparent pair, from the session hub's ADSR lane. The
measurements of 2026-10-24 in §7 are unchanged; docs/229 §229.2/§229.5 and docs/233 §233.6/§233.9 carry the
evidence.

**Scope.** One direction: `codec::akao::Sequence` + `play::AkaoBank` (+ optional `config::InstrumentModel` and
`edit::NoteVelocities`) → a valid IT 2.14/2.15 module. The input side (`.it` → model) is another workstream and
is not described here except where the two meet (the note-off, loop and volume conventions the importer and
this writer share).

**Out of scope / owned elsewhere:** the driver registry row and the shell's Save/Export wiring (Lead:
`config/driver.h`, `driver/builtin_outputs.cpp`, `tools/ittool`); the `.it` sample import into the bank
(`it_bank.h`); the import semantics (`it_import.h`). The writer never touches files: the shell owns I/O
(docs/83 §2, the drivers-only-bytes rule).

**Evidence tags**, as in docs/121: **[M]** measured by the test named beside it, **[C]** code/format read,
**[D]** a decision with its reason, **[U]** unresolved.

## 0. Sources and conventions

| source | what it establishes |
|---|---|
| ITTECH.TXT (Jeffrey Lim, IT 2.14p5) — read from the schismtracker wiki copy `<https://github.com/schismtracker/schismtracker/wiki/ITTECH.TXT>` | file header, order list, offset tables, pattern cell packing, sample/instrument header layouts, envelope layout, volume column, effect letters. Every field this writer emits is traced to it. |
| OpenMPT `soundlib/ITTools.h` (`<https://browse.dgit.debian.org/libopenmpt.git/tree/soundlib/ITTools.h>`) | the same layout as C++ structs with explicit widths. Used to CONFIRM what ITTECH.TXT draws as a hex diagram: the instrument is 554 bytes with `filename[13]`, `trkvers`/`nos` and a 4-byte dummy tail; the sample header is 80 bytes with `filename[13]`; the four bytes after the pitch envelope are padding, not autovibrato. |
| Independent writer `I:\music work\spc\it2amk\pyIT.py` | read for the ORDER sections are written in and for a second opinion on the header defaults. Nothing copied: its pattern packer writes last-value masks; this writer writes every mask explicitly (a deliberate correctness-over-size choice, §3.2). |
| `play::buildExpandedTimeline`, `edit::loopRegions`, `edit::bpmForPeriod`, `chip::spu::decodeBlock`, `AkaoBank::pitchFor`/`rateTuningShift` | the project's own laws, reused rather than re-derived: the music timeline, the canonical loop pair, the model's tempo conversion, the PSX ADPCM decoder, and the pitch law the C-5 rate is derived from. |
| `core/include/akseq/codec/it/it_bank.h` | the ONE IT-note ↔ model-key mapping (`kItNoteModelKeyOffset = 12`, `modelKeyForItNote`, `itNoteForModelKey`). This header does not declare a second copy. |

**Live check before this document was written.** The scratch fixture was linked against the parser teammate's
`readItFile` and re-read: magic/order/instrument/sample/pattern counts, sample length/loop/C-5 and instrument
keyboard map all match (§7). The whole test target also round-trips five real corpus modules through the
parser (§7.3).

## 1. The API

Two stages plus one convenience call, in `codec::it` (all failures are `base::Result`, errors are
`Code::UnsupportedValue` for a format ceiling and `Code::CorruptHeader` for an impossible module):

```
Result<Module>                     moduleFromSong(const Sequence&, const AkaoBank&,
                                                  const InstrumentModel* = nullptr,
                                                  const NoteVelocities* = nullptr,
                                                  const WriteOptions& = {},
                                                  ExportReport* = nullptr);
Result<std::vector<std::uint8_t>>  writeItFile(const Module&, std::vector<std::string>* diag = nullptr);
Result<std::vector<std::uint8_t>>  exportItFile(... same inputs ..., ExportReport* = nullptr);
```

* **Stage 1 is the semantic half.** It expands counted loops into the timeline the Player actually renders,
  derives the tempo map, chooses the speed, decodes every articulation's ADPCM run, rebuilds the instrument
  keyboard maps and places cells. Everything it cannot represent is counted and named in
  `ExportReport::diagnostics`; it does not fail for an approximation.
* **Stage 2 is a pure container serialiser.** It sanitises every bounded field and writes the layout. It also
  round-trips a PARSED module faithfully (envelopes included) — that is what the corpus pass-through exercises.
  `exportItFile` is exactly stage 1 followed by stage 2, with the file size filled into the report.
* **`WriteOptions`** exposes the song name/message (the canonical model carries neither), the default BPM
  (120, matching `PlayerOptions::defaultBpm`), rows per pattern (64), and the format ceilings as clampable
  values. `writeNoteOffs` lets a caller suppress the reconstructed note-off cells (§3.5).
* **`ExportReport`** carries the chosen timing (ppqn, speed, tick scale, initial tempo, total rows), the
  measured quantisation error, all cell counts, the loop row, the sample-data size, and the diagnostic list.
  `ExportReport.ok`/`error` state the outcome; a success with non-empty diagnostics is the normal case.

## 2. The timing law (this is what makes an export sound like the song)

### 2.1 The derivation

An IT tick lasts **2.5 / IT_tempo** seconds, and 24 ticks make a beat (ITTECH.TXT, and the tracker's own
tempo display). The model's tick at ppqn `P` and tempo `B` lasts **60 / (P·B)** seconds. So one IT tick is
exactly `m` model ticks when

```
row = S IT ticks = S·m model ticks,  row seconds = S·2.5/IT_tempo  and  S·m·60/(P·B)
  =>  IT_tempo = 2.5·P·B / (60·m) = P·B / (24·m)                                     (m = 1 normally)
```

`m = 1` is the default: one IT tick per model tick, and the IT tempo field carries `P·B/24`. Consequences, all
measured or immediate:

* an imported `.it` arrives with `ppqn = 24` (the importer's law, docs/140), so **IT tempo == BPM** and the
  song round-trips to its own tempo [D/M: `checkTuningLaws`, `testFixtureExport`];
* an FF7-shaped song has `ppqn = 48`, so it writes **IT tempo = 2 · BPM** — a 120 BPM song gets `T=240`, which
  is the same musical speed, not a double-speed export [M: `testTempoLawAtPpqn48` — header byte 0x33 = 240];
* `m > 1` happens only when `P·B/24` exceeds IT's ceiling of 255. The tick is then made `m` model ticks long
  (`tickScale`) and the tempo field falls by the same factor. A 200 BPM ppqn-48 song would want 400; it writes
  `T=200` with `tickScale=2` and plays at exactly 200 BPM [M: `testTickScaleForFastTempo`];
* the IT tempo field is a whole number in 32..255, so a fractional BPM is rounded and a BPM below
  32·24/P is clamped. Both are counted (`tempoRounded`, `tempoClamped`) [D: clamps at both ends are stated in
  the report; no silent timing error].

### 2.2 Speed choice and quantisation

A song of `T` model ticks needs `T / (S·m)` rows. The writer picks the **smallest** speed `S` from
`{1,2,3,4,6,8,12}` whose row count fits `maxPatterns × rowsPerPattern` (240 × 64 = 15,360 rows by default;
`maxOrders - 1` patterns, since the order list needs its end marker). Smallest is the right rule twice over:
it is the finest event resolution and it minimises the quantisation error. This is the same list and the same
"smallest that fits" rule the FF8/FF9 writer uses (docs/83).

Every event's row is `round(tick / (S·m))`; the largest `|row·(S·m) − tick|` over the placed events is
`ExportReport::quantiseErrorTicks`, and the same figure is converted to milliseconds at the opening tempo
(`quantiseErrorMs`). At speed 1 every integral tick lands exactly (error 0) [M: fixture]. A 20,001-tick song
must use speed 2, and the odd tick then rounds by 1 tick [M: `testSpeedChoiceAndQuantisation`].

If the song does not fit even at `S=12`, it is **truncated** at the budget, `ExportReport.truncated` is set,
and the diagnostic names the first tick not written. A clipped file the user can hear and an explicit report is
considered better than no export; 240 patterns at 12 ticks/row covers 184,320 model ticks (≈1,024 seconds at
24 ppqn/120 BPM) [D/M: `testTruncation` writes exactly 240 patterns and drops the beyond-budget note].

### 2.2a Why the written module has more patterns than the source

A source tracker pattern is 64 ROWS, and an IT row at speed `S` covers `S` ticks; the writer chooses `S` for
row budget and resolution, not to reproduce the source's row grouping. An imported `.it` arrives at
`ppqn = 24`, speed-1-equivalent ticks, so a 58-second song at the source's tempo is ~9,600 model ticks and the
writer MUST place one row per tick at `S = 1` — that is 150 patterns where the source had 62. The export is
therefore longer in PATTERNS but identical in TIME: pattern boundaries are a storage detail, the order list
plays them back to back, and the tempo law keeps each row's duration exact (measured: `turittl` 62 source
patterns → 151 written, both 24 ppqn, tempo 180, quantise error 0 ticks; `ff6_troian` 12 → 59). A caller that
wants the source's grouping back is asking for a different (lossy) remap of the music onto 64-row blocks, not
for correctness; docs/140 owns that decision on the import side.

### 2.3 Tempo changes

The model's `0xE8 Tempo` operand is a 16-bit SPU period, not a BPM; the writer converts it with
`edit::bpmForPeriod` — the same law the Player's tempo map and the editor use — and rejects a value outside the
Player's 20..400 plausibility window. The LAST event at tick 0 becomes the header tempo; every later distinct
BPM becomes a `Txx` cell at its row, on the first pattern channel whose effect column is free [M:
`testTempoChangeCell`: 60 BPM change → `T60` on row 24]. A tempo change that cannot be placed (every channel
busy on that row) is counted, not dropped silently.

## 3. Patterns

### 3.1 Layout

Patterns are 64 rows (the format's norm and what a null pattern offset means) except a shorter final pattern,
which carries only the rows that exist. Every pattern is numbered 0..N-1 and the order list is
`0,1,…,N-1, 255` (`---` end). A pattern with no cells and 64 rows is written with offset **0**, the format's
"empty pattern slot" (smaller and unambiguous); a short empty pattern is written with its rows instead so the
row count survives a re-read. `Pattern::channels` is the highest channel the pattern addresses, as a tracker
would show it.

### 3.2 The cell stream, and why every mask is explicit

ITTECH.TXT's S3M-style packing: a row is a run of channel entries terminated by a zero **channel byte**; a
channel byte with bit 7 set is followed by a **mask**; mask bits 1/2/4/8 mean note / instrument / volume /
effect+parameter bytes follow, and bits 16/32/64/128 mean "repeat that channel's last value".

This writer emits only the explicit form — bit 7 set on every entry and a mask every time — and never sets a
repeat bit. It is a few bytes larger than the clever version and it cannot depend on a reader's mask memory.
`tests/it_write.cpp` pins the first row of the fixture byte for byte, so a structural change moves a check:

```
81 07 3C 01 40  82 0C 32 18 00  00
|  |  |  |  |   |  |  |  |  |   +-- end of row
|  |  |  |  |   |  |  |  |  +------ Xxx param 0 (pan left -> 0 of 255)
|  |  |  |  |   |  |  |  +--------- Xxx (effect 24) Set Panning
|  |  |  |  |   |  |  +------------ volume column 50 (model Volume 100)
|  |  |  |  |   |  +--------------- mask 0x0C = volume + effect
|  |  |  |  |   +------------------ channel 2 (track 1), new mask
|  |  |  |  +---------------------- volume column 64 (full)
|  |  |  +------------------------- instrument 1
|  |  +---------------------------- note 60 = C-5 (model key 72 - 12)
|  +------------------------------- mask 0x07 = note + instrument + volume
+---------------------------------- channel 1 (track 0), new mask
```

### 3.3 Note mapping

`IT note = model key − 12` (`kItNoteModelKeyOffset`, it_bank.h), clamped into IT's C-0..B-9 (0..119). An FF7
middle-C key 72 is IT note 60, which is exactly the "C-5" that `C5Speed` is stated at — that identity is what
makes the sample pitch law in §4.2 exact. A key that clamps is counted (`ExportReport` + a diagnostic). Ties
and rests emit no cell: IT notes last until the next note/off, and a tie only extends the previous note.

### 3.4 Level automation vs per-note velocity — two concepts, one IT byte

This is the round's central mapping decision, and getting it wrong was MEASURED: the first version folded the
sequence's effective level (`0xA3 Volume × 0xA8 Expression`) into every note row's Set Volume cell. An importer
reasonably reads that cell as the note's VELOCITY too (`it_import`: Set Volume → `noteVolume` AND →
`NoteVelocities`), so on re-import every baked amplitude automation became a velocity entry — ff6_troian
312 → 699, smw_airship 253 → 1375, turittl 2943 → 4809. The two meanings are now kept apart:

* **When a `NoteVelocities` table is supplied** (the `.it` import path, where the model really has per-note
  velocity data): a note row's volume column carries ONLY the velocity,
  `Set Volume = round(velocity · 64 / 127)` — the inverse of `it_import`'s `velocityForVolumeColumn` — and a
  default (127) note leaves the column empty. Measured after the fix: 312 → 312, 253 → 253, 2947 → 2947, and
  the table's size is asserted unchanged by `testVelocityThroughImport`.
* **When no table is supplied** (the FF7-shaped export, where the model's only per-note amplitude IS the
  Volume/Expression level): the note row carries the effective level, `round(level · 64 / 127)`. It must go on
  the note row because IT's channel-volume state does not survive an instrument change (the importer's
  `installInstrument` resets it to the sample default), so a preceding automation row could not carry it in.
* **Level automation is always written at its own tick** as a Set Volume cell, never folded into a note row:
  `0xA3`/`0xA8` events and the `0xA9` expression fade. The fade is expanded to one cell per row it covers with
  the Player's own `value = start + (target − start)·s/steps` law (`steps = clamp(length, 1, 64)`) — a ceiling
  on resolution, not a change of curve, because IT has no "fade to" command.
* **Pan**: `0xAA` becomes `Xxx` with `param = model_pan · 2` (0..127 → 0..254, centre 64 → 128), and `0xAB
  PanFade` expands like the volume fade. When a row's effect column is already used by another effect, pan
  falls back to the volume column's Pan command (128..192, centre 160) and the count is reported.

`testVelocityThroughImport` is the regression for this: a synthetic module with a Set Volume velocity of 32 on
one note and a baked level ramp around it must import with ONE velocity entry, and after write → read → import
the entry must still be 32 — not the level.

### 3.4a Instrument selection: the program is the selector, the keyboard map is a source artifact

The canonical model's only per-note sound selector is the `0xA1` program; `AkaoBank::articulationForProgram` is
what every Player path resolves it through, and it-import emits one program per note (its bank `programMap` is
1:1 with the articulation ladder). An IT instrument, by contrast, is a source KEYBOARD MAP (transpose, key
splits, many samples) and that map CANNOT be inverted from the model: the model keeps the note's absolute key
and the program, and `InstrumentRegion` has no transposition field (`it_bank.h` says the authoritative played
pitch lives in `ItInstrumentInfo`, which the model does not carry).

So the writer prefers the model's own instrument (its name and map survive), proves its entry for the written
key names the program's articulation, fills an unassigned key in (a transposed map's blank), and appends a
synthesised 1:1 instrument only when two programs need different samples at the same instrument+key. The
cascade is counted (`keyboardRemaps`, `fallbackInstruments`). Measured consequence: turittl's transposing maps
(the class that cost 77 notes) now round-trips 5600 → 5600 notes with its 47 instrument headers intact.

### 3.5 Note offs: reconstructing lengths the format cannot store

IT has no duration field: a note sounds until the next note on its channel or a note-off. The canonical model's
notes do have a sounding length — `audibleTicksOfNote` (the written span minus the driver's two-tick cut, plus
every tie), and that is what the writer uses. For each note it emits a cell at `round((tick + length)/(S·m))`:

* a `===` **Note Off** (255) when the row is after the note's own row and no note occupies that row;
* a `^^^` **Note Cut** (254) when an instantaneous `0xB2 ReleaseRate` command sits at the note's end — that is
  how the importer bakes an IT `^^^` into a playable sequence (docs/140);
* nothing when the next note starts on the same row: IT cuts the old note anyway.

`~~~` **Note Fade** (253) is never invented: IT's fade is an envelope behaviour, and the canonical model bakes
a fade as a volume ramp instead. The 253/254/255 byte class therefore does not round-trip byte-for-byte; the
duration and count do (documented tolerance, §6.2).

### 3.6 The song loop: `Bxx` (+ `Cxx`)

The canonical model states a song loop as `0xC8 LoopStart` … `0xCA LoopAgain` (the NDS importer's convention;
`it-import` emits the same pair for an IT `Bxx`). `edit::loopRegions` reports it as an **uncounted** region, and
the writer places, on the row containing the LoopAgain tick:

* `Bxx` = position jump to the order containing the LoopStart tick, and
* `Cxx` = pattern break to the row inside that pattern, when the loop does not start on a row boundary.

Both are placed on free effect columns (possibly two different channels on the same row) and
`ExportReport.looped`/`loopRow` say what happened [M: `testLoopJump` — the fixture's C8@0 / CA@48 writes
`B00` on row 48].

**Counted** `0xC9 LoopUntil` regions are already unrolled into the expanded timeline this writer walks (that is
the timeline the Player renders), so they are written as the expanded music and reported: an IT row cannot
state a repeat count. Playback is identical; the repeat count is not preserved as a number.

**ONE PASS, NOT THE PLAYER'S PADDING.** `buildExpandedTimeline` is the Player's walk and it PADS an infinite
track to the song's longest track by repeating its body — and the repeat starts AT the LoopAgain tick, so the
body's first event lands exactly on the loop end. Writing that timeline verbatim invented one extra note at
the loop-end row of every looping track: measured +6 notes on ff6_troian and +6 on smw_airship (the Lead's
`ittool --roundtrip`). The writer therefore walks a looping track's MODEL events — already exactly one pass —
and stops at its own LoopAgain tick (inclusive: a note on that row still sounds before the jump); a track that
also carries a counted loop inside it needs the expansion and is cut one tick before its loop end, reported.
After the fix both files round-trip with identical note counts.

### 3.7 Slur: `G FF` glide targets (0xCC SlurOn / 0xCD SlurOff)

The AKAO slur retunes the sounding voice instead of re-attacking it. In a tracker the same statement is
`Gxx` (tone portamento) on the TARGET note: the cell names the note, the effect glides the running sample to it,
and no instrument column is written (an instrument column would re-key the sample). So, while the model's
`0xCC SlurOn` is in force, the FIRST note of the run attacks normally and every later note becomes
`G FF` — IT's fastest glide — with its instrument column omitted. No `===` is placed between two slur notes
(the glide must not be cut two ticks early); the run's last note still gets its normal off. Counts:
`ExportReport::glideCells` and `glideApproximations` (a program change inside the run cannot glide — the sample
must change — and a row whose effect column is already taken keeps its other effect; both are named in the
diagnostics). [M: `testSlurGlide` — second note's row has effect 7 (`G`), param `0xFF`, no instrument, and no
note-off between the two notes.]

## 4. Samples

### 4.1 Decoding the bank's PSX ADPCM

One IT sample per bank articulation — the user's "all samples in the sample list" round-trip. **The bank's
native rows win where the source published them:** `AkaoBank::sourcePcm` is the source-domain PCM and the loop
points a bake or an IT import states BESIDE its PSX row, and `decodeArticulationRun` writes those frames and
loop points (docs/227 §2, docs/233 §233.9) — so a GameCube/Wii, SNES-auto or `.it` bank reaches the module
without a second 4-bit quantisation, and the PSX-ADPCM row exists for the PSX/SPU target rather than for this
export. Only an articulation with no native row falls back to the PSX row, where the writer decodes the 16-byte
PSX ADPCM blocks with the project's own `chip::spu::decodeBlock`
(the same decoder the Player and the SF2 exporter use) and bounds the run by

* the articulation's **end-flagged block** (END is bit 0 of the block's flags byte; the hardware stops there),
* never past the **next articulation's start** in the same collection or the **section's end** — so a malformed
  or unbounded run cannot read another sample's bytes.

The loop comes from the SPU addresses, not from a length field: `loopBytes = spuLoop − spuStart`, rounded down
to the 16-byte block grid and converted with 28 samples per block. A final block with END set and **REPEAT**
clear is an End+Mute one-shot and gets no IT loop [C: ITTECH.TXT sample flags; `chip/spu_adpcm.h`]. The start of
a sample is never assumed 0: the articulation's own `spuStart` is the offset.

Measured on the fixture (synthesized two-block run, block 1 = END|REPEAT, `spuLoop` = block 1's address):
56 decoded frames, `loopBegin = 28`, `loopEnd = 56`, `looped` set [M: `checkFixtureHeader`, exact byte offsets
and values]. A run that hits the writer's 4,194,304-sample ceiling is clipped and counted.

**Which BANK the writer is handed, which is the law's real subject.** A target that can take PCM exports from
the central format's own material: `hubMaterialBankForExport` (`ui/shell.cpp`) builds the bank from the session
`hub::HubScore` plus its native material through `bakeHubMaterialToAkaoBank`, so the export cannot re-resolve a
region the way the PSX bake does (AGENTS.md §16, docs/233). The selected bake stays for the PSX/SPU target,
which is the only target that needs the fallback encoding. With no hub material in the session the request
falls back to `playback_.sharedBank()` and the report says so by name rather than exporting silence.

### 4.2 The tuning law (C5Speed), and why `storedRateHz` is NOT multiplied in

IT plays a sample at `C5Speed · 2^((note − 60)/12)`. The model's pitch law is `AkaoBank::pitchFor`:

```
playedRate(K) = storedRate · 2^((K − unityKey)/12 + fineTuneCents/1200)
```

so with the note mapping of §3.3 (IT note 60 == model key 72) the C-5 rate IT must see is

```
C5Speed = 44100 · 2^((72 − unityKey)/12 + fineTuneCents/1200)          (clamped to 1..9,999,999)
```

where 44100 is `play::kPitchRegisterRate` (`chip/spu_pitch.h`: register 0x1000 = one source sample per output
sample at the chip's clock). **`storedRateHz` is deliberately not a term.** The bank builders fold the
difference between a row's stored rate and 44100 into `unityKey`/`fineTuneCents` via
`play::rateTuningShift` (e.g. `buildFf4Bank`, `buildFf6Bank`, `nds_bank`), so the two tuning fields already
describe the PCM's own rate; multiplying `storedRateHz` in as well would apply the same shift twice and detune
the sample by that amount. A test pins this: a folded 32 kHz row (`unityKey = 72 − (−6) = 78`,
`fineTuneCents = 46`) computes 32,022 Hz — within 100 Hz of 32,000 [M: `checkTuningLaws`].

The 1:1 keyboard map then has the right pitch relationship, not merely a convenient one: at written key `n`
(IT note `n`) the playback rate is `C5Speed · 2^((n−60)/12) = storedRate · 2^((n+12−unityKey)/12 + fine/1200)`,
which is model key `n+12`'s model rate.

### 4.3 Storage

Every sample is written **uncompressed, signed 16-bit PCM** (sample header flag bit 1, `Cvt = 1`), mono unless
the Module's sample says stereo (interleaved, flag bit 2 — kept for a parsed module; a model-built module is
always mono because a bank articulation is). Sample names are the model's sample name, else the bank's
articulation name, else `Sample N`. Default volume 64, global volume 64, default pan "not used" (0) — the pan
the music hears is the sequence's `Xxx` cells, not a header default. The sample's own vibrato bytes are written
from the Module (a parsed module keeps them; a model-built one has zeroes, because IT's auto-vibrato is a
SAMPLE-header property and the model's vibrato is an event the writer already emits as `Hxy`, §5.3).

Size consequence of always writing 16-bit uncompressed: a compressed corpus module grows (§7.3:
`compare.it` 516,450 → 788,579 bytes). That is the deliberate trade: the output must open in any tracker, and
reproducing IT 2.14/2.15 compression is a later optimisation with its own tests, not part of "valid output".

## 5. Instruments

### 5.1 With an `InstrumentModel` (the `.it` import path)

Every model instrument becomes one 554-byte `IMPI` header, in model order, so the instrument LIST and count
survive (measured: ff6_troian 6 → 6, smw_airship 19 → 19, turittl 47 → 47). The pattern's instrument column is
NOT simply "model instrument N" — the canonical model selects sound by PROGRAM, not by IT instrument identity,
so the selected instrument is proven to carry the program's articulation at the written key (§3.4a). When the
source keyboard map is a plain 1:1 map the model instrument is used directly; an unassigned key is filled in;
a genuine conflict appends a synthesised 1:1 instrument and is counted.

The keyboard map is rebuilt from the instrument's own data instead of invented:

* a **kit** (`drumRecords`): the record for the written model key provides the sample; every entry is a 1:1
  note/key map (the note column already carries the absolute pitch, so a keyboard transpose would apply the
  record's pitch twice). `drumRecordForKey` applies the FF7 twelve-record `24 + key % 12` rule, so both kit
  shapes work.
* a **region map** (`regions`): the first region whose `[lowKey, highKey]` contains the written key's model key
  provides the sample; `keyboardNote = the written key` (the model's regions carry no transposition).
* a plain `samples` list: its first sample answers every key.
* an unassigned key gets keyboard sample 0 ("no sample") rather than a guessed sample; a note that needs that
  key is filled in by §3.4a when the program selects a sample there.

The model-key range is 0..131 (IT key + 12), so a whole-keyboard region must reach **131**, not 127, to cover
IT's B-9. The fixture's model region is written that way.

Sample numbers are the BANK ARTICULATION index + 1, not a model-list position: `it_bank` emits one
`config::Sample` per module sample SLOT with `Sample::id` = the articulation that slot produced (or −1 for a
slot with no PCM), and the writer emits one IT sample per articulation in articulation order. Mapping by list
position instead is what dropped 77 turittl notes (the keyboard sample landed past the written sample count and
was clamped to 0); mapping by id round-trips correctly. CONSEQUENCE, documented not hidden: the model path
writes only the slots that HAVE an articulation, so a module with empty sample slots re-imports with fewer
sample headers (turittl: 94 source sample slots → 21 written samples-with-PCM, the Lead's own acceptance
criterion; the 21 are the ones that make sound). The container pass-through path (`writeItFile` of a parsed
Module) preserves every slot.

### 5.2 Without a model (the hub-material export)

**One IT instrument per bank GROUPING where the bank declares one.** `AkaoBank::instrumentLayout`
(`config/instrument_layout.h`, docs/150) is the bank's own statement of which regions are one instrument, and
`buildInstruments` writes one IT instrument per layout entry the song selects, its 120-key table built from the
entry's regions under the source's own first-region-wins rule (docs/229 §229.2/§229.3: the SMRPG kit rows and
the Twilight Princess key splits both reach the module this way, measured 14 → 33 instruments and 2- and
3-region maps). A bank that declares no grouping falls back to **one instrument per USED ARTICULATION**, each
mapping all 120 keys to that articulation 1:1, and a program the grouping does not cover keeps the
`AkaoBank::articulationForProgram(program)` route. It is not one instrument per AKAO program: that was the
first implementation, it wrote 128 byte-identical instruments for a 3-sample song and was replaced on the
user's 2026-11-07 report. §4.2 makes every note sound at the model's pitch, and the report counts which route
each written instrument took.

### 5.3 The volume envelope comes from the source's ADSR register

The bank articulation's ADSR register is the source's own statement of the instrument's shape, so
`applyAdsrEnvelope` simulates it with the chip law (`chip::spu::Ramp`) and writes IT's VOLUME envelope from the
result: attack to full, decay to the sustain level, a frozen or a continuing sustain, and the release node, with
the instrument's fadeout as the backstop. A register that states nothing (all-zero, the IT/N-SPC bank case) is
counted as no information and the end policy releases instead of cutting. The pitch and pan envelopes stay
flags 0 — the model's vibrato and pan motion are events (§5.4), not envelopes.

**Where the bank's register is the bake's TRANSPARENT pair the envelope comes from the HUB.** A GameCube/Wii
PS1 fallback bake cannot carry the JAS envelope, so it writes a pair that says "no shaping"; the writer then
takes the instrument's envelope from the session hub's ADSR lane (`OutputRequest::hub` → `it_write`'s `hub_`),
resolved per program through the bank's program map because a hub instrument names the SOURCE bank program
while a grouping is indexed by the document's slot (docs/229 §229.5: `2 instrument(s) name a bank envelope that
is the bake's TRANSPARENT pair; 2 of them took the session hub's ADSR lane instead`). A program whose envelope
came from the hub is never copied from the sequence's `0xAD`–`0xB3` register (`hubEnvelopePrograms_`) — that
register is the same hub lane restated, and copying it replaced a real decay with a hold, ringing 249 of 876
Twilight Princess notes (docs/233 §233.6). Separately, a track register that differs from its bank row becomes
a named instrument VARIANT whose name ends in `env` (`envelopeVariantFor`, ≤ 48, counted), which is how a
per-track `0xAD`–`0xB3` override reaches the module.

The only other exception is a **parsed Module** sent through stage 2: its envelopes are re-emitted (absolute
nodes, carry flag cleared because the parser normalises carry), because that path is a container re-save, not a
model export.

Per-instrument autovibrato: IT's auto-vibrato lives on the SAMPLE header (see §4.3) and the model's vibrato is
an event; the instrument header's four trailing bytes are IT padding and are copied raw from the Module (zero
for a model-built one) so a parsed file round-trips them byte-class-correctly.

### 5.4 LFO effects: Hxy / Ixy / Yxy

`0xB4`+`0xB5` vibrato, `0xB8`+`0xB9` tremolo and `0xBC`+`0xBD` pan LFO become `Hxy`/`Ixy`/`Yxy` cells. The
**speed** is not guessed: the model's rate operand is converted through the tree's own
`play::lfoRateHzForCode(rate, shape)`, then to IT's speed (`IT vibrato advances speed·4 entries of a 256-entry
table per tick`, so `speed = hz · 64 · secondsPerTick`, clamped 0..15 and floored at 1). The **depth** is a
linear rescale of the AKAO register quantity into IT's 0..15 field; and the AKAO driver's 16 LFO waveform
tables are not IT's four waveforms, so the waveform is approximated by IT's sine. This is named as an
approximation in the report, never claimed exact. `0xB6/0xBA/0xBE` turn the LFO off with `Hx0`/`Ix0`/`Yx0`.

## 6. What is approximate, dropped, or changed — and why

Everything below is counted in `ExportReport` and/or named in `diagnostics`; nothing is silent.

### 6.1 Measured quantisation limits

| item | behaviour | why |
|---|---|---|
| event tick → row | `round`, worst error reported in ticks and ms | IT has no sub-row time; the speed choice minimises it |
| fade ramps | one Set Volume / `Xxx` cell per row | IT has no "fade to" command; the model's curve is preserved at row resolution |
| IT tempo field | whole number 32..255; rounding and clamping counted | ITTECH.TXT's field is a byte |
| note ends | note-off row `round(endTick/(S·m))`; a cell is skipped if the next note shares the row | the format stores no duration |
| loop start | `Bxx` destination is the ORDER/row containing the C8 tick; a non-row-boundary loop start is rounded | IT jumps to an order+row |

### 6.2 Deliberately not round-trip identical

* **`253`/`254`/`255` byte class**: durations and counts round-trip; the class does not (a fade is a baked
  volume ramp, a plain release is indistinguishable from a key-off). Documented and asserted as a tolerance.
* **Sample storage flags**: 8-bit/compressed/stereo source samples are re-written as uncompressed signed 16-bit
  (stereo kept); size grows, length/loop/C5 do not move (asserted on the corpus).
* **Empty module sample SLOTS** are not written by the model path (the bank only carries articulations): a
  94-slot module writes its 21 sounding samples and re-imports with 21 headers. The container pass-through path
  keeps every slot.
* **Counted `0xC9` loops**: unrolled into the written timeline instead of a repeat count.
* **Per-key keyboard transposition**: the model cannot carry it (`InstrumentRegion` has no transpose field), so
  the writer reconstructs each note from its PROGRAM instead. Sound (sample + absolute pitch) is preserved;
  the source's transposed keyboard table is not reproduced verbatim.
* **Instrument list vs program**: the model instrument headers/names/count survive, but the pattern's
  instrument column is chosen by program + articulation proof (§3.4a), not by "the source had instrument 3
  here". A module whose source maps are ambiguous in the model can therefore differ in which header a note
  names while sounding the same.
* **Note-row velocity vs level** (§3.4): one IT byte carries both concepts; with a velocity table the note row
  is velocity and automation lives on its own rows, so a model whose LEVEL at a note disagrees with its
  VELOCITY (a mixed origin: FF7 level automation plus editor velocities) cannot express both at that row.
  IT-imported models are consistent by construction and round-trip exactly.
* **Slur runs**: `G FF` is written for glide targets; a program change inside a run cannot glide (it
  re-attacks), and a run's last note gets a normal note off rather than an infinite sustain.
* **Sample-vibrato header bytes outside the format ranges** (e.g. `0xFF` in a 0..64 field) are clamped.
* **Pattern bytes**: a parsed module's last-value mask memory is re-written explicitly (semantics identical).

### 6.3 Dropped control events (counted per class)

The writer carries notes, program changes, volume/expression (+fades), pan (+fades), the three LFO families,
tempo and the loop. Everything else in the AKAO control vocabulary has no IT cell and is dropped by class in
the report — notably `0xA4` pitch slides and `0xD8` tuning (IT `E/F/G` slides are a different arithmetic and
would be an invention, not a conversion), the ADSR field commands that state no track override (`0xAD`–`0xB3`;
the ones that do state one reach the module as the named envelope-variant copies of §5.3, and the mode bytes
stay dropped), the reverb/PMOD/noise switches, slur/legato, alternate and overlay voices, the drum kit on/off
commands and the `0xF2` sample-offset semantics. The corpus fixture songs exercise none of the expressive ones
through this path; the count is there so a song that uses them says so.

`ExportReport` also counts: keys clamped into C-0..B-9, notes that share a row/channel after quantisation,
events past the truncation budget, notes with no instrument mapping, effect-column conflicts, tempo placement
failures, articulation runs with no decodable ADPCM, articulation/instrument counts beyond the 255 usable
numbers, unresolved model sample ids, clamped drum transpositions, and streamed/animated samples (which play in
this app's player only; the export writes the row's static sample bytes).

### 6.4 Format ceilings enforced

samples ≤ 255 (the instrument keyboard map's sample byte is 1..255, so 256 could not be addressed from an
instrument), instruments ≤ 255, patterns ≤ 240, orders ≤ 256, rows 1..200, tempo 32..255, speed 1..255, pan
0..64/0..255, volume 0..64, loop points inside the sample, pattern packed length < 65,536. `writeItFile`
returns `UnsupportedValue` rather than truncating a pattern/instrument/sample/order list; `moduleFromSong`
caps what it builds and reports.

## 7. Verification record

### 7.1 The command

```
pwsh -File tools\devbuild.ps1 -Target it_write -Test "^it_write$"
```

green, `/W4 /permissive-`, zero warnings. The test executable reports **444 checks passed** and prints the
corpus lines below. (The parser round-trip and import-regression sections are behind a local
`AKSEQ_IT_PARSER_READY` switch that is **1** now that `it_module.cpp` defines `readItFile`/`looksLikeItFile`
and `it_import.cpp` defines `importIt`; it was 0 while those were landing so the target never failed to
link.)

### 7.2 Fixture-free writer checks (the byte-layout pin)

A hand-built canonical song — two tracks, four notes with one tie, a 120 BPM tempo event at ppqn 24,
Volume/Expression/Pan events, an `InstrumentModel` with one whole-keyboard region — plus a hand-built bank whose
sample is a synthesized two-block PSX ADPCM run (block 1 END|REPEAT, `spuLoop` = block 1).

| check | measured |
|---|---|
| file size | **1,043 bytes**, layout exactly predicted: 192 header + 2 orders + 3×4 offset tables + 91 pattern + 80 sample header + 554 instrument header + 112 sample data |
| header | magic `IMPM`; ord=2 ins=1 smp=1 pat=1; Cwt/v=Cmwt=0x0214; flags 0x0D; special 0; speed 1 tempo 120; pan centre/vol full on all 64 channels |
| pattern | 49 rows (ticks 0..48 at speed 1); row 0 packs `81 07 3C 01 40 82 0C 32 18 00 00` (pinned) |
| cells | 4 notes at the expected (row, channel); Volume 100 → 50, Volume 50 → 25; pan-left `X00`; note-offs on rows 23, 35, 46 |
| sample | `IMPS`, flags 0x13 (present|16-bit|loop), length 56, loop 28..56, C5 = 44,100, data pointer after the instrument headers, file ends after data |
| instrument | `IMPI`, name "Piano", keyboard key n → note n sample 1 for keys 0/60/72/119, all three envelope flags 0 |
| stage 1 → 2 identity | `exportItFile` bytes == `writeItFile(moduleFromSong(...))` bytes |
| tuning | C5 rates 44100 / 88200 / 22050 at unity keys 72/60/84, +46722 at +100 cents, folded-32 kHz row ≈ 32000; IT tempo 120@24, 240@48, 120@48/m=2, clamps at 255 and 32 |
| ppqn 48 | header tempo 240 (same musical speed) |
| tempo change | one `T60` on row 24 |
| speed choice | 20,001 ticks → speed 2, row 10,001, quantisation error 1 tick |
| tick scale | 200 BPM/ppqn 48 → tickScale 2, tempo 200 |
| truncation | 400,010 ticks → 240 patterns, speed 12, note dropped, report says truncated |
| loop | C8@0/CA@48 → `B00` on row 48, report looped; the body is written ONCE |
| velocity | a velocity of 64 writes Set Volume 32 (round(64·64/127)); the level automation is not folded in |
| slur | 0xCC/0xCD: second note row carries effect 7 (`G`), param `0xFF`, no instrument column, no note-off between the run's notes |

### 7.3 Parser round-trip and corpus pass-through (measured)

Fixture: `looksLikeItFile` true; `readItFile` returns 2 orders, 1 instrument, 1 sample, 1 pattern of 49 rows and
2 channels; notes at rows 0/12/24 with the expected notes/volumes, note-off at row 46, 4 notes / 3 note-offs;
sample 56 frames, loop 28..56, C5 44100, 56 PCM frames; keyboard map preserved; then the parsed Module is
re-serialised and re-read with identical pattern/order/instrument/sample counts.

Five real modules from `I:\music work` (the test walks the directory; fixtures are never committed):

| file | patterns | orders | instruments | samples | notes | non-empty cells | original → re-written |
|---|---:|---:|---:|---:|---:|---:|---:|
| `16bitsongtest.it` | 5 | 7 | 32 | 32 | 175 | 351 | 983,358 → 983,982 |
| `DOS/compare.it` (compressed) | 6 | 7 | 6 | 6 | 360 | 672 | 516,450 → 788,579 |
| `DOS/customfftitle.it` | 15 | 17 | 39 | 35 | 1,108 | 3,672 | 112,922 → 117,648 |
| `DOS/ff4-dec1-1.it` | 33 | 37 | 19 | 17 | 3,759 | 7,163 | 190,674 → 268,334 |
| `DOS/ff7ac_cloudsmiles.it` | 30 | 31 | 33 | 25 | 1,768 | 6,326 | 636,853 → 647,915 |

For every file the pass-through is **cell-exact** (non-empty cells and note cells identical), and the
pattern/order/instrument/sample counts, every sample's length/loop/C5, and every instrument's 120-key keyboard
map survive. The `compare.it` size growth is its compressed samples being written uncompressed (§4.3); the
others are mostly 8-bit samples widened to 16-bit. The test exits **3 (SKIP)** when `I:/music work` is absent.

### 7.4 Canonical round trip (`readItFile → importIt → exportItFile → readItFile → importIt`)

This is the chain the Lead's `build-ui\tools\ittool.exe --roundtrip` exercises and the one (§3.4, §3.6, §3.4a)
exist for. Measured after the fixes, on the five-module set the Lead reported (all PASS: same tracks, same note
count, same velocity-table size):

| file | source notes | re-imported | source velocity entries | re-imported | written instruments |
|---|---:|---:|---:|---:|---:|
| `ff6_troian (1).it` | 842 | **842** | 312 | **312** | 6 |
| `smw_airship_2.it` | 2123 | **2123** | 253 | **253** | 19 |
| `turittl.it` | 5600 | **5600** | 2947 | **2947** | 47 |
| `ccchime.it` | 3 | **3** | 0 | **0** | 2 |

(The source counts here are what it-import produces at this commit; the Lead's earlier run saw 807/2123/5592
with 312/253/2943 because the importer changed in between. Instrument counts are the written module's model
instruments — preserved — and sample-with-PCM counts are 6/19/21/2, matching §5.1's documented slot drop.)

`testVelocityThroughImport`, `testNoteCountThroughImport` and `testLoopNoteCountThroughImport` assert the three
defect classes the Lead measured (velocity/level conflation, +6 invented loop-padding notes, and note counts at
tie/rest boundaries) at the level of the whole chain, so a regression cannot hide behind the writer's own
report.

## 8. Open items

1. **Effects fidelity through the model** is one-directional so far: the writer can emit H/I/Y/X/T/A/B/C/G and
   volume/pan cells, but no test yet imports a module whose LFOs were exactly expressible and checks they come
   back. The importer's "arm where exact / bake where not" split (docs/140) is what will make that a number.
2. **Compression**: output is always uncompressed 16-bit. IT 2.14/2.15 sample compression (ITTECH.TXT "Sample
   Compression Schemes", `pyitcompress.py` as an independent decoder) is available if export size matters; it
   changes no semantics and would need its own decode-back assertion.
3. **Tracker-application open check**: the bytes are verified against this project's parser and an
   independent structural walk; loading the fixture into a real tracker (OpenMPT/IT) is a manual step this
   round did not run. `pyIT.py` in the user's it2amk folder was the intended second reader but it is Python 2
   source and the box has Python 3.13 only. The test can dump the fixture module for a manual check:
   `AKSEQ_IT_WRITE_DUMP=<path> build-ui\tests\it_write.exe`.
4. **Slur is one-directional so far**: the export writes `G FF` (§3.7) and the test proves the cells, but the
   IMPORT side of the user's new rule is it-import's work (docs/140); a written slur run is not yet asserted to
   come back as a 0xCC/0xCD model pair.
5. **Shell wiring** (Save-as-.it through the output-driver registry, the `NoteVelocities`/`InstrumentModel`
   side tables in `driver::OutputRequest`, the velocity tab) is the Lead's driver-registration work, not this
   file's.
