# Zelda 64 / Majora's Mask system-menu sound effects: the stereo is in the sequence

**Round 2026-11-30.** The user's report: *"For zeldaN64 and Majora's mask, I'm hearing sound effects with
stereo sequences (especially the system menu sound effects). Are they done that way in the sequence? If so,
can we please begin supporting that?"*

**Answer: yes, it is authored in the sequence** — per layer, as `notepan` (0xCA) positions plus the bank
handler's `panweight` blend, and on Majora's Mask also as the AL `effects` stereo/headset bit (0xD0 0x80).
This document records the evidence, the two defects that kept it out of 8Cetra, the fix, the measurements,
and the one thing that is still not carried.

Tags: **[C]** read from source (path:line), **[M]** measured on this machine, **[?]** unresolved.

---

## 226.1 What the sequence actually says

The two decompilations ship the handwritten SFX programs as MML source, with every instruction's byte
offsets in comments:

* Ocarina of Time: `oot/assets/audio/sequences/seq_0.prg.seq` (655,296 B, `NA_BGM_GENERAL_SFX`).
* Majora's Mask: `mm/assets/audio/sequences/seq_0.prg.seq` (1,232,826 B).

The general-SFX program dispatches a game request through a per-bank **handler** channel: the handler waits
for an id in sequence IO ports 4/5, runs its per-request setup, and `dyncall`s the per-effect channel
script out of that bank's dyntable. The stereo is in two places:

| game | what | where | value |
|---|---|---|---|
| OoT | system handler's stereo weight | `systembank_handler_1`, 0x56FE (`0xDC 0x00`) | `panweight 0` — the layer's pan wins |
| OoT | system handler's stereo law | 0x56FA (`0xD0 0x00`) | `effects FALSE` — the plain pan law |
| OoT | `NA_SE_SY_WIN_OPEN` | CHAN_57B9 -> LAYER_57C7 / LAYER_57DF | `notepan 54` / `notepan 74` (a left/right pair) |
| OoT | `NA_SE_SY_WIN_SCROLL_LEFT` | CHAN_5BBE -> LAYER_5BCC, 0x5BCC | `notepan 24` |
| OoT | `NA_SE_SY_WIN_SCROLL_RIGHT` | CHAN_5BE8 -> LAYER_5BF6, 0x5BF6 | `notepan 104` |
| OoT | `NA_SE_SY_DECIDE` | CHAN_58E9 -> LAYER_590D, 0x590F..0x592D | `notepan 34, 94, 34, 94, 34, 94, 64` |
| MM | system handler's stereo weight | `systembank_handler_1`, 0xA4A9 (`0xDC 0x00`) | `panweight 0` — **after** the wait loop |
| MM | system handler's stereo law | 0xA491 (`0xD0 0x80`) | `effects TRUE` — the AL stereo law |
| MM | `NA_SE_SY_WIN_OPEN` | CHAN_SY_WIN_OPEN -> LAYER_A58F / LAYER_A5A7 | `notepan 54` / `notepan 74` |
| MM | `NA_SE_SY_WIN_SCROLL_LEFT` / `_RIGHT` | LAYER_A9B9 / LAYER_A9E3 | `notepan 24` / `notepan 104` |
| MM | `NA_SE_SY_DECIDE` | LAYER_A6D5 | `notepan 34, 94, 34, 94, 34, 94, 64` |

So the "stereo sequences" are not a runtime effect of the menu's screen position: the pan positions are
hand-written into the sequence's layer scripts. The engine's law for them is
`oot/src/audio/internal/playback.c:11-101` (`Audio_InitSampleState`): the final note pan is
`(panChannelWeight * channelPan + (128 - panChannelWeight) * layerPan) / 128` (docs/166 §4.7), and the
`effects` bit selects `gStereoPanVolume`/`gHeadsetPanVolume` instead of `gDefaultPanVolume`.

**The two games differ on purpose**: OoT's system bank clears the stereo law (`effects FALSE`), so its menu
positions use the default pan law. MM's system bank sets it (`effects TRUE`), so its menu positions use the
wider AL stereo law. That is why the user hears the effect "especially" in Majora's Mask.

