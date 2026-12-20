# 68. The FF8 input driver — VERSION_3_1 songs as static-channel FF7 songs

> **2026-12-20 capability audit:** this is an earlier round's record. Statements about a driver having no output writer (FF8/FF9, FF4-6/SNES, N64, GC, IT, FFX, ...) describe that round, not today: 22 output writers are registered (19 writable, 3 read-only). The current state is `docs/247-effects-destination-capability-audit.md`.

This document describes the input driver added for the FF8 round: it reads an FF8 (AKAO
`VERSION_3_1`) document out of its flattened PS-X EXE image and converts it into the model this build's
existing player already speaks — an FF7-shaped `Sequence` plus a hand-built `AkaoBank`. It is the
implementation companion to the research docs [61](61-ff8-akao-driver-reference.md),
[62](62-ff8-bank-and-sample-format.md), [63](63-ff8-sequence-opcodes-and-effects.md),
[64](64-ff8-driver-code-map.md) and the plan [65](archive/65-ff8-implementation-plan.md).

**Scope, as the user set it.** Input only (no FF8 output driver yet), and the conversion is treated like
FF8 → FF7: **no dynamic channel allocation**. The Player maps track *i* to voice *i* permanently when the
sequence contains no `0xF4` (`player.cpp:172`, `:209`), so a converted song is a fixed one-track-per-
channel arrangement. Some songs will not sound right; that is accepted for a first playable path.

## 68.1 Where it lives

| File | What it is |
|---|---|
| `core/include/akseq/codec/akao/akao_ff8_import.h` | The API: `looksLikeFf8Image`, `importFf8`, the import result and its tally. |
| `core/src/codec/akao/akao_ff8_import.cpp` | Parser, execution-order walk, program synthesis, bank construction. |
| `tests/ff8_import.cpp` | Fixture-backed end-to-end test: one song field by field, a 2 s render, then all 86 FF8PSF documents. |
| `tools/psfinfo/main.cpp` | `--ff8-import` and `--ff8-render` headless modes (see §68.6). |
| `ui/shell.cpp` `MainWindow::openSong` | Detection, import, host-image choice, bank override, mapping modal. |

## 68.2 What is read, and from where

