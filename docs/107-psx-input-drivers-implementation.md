# 107 — PlayStation non-AKAO input drivers: implementation

**Status: implemented 2026-10-20.** The research round (docs/100–106) measured four retail PlayStation
music sets that are **not** AKAO: FF5 PSX and FF Origins FF1 use Sony's official `libsnd` SEQ+VAB
engine, and FF6 PSX / Chrono Trigger PSX use the undocumented TOSE "SNTp" engine. This document records
the implementation that turns all four into first-class input drivers of this application, converting
them into the canonical model and targeting the **FF9 AKAO VERSION_3_2 driver by default** — the user's
instruction: *"by default we are going to have it convert to the Final Fantasy IX Akao driver."*

The research references are unchanged: **start with [106](106-psx-input-research-overview.md)**; the
per-family format facts are [100](100-psx-ff5-sony-seq-vab.md) (FF5), [101](101-psx-ff1-ff2-origins.md)
(FF1), [102](102-psx-ff6-ct-tose-format.md) and [103](103-psx-ff6-ct-corpus-and-validation.md) (FF6/CT),
the conversion specification [104](104-psx-to-ff9-conversion.md), and the provenance/coverage census
[105](105-psx-external-references-and-coverage.md).

---

## 1. What ships

| driver id | game | source engine | decoder | `akaoVersion` | default output target |
|---|---|---|---|---|---|
| `ff5psx` | FF5 PSX | Sony PSY-Q `libsnd`: `pQES` SEQ v1 + `pBAV` VAB v7 in a PS-X EXE pack | `importSonySeq` | `SonySeqVab` | **ff9** |
| `ff1psx` | FF Origins FF1 | Sony PSY-Q `libsnd`: complete self-contained VAB + SEQ resident in RAM | `importSonySeq` | `SonySeqVab` | **ff9** |
| `ff6psx` | FF6 PSX | TOSE "SNTp": overlay descriptor + `SNTp` bank + 32-bit-word streams | `importSntp` | `ToseSntp` | **ff9** |
| `ctpsx` | Chrono Trigger PSX | the same TOSE SNTp engine, different overlay addresses/payload | `importSntp` | `ToseSntp` | **ff9** |

Both decoders produce the same output contract as FF8/FF9 (`codec::akao::Sequence` + `play::AkaoBank` +
instrument rows + report), so every existing surface — playback, editing, the instrument tab, export —
works without a second model. The converted songs are **FF7-shaped AKAO V1_0 events** (the model the
Player and editor speak), and their default conversion target is the FF9 V3_2 writer through
`config::kSourceOutputTargets`. There is no writer for either source format, and none is claimed.

The four drivers are registered in the plugin registry (`InputDriver` adapters in
`core/src/driver/builtin_inputs.cpp`), appear as `Current` rows in the driver catalogue, carry their own
non-AKAO version labels ("SONY SEQ+VAB", "TOSE SNTp"), and are detected structurally — never by file name.

---

## 2. Where the code is

| file | what it owns |
|---|---|
| `core/include/akseq/codec/psx/psx_common.h` + `core/src/codec/psx/psx_common.cpp` | the shared contract: a bounded VMA `Image` view, `findPsxLoopOffset`/`psxSampleLoops` (PSX ADPCM loop flags), `PsxSampleSpec`/`PsxArtSpec`, `buildPsxBank` (verbatim sample copy + articulation composition), `PsxImportStats`, `PsxInstrumentRow`, `PsxImport`, `PsxImportOptions`, `kPsxBankSpuBase` |
| `core/include/akseq/codec/psx/sony_seq_import.h` + `.cpp` | detection (`looksLikeSonySeqImage`, `sonySeqGameId`), the Sony SEQ v1 + VAB v7 decoder and conversion |
| `core/include/akseq/codec/psx/sntp_import.h` + `.cpp` | detection (`looksLikeSntpImage`, `sntpGameId`), the TOSE SNTp decoder and conversion |
| `core/src/driver/builtin_inputs.cpp` | the four `PsxInputDriver` adapters (`ff5psx`, `ff1psx`, `ff6psx`, `ctpsx`) over the two decoders |
| `core/include/akseq/config/driver.h`, `core/src/config/instrument_standard.cpp`, `core/src/edit/tempo_range.cpp` | catalogue rows, version labels, the `ff9` default-target table, the instrument-effect profiles |
| `core/src/driver/registry.cpp` | `outputTargetForSource`: a source-only system resolves to its preferred target (ff9) instead of the lowest fallback |
| `ui/shell.cpp` / `ui/shell.h`, `ui/command_line.*`, `ui/main.cpp` | the open path, the Song List preview path, and the `--selftest-psx` check |
| `tools/psfinfo/main.cpp` | `--psx-import` and `--psx-render` headless reports |
| `tests/ps1seq_import.cpp`, `tests/sntp_import.cpp`, `tests/psx_to_ff9_conversion.cpp`, `tests/plugin_registry.cpp`, `tests/driver_registry.cpp` | the tests (see §7) |
| `tools/check_psx_ff9_oracle.py` | the real-driver verification through the PSF-SPU-Player MCP oracle and the app's PSF exporter |