## 226.2 Defect 1 — the handler state was stripped (both games)

`decodeChannelScriptAtOffset` decodes a row in its channel context: it finds the channel's prologue from
the sequence header's `startchannel` commands and redirects the prologue's first control transfer at the
row. Then it **stripped every channel command before the row's entry point** ("they are channel init, not
the effect"). That strip removed the handler's `panweight`, which is exactly the command that makes the
layer's `notepan` audible. With `panweight` gone, the mapper's default weight (128, channel pan wins) was
used, and every system-bank pan became the channel's centre pan.

Measured on the shipped decoder before this round (real OoT cartridge, `SFX_ENGINE_system_*`):

| row | sequence says | model emitted |
|---|---|---|
| `SFX_ENGINE_system_000` (WIN_OPEN) | 54 and 74 | 64, 64 |
| `SFX_ENGINE_system_037` (SCROLL_LEFT) | 24 | 64 |
| `SFX_ENGINE_system_038` (SCROLL_RIGHT) | 104 | 64 |
| `SFX_ENGINE_system_008` (DECIDE) | 34/94/... | 64 |

**[M] probe `scratch/n64/probe/sfx_probe.cpp` + `build-ui/tools/sfx_probe.exe`.**

## 226.3 Defect 2 — Majora's Mask's engine rows were not enumerated at all

`enumerateN64SoundEffects` refused MM's engine-script class by name ("the MM seq-0 layout is not the OoT
seven-CHAN-table one ... MM mixes TABLE-section dyntables"). MM's catalogue therefore carried its 541 font
SFX entries and nothing from the system/item/player/... banks: the menu effects the user asked about were
absent from the Effects tab, not merely centred.

MM's own decomp declares the layout (`mm/tools/extract_audio.py:179-194`): the handler set is 2-3 channels
per bank and the dyntable is selected from the id's high bits, but the CHAN tables are contiguous. That
makes a bank one table:

| bank | sequence-0 offset | entries |
|---|---|---|
| player | 0x012E | 464 |
| item | 0x1990 | 112 |
| environment | 0x23E8 | 464 |
| enemy | 0x567E | 733 |
| system | 0xA4C1 | 96 |
| ocarina | 0xB163 | 16 |
| voice | 0xB30E | 390 |
| **total** | | **2,275** |

OoT keeps its own layout (player 224, item 80, environment 248, enemy 499, system 72, ocarina 8, voice 128 =
1,259). The layout is chosen by the set's ABI and validated structurally (every entry must be a script
offset inside the set's own sequence-0 blob), so a different build is refused by name rather than read at
guessed offsets.

## 226.4 The fix — decode the row at the handler's dispatch

`decodeZeldaRowAtDispatch` (`core/src/codec/n64/n64_sfx.cpp`) runs the handler the way the engine does once
a request has arrived:

1. decode the handler; the wait loop's back edge is the only backward jump the walk reaches;
2. point that jump past the loop and decode again, so the post-loop setup executes and the handler's
   one-byte `dyncall` appears;
