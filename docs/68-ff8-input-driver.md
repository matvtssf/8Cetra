# 68. The FF8 input driver — VERSION_3_1 songs as static-channel FF7 songs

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
| notes `0x00..0x83`, ties `0x84..0x8E`, rests `0x8F..0x99` | FF7 note/tie/rest model; written span minus the driver's two-tick cut, full span under a tie or `CC` slur |
| `0xF0..0xFD` explicit-length note/tie/rest | same, with the explicit length |
| `FE 00` tempo (u16, `BPM = t/218.4533`) | `0xE8` with the operand rescaled to the FF7 divisor (`t × 214.998204/218.4533`; 18569 → 18275) |
| `FE 02` reverb depth | `0xEA` |
| `FE 15` / `FE 16` meter / measure | `0xFD` / `0xFE` (display events; the Player ignores them, the views do not) |
| `FE 04`/`FE 05` drum on/off | state only — drum notes are baked as programs; no `0xEC` is emitted |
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
* **Arrange now works.** *Convert Original / Replace Soundbank* keeps the FF8 bank. *Arrange to Driver*
  creates a copy of the FF7 host bank whose `programMap` redirects every program of a mapped instrument
  row to the chosen FF7 articulation (`arrangeFf8BankOnFf7`). The sequence is not rewritten — its baked
  `A1` numbers keep working — so the same notes play FF7's samples and instruments. Rows left at
  "no suggestion (leave unchanged)" fall back to the host's own mapping.

Reloads caused by edits must not lose an imported bank: `Playback::load` re-finds the bank from
`flattened_` when no override is passed, so `commitEdit`, `undoEdit`, `redoEdit` and the reverb rebuild
now hand the current override back (`bankWasOverridden() ? sharedBank() : nullptr`). Before this, an
imported bank survived until the first edit and then silently reverted to the FF7 host bank.

## 68.6 Verification

```powershell
. .\tools\devshell.ps1
pwsh -File tools\ninja_locked.ps1 -BuildDir build-ui ff8_import psfinfo akseq-qt
.\build-ui\tests\ff8_import.exe
.\build-ui\tools\psfinfo.exe --ff8-import "FF8PSF\102 Balamb Garden.psf"
.\build-ui\tools\psfinfo.exe --ff8-render "FF8PSF\102 Balamb Garden.psf" scratch\ff8\impl\102.wav 60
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
case (needs 31 channels, falls back to 24). 84 checks, 0 failures.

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
4. **Not mapped (counted):** region volume (`track+0x10A`), drum attenuation and pan/reverb byte, `FE 1C`
   key-adjust windows, `FE 19` per-note expression fade, `FE 12` volume fade, secondary volume/pan offsets,
   and the reserved/unknown commands.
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