The loop-flag reader deserves its own note because two engines disagree: PSX ADPCM blocks carry the flags
in **byte 1** (byte 0 is the shift/filter header), bit 0 END, bit 1 REPEAT, bit 2 LOOP START — the
project's own decoder convention (`chip/spu_adpcm.h`, confirmed against the SPU oracle). Sony VAG bodies
mark the **first** LOOP START block, while the SNTp payloads mark every looping block and the audible
loop is the **last** bit-2 block before END; the SNTp importer therefore computes its own loop address
and passes `PsxSampleSpec::loopOffset` explicitly.

### 2.1 Companion libraries (`_lib`) — why a CT set needs `ct.psflib`, and where it is looked for

A Chrono Trigger PSF is an **overlay**: it carries the sequence and the per-song bank tables, and names
its shared driver+samples through `_lib=ct.psflib`. The retail set's songs are 1–2 KB each; the 430,615-byte
`ct.psflib` (`sha256 861ea303…9169c39`, docs/105 §4) is the library, and without it the SNTp importer has
no sample payload to copy (FF6's set ships `ff6.psflib` beside its songs; the CT set as distributed here
does not). Opening a CT song without the library therefore fails with a `NoSequence` that names the
missing library — that is the state that produced the user's "why is CTPSX not loading when I load its
folder? … CTpsx just doesn't do anything".

The chain walk now searches for a `_lib` that is not a sibling (2026-10-20, `psf_file.h`): after the
normal sibling, the same **relative name** is looked for, bounded and by exact name, in the song's parent
directory, the song directory's own subdirectories (two levels) and the song's grandparent. So a set
unpacked as `CTPSX/songs/*.psf` with `CTPSX/ct.psflib`, or with the library in a `lib/` inside the songs
folder, loads as-is. **Sibling folders are deliberately not searched** — taking a library from a folder
beside the song's parent attached the repository's `FF8PSF/ff8.psflib` to an unrelated minipsf (the
`psf_writer` missing-companion check caught it) and could attach one set's library to another set's songs.
`..` references are still refused, hidden/build/scratch-style directories are skipped, and a small entry
budget bounds the walk. If the library is genuinely absent the load error now says so **and tells the user
to copy it next to the songs**. On this machine the real `ct.psflib` was placed beside the CT songs after
the report, so `CTPSX` now opens (and `--selftest-psx` runs the ctpsx case instead of skipping it).

---

## 3. Sony SEQ+VAB (FF5 PSX, FF Origins FF1)

### 3.1 Detection

* **FF5 PSX** — a PS-X EXE pack with the descriptor `{2, 0x0C, seq_off}`, a `pBAV` VAB at `+0x0C` whose
  tables and declared size land exactly on a `pQES` SEQ v1 header at `seq_off`.