The importer expects the **flattened** image the PSF loader already builds (`psf::loadChain` +
`psf::flatten`): the base program (the user's `ff8.psflib`) plus the song overlay superimposed at VMA
`0x80100000`. A `.psf`/`.minipsf` whose `_lib` did not resolve has no driver tables and is refused with
`Code::NoSequence` rather than guessed at.

* **Identification** — the FF8 boot patch leaves `"FF8PATCH.EXE"` / `"Final Fantasy 8 psf driver
  v1.0"` in the base image. The marker is checked rather than the PS-X EXE size, so the four merged
  Celebration documents (which carry the same program in a self-contained container) are recognised too.
* **Overlay** — five `u32` at VMA `0x80100000`: `{2, 0x14, seqSize, collOffset, collSize}`; the sequence
  begins at `overlay + 0x14`.
* **Sequence header (0x40 bytes)** — id, block size, reverb type, track mask (`(1<<n)-1`), instrument-set
  and drum-set pointers (relative to the field's own address), and the `u16` track-pointer table at
  `+0x40` (relative to each slot, **no** FF7 `+2` bias). Track streams are not assumed to be in address
  order: the merged documents store some out of order.
* **Instrument sets** — 16 `u16` slot pointers (`0xFFFF` unused, `0` valid) to 8-byte key-split region
  records terminated by eight zero bytes.
* **Drum kit** — 8-byte key-indexed records, bounded by the song collection's offset (the file table is
  highest-used-key+1 records plus a 4-byte pad, *not* a fixed 128).
* **Sample collections** — the song collection and the two shared collections (VMA `0x800C0000` id 0,
  VMA `0x800D0000` id 5). Each has a `0x40`-byte header and `0x10`-byte articulation records; sample and
  loop offsets are relative to the collection's SPU destination. The effective art-id space is
  `0..127`: shared id 0 supplies `0..31`, shared id 5 overwrites `32..63`, the song supplies `64..`.
  **The load order matters** (id 0, then id 5, then the song): later collections overwrite earlier ones,
  and parsing the song first let id 0's 256 filler records clobber the song's arts. All three collections
  are parsed in the driver's order.
* **Every real sample is imported, not only referenced ones.** The song collection, the global patch
  (id 5, which carries the shared Strings/choir), and the shared sound-effect bank (id 0) are all copied
  whole. Filler arts alias their last real sample, so collecting unique sample starts collapses them; the
  user's report — *"not all samples from that song are being imported, the global Strings need to also be
  imported"* — was this gap.
* **Driver tables** — the command length table (`0x800516F8`, 96 bytes), the `0xFE` sub-opcode width
  table (`0x80051758`, 32 bytes) and the eleven-entry note-length table (`0x800517D8`) are read from the
  base image. A wrong width therefore fails the walk instead of silently desynchronising a track.

## 68.3 The conversion

**Regions are baked into the sequence, not modelled as instruments** (the user's instruction). For every
note the walk resolves the track's current selection:

* `FE 14` selects one of the 16 instrument slots; the note's key (plus tune and transpose) picks the first
  region whose `keyLow..keyHigh` contains it. The region's articulation and the driver's composed
  envelope (art ADSR seeds, region rate/mode/release overrides) become a **program**.
* `A1` / `FE 0A` select an articulation directly; its own art envelope becomes a program.
* `FE 04` switches the track into drum mode and the written key indexes the kit record; the record's
  articulation and composed envelope become a program, and the note is emitted at the sample's unity key.
  Tracks start melodic; drums are decided per note from the running state, because the `FE 04` arrives a
  handful of events into the stream.

Every distinct `(articulation, composed ADSR)` is one program (up to 256). When a note needs a different
program than the track last selected, an `0xA1` is emitted before it. This is what lets one FF7-shaped
bank carry FF8's many-to-one key splits.

**The programs are global, and the `0xA1` numbers are globalised.** Each track's walk numbers its programs
from zero in its own table; `importFf8` merges those tables into one bank and then rewrites that track's
`0xA1` operands to the merged numbers (`Ff8Import::sourceTrackPrograms` records the per-source-track
mapping, and the merged table's first-use order is the order the first appearances in the A1 stream
follow). This was a real defect, found by the oracle cross-check: before the fix, 152 of 102's 153 baked
program changes named another track's program - most of the song played the wrong sample. The shell's
export/arrange paths depend on these numbers being the bank's own.

**The bank is synthesized.** Every real sample of the three resident collections is copied verbatim
(16-byte ADPCM blocks, loop offsets preserved) into one contiguous section at SPU `0x2000`; each program
gets an articulation with those absolute addresses, the composed ADSR register (and its eight fields, so
sequence ADSR commands can edit it), the art's unity key, and the art's raw pitch multiplier expressed as
a cents fine tune. No sample catalogue is built: program labels are just `FF8 program N (art A)`.

The bank is no longer capped at 128 entries. Note-addressed programs still stop at 256 because an `A1`
operand is one byte, but the bank itself now holds up to **4096** programs: every instrument slot gets a
representative program (even a slot the sequence never selects), so the mapping modal can list and
audition the whole instrument palette, and `programMap` is sized from the vector rather than a fixed 128.
Measured bank sizes after the change: 102 = 52 samples / 419,264 bytes; 908 = 46 / 375,360; 215 = 36 /
421,440; 212b = 59 / 419,840 — all inside the 512 KiB ARAM budget with the `0x2000` base.

**The walk is an execution walk, one output track per source track.** Per track it follows forward
`FE 06` jumps, expands counted `0xC8`/`0xC9` (and `FE 08`/`FE 09`) loops, and **inlines an alias track**:
a short setup followed by a backward `FE 06` into an earlier track's stream is FF8's static layering, so
the walk continues at the target. The song's own backward jump is unrolled into one intro plus two loop
passes and then left linear — the file's `length` tag then ends playback at the same time the real song
would, without asking the Player to loop a sequence that has no loop markers.

More than 24 source tracks cannot all sound on 24 channels under a static one-channel-per-track layout.
Two things happen, in order:

1. Alias tracks are dropped first (a part another track already plays).
2. **Track consolidation** (default on, and a checkbox in the FF8 mapping modal): tracks whose parts do
   not overlap in time share a channel, because a static layout only needs a channel while a part is
   sounding. Parts are grouped by their note windows, and each shared channel emits a **handoff reset**
   before the next part: volume 127, expression 127, pan 64, transpose 0, ADSR back to the articulation
   (`0xB3`), vibrato/tremolo/pan-LFO off, reverb off, noise off, pitch-mod off, slur off, portamento off.
   The next part's own setup events (its initial volume/pan/program and effects, written at tick 0 in the
   source) are moved to the handoff so they configure that part instead of leaking onto the previous one.
   `0xB3` and the reset set are covered by the test, and a merged channel is asserted to contain no two
   overlapping notes.
3. Songs whose parts genuinely overlap need more channels than the hardware has (the driver used dynamic
   voice allocation). Consolidation cannot fit those; the 24 busiest tracks are kept and the report says
   the overlap needs N channels. This is the case the dynamic FF8 driver will solve.

## 68.4 What maps to what

| FF8 | Converted to |
|---|---|
| notes `0x00..0x83`, ties `0x84..0x8E`, rests `0x8F..0x99` | FF7 note model; **ties are folded into the note's `duration` and written span, and continue to do so when control events sit between the ties** (the ordinary FF8 shape `Note, Tie, ExpressionFade, Tie, ...`), written span minus the driver's two-tick cut when no tie follows, full span under a tie or `CC` slur |
| `0xF0..0xFD` explicit-length note/tie/rest | same, with the explicit length |
| `FE 00` tempo (u16, `BPM = t/218.4533`) | `0xE8` with the operand rescaled to the FF7 divisor (`t × 214.998204/218.4533`; 18569 → 18275) |
| `FE 02` reverb depth | `0xEA` |
| `FE 15` / `FE 16` meter / measure | `0xFD` / `0xFE` (display events; the Player ignores them, the views do not) |
| `FE 04`/`FE 05` drum on/off | state only — drum notes are baked as programs; no `0xEC` is emitted. A drum note is emitted at the kit record (`relUnity`), which is the driver's per-hit pitch |
| `FE 06`/`FE 07`, `FE 08`/`FE 09` jumps/loops | walk control, no output event |
| `FE 14`, `A1`, `FE 0A` | state only — the resolved program is baked as `0xA1` when needed |
| `A0..CF` (FF7's unchanged block) | passed through: volume, expression, pan, ADSR field edits, LFOs, reverb, noise, pitch-mod, slur, portamento |
| `D0..DF` extensions | `D8`/`D9` tuning kept (D9 folded to absolute D8); `DD`/`DE` depth fades kept; the no-ops and the side-chain/unknown ones are dropped and counted |
| `FE 1A`/`FE 1B` (real legato) | not emitted today (the retail corpus never uses them) |
| everything else (`FE 0B`, `0E/0F`, `12`, `17/18`, `19`, `1C`, reserved voices, `E0`, `E1..`) | dropped and counted |

## 68.5 The user path in the app

`openSong` detects the FF8 marker, calls `importFf8`, sets `seq_` and `driverId_ = "ff8"`, and passes the
synthesized bank to `Playback::load` as an override labelled `FF8 sample bank (N channels, M programs)`.
`flattened_` is deliberately kept as a **real FF7 host image** (the default Prelude is loaded if the
previous image was empty or also FF8): the export and bank paths build on that image, and an FF8 overlay in
it would make the PSF export read a bank table that is not there.

The **instrument mapping modal** the FF4/FF5/FF6 imports use is shown for FF8 too, and it is wired the
way those imports are:

* **The rows are INSTRUMENTS, not samples.** Each FF8 bank slot is one row (a key-split multisample),
  each direct `A1` art is a row, and the drum kit is a row. Slots the sequence never selects are included
  — slot 0 is the shared global patch, so the Strings are map-able even in a song that never programs it.
  A row's play button auditions that instrument through the synthesized FF8 bank.
* **Both audition columns have real banks.** The input column plays the FF8 bank above; the output column
  plays the project's locked FF7 bank loaded from `flattened_`. The first version passed no preview banks,
  so both buttons fell back to the Player's synthetic beep — the user's *"I can't hear the instruments
  playing when I press play on the FF8 input instruments"*. Verified headlessly with
  `AKSEQ_MAP_PREVIEW_DEMO`: input rows peak 2,500..6,000 LSB and output rows peak ~5,200 through the
  99-articulation FF7 project bank.
* **Track consolidation checkbox.** The modal carries "Merge tracks with empty parts to fit all
  channels", checked by default. It is an import decision read by both accept buttons: when unchecked the
  shell re-converts with `Ff8ImportOptions::mergeEmptyTracks = false` before arranging/loading, so the
  sequence, bank and program table all agree with the choice.
* **Arrange now works, and it is the host bank with a rewritten sequence.** *Convert Original / Replace
  Soundbank* keeps the FF8 bank. *Arrange to Driver* **does not touch a bank at all**: it rewrites the
  converted sequence's baked `0xA1` program numbers to the FF7 programs the user chose for each instrument
  row (`arrangeFf8SequenceOnFf7`, using `programRow`), then plays through the FF7 host bank that
  `flattened_` already carries. A row left at "no suggestion (leave unchanged)" keeps the host's own
  mapping of the same number, masked to the FF7 driver's one-byte/128-record program space. This is the
  user's rule: *"arranged mode in FF8 to FF7 music would just utilize FF7's samples"* - no per-sample
  change and no bank redirect exists on this path. The earlier arrangement redirected a *copy* of the FF7
  bank's `programMap` while the sequence still named FF8 programs; that could not be exported as an FF7
  sequence (its A1 operands were not the host's) and the shell no longer calls it (`arrangeFf8BankOnFf7`
  remains for the FF8 test and FF9's own path). The export of an arranged song carries no bank rewrite:
  `psfBankRewrite` returns an empty closure for driver `ff8` after the arrange branch set
  `arrangedOnHostBank_`, and `psfExportForCheck` prints "bank the image's own".

Reloads caused by edits must not lose an imported bank: `Playback::load` re-finds the bank from
`flattened_` when no override is passed, so `commitEdit`, `undoEdit`, `redoEdit` and the reverb rebuild
now hand the current override back (`bankWasOverridden() ? sharedBank() : nullptr`). Before this, an
imported bank survived until the first edit and then silently reverted to the FF7 host bank.

**The Songs tab's preview plays FF8 documents (fixed 2026-10-18).** The sidebar's song list and the Open
modal both reach one function, `MainWindow::previewPlaySong`, and its folder branch used to hand every
`.psf` to the FF7 decoder. An FF8 document is a PS-X EXE with an AKAO VERSION_3_1 sequence and no FF7
header, so the decode failed and the preview produced no audio — measured against that build with
`diag_song FF8PSF/102 Balamb Garden.psf`: "no AKAO sequence header found in the image". That branch now
detects FF8 with the same `looksLikeFf8Image` predicate `openSong` uses and previews through `importFf8`
and the song's own synthesized bank. It deliberately shows **no mapping modal**: browsing a list must not
ask a question per row, and the import's own bank is the sound the modal's "Convert Original" keeps.
Arranging to FF7 samples still happens by opening the song, where the choice belongs. FF9 got the twin
branch (with its `length`-tag clamp) in the same fix; [docs/76](76-ff9-input-driver.md) §4 records it.

Verified by `--selftest-songlist-preview`, which presses the Songs tab's **own Preview button** (the
button → `previewPlayRequested` → shell connection, not the slot behind it) for one FF7, FF8 and FF9
document and then renders two seconds of the sandbox player to measure the peak sample:

| Document | Before the fix | After the fix |
|---|---|---|
| `FF7PSF/101 The Prelude.minipsf` (control) | `started=1 playing=1 peak=4560` PASS | same PASS |
| `FF8PSF/102 Balamb Garden.psf` | `started=0 playing=0 peak=0` **FAIL** | `started=1 playing=1 peak=5433` PASS |
| `FF9PSF/105 Vivi's Theme.psf` | `started=0 playing=0 peak=0` **FAIL** | `started=1 playing=1 peak=2362` PASS |

## 68.6 Verification

```powershell
. .\tools\devshell.ps1
pwsh -File tools\ninja_locked.ps1 -BuildDir build-ui ff8_import psfinfo akseq-qt
.\build-ui\tests\ff8_import.exe
.\build-ui\tools\psfinfo.exe --ff8-import "FF8PSF\102 Balamb Garden.psf"
.\build-ui\tools\psfinfo.exe --ff8-render "FF8PSF\102 Balamb Garden.psf" scratch\ff8\impl\102.wav 60
.\build-ui\ui\akseq-qt.exe --selftest-songlist-preview
.\build-ui\ui\akseq-qt.exe "FF8PSF\102 Balamb Garden.psf" --screenshot scratch\ff8\impl\102.png --shot-delay 2500 --exit-after 7000
```

The test asserts, on 102: 26 source tracks → at most 24 kept, notes match the sequence count, tempo
rescaled to 18275, ≥20 baked programs, ≥50 samples (every song + shared sample), a >350,000-byte bank,
instrument rows present including "Instrument slot 0" for the global patch, every program assigned to a
row, `adsr == adsrFromFields(adsrFields)`, a 2 s render above the noise floor, and on the whole fixture
set: 86/86 import, every one with notes, no `0xF4`/`0xF8`/`0xEC`/`0xED`, ≤24 tracks. A synthetic
8-articulation host bank checks `arrangeFf8BankOnFf7` redirects mapped rows and leaves unmapped ones on
the host's own mapping. 908 Choir Chant additionally proves drum-only songs sound (16 drum notes, RMS
≈1590). The consolidation section imports 303/412 with the toggle on and asserts the channel count, the
source-track accounting, no overlapping notes inside a channel and the handoff resets; 203 is the negative
case (needs 31 channels, falls back to 24). 188 checks, 0 failures. The oracle, drum-pitch, loop-inflation,
export-plan and interleaved-tie regressions are sections [6]..[11].

Merged audio was compared with the unmerged render: 303's first 20 s correlates 1.0000 (the extra merged
parts are later in the song) and the whole render's RMS is unchanged (2787.8 vs 2786.6), so consolidation
did not disturb the parts that were already playing.