3. overwrite the `dyncall` byte with a channel `jump` to the row (the two bytes it overwrites are the
   handler's post-dispatch loop, unreachable once the jump is taken: no real script byte changes);
4. decode, then keep the row's own commands plus the handler's inherited STATE commands (`pan`, `panweight`,
   volume/gain, instrument/font, reverb, `effects`) and drop its flow and table/IO plumbing, which describe
   the handler rather than the effect.

Step 1-2 is what MM needs: its `panweight 0` is at 0xA4A9, i.e. **after** the wait loop, so redirecting the
loop's first instruction (the old behaviour) could never see it. OoT's is before the loop (0x56FE), which is
why OoT needed only the strip removed — but both now run the same path, so both inherit the handler's
`effects`/`font`/`reverb` state too. If any step cannot be established the old prologue redirect is used
and the report names why (never a silent fallback).

The mapper already composed the pan law (`applyPanLaw`, 2026-11-14): the channel `pan`/`panweight` timeline
merged with the layer's `notepan` timeline at the sequence's weight, emitted as `0xAA Pan`. With the
handler's `panweight 0` restored, that blend now uses the layer's value, which is the authored position.

## 226.5 Measurements

Model (real cartridges, `decodeN64SoundEffect` -> `N64Import::sequence` 0xAA events) **[M]**:

| row | OoT cartridge | MM cartridge |
|---|---|---|
| `SFX_ENGINE_system_000` | 54, 74 | 54, 74 |
| `SFX_ENGINE_system_037` | 24 | 24 |
| `SFX_ENGINE_system_038` | 104 | 104 |
| `SFX_ENGINE_system_008` | 34, 94, 34, 94, 34, 94, 64 | same |

MM catalogue: **2,817 rows** = 541 font + 2,275 engine + 1 honest unenumerable-class row. OoT: 1,437 = 177 +
1,259 + 1 (unchanged).

Render (`tools/psfinfo --n64-sfx <rom> <row> out.wav 1.5`, 44.1 kHz stereo) **[M]**:

| file | L RMS | R RMS | L/R |
|---|---|---|---|
| MM `system_037` (SCROLL_LEFT, pan 24) | 716.8 | 372.7 | **+5.7 dB** |
| MM `system_038` (SCROLL_RIGHT, pan 104) | 368.4 | 716.8 | **-5.8 dB** |
| MM `system_000` (WIN_OPEN, 54+74) | 839.1 | 810.1 | +0.3 dB (a symmetric pair: the width is in the two layers' difference, not the balance) |
| OoT `system_037` | 716.8 | 372.7 | +5.7 dB |

The mirrored pair is the check: the two SCROLL effects are the same notes with opposite authored positions,
and the render's balance mirrors to within 0.1 dB. The OoT and MM renders of `system_037` are bit-identical
because they use the same soundfont sample, the same notes and the same position — the `effects` law is not
yet applied (§226.6), which is also why the OoT/MM pair does not differ here.

Gate: `tests/n64_sfx.cpp` now pins every value above on the real OoT and MM cartridges (the cartridge route
runs when the extracted census set is absent). The pins fail on the pre-fix behaviour: 64 everywhere, and on
MM the rows did not exist at all. `n64_import` 581/581, `tools/verify_area.ps1 -Area n64` 22/22.

## 226.6 What is still not carried — the AL stereo/headset GAIN LAW

The pan **positions** are carried. The gain **law** the `effects` bit selects is not:

* `Audio_InitSampleState` (playback.c:42-101) selects `gHeadsetPanVolume` (headset mode, plus the Haas
  delay) or `gStereoPanVolume` + the "strong left/right" bits (stereo mode) instead of
  `gDefaultPanVolume`.
* The decomp's `gStereoPanVolume` table is **not a monotonic pan law**: at pan 24 it gives a 20.6 dB L/R
  ratio, at 32 it is 45.1 dB, at 40 it is 14.0 dB again. That shape cannot be a plain gain table, so the
  engine's remaining behaviour (the strong-side bits, the RSP mixer's cross-feed, the Haas delay) is not
  understood from the table alone, and implementing it as a gain law would be a guess. **[?]**
* The model's `0xAA Pan` carries a position, not "use law X"; a faithful carry needs a model-level
  pan-law flag (a track-scope control event the Player reads). That is the next increment, named here and
  counted: `N64ImportStats::perNotePanEvents` is now documented as the **stereo/headset pan-law site count**
  (the pan positions are carried; the law is the gap), and the report line says exactly that instead of
  claiming "per-note pan dropped".

So: the sequence's stereo positions now sound; the source's wider stereo law on MM (and the headset Haas
effect) remains a measured, named gap rather than a silent one.

## 226.7 Files

* `core/src/codec/n64/n64_sfx.cpp` — the two layouts, the ABI-keyed layout selection, the handler-dispatch
  decode, the inherited-state whitelist, the honest law line.
* `core/include/akseq/codec/n64/n64_sfx.h` — the shape-(b) contract, both layouts, the decode context.
* `core/src/codec/n64/n64_import.cpp`, `core/include/akseq/codec/n64/n64_import.h` — the
  `perNotePanEvents` meaning and report line.
* `tests/n64_sfx.cpp` — the cartridge gate (OoT + MM pan pins, the MM layout counts).
* `tests/n64_import.cpp` — the reordered report line.