* **FF1 Origins** — the RAM-resident pair: a complete VAB (`ps`/`ts`/`vs` and a 256-entry size table whose
  bodies end at the VAB's `total_size`) followed immediately by a `pQES` header. The locator scans the
  whole image by VMA, which covers both the 0x80194000 group and the 0x80150000 documents (105/136/902).
* A sequence header is validated by walking its first delta VLQ and requiring a legal start status
  (`9x`/`8x`/`Bx`/`Cx`/`Ex`/`FF`) — this is what accepts `136 Ending Theme`, whose stream opens with a
  multi-byte delta (`85 46`, delta 710).
* All 92 fixtures (56 FF5 + 36 FF1) are claimed by exactly one game id; the tests pin both predicates over
  the whole corpora.

### 3.2 Decode

* SEQ v1: big-endian header (version, division 480, 24-bit tempo µs/quarter, rhythm, events at `+0x0F`),
  delta VLQ, running status including `0xFF` tempo, note-on/note-off (`9x` velocity 0), CC7/10/11/99/6/0,
  program change, 14-bit LSB-first pitch bend (centre 0x2000), `FF 51` tempo, `FF 2F` end, and the
  `CC99=20` / `CC6=127` / `CC99=30` loop protocol. Unknown/malformed bytes are hard errors with the byte
  offset, never silent skips.
* VAB v7: header, the 128×16 ProgramAtr table, the packed valid-program-order tone table (FF1's and FF5
  song 103's layout), the 256-entry VAG size table, and the sample bodies: FF5's are the 39 raw VAGs the
  shared `ff5.psflib` stores at VMA 0x80120000; FF1's are inline after the VAB tables. Bodies are copied
  **verbatim** — both sides are PSX ADPCM.
* VAB fields: `[min,max]` key splits, `center` (unity), `shift` (fine tune, 100/128 cents per unit),
  ADSR1/ADSR2, tone volume/pan, mode bit 2 (reverb-on), and the per-tone `pbmin/pbmax` bend range.

### 3.3 Conversion

* One model track per source channel, **split into overlap lanes** so a track is monophonic (see §6.1).
* One bank articulation per used tone record, one baked `0xA1` program change per `(tone, ADSR)` used —
  the VAB program/key split is baked, exactly as the FF8 importer bakes its regions.
* Volume laws: `A8` = velocity² × tone volume × program mvol × master volume × CC11² (**CC11 measured
  squared**, docs/110 §3.2), `A3` = CC7², `AA` = squared pan inverted into the Player's linear ramp;
  tone reverb-on → `C2/C3`.
* Pitch bend: 14-bit LSB-first, centre 0x2000, per-tone semitone range, **per-program attribution**,
  **instant steps, no key-on persistence** (measured 2026-10-20, docs/110 §3.3). Runs are classified and
  counted: inaudible (source no-op), periodic → `B4`+`B5`+`B6` (form from the run's shape: 1 square /
  9 triangle / 6 sine), one-shot → instant `A4` steps of length 1 + a `0xD8` residual on the Player's
  6.25-cent grid. **No class is dropped** — the previous "dropped sub-semitone gestures" class is gone
  (was FF5 3,987 + FF1 141 events) and `sum(classes) == source bends` is still asserted for both corpora.
  RPN 0 (bend sensitivity) is parsed and cleared by a program change. The driver has **no LFO, no
  portamento and no slur** (every related CC/NRPN path measured inert; CC64 does not hold notes) — the
  audible legato is ADSR release + the written overlap the lane split already preserves.
* Loops: `0xC8` at the `CC99=20` tick on **every** track, `0xCA` at `CC99=30`, then `0xA0`; songs without
  a loop end linearly (`109 Requiem`).
* Tempo: the header tempo and every `FF 51` become `0xE8` events through the FF8 importer's divisor law.
* **Reverb — the AKAO default templates (2026-10-20 follow-up).** A Sony SEQ header carries no reverb
  field, so the source alone cannot name a preset. FF5's rip host *does* carry the sony `libsnd` `rtype`
  in its documented config bytes (docs/100 §1.2; the shipped set has `01` = Room), and the importer reads
  it through the host's own `rtype` marker at `0x80010008`, maps it by name onto the AKAO template set
  (`reverbTypeForSonyHost`: Room/Studio A → Studio Small, Studio B → Studio Medium, Studio C → Studio
  Large, Hall → Hall, Space → Space Echo, Echo/Delay → Half Echo, Pipe → Hall, Off → none). FF1 Origins
  has no host config in its self-contained image, so it takes the **AKAO default template, Hall (4)**.
  The model is never left at 0 ("none") by default: the FF9 writer already turned a model 0 into 4, so a
  0 here meant the app played the song DRY while its export was wet — the user's "they all need to use the
  Akao default reverb templates". The mapped template travels into the FF9 export's header (measured:
  FF5 PSX `101` exports as `reverb type 1`, Studio Small) and the per-tone reverb SEND bit (baked as
  `C2/C3`) is now audible on both playback and export.

### 3.4 Measured corpus results (tests, and independently re-run through `psfinfo`)

| set | documents | events | notes | programs | CCs | bends | `FF51` | loop marks | tone records |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| FF5 PSX | 56/56 | 150,951 | 63,795 | 492 | 6,528 | 16,117 | 168 | 54 | 936 |
| FF Origins FF1 | 36/36 | 113,576 | 46,987 | 501 | 16,586 | 2,245 | 234 | 28 pairs | 2,021 |

Both rows are **exactly** docs/100 §2.6 and docs/101 §2 — the implementation reproduces the research
census, not an approximation of it. The FF5 shared bank is 215,712 bytes (39 VAGs) copied per song; the
FF1 per-song VABs total 6,414,928 bytes over the corpus. Named, counted approximations (never silent):
the unmeasured CC10+tone-pan combination law and the pitch-bend residual on the Player's 6.25-cent grid
(docs/110 §3.6). The early `reverbType = 0` note is superseded: FF5's host `rtype` and the AKAO default
template are now parsed onto the model (docs/107 §3.3 reverb bullet).

---

## 4. TOSE "SNTp" (FF6 PSX, Chrono Trigger PSX)

### 4.1 Detection

* The overlay descriptor `{2, bank_off, seq_off}` in the PSF library text, an `SNTp` bank header whose
  record table and 8-byte-unit sample table are consistent, and a sequence header at `seq_off` with
  version `0x22`/`0x23`, ppqn 48 and a valid track table.
* The game is decided by the overlay base VMA: **0x80150000 → `ff6psx`**, **0x80170000 → `ctpsx`**.
  `ff6.psflib` is CT driver code with FF6's payload and four patched song-buffer bytes (docs/105 §4), and
  the real `ct.psflib` is required beside CT songs, as documented.

### 4.2 Decode

* Sequence header, the track-pointer formula `seq + 4 + 4*count + (entry & ~3)`, and the 32-bit words
  `[time:10][op:8][arg:14]` with both `0x3FF` escapes (full 32-bit Q14 time as the next word).
* **The audible-onset convention**: a word's time is the wait AFTER its event, so a note sounds for the
  gap to the next event — the convention docs/103 §6.2 validated 859/859 notes with the SPU oracle. It is
  the basis of the corpus legato figures below.
* Notes: key = opcode + the exact `0x88` tuning state (`scale*arg/8192` semitones, split exactly as the
  driver's `+0x34/+0x36` handlers) + the `0xC0` coarse/fine offset; gate = duration; velocity scaled and
  baked as `A8` with the measured instrument gain.
* Every `0x80..0xFF` opcode is handled: stop/no-op/markers, track volume/pan (`A3`/`AA`), loops
  (`0x90..0x97` starts + `0x85` jump → `C8` + `CA` infinite or `C9` count; `0x7F` infinite), instrument
  (`0x87` → `A1`), reverb send/config (`0x89/0x8A/0xA2/0xA3` → `C2/C3` + `sequence.reverbType`),
  tempo (`0xA5` → `E8` global lane), tuning/transpose (`0x88`, `0xC0`), and the counted-dropped classes
  (packed config, silent callback, retrigger, reverb/mix config) reported in `stats.diagnostics`.
  **Modulation (2026-10-20 round, docs/110 §4): the four driver engines are now CARRIED, not dropped:**
  `0xD2/0xD3` vibrato → `B4/B5/B6`, `0xD4/0xD5` tremolo → `B8/B9/BA`, `0xD0/0xD1` auto-pan → `AA` +
  `BC/BD/BE`, `0xD6..0xDA` pitch slide → a per-note key offset + relative `A4` ramps, state replicated
  onto every overlap lane; `stats.autoPanCommands`/`vibratoCommands`/`tremoloCommands`/`pitchSlideCommands`
  carry the counts (FF6 34/20/28/0, CT 355/2/0/0) and `droppedEvents` fell by exactly that set.
  **Reverb (2026-10-20 follow-up):** `0xA3`'s argument addresses the SNTp driver's own 36-entry table,
  not the AKAO template set, so it is mapped onto the AKAO presets by name/index (`reverbTypeForSntpType`:
  the driver's `0` = its first room → Studio Small, 1..6 carry as AKAO templates, anything else → the
  AKAO default Hall); a song that sends **no** `0xA3` takes the AKAO default template rather than staying
  dry. The raw `0xA3` value is always named in the diagnostics, so the approximation is visible rather
  than silent.
* Bank: the per-song SNTp bank's 16-byte records (sample id, volume, pan, tuning word, ADSR1/2, reverb
  flag), one art per record, ADSR verbatim; payload from the library's global SNTp bank at 0x801F8000 /
  0x80180000, with `SSA = 0x202 + table[sid]` (SPU register units; byte 0x1010 + arrow) and the
  engine-specific loop rule (last bit-2 block before END, per §2).
* One model track per real source track — the conductor/stop track and note-less setup tracks are dropped
  and counted — then **split into overlap lanes** (§6.1).

### 4.3 Measured corpus results

| set | documents | events | notes | tracks | bank records | loop songs | legato (overlap/butt/rest) |
|---|---:|---:|---:|---:|---:|---:|---|
| FF6 PSX | 85/85 | 206,649 | 78,752 | 877 | 987 | 73 | 5,793 / 46,646 / 25,552 |
| Chrono Trigger PSX | 75/75 | 141,469 | 84,517 | 798 | 762 | 59 | 11,383 / 39,523 / 32,834 |

Exactly docs/103 §4/§6 (the CT row needs the real `ct.psflib` beside the songs; the committed test prints
a SKIP note without it and still runs FF6). Conversion totals: FF6 987 arts / 677 samples / 3,144,000
ADPCM bytes; CT 762 / 539 / 2,846,448. Four-second renders of FF6 106/105/102 through the real Player are
non-silent (RMS 0.0175/0.0120/0.0069).

---

## 5. Registration, catalogue and default target

* `config::AkaoVersion::SonySeqVab` / `ToseSntp` are **source** versions; `akaoVersionFamily()` answers
  `None`, so no AKAO capability predicate (multisample, legato, sequence-instrument) can leak. The four
  rows are `Current`, budget `{24 voices, 512 KiB, 16 tracks}` — the PlayStation hardware.
* `config::kSourceOutputTargets` maps `ff5psx`/`ff1psx`/`ff6psx`/`ctpsx` → **`ff9`**; a compile-time
  assertion checks both ends name real catalogue rows, and `driver::outputTargetForSource` falls back to
  the lowest target only if the preferred writer is not registered. Every other game with no writer
  (FF1–3) keeps the documented lowest-target fallback.
* `config::instrumentProfileForDriver` gives each new row a profile: no native instrument-level storage
  is claimed for an output format that does not exist; every effect is `baked` into the sequence, and the
  key-split row agrees with `multisample = false` (checked by the profile static asserts).
* Plugin adapters: each game is its own driver id over the shared decoder; `canRead` asks the structural
  predicate **and** that the game id equals its own, so the two Sony games (and the two TOSE games) can
  never claim each other's documents.

---

## 6. Fidelity: overlap lanes and the target writer

### 6.1 Overlap lanes

A source channel can carry simultaneous notes (FF5: 6,590 overlapping note-ons corpus-wide; FF1: 17,465 —
37% of its notes, up to six voices on one channel), and an AKAO track is monophonic. Keeping a channel on
one model track therefore loses notes when such a song is encoded: the second note retriggers/replaces
the first. Measured before the fix: FF5 `109 Requiem` converted 75 source notes to 70, and the headless
export reported `dropped 22 x note with a duration over 256 ticks` for `101` (the long-note class, §6.2).

Both importers now **split a channel's notes into overlap lanes**: each lane becomes one model track,
deterministically ordered (channel/track ascending, then lane), and a note goes on the first lane whose
previous note ends at or before it starts. Channel-level state (program `A1`, volume/pan/expression,
pitch events, reverb) is replicated onto every lane; global tempo is emitted once; the loop markers
`C8`/`CA` go on every lane; a channel's lane total above the target's track ceiling is **packed onto
shared tracks by the same non-overlap rule** (notes, not lane spans, so no note is lost) with the count
reported. Every emitted lane is asserted non-overlapping, and the converted model's note count now equals
the source's for all 92 Sony documents and all 160 TOSE documents.

Measured lane counts (all notes kept, zero dropped tracks):

| corpus | channels → lanes → model tracks | widest song | overlap caused |
|---|---|---|---|
| FF5 PSX | 491 → 548 lanes → 548 tracks | 20 tracks | 57 extra lanes |
| FF1 Origins | 455 → 956 lanes → 782 tracks (9 songs packed) | 32 tracks | 501 extra lanes |
| FF6 PSX | 757 note-bearing tracks → 870 tracks | 25 tracks | 113 extra lanes |
| CT PSX | 722 → 934 tracks | 22 tracks | 212 extra lanes |

FF9 capacity: the model's 32-track ceiling holds every corpus (FF1 packs only when a channel's lane total
would overflow, and then only when the widest simultaneous note count allows it — its 9 packed songs fit
with zero notes lost). A static FF7 target (24 tracks) is the only case that could force a merge, and
that is reported rather than silently done.