## 68.7 Known limitations (next increments)

1. **No loop markers** — the converted song plays one intro plus two passes linearly; the `length` tag
   ends it at the right time, but it does not loop in the player.
2. **Tracks beyond 24** are consolidated by non-overlapping parts when possible; 3 of the 14 songs with
   more than 24 tracks fit this way (303 Movin' 31 -> 23 channels, 412 Overture 27 -> 20, 402 Ride On
   27 -> 23). The other 11 need 25-31 non-overlapping channels because their parts overlap in time
   (measured: 102 needs 25, 203 needs 31, 409 needs 26); they keep the 24 busiest tracks and report why.
   Those songs are exactly what dynamic channel prioritisation will fix, not a static merge.
3. **Region selection is first-match key containment**, while the driver's scan is history-dependent
   (forward/backward from the previous region). Songs with wide overlapping zones may pick a neighbouring
   region for a note.
4. **Not mapped (counted):** `FE 1C` key-adjust windows, `FE 19` per-note expression fade, `FE 12` volume
   fade, secondary volume/pan offsets, and the reserved/unknown commands. **Region volume and the drum
   record's attenuation/pan/reverb bytes are no longer in this list**: the driver semantics were measured in
   [docs/79](79-ff8-drum-instrument-pan-reverb.md) and the converter now BAKES them into the converted
   stream as the FF7 driver's own `0xA3`/`0xAA`/`0xC2`-`0xC3` events before each note (option A of docs/79
   §79.7.2; the implementation, the driver table it obeys and its limits are
   [docs/81](81-instrument-standard.md), and `Ff8ImportStats::bakedVolumeEvents`/`bakedPanEvents`/
   `bakedReverbEvents` count what was written).
