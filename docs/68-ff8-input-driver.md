# 68. The FF8 input driver — VERSION_3_1 songs as static-channel FF7 songs

This document describes the input driver added for the FF8 round: it reads an FF8 (AKAO
`VERSION_3_1`) document out of its flattened PS-X EXE image and converts it into the model this build's
existing player already speaks — an FF7-shaped `Sequence` plus a hand-built `AkaoBank`. It is the
implementation companion to the research docs [61](61-ff8-akao-driver-reference.md),
[62](62-ff8-bank-and-sample-format.md), [63](63-ff8-sequence-opcodes-and-effects.md),
[64](64-ff8-driver-code-map.md) and the plan [65](65-ff8-implementation-plan.md).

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

**The bank is synthesized.** The used sample spans of the three resident collections are copied verbatim
(16-byte ADPCM blocks, loop offsets preserved) into one contiguous section at SPU `0x2000`; each program
gets an articulation with those absolute addresses, the composed ADSR register (and its eight fields, so
sequence ADSR commands can edit it), the art's unity key, and the art's raw pitch multiplier expressed as
a cents fine tune. No sample catalogue is built: program labels are just `FF8 program N (art A)`.

**The walk is an execution walk, one output track per source track.** Per track it follows forward
`FE 06` jumps, expands counted `0xC8`/`0xC9` (and `FE 08`/`FE 09`) loops, and **inlines an alias track**:
a short setup followed by a backward `FE 06` into an earlier track's stream is FF8's static layering, so
the walk continues at the target. The song's own backward jump is unrolled into one intro plus two loop
passes and then left linear — the file's `length` tag then ends playback at the same time the real song
would, without asking the Player to loop a sequence that has no loop markers.

More than 24 source tracks cannot sound on 24 channels: alias tracks are dropped first (a part another
track already plays), then the emptiest tracks down to 24. That count is reported, not hidden.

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

The **instrument mapping modal** the FF4/FF5/FF6 imports use is shown for FF8 too. Its default button
(*Replace Soundbank / Convert Original*) plays the FF8 bank and therefore keeps the FF8 samples. The
*Arrange to FF7 instruments* button is not implemented for FF8 yet; choosing it keeps the FF8 bank and
says so in the status bar rather than silently doing nothing.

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
rescaled to 18275, ≥20 baked programs, ≥4 samples, a non-empty block-aligned bank whose articulation
addresses are inside it, `adsr == adsrFromFields(adsrFields)`, a 2 s render above the noise floor, and on
the whole fixture set: 86/86 import, every one with notes, no `0xF4`/`0xF8`/`0xEC`/`0xED`, ≤24 tracks.
908 Choir Chant additionally proves drum-only songs sound (16 drum notes, RMS ≈1590).

## 68.7 Known limitations (next increments)

1. **No loop markers** — the converted song plays one intro plus two passes linearly; the `length` tag
   ends it at the right time, but it does not loop in the player.
2. **Tracks beyond 24** are dropped (alias tracks first). 14 FF8 songs exceed 24 tracks.
3. **Region selection is first-match key containment**, while the driver's scan is history-dependent
   (forward/backward from the previous region). Songs with wide overlapping zones may pick a neighbouring
   region for a note.
4. **Not mapped (counted):** region volume (`track+0x10A`), drum attenuation and pan/reverb byte, `FE 1C`
   key-adjust windows, `FE 19` per-note expression fade, `FE 12` volume fade, secondary volume/pan offsets,
   and the reserved/unknown commands.
5. **Arrange to FF7 instruments** in the mapping modal is not implemented; only the FF8 bank path.
6. **No sample catalogue or names** (deliberately: the user said cataloguing is later); the program
   labels the bank carries are `FF8 program N (art A)`.
7. **Converted length can exceed the container's `length` tag** on a few songs (measured: 215 Wounded,
   203 Martial Law, 212b Fithos Variation) because the loop pass is measured from the shared loop point
   and the tag is a shorter playback window. The app still stops at the tag (it is passed to `Playback`
   as the playback window), so this shows in the piano-roll length, not in what is heard.
8. **A 256-record shared collection (id 0) must be parsed before the song collection** or its filler
   records overwrite the song's 64..127 arts and every region points at one sample; the importer does the
   driver's load order (id 0, id 5, song) for exactly this reason. This was the one defect the first
   fixture run exposed and it is now covered by `tests/ff8_import.cpp`'s per-program sample assertions.