### 6.2 The target writer: octaves and long notes

Two FF9-writer defects were exposed by the PSX chain and fixed in this round (they affect any non-FF7
source, and are recorded here because the PSX conversion is what measured them):

1. **Octave collapse.** A V3 note byte carries `pitchClass*11 + durationIndex`; the **octave** lives in the
   driver's `0xA5` OCTAVE state. The FF8/FF9/PSX importers store the absolute key in `Event::key`, and
   the writer copied the note byte unchanged with no `0xA5`, so every converted song played about six
   octaves low. The SPU oracle measured PITCH 0x003F for the exported `101` (rate 0.015x) where the
   source's notes are ordinary. The writer now derives the octave from `Event::key` and emits the state
   command before the note (rewriting the pitch-class part if it disagrees); the oracle and our FF9
   reader both measure musical pitches afterwards.
2. **Long notes dropped.** The V3 explicit-length note form carries one tick byte (1..256), so the mapping
   dropped every longer note. Long notes, ties and rests are now expanded into `NOT` + chained `0xFC`
   TIE bytes (`0xFD` for rests), exactly as the driver represents them; `report.dropped` for a converted
   song no longer contains this class. A 1000-tick note survives as a 1000-tick sounding span.

The writer's Phase-2 16-slot instrument set is present but **opt-in** (`V3InstrumentSetMode`:
`Empty` default = byte-identical old exports, `Declared` for a caller with source grouping,
`DerivePerProgram` fallback). The PSX importers' baked `A1`-per-tone design does not need it: their key
splits are already in the stream. The one source-side plumbing left for a faithful declared set is VAB
tone key-range metadata in `PsxArtSpec` (named in §8).