5. **No name-based mapping suggestions.** The modal's output column starts at "no suggestion (leave
   unchanged)" because FF8 has no instrument names without a catalogue; the user picks each FF7
   instrument by hand. Arrange still applies a sensible fallback for untouched rows.
6. **No sample catalogue or names** (deliberately: the user said cataloguing is later); the program
   labels the bank carries are `FF8 program N (art A)`.
6a. **The whole FF8 library cannot be resident at once, and the bank does not pretend it can.** Measured
   with the fixture: the shared psflib library is **30 unique samples** (id 0: 18 / 28,544 bytes; id 5:
   12 / 130,880 bytes), the largest song collection is **41 unique samples / 262,016 bytes**, and all 82
   song collections together hold **1,055 unique sample payloads / 11.36 MiB** (exact-byte dedupe). One
   song plus the shared libraries is at most ~71 samples / ~421 KiB, which fits; 11.36 MiB cannot fit in
   512 KiB, so a per-song bank is the model and the rest of the library is reachable by opening the song
   that owns it. Bank metadata capacity was raised to 4096 programs regardless.
7. **Converted length can exceed the container's `length` tag** on a few songs (measured: 215 Wounded,
   203 Martial Law, 212b Fithos Variation) because the loop pass is measured from the shared loop point
   and the tag is a shorter playback window. The app still stops at the tag (it is passed to `Playback`
   as the playback window), so this shows in the piano-roll length, not in what is heard.
8. **A 256-record shared collection (id 0) must be parsed before the song collection** or its filler
   records overwrite the song's 64..127 arts and every region points at one sample; the importer does the
   driver's load order (id 0, id 5, song) for exactly this reason. This was the one defect the first
   fixture run exposed and it is now covered by `tests/ff8_import.cpp`'s per-program sample assertions.

## 68.8 Oracle audit: every sample the real driver keys is imported, correctly looped and tuned

The audit's authority is the **PSF-SPU-Player** emulator core, running the real FF8 MIPS driver out of the
flattened PSF image (`C:\AI_Work\PSF-SPU-Player`, external checkout, read-only). The raw tracer
(`tools\psf_trace.ps1` wrapping `psf_spu_trace.exe`) records every SPU register write (`k=w`: SSA/LSAX/
PITCH/ADSR1/ADSR2/KEYON_LO/HI) and every 60 Hz voice snapshot (`k=v`). The importer side of the comparison
is its own source-sample origin table, exposed by `psfinfo --ff8-sample-map`: for every copied sample, the
real driver's address `collectionSpuDest + art.sampleOffset` (SSA byte address; the SSA register is that /
8) next to the synthesized bank's address, plus the art's loop offset, unity key, raw pitch multiplier and
ADSR base, and every alias art id that names the same bytes.