### 6.3 End-to-end conversion

`tests/psx_to_ff9_conversion.cpp` (fixture-backed) walks the whole chain on real documents: PSX import →
`driver::OutputDriver("ff9")` encode with a 0xF0000 driver base → `importFf9` — and asserts the re-import
contains the source's notes, per track, in order, as the first pass of the exported loop (a converted
file loops, so the importer unrolls it; the *first pass* is the identity that matters), plus a tempo and a
non-empty collection.

### 6.4 The FF9 default target on every surface (2026-10-20 follow-up)

The user: *"make CTPSX, FF1/2 PSX, FF5/6PSX all output to FF9's music system by default please. It makes
it less clicky."* The registry mapping of §5 already resolved the target correctly, but two user-facing
surfaces still fell back to the session's target (ff7 in a fresh session), and the reverb was left at
"none" (above). All four now default to FF9:

* **Song List / Open dialog** — a selected non-AKAO PSX file used to fall through the dialog's FF8/FF9
  branch to `suggestOutputDriver("ff7")` and then fail the FF7 decode. `SongListDialog::psxPreferredOutputTarget`
  (path and flattened-image forms) now names the file's own game and its preferred writer, so the info
  column shows the source system (e.g. "FINAL FANTASY V (PLAYSTATION)" / "SONY SEQ+VAB") and the combo
  suggests **ff9** for FF5 PSX, FF1 Origins, FF6 PSX, CT PSX and the FF9-native documents (the FF9 set and
  FF2 Origins).