**Commands** (fixture set `FF8PSF/`, traces under `scratch/ff8/audit/traces/`; `AKSEQ_SPU_CACHE` and
`PSF_SPU_MCP_STATUS` point under `scratch\verify\psf-cache` so the checkout stays read-only):

```powershell
$env:AKSEQ_SPU_CACHE="$PWD\scratch\verify\psf-cache"
$env:PSF_SPU_MCP_STATUS="$env:AKSEQ_SPU_CACHE\mcp-live.json"
foreach ($s in @('102 Balamb Garden','106 Find Your Way','110 Force Your Way',
                 '318a Tears of the Moon','318b Tears of the Moon (Descent)','908 Choir Chant')) {
  $safe = $s -replace '[^A-Za-z0-9]','_'
  pwsh -NoProfile -File tools\psf_trace.ps1 -Psf "FF8PSF\$s.psf" `
       -Out "scratch\ff8\audit\traces\$safe-60.jsonl" -Seconds 60 -RequireAkao
}
python scratch\ff8\audit\audit_ff8_samples.py    # writes audit-report.{json,md}
```

`audit_ff8_samples.py` (scratch, not ctest - the external checkout may be absent) maps every traced key-on
back to `(collection, sample start)` through the real collection destinations and reports presence, loop
delta, ADSR provenance, identity and the converted-direction pitch match. Result over the six songs:

| song | driver-keyed distinct samples | missing from bank | loop delta | ADSR | pitch identity | converted notes -> trace key-on |
|---|---|---|---|---|---|---|
| 102 Balamb Garden | 21 (shared id 5 arts 36..41 + song 64,65,66,67,68,70,71,76,77,78,79,80,82,83,84) | **0** | 334/334 | 0 unexplained | 334/334 integer note | 322/322 |
| 106 Find Your Way | 15 (shared 32,36..41 + song 64..70,72) | **0** | 490/490 | 0 unexplained | 490/490 | 446/446 |
| 110 Force Your Way | 27 (shared 32,33,36..43 + song 64,68,69,70,72,73,75,79..84,86,91,92,93) | **0** | 1992/1992 | 0 unexplained | 1992/1992 | 1929/1999 |
| 318a Tears of the Moon | 28 (shared 32..39 + song 64..84) | **0** | 383/383 | 0 unexplained | 383/383 | 338/338 |
| 318b Tears of the Moon (Descent) | 28 (shared 32..39 + song 64..84) | **0** | 374/374 | 0 unexplained | 374/374 | 374/374 |
| 908 Choir Chant | 16 (all song-collection drum arts 64..79) | **0** | 16/16 | 0 unexplained | 16/16 | 16/16 |

How each column is measured:

* **driver-keyed**: distinct SSA (start address) values in key-ons that are not the provider's 24-voice
  register reset (SSA 0x200 / PITCH 0x3FFF). Mapped to the importer's origin table, so a mismatch would be
  a sample the importer did not copy. The canonical art list per collection is identical to the Lead's
  independent 60 s `ssa_map.py` list for 102 (the same 21 samples; the Lead's "23" was an arithmetic slip
  over that list) and to 908's 16 drum arts. 908's art 127 sighting is the filler alias of art 79: the
  origin table records it under `alias-only arts` because both ids name the same bytes, and the drum record
  carries art 79.
* **loop delta**: LSAX-written key-ons only. The driver does not rewrite LSAX for every key-on (110: 2016
  SSA writes, 1992 LSAX writes), so a stale loop address is skipped, not counted as a disagreement. A
  zero-length placeholder sample shares its start with the next sample but keeps its own loop, so the check
  accepts the loop of any art record that names the start (which fixed 110's 10 apparent mismatches).
* **ADSR**: the traced ADSR1/ADSR2 versus the bank program's composed fields. Every key-on is either the
  program's composed envelope or that envelope with the stream's own attack-rate override (0xAD); 0
  unexplained in all six songs. (The audit originally masked the direct-articulation ADSR2 down to the two
  bits the region path re-applies - see §68.10 defect 4.)
* **pitch identity**: `unityKey + 12*log2(PITCH / (4096*multiplier))` must land on an integer driver note
  using the origin table's copied unity key and raw multiplier; worst fractional note over all six songs
  0.043. The cents representation the FF7 articulation stores loses at most 0.50 cents.
* **converted notes -> trace key-on**: the honest direction for conversion fidelity, and per note, not an
  average. Every converted note in the first 60 s (track, tick, key, program/art, plus the track's 0xC0
  transpose and 0xD8 tuning state) must find a trace key-on of the same sample at the expected pitch. The
  trace's own clock runs at 0.9611x the converted timeline on this provider (fitted per song, used only to
  align the two clocks; sample/pitch/loop/ADSR facts do not use it). Unmatched converted notes are counted,
  not called pitch errors: 110's 70 are on the 3 of 27 source tracks the static 24-channel conversion
  drops, and 102's 12 unmatched key-ons are the two dropped tracks' voices.

**Drum pitch**: the driver pitches a drum hit from the kit record's **relative unity key**, not the
articulation's unity key. 908's 16 chant records all carry relUnity 53 against art unity 72, and the traced
PITCH is 1366 = 4096*2^((53-72)/12) on every one; emitting the art unity key played them 19 semitones
sharp. 318a's record art 64/relUnity 65 (art unity 72) is the same defect at 7 semitones. The audit now
checks 908 16/16, 318a/b 2/2 and 110 6/7 drum samples against the records' relUnity pitch set (110's one
"mismatch" is two records sharing one art, which per-sample matching cannot attribute; the parsed set
contains the observed pitch).

**What the trace cannot measure:** the absolute pregain (a track state at the moment of a hit), and the
reserved commands are still not mapped (§68.7.4). **Region volume and drum attenuation/pan/reverb are now
baked into the converted stream** (docs/79 §79.7.2 option A, docs/81), so a converted song's mix is no longer
missing them; sample identity does not imply bit-exact mix fidelity, and this audit makes no claim about
that.

## 68.9 The converted FF7-output export: the samples are loaded by the real FF7 driver

`Convert Original / Replace Soundbank` exports the FF8 song as a **converted FF7 song**: the converted
sequence laid out as an image-less FF7 sequence at the FF7 host's own sequence VMA (the Prelude host the
import already loaded: `songFolder_/101 The Prelude.minipsf`, else `FF7PSF/101 The Prelude.minipsf`), plus
a **compact copy of the synthesized bank** spliced into the host image by `replaceBankInImage`. Compact
means: the exported sequence's baked programs are `maxA1 + 1` records (`compactBankForExport`; program 0 is
always included because a track with no initial A1 starts there), so the FF7 host's 128-record table can
hold them; the samples are the whole imported set. The rest of the host's own record table is left in
place - `replaceBankInImage` now preserves the host's unused tail instead of zeroing it (§68.10 defect 6).

**The host must be the FF7 container, not the FF8 file.** `psfExportHost` used to return `songPath_` for
any song with a real file, which for an FF8 import is the FF8 `.psf`; `exportSong` then patched a converted
FF7 sequence into the FF8 overlay and `replaceBankInImage` failed with "the image carries no sample bank to
replace". Imported drivers now resolve the FF7 host exactly as ROM imports do, and `exportPsfTo` anchors an
image-less sequence (`length == 0`) to the host's decoded sequence VMA. The image-less export also goes
straight to `exportSong` instead of through `exportPsfToPath`: that wrapper laid the model out first, which
set its `length` and made `exportSong` take the image-preserving path and mix host sequence bytes into the
converted stream. Measured: a converted 106 exported that way crashed the real FF7 driver at 0.18 s
("BREAK!").

**The prove-it-through-the-real-driver commands** (files under `scratch/ff8/audit/export/`, traces beside
them; `AKSEQ_SPU_CACHE`/`PSF_SPU_MCP_STATUS` under `scratch\verify\psf-cache`):

```powershell
.\build-ui\ui\akseq-qt.exe "FF8PSF\102 Balamb Garden.psf" `
    --export-psf "scratch\ff8\audit\export\102-converted.minipsf" --exit-after 20000
.\build-ui\ui\akseq-qt.exe "FF8PSF\106 Find Your Way.psf" `
    --export-psf "scratch\ff8\audit\export\106-converted.minipsf" --exit-after 20000