* **Songs-tab preview** — with no per-row picker the preview used to fall back to `currentDriverId_`; a
  fresh session therefore auditioned a PlayStation file through the FF7 bake. `previewPlaySong` now
  fills only the silence the explicit choices (the dialog's live combo, the `--selftest` seam) leave: a
  file whose own game prefers ff9 previews through ff9 even while the session targets ff7.
* **Session and Export dialog** — opening one of these files already adopts `currentDriverId_ = "ff9"`
  and `psfOutputDriverId_ = "ff9"`; `--selftest-psx` now asserts both writes directly instead of only the
  resolver's answer.

Measured (`--selftest-psx`, all PASS): ff5psx/ff6psx/ff1psx/ff9 rows each report
`target=ff9 fileDefault=ff9 session=ff9 exportDefault=ff9` plus their parsed reverb template (FF5:
`1/Studio Small`, FF6/FF1/FF2: `4/Hall`); the Songs-tab check forces `session=ff7` and measures
`preview=ff9 peak=6480`; the previews' effect summary changed from `psxReverb[disabled]` to
`psxReverb[enabled]` for all four sets, and a FF5 PSX FF9 export now carries `reverb type 1` in its
sequence header.

---

## 7. Verification

### 7.1 Tests (all in `ctest`)

| test | what it pins | result |
|---|---|---|
| `ps1seq_import` | synthetic + malformed cases; 56/56 FF5 and 36/36 FF1 corpora with the docs/100/101 census; note-count equality, per-track non-overlap, lane statistics, a real Player render, and a 4-song FF9 chain | 173 checks, 0 failures |
| `sntp_import` | synthetic + malformed cases; 85/85 FF6 (and 75/75 CT with the real `ct.psflib`) with the docs/103 census; note-count equality, non-overlap, lane statistics, real Player renders and a 4-song FF9 chain | 1,451 checks fixture-only / 2,676 with CT, 0 failures |
| `psx_to_ff9_conversion` | the import → ff9 writer → importFf9 chain on FF5 101/109, FF6 102, FF1 104: linearised exact per-track key identity plus the looped file (CT when the library is present) | 69 checks, 0 failures |
| `psf_library_optional` | the tolerant `_lib` chain **and the nearby-library discovery of §2.1**: a library one directory up, in the song folder's `lib/`, or in a folder beside the song folder resolves; a library three levels down stays `LibMissing`; `..` is refused | 48 checks, 0 failures |
| `plugin_registry` | the four ids are registered with their non-AKAO versions, the two games of each family are distinct, `read` equals the direct importer, and detection routes each fixture to its own id | 103 checks, 0 failures |
| `driver_registry` | ten `Current` rows, the version labels, the source-only systems' **ff9** default target, chip labels | all pass |
| `v3_encode`, `ff9_import`, `akao_effect_map` | the writer's octave derivation, long-span expansion and instrument-set modes; the FF9 importer's full written span (no `delta-2` cut — docs/104 §1.4 finally implemented) | 172 + 2,428 + 158 checks, 0 failures |

The four FF9-target-side changes carry their own regression evidence: reverting the octave fix, the
long-note expansion or the no-cut importer law makes exactly the new checks fail (see the commit bodies).

### 7.2 Independent corpus re-measurement

Run by hand through `build-ui\tools\psfinfo.exe --psx-import`, independent of the tests:

```
FF5 PSX   56/56 docs, 150,951 events, 63,795 notes
FF6 PSX   85/85 docs, 206,649 events, 78,752 notes
FF1 Orig  36/36 docs, 113,576 events, 46,987 notes
CT PSX    75/75 docs, 141,469 events, 84,517 notes   (real ct.psflib staged beside the songs)
```

### 7.3 The real FF9 driver: PSF-SPU MCP + the app's PSF exporter

`tools/check_psx_ff9_oracle.py <song.psf> <real-FF9-document.psf>` is the round's acceptance instrument.
It runs the **app's own exporter** headlessly (the same `exportPsfWithOutputDriver` the Export dialog
calls), then asks the **PSF-SPU-Player MCP server** (the player's own emulator core) to execute the file:

1. **Driver prefix** — the exported text's first 0xF0000 bytes must be **byte-identical** to the chosen
   real FF9 document's driver text. This is the literal proof that the drivers target the FF9 driver.
2. **The exporter** — the file is written, no `FAIL` line, and no long-note drop (§6.2).
3. **Our FF9 reader** — `psfinfo --ff9-render` re-imports the exported file and renders non-silent audio.
4. **The real driver** — the MCP oracle runs it: notes are keyed (KEYON writes), voices sound, and every
   SSA/LSAX address lies inside the exported collection at SPU 0x3100. Pitches are checked to be musical
   (the octave-loss defect measured a median rate of 0.015x — six octaves down; the fixed output's median
   is near unity) and varied.

The oracle's AKAO auto-detection (`akao_detected`) is a RAM-scan/counter heuristic; on a converted
document it can fail to classify even while the driver is plainly executing (measured on all four
converted families while the same driver base detects on the FF7→FF9 export). The tool therefore treats
it as information and decides on the structural prefix check plus the register evidence. This is recorded
as a measurement-tool limitation, not worked around by weakening a product check.

Measured after the fixes, one document per family, 8-second oracle window (`--seconds 8`):

| case | exported PSF | our reader render | real driver: keyons / voices | sample+loop addresses | median pitch rate |
|---|---:|---:|---:|---|---:|
| FF5 PSX `101` | 191,640 B | RMS 1,895, peak 9,797 | 166 / 12 | all inside [0x620..0x6F74] | 0.50x (20 distinct) |
| FF6 PSX `102` | 44,085 B | RMS 315, peak 1,988 | 20 / 6 | all inside [0x620..0x172A] | 0.45x (10 distinct) |
| FF1 Origins `104` | 131,336 B | RMS 1,809, peak 8,538 | 129 / 18 | all inside [0x620..0x4ED8] | 1.29x (11 distinct) |
| CT PSX `102` | 50,481 B | RMS 1,259, peak 7,199 | 93 / 10 | all inside [0x620..0x1AC4] | 0.75x (13 distinct) |

All four: `14 checks, 0 failures` each, including the byte-identical driver-prefix check. (KEYON writes
are masks — one write can key several voices — so they are a lower bound on notes, which is why the
density check is a range.) The FF9 collection spuDest is the measured constant 0x3100 (docs/69, docs/85).

---

## 8. Named limits and open items

* **Reverb is a NAME-LEVEL mapping, not a bit-exact preset copy.** The source tables are not the AKAO
  template set: Sony libsnd's ten `rtype` names have no "Room" index in the model (AKAO's 0 means
  "none"), so Room/Studio A land on Studio Small; the TOSE 36-entry `0xA3` table is mapped by
  name/index (its 0 = first room → Studio Small, 1..6 carried, the rest → Hall). The real preset's exact
  diffusion/delay values are therefore approximated by the nearest AKAO template — the AKAO default
  (Hall, 4) is used whenever the source names nothing this mapping can carry, and the raw source value
  is always in the diagnostics. A future round could calibrate each source table against the SPU preset
  bytes (the FF9 collection carries its own), which would turn this from a name map into an exact one.
* **Pitch-bend shapes** (family A): periodic runs → `B4/B5/B6` (form from the run's shape), one-shot
  movement → instant `A4` steps + a `0xD8` residual on the Player's 6.25-cent grid. Sub-semitone gestures
  are **carried**, not dropped (the old dropped class is gone; docs/110 §3.5/§3.6), and
  `sum(classes) == source bends` is asserted. The driver has no LFO/portamento/slur at all (measured,
  docs/110 §3.2/§3.4) — reproducing that absence is the correct conversion.
* **Pan law**: a channel's CC10 is not combined with a tone's own pan (the source combination law is
  unmeasured, docs/100 §4.3); reported per song.
* **`reverbType`** is a real AKAO template for every one of these imports (docs/107 §3.3 reverb bullet):
  FF5 from the host `rtype`, FF1 from the AKAO default Hall, SNTp from `0xA3` or Hall — never left at 0.
* **Post-loop events** are kept in the model (they are audible on straight playback and no note is
  dropped); FF5 corpus: 163 events / 4 notes after `CC99=30`.
* **SNTp approximated classes**: record pan is not per-note expressible and is named; packed config
  `0xB0..0xB8`, reverb/mix `0xA0/A1/A4`, `0x8C` retrigger and `0x8B` are counted and dropped (no silent
  drops; `unknownCommands == 0` on both corpora). **The LFOs/pitch slide are no longer dropped**: the four
  engines are carried (docs/110 §4.3) with their residual approximations named in diagnostics
  (depth/rate rounding, phase reset, symmetric tremolo swing, one-sided pan law, whole-semitone slide
  quantisation). `0x7E` loop count is treated as two passes (the global is game-side, OPEN), and one CT
  song (201) has a per-song bank table that diverges from the library payload by two ids (reported).
* **Sequence id**: a Sony SEQ has no id field, so the model gets `id = 1` (the Player reserves 82 and 0
  means none); the id is not carried into an FF9 export.
* **FF1** has 37% same-channel overlap notes; the lane split makes them all playable in the target, at the
  cost of more model tracks in the editor (honest and countable rather than dropped).
* **FF9 writer**: the 16-slot instrument set is opt-in (§6.2) and no drum kit is written (drums are baked
  as programs); a faithful *declared* set from a VAB needs the tone key-range metadata in `PsxArtSpec`
  that does not exist yet.
* **CT fixture / the CTPSX set needs its library**: the committed tests skip the CT corpus without the
  user's `ct.psflib`; the real library (430,615 B) is evidence under `scratch/psxresearch/externals/`,
  never committed, and the application needs it beside the CT songs or in one of the nearby folders the
  `_lib` search of §2.1 examines. The search is deliberately bounded (the song folder's own subfolders two
  levels deep, the parent, the grandparent; a 4,000-entry budget; sibling folders not searched); a file
  whose library lives farther away must have it copied next to the songs, and the load error says so.
* **The FF9 reader caps imported tracks at 24** (`akao_ff9_import.cpp`, "the player's 24 voices"). The
  overlap lanes give 14 of the 36 FF1 documents 25–32 model tracks; those files play correctly on the FF9
  driver (the writer supports 32 and the oracle confirms the voices), but **re-opening the export through
  this project's FF9 importer loses the tracks above 24**. Our conversion gate's cases are 12/6/8/19
  tracks, so it is unaffected; a model-side cap increase is the follow-up, not a writer defect.
* **One FF6 document cannot fit one V3 sequence block**: `315a Ending Theme (part 1)` converts to
  410,958 bytes against the format's `u16` block size and the writer refuses it by name (84/85 FF6
  documents encode; the other 159 PSX documents are within the limit). A real FF9 container would carry
  that song as multiple sequences; the refusal is honest, not a silent truncation.