$env:AKSEQ_FF8_ARRANGE_DEMO="1"
.\build-ui\ui\akseq-qt.exe "FF8PSF\102 Balamb Garden.psf" `
    --export-psf "scratch\ff8\audit\export\102-arranged.minipsf" --exit-after 20000
Remove-Item Env:AKSEQ_FF8_ARRANGE_DEMO
foreach ($f in @('102-converted','106-converted','102-arranged')) {
  pwsh -NoProfile -File tools\psf_trace.ps1 -Psf "scratch\ff8\audit\export\$f.psf" `
       -Out "scratch\ff8\audit\export\$f-trace.jsonl" -Seconds 15 -RequireAkao
}
python scratch\ff8\audit\audit_export.py
```

Measured on the exported files with the PSF-SPU-Player oracle (all three: `akaoDetected=1`,
**`akaoDriverType=1` = the real FF7 MIPS driver**, 15 s rendered, `renderFailed=0`, `sawPitchWrite=1`):

| export | bank the file carries | key-ons / 15 s | distinct SSA (byte) | SSA range vs bank | activity |
|---|---|---|---|---|---|
| 102-converted | spliced FF8 bank (26 records, 419,264 sample bytes at SPU 0x1020) | 313 musical | 12 | every SSA inside **0x01020..0x271D0** (the spliced FF8 bank window) and equal to a record start (12/12) | 13 voices ENVX>0 at the Lead's independent read (14 on the current file's per-voice census), max 32767; max 5 simultaneous keyed voices |
| 106-converted | spliced FF8 bank (17 records, 286,784 sample bytes) | 237 musical | 12 | every SSA inside the spliced window; 12/12 record starts | 15 voices ENVX>0; max 6 simultaneous |
| 102-arranged | the host Prelude bank, untouched (no rewrite) | 313 musical | 12 | every SSA is a host art start, **0x01160..0xC710** (the Prelude bank's own starts) | 14 voices ENVX>0; max 4 simultaneous |

The converted exports therefore play the FF8 samples through the **FF7 driver**, and the arranged export
plays the host bank's own samples with the sequence's program numbers rewritten - which is the user's rule
("arranged mode in FF8 to FF7 music would just utilize FF7's samples"). `scratch/ff8/audit/audit_export.py`
is the re-runnable check behind the table (driver type, SSA inside the carried bank and equal to a record
start, nonzero PITCH/ADSR writes and voices reaching ENVX).

**The initial-state cluster: the lane-consolidated documents were unrecognised by every player.** The
user's follow-up report *"it seems FF7 PSF exports are not working (the PSF stream is corrupted and doesn't
play music)"* was a second defect in this path, and it was **identification, not playback**: the failing
files still made register writes and keyed notes, but every PSF player reported `akaoDetected=0`.

The rule [D] is the PSF-SPU-Player's early-format detector
(`audacious_akao_initial_state_from_track`, `source/src/providers/psf2_provider_audacious.cc`): it scans
**track 1's first 128 bytes** for an `0xE8` tempo (nonzero period), a valid `0xFD` time signature and an
`0xFE` measure, and requires the three addresses within one 64-byte window. FF8's track consolidation copies
a source track's events - its tick-0 globals included - onto a lane track, so the tempo can land on a LATER
track while track 1 keeps only the default FD/FE block. Measured before the fix: FF8 `303 Movin'` exported
with track 1 = `fd 30 04 fe 01 00 ...` and its tick-0 `E8` at sequence `+0x3438` on a later track; the file
reported `akaoDetected=0`/`driverType=0` while keying the same 38 notes in 4 s that it keys after the fix.
The documents whose source tracks exceed 24 (`102, 108, 110, 203, 206, 214, 303, 313, 317, 402, 406, 407,
409, 412 Overture`) are the ones that consolidate or drop; `104a`/`105`-style documents keep every track and
never showed the defect.

**The fix is shared with FF9 and lives in the encoder** (`normaliseInitialStateBlock`,
`core/src/codec/akao/akao_encode.cpp`, called from `layoutImageLessSequence`): usable tick-0 `FD`/`FE`/`E8`
events are moved to the FRONT of track 1 in the order FD, FE, E8; a genuinely missing one is injected
(`FD 30 04`, `FE 01 00`, `E8` with the model's first tempo / `0x4444` fallback); only tick-0 globals move; a
sequence that already carries a detectable trio is returned byte-identical. docs/76 §12 records the same rule
with the FF9 evidence and the regression tests.

Measured through the PSF-SPU-Player, 4 s each, converted + arranged exports (`tools\psf_trace.ps1
-RequireAkao`; files/traces under `scratch/ff7export/matrix/`):

| export | `detected`/`driver` | key-ons / 4 s | voices ENVX>0 | renderFailed |
|---|---|---|---|---|
| 102 converted (control, already passed) | **1 / 1** | 70 | 6 | 0 |
| 303 converted (was 0 / 0 before) | **1 / 1** | 38 | 4 | 0 |
| 402 converted | 1 / 1 | 69 | 4 | 0 |
| 412 Overture converted | 1 / 1 | 19 | 2 | 0 |
| 108 converted | 1 / 1 | 2 | 0 | 0 |
| 110 converted | 1 / 1 | 260 | 10 | 0 |
| 203 converted | 1 / 1 | 133 | 19 | 0 |
| 206 converted | 1 / 1 | 71 | 3 | 0 |
| 313 converted | 1 / 1 | 42 | 11 | 0 |
| 317 converted | 1 / 1 | 37 | 15 | 0 |
| 406 converted | 1 / 1 | 44 | 2 | 0 |
| 407 converted | 1 / 1 | 97 | 5 | 0 |
| 409 The Extreme converted | 1 / 1 | 59 | 3 | 0 |
| 214 Premonition converted | 1 / 1 | 190 | 7 | 0 |
| 121 Roses and Wine converted (low-track control) | 1 / 1 | 22 | 3 | 0 |

Every arranged twin of these documents was exported and traced the same way and reported `detected=1`,
`driverType=1`, `renderFailed=0`; the arranged files carry the host bank unchanged (the rule above), so the
sequence bytes are the only difference from the converted twin (each arranged file is ~721 KB - the host
bank - against ~548-579 KB for the spliced converted one). The crash the matrix exposed in the largest
documents (214 Premonition, 407 The Legendary Beast, 409 The Extreme; FF9 205) is **fixed and measured**.
AddressSanitizer placed it in `core/src/edit/song_edit.cpp` (`exportSong`): the encoded sequence was copied
into the SOURCE program unconditionally, but an imported song's source is the FF7 host container whose
overlay is a 0x8000-byte PS-X EXE text - these converted sequences are 40-66 KB, so the copy overran the
heap (`WRITE of size 65353` for 407, 55915 for 214, 44298 for 409 The Extreme, 40575 for FF9 205; the
Release fail-fast codes 0xC0000374/0xC0000409 were this). Sizes between 0x8000 and 0x10000 overran it
silently (131/402/317), which is why their files were correct - the container is rebuilt from the flattened
image and the patched source program is thrown away. The fix copies only when the sequence fits, skips the
redundant copy when the container will be rebuilt from the flattened image (byte-identical output), and
otherwise returns a structured error instead of overwriting the heap. Measured after: **5 converted + 5
arranged exports of each of 214/407/409 The Extreme exit 0** with byte-identical sizes to the known-good
files (214 577657/720935, 407 577608/721026, 409 579523/720588 bytes) and each traced
`akaoDetected=1`/`driverType=1` with music (214 190 key-ons/7 voices, 407 97/5, 409 59/3). The new
regression section `tests/ff7_export.cpp` [4] fails deterministically on the pre-fix code under ASan and
passes at 195 checks / 0 failures after it. 108's 2 key-ons / 0 ENVX in its first 4 s is the song's own
quiet opening, not silence of the file: `psfinfo --ff8-render` of the SOURCE also peaks at 0 over its first
8 s, while a 20 s render peaks at 5316 (source) and 1452 (converted export).

**The exported container's tag section is the spec-canonical form.** `psf::rebuildTagSection`
(`core/src/psf/psf_file.cpp`) wrote `"[TAG]\n"` before the tag text: an empty first tag line between the
5-byte signature and the first tag, which neither the Corlett spec nor any real fixture produces (strict
parsers may read the remainder as invalid). It now writes `"[TAG]"` immediately followed by the tag lines -
`utf8=1` once from the parsed declaration, then the tags - which is the fixture's own form. Measured on an
exported converted file before the fix: `[TAG]\nutf8=1\n...`; after: `[TAG]utf8=1\n...`, byte-identical to
`FF7PSF/101 The Prelude.minipsf`'s signature head. Files with no tag edit still re-emit their original tag
bytes (`serialize` preserves `tagSection`), so this changes only rebuilt sections. The round trip is asserted
by `tests/ff7_export.cpp` (serialise -> parse, tags equal, CRC valid) and the existing `gate_psf_robustness`.

**A converted song needs a non-zero sequence id.** The FF8 importer set `seq.id = 0` to avoid the Player's
id-82 One-Winged-Angel special case, but the real FF7 driver treats sequence id 0 as "no sequence": a
converted 102 exported with id 0 ran the driver and keyed only the register-reset voices, while the same
file with id 1 keyed 211 notes in 15 s with 13 voices in ENVX. The id is now 1 (82 still avoided).

## 68.10 Defects the oracle audit found and fixed

1. **Track-local A1 program numbers were not globalised** (102: 152 of 153 wrong; most tracks played
   another track's program). Fixed in `importFf8` with the merge-order remap, exposed as
   `Ff8Import::sourceTrackPrograms`; tested by `tests/ff8_import.cpp` [7], which fails if the remap is
   removed.
2. **Drum notes were emitted at the art's unity key instead of the record's relative unity key** (908: 19
   semitones sharp on all 16 chant records). Fixed in `walkTrack`; tested by [9].
3. **Counted loops re-entered AT the 0xC8 instead of after it.** The driver pushes the stream pointer after
   the opcode; re-entering at the LoopStart pushed a fresh frame and count every pass. 110 Force Your Way
   converted to 2,856 s / 27,130 notes / 10,886 loop passes; after the fix 315.78 s / 7,292 notes / 5,222
   passes, and its converted-note/trace-key-on match went from 69% to 96.5%. Tested by [8].
4. **Direct-articulation notes got a masked ADSR2.** The region-composition path re-applies only two ADSR2
   bits; the direct path must use the art record unchanged (`0x5FC7`, not `0x2020`), which had left every
   direct-art program with sustainRate 0 / release rate 0. That is 106's whole melodic layer (1,330 notes).
   Fixed in `composeMelodicAdsr`.
5. **The exported sequence's programs and the spliced bank had to agree.** Handled by
   `compactBankForExport` + the shell's span computation; tested by [10] (records written == span, every
   record address inside the spliced section).
6. **A zeroed record tail crashes the real FF7 driver.** A converted 106 (17 records) exported with the
   host table's tail zeroed crashed the driver with "BREAK!" at 0.18 s; the same file with the host's own
   tail records played (78 key-ons in 5 s). `replaceBankInImage` now keeps the host's records for the
   entries the exported bank does not name.
7. **Image-less exports took the image-preserving encode path** (host bytes mixed into the converted
   stream) and were anchored to the source game's overlay VMA. Fixed in `exportSong` / `exportPsfTo` /
   `psfExportHost`.
8. **Sequence id 0** (above).
9. **A tie separated from its note by a control event was dropped, cutting long notes short.** The fold
   rule extended a note only while the *immediately preceding emitted event* was the note. FF8's ordinary
   held-note shape interleaves the ties with parameter changes - `Note, Tie, ExpressionFade, Tie,
   ExpressionFade, Tie, ...` - so every tie after the first interleaved control was orphaned. Measured on
   the user's report, 901 The Landing (Alternate): the raw stream of track 3 is `Note(96) + TieLen(72) +
   ([ExpressionFade, Tie(192)] x 5) + Tie(192) x 5 + Volume + Tie(48)` = **2136 ticks**, and the real driver
   (PSF-SPU-Player tracer, SSA `0x0B000`) keys that pad at 0.09 s and re-uses the voice at **43.8 s**; the
   conversion emitted **168 ticks (3.5 s)**. Corpus-wide, 70 of the 86 documents contain ties separated from
   their note by control events (14,666 orphaned ties), so this is a class, not one song. The walk now keeps
   the index of the last emitted Note (`lastNoteEvent`, replaced by a new note, cleared by a rest) and
   extends its `duration` and `deltaTime` across control events; the image-less model's exporter already
   turns a note that owns events inside its span into a note byte plus tie bytes. Tested by [11], which
   asserts the pad is 2136 ticks and has no later note before that.

## 68.11 Oracle caveats and open items

* **The audit clock is not the model clock.** The provider's traced wall time runs at ~0.9611x the
  converted timeline (same ratio across five songs), so the note-to-key-on alignment fits a line per song.
  Sample identity, loop addresses, ADSR and pitch identity do not depend on it. The converted tempo itself
  is unchanged (102 = 196.2 s converted vs its 198 s tag).
* **110's converted length (315.8 s) still exceeds its 3:41 tag** - the documented intro + two loop passes
  model (§68.7.7), now at a plausible scale rather than the inflated 2,856 s.
* **Region selection remains history-dependent** (§68.7.3); 110's 70 unmatched converted notes are on its 3
  dropped source tracks and dense arpeggios. Region volume and drum attenuation/pan remain unmapped
  (§68.7.4).
* **FF9 is only half-covered.** The host/anchoring/image-less-export fixes are written against driver id
  (not "ff8"), so they apply to FF9 too, but FF9's *arrange* path still uses `arrangeFf9BankOnFf7` and its
  export would splice an FF9-derived bank, not the host's. That needs the same sequence-rewrite treatment
  as §68.5 before FF9 arranged export can be claimed.