* **Loop-replay residue in the reader's model**: a few very long songs show ±1-octave key differences or a
  couple of notes short when the *reader* replays a converted loop, because the execution-order walk keeps
  the octave state across the loop jump where the real driver would re-execute the `A5` bytes inside the
  body (FF6 205/314a). The exported file itself is correct — the oracle is the arbiter — and the model
  census is exact. Likewise CT 314/317's sentinel-like time escapes put later copies past the reader's
  400,000-tick analysis bound (a reader limit on absurd timelines, 10 CT documents).
* **MCP oracle**: the auto-detect heuristic limitation in §7.3.

---

## 9. How to reproduce

```powershell
. .\tools\devshell.ps1
cmake --build build-ui --parallel
ctest --test-dir build-ui -j 4                       # all tests, including the new ones

# headless import report (any of the four sets)
.\build-ui\tools\psfinfo.exe --psx-import "FFAPSX\FF5\101 Ahead on Our Way.psf"

# the app's open path, headless (driver, notes, bank, default ff9 target)
.\build-ui\ui\akseq-qt.exe --selftest-psx

# export to FF9 through the product's export path, then verify on the real driver
python tools/check_psx_ff9_oracle.py "FFAPSX\FF5\101 Ahead on Our Way.psf" "FF9PSF\105 Vivi's Theme.psf"
```

The oracle tool needs the PSF-SPU-Player checkout and its MCP server (`AKSEQ_PSF_PLAYER` /
`AKSEQ_SPU_MCP_SERVER`, see `tools/psf_mcp_client.py`); the rest needs only this repository's fixtures.

---

## 10. Change log

* 2026-10-20 — implemented: shared PSX bank builder + loop flags, Sony SEQ+VAB decoder (FF5/FF1), TOSE
  SNTp decoder (FF6/CT), four plugin input drivers, catalogue/version/default-target/profiles, shell open
  + preview + `--selftest-psx`, `psfinfo --psx-import/--psx-render`, overlap-lane splitting, FF9 writer
  octave + long-note fixes, FF9 importer full-span law (docs/104 §1.4), 16-slot instrument-set writer
  (opt-in), tests, oracle tool, this document.
* 2026-10-20 (follow-up, the user's "output to FF9's music system by default ... less clicky" and "they
  all need to use the Akao default reverb templates"): the Song List dialog suggests ff9 for every PSX
  set + the FF9-native documents, the Songs-tab preview resolves a PSX file's own ff9 target when no
  explicit target is chosen, `--selftest-psx` asserts the session/export adoption of ff9 and the parsed
  reverb template, and both importers now parse the source reverb onto the AKAO template set (Sony host
  `rtype`, TOSE `0xA3`) with Hall (4) as the default instead of leaving the model dry. Tests: ps1seq 173,
  sntp 1,451 (2,676 with CT), conversion gate 69, all green; previews now report `psxReverb[enabled]`.
* 2026-10-20 (the user's "why is CTPSX not loading when I load its folder?"): the CTPSX set is 75 overlay
  PSFs and needs the shared `ct.psflib` (430,615 B, sha256 `861ea303…9169c39`) beside them; it was absent
  from the set, so every CT load failed with `NoSequence`. The real library was placed beside the songs
  (and `--selftest-psx`'s ctpsx case now runs instead of skipping). The chain walk additionally searches
  for a non-sibling `_lib` by exact relative name in the song's parent, the song folder's own
  subdirectories (two levels) and the song's grandparent — sibling folders are deliberately NOT searched
  (that cross-set attachment was caught by the `psf_writer` missing-companion check), bounded and with
  `..` still refused. So a set unpacked as `CTPSX/songs/*.psf` with `CTPSX/ct.psflib`, or with `lib/ct.psflib`
  inside the songs folder, loads as-is; a genuinely absent library still fails, with a message that says to
  copy it next to the songs. `psf_library_optional` grew the 8 discovery checks (48 total).

Commits: see `git log --oneline -- docs/107-psx-input-drivers-implementation.md`.
