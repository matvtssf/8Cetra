# Lufia 1/2 playback fixes — echo, drums and driver settings (2026-11-12)

**Scope:** `core/src/codec/snes/lufia_spc.cpp`, `core/include/akseq/codec/snes/lufia_spc.h`,
`core/src/codec/snes/lufia_to_akao.cpp`, `core/src/play/snes_auto_bank.cpp`, `tests/lufia_spc.cpp`.
The effect-tab side of the same user report is docs/182; the byte-level driver law and its spcplay
measurements are docs/183 (committed as `99a7a31e`).

**The user's report:** Lufia 1 has drums that do not play and wrong samples on some crash cymbals (example:
"Journey's End"); echo is missing on Lufia 1; Lufia 2 needs its driver settings; the driver is Neverland's, NOT
Akao (Akao SNES = FF4/5/6/CT/RD only); and some FF7 effect tabs (Crossfade, Sample Offset) appear where the
Neverland driver never has them.

---

## 1. Echo was decoded from the captured S-DSP registers — that is the pre-service state

A Lufia `.spc` snapshot is taken as the song starts. Its 128-byte S-DSP block is the state the game's LOAD
routine left, and the driver's echo service has not run yet: the captured **EON is 0 in 30/35 Lufia 1
snapshots** and **EVOL is 0 in 60+/63 Lufia 2 ones** (docs/183 §1/§2). The old decoder copied EDL/EFB/EVOL/EON/
FIR/MVOL straight out of that block, so it decoded "no echo" — and the bridge then had no routing mask, hence no
per-track `0xC2` cue. That is the user's missing Lufia 1 echo, exactly.

**Fix:** `decodeLufiaSpc` reads the driver's own ARAM shadows instead:

* **Lufia 1** (song-start block `$1664-$16C2`, echo service `$1FAD`): `$039D` EDL (=4), `$039B` EFB (=0x30;
  0x30/0x3C only per song), `$0392/$0393` EVOL L/R (=0x40), `$0390` MVOL (=0x48), `$039A` EON
  (= `0xFF & ~` the `$1F99` bit of every header entry whose bit 7 is set, so percussion tracks AND disabled
  `0xFF` slots are masked out), `$039E` FLG (echo enabled), FIR preset `$03A3` (=3) read from the table at
  `$1F25`.
* **Lufia 2** (load song `$356E`, echo reset `$42C4`, per-tick EVOL recompute `$40C2`): EDL = header `+$19`
  (`$08C9`), EFB `$08C8` (stream `FF 01` then overrides it), FIR preset `$08C7` (=0) read from `$3FDD`, MVOL
  `$08C3` (=0x70), EVOL = `($08C5/$08C6 * $08CA) >> 8` (already `arg*MVOL*2/256`), EON = `$A3 & $A7`, FLG
  `$08CE` (enabled after the load's buffer clear).

The bridge (`lufia_to_akao.cpp`) now also: keeps separate L/R EVOL shadows, scales Lufia 2's `FF 0D` operand by
MVOL (`arg*MVOL/128`) instead of copying the raw byte, keeps the *last* EVOL value instead of the maximum, and
**clears** the routing bit on `FF 04 EON off` (it used to emit `0xC3` but leave the global mask set).

**Measured (spcplay oracle, docs/183 §1/§2):** Journey's End with the driver's echo vs the ARAM-shadow dry copy
is **-10.88 dB** over the whole file and **-11.63 dB** in the 20–30 s window, sustained across 203 s;
"03 Last Battle" -11.48 dB. Lufia 2: "114 The Prophet" -9.47 dB, captured-EFB patched to 0 -11.35 dB sustained.

**Ours (core Player, same song):** the patched full mix versus the pre-fix mix (which had no echo routing) is
**+0.19 dB overall** (the oracle's own full-vs-dry is +0.32 dB; the rest of the difference is the removed
spurious drum notes in the first seconds). Per second from 6 s on, the added signal is **-8.6 … -12.3 dB**
below the dry mix, in the oracle's own -11.6 dB band.

## 2. Lufia 1 percussion: an unmatched note is SILENT, not a melodic program

The L1 handler (`$1995-$19BE`, docs/183 §3) searches `$1F62` and on a miss **RETs before the KON mask is set**
(`$19A2`), i.e. the hit is silent hardware-side. The bridge used to fall back to the last melodic program, so
every miss played a wrong instrument. In **"35 Journey's End" the percussion tracks carry 39 note events for
`0x3C`**, which is not in the driver's 11-entry table, and they sounded as a stray melodic row — the user's
"wrong samples are playing on some crash cymbal samples". Corpus-wide the L1 misses are 153 events
(`0x3C`x80, `0x1C`x60, `0x23`x13; docs/183 §3).

**Fix:** for a Lufia 1 percussion track, a note with no `percRow` match emits a REST of its duration (the
driver's own no-op) and no program/pan events; the melodic-program fallback was deleted. Lufia 2 keeps the note
on a miss because its handler (`$3721`) requests KON before the scan; the L2 corpus has **0 unmatched
percussion notes** (measured over all 63 snapshots), so nothing audible is guessed there.

**Ours vs oracle (same song, PCM level):** before the fix track 6 had audible output at 1.4/2.8/4.2 s
(RMS 0.0175/0.0146/0.0183) exactly where the oracle's voice 6 solo is **silent** (0.0000); after the fix those
windows are 0.0000 in both. The legitimate hits keep matching the oracle's channels (t=0 cymbal: strongest bands
3673/5220 Hz in both; t=5.66 kick: both active).

## 3. "27 Underground Market.spc": the whole driver image is relocated -0x12

That snapshot runs the same driver at `$16B1` (not `$16C3`) with its `$1Fxx` data tables 0x12 bytes lower
(percussion table `$1F50`, FIR presets `$1F13`, KON mask `$1F87`, pitch table `$1F38`), while the `SFC` header,
the playlists, the instrument table at `$6100` and the driver's RAM variables (`$02xx/$03xx`) stay where they
were (measured in docs/183 §7 item 7). The old decoder read `$1F62` there — a different table's bytes — so its
drums were mapped against garbage and most percussion rows were rejected ("some drums are not playing" for that
song).

**Fix:** `LufiaProbe` now carries `driverShift` and `firPresetTableAram`; the -0x12 variant is recognised by its
`$16B1 = 0x8F` loader signature and the percussion/FIR table bases are shifted, while the instrument table stays
at `$6100`. `tests/lufia_spc.cpp` pins the shift, the `$1F50` table's first entry (`note 0x31, prog 0x36`) and
that the bank maps it.

## 4. Driver identity — Neverland, not Akao

Nothing in the product calls the Lufia driver Akao: `akaoVersionName(LufiaSnes)` and
`akaoVersionDisplayName(LufiaSnes)` both answer **"NEVERLAND SPC700"** (`core/include/akseq/config/driver.h`),
the driver registry rows are `lufia1`/`lufia2` with titles "Lufia & the Fortress of Doom" / "Lufia II: Rise of
the Sinistrals", the chip label is SNES/SFC, and docs/179 is titled "Neverland SNES audio drivers". The
`SourceDriver::LufiaSnes` enum member is the internal bridge id, not a claim that the driver is Akao. The effect
tabs are keyed on that enum member and no longer speak the FF7 vocabulary (docs/182).

## 5. Effect tabs (summary; detail in docs/182)

`effectLanes`/`effectRack` now have a `SourceDriver::LufiaSnes` dialect branch: a Lufia document offers only the
effects its own byte stream expresses (Volume `$F1`, Pan `$F2`, Echo `$FF 03/04`, Pitch `$F6`, plus Lufia 2's
`$F0`/`$FF 15/16` vibrato/tremolo) and never Crossfade/SampleOffset/Slur/Legato/Sustaining/Sustain/Noise/
Velocity/ADSR. The old FF7 walk read short notes (`0x80|note`, e.g. `0xC4`) as `NoiseOn`, `$F2` pan as
`ProgramChangeNoAttack` ("Sample Offset") and `$F4/$F5/$F6/$F7` as the overlay/crossfade opcodes. `$F4` "FF7
tabs" on a Neverland song are therefore gone; the layer/typed-node/level/slur/loop consumers refuse Lufia
documents for the same reason. Measured before/after: 15,061 FAIL lines before, PASS over 35 L1 + 63 L2 / 697
tracks after (tests/lufia_lanes_audit.cpp).

## 6. Verification

- `build-ui/tests/lufia_spc.exe` (35 L1 + 63 L2 snapshots + ROM paths + the new pins below) — PASS.
- New pins in `tests/lufia_spc.cpp`: Journey's End's decoded echo state (EDL 4, EFB 0x30, EVOL 0x40, MVOL 0x48,
  EON 0x1F, FIR preset 3) and its bridged routing/volume/5 tick-0 `0xC2` cues; the 39 silent `0x3C` percussion
  events (none bridged as a note, other hits kept); Lufia 2 103's driver settings (EDL = header+$19, MVOL 0x70,
  FIR preset 0, stream EFB 0x68, EVOL 24, routing 0x3F); "27 Underground Market" shift/table/bank.
- `lufia_lanes_audit` — PASS (docs/182).
- Spcplay oracle renders and A/B scripts: `scratch/lead-lufia/` (my harness: `render.cpp`, `ab.py`, `align.py`,
  `hitcmp.py`, `dsp_regs.py`, `echo_census.py`, `tables.py`) and `scratch/lead-lufia/oracle/` (the independent
  byte-level spec and 34 render WAVs from docs/183).

## 7. Open items (not fixed here)

- The overall Lufia PCM level of the engine sits ~8-10 dB below an spcplay full-mix render while FF6's engine
  matches spcplay within ~2 dB. Not chased to ground this round; it does not affect pitch, sample identity,
  drums or echo. `spcplay -s` solo renders on Lufia files are NOT clean solos (the driver rewrites the voice
  volume registers every tick), so comparisons must use full mixes or A/B variants — recorded here so the next
  round does not repeat that trap.
- Lufia 2's percussion miss behaviour (`$3721` KON-before-scan, docs/183 §8 item 2) is not audio-isolated; the
  corpus never hits it.
- Docs/182's remaining UI items: Lufia 2 `$F4` tempo is not read by the Tempo page (`findTempo`), the bridge
  emits no ADSR/noise commands so those tabs stay unoffered by decision, and Lufia loop regions are honestly
  empty pending a `Category::Loop` derive. (The lane-drag hole is fixed — §9.)
- `core/src/edit/source_notes.cpp:isSourceByteDocument()` still does not list `LufiaSnes`, so a PIANO-ROLL note
  drag on a Lufia document routes through the AKAO note-edit path rather than a Neverland one. It is a separate
  ticket from the effect-lane hole fixed in §9: Lufia has no encoder yet, so "editable" there should not be
  claimed until a Neverland writer exists — but no AKAO-byte primitive can be reached for a Lufia document any
  more (§9 covers the control-event editor the effect rack uses).

## 8. Architecture note — the central model vs the neutral hub score (2026-11-12 question)

The user asked why a "Lufia → AKAO" converter exists when 8Cetra should own a central format. Answer, stated so
the next round does not re-litigate it:

* **8Cetra does have a central model, and playback/editing already goes through it.** docs/137 §5 defines it:
  "the central model is AVOID-CANON: the FF7-shaped `codec::akao::Sequence` every importer produces". The one
  `Player`, the effect system, project save and the exporters consume it. `lufiaToAkao` is the Lufia→central-
  model adapter, the same role `ninspcToAkao` (N-SPC), `suzukiToAkao` (SD3/SMRPG), the FF4/5/6/CT/FF7/8/9
  converters and the MIDI/N64/IT paths play. It lands a PLAYBACK COPY only: the loaded document keeps
  `SourceDriver::LufiaSnes` and its own Neverland bytes for display/export, the effect vocabulary is the
  Neverland dialect (docs/182), and the user-visible driver identity is NEVERLAND SPC700.
* **The neutral hub score is a second, different thing.** `akseq::hub` (the `.8CT` HUB0 chunk,
  `core/src/hub/hub_score.cpp` + `project_hub.cpp`) is a neutral JSON score used for project persistence and
  cross-format projection (`hub/psx_projection`, `hub/snes_projection`) — not the Player's model. A source with
  no adapter is refused by `regenerateProjectHub`; Lufia has no hub adapter yet, so a Lufia session gets no
  regenerated HUB0 payload. Adding `hub/neverland_projection` (+ a playback path that can consume the hub score,
  or a documented "hub is persistence-only" rule) is the clean architectural follow-up if the hub is to become
  the single centre. That is feature-scale and independent of the fixes above.
* **The real wart is naming, not direction.** `SourceDriver::Akao` on the landed copy means "the central model's
  AKAO-shaped vocabulary", not "the Lufia driver is Akao". A follow-up can add a model-vocabulary enum (e.g.
  `LandedModel::Akao`) or rename the file to `lufia_to_central_model.cpp`; both are mechanical and touch nearly
  every driver/UI file, so they are not part of this round.

## 9. UI hole closed the same day: the AKAO byte editor refuses source-byte documents

The effect rack's node gestures (`MainWindow::applyRackNodeEdit`) call four AKAO byte primitives directly:
`insertControlEventBytes`, `moveControlEventToTick`, `deleteControlEvent`, `setControlEventOperand`. On a
source-byte document those bytes are the SOURCE driver's own (Lufia `$F2` = pan, not ProgramChangeNoAttack;
N-SPC `$F4` = tuning; a short note is `0x80|note`), so a lane drag / value edit / delete could rewrite the .spc
stream as if it were AKAO. The primitives now refuse any document whose `Sequence::driver` is not
`SourceDriver::Akao`, with the named reason ("this document is written in its source driver's own bytes…"), so
the status bar shows an honest refusal instead of corrupting the source. This covers Lufia, N-SPC, Suzuki and
NES documents and needs no `ui/shell.cpp` branch. Pinned in `tests/lufia_spc.cpp` for all four source drivers
(refusal + document unchanged) and against AKAO (same gestures still succeed).


## 10. Regression found and fixed the same day: the ROM route went SILENT

After commit `0f1695a8` the user reported "Lufia 1 is now silent". Root cause (mine, not GLM's): the ROM open
path synthesizes the SPC image with `buildLufiaSpcFromRom`, which copies the cartridge's driver/song data but
never RUNS the driver — so the ARAM echo-shadow block (`$039x` L1 / `$08Cx` L2) is **all zero** in that image.
The new decode read `MVOL = 0` from it, and the Player's dry gain is `MVOL/127`, so every ROM-loaded Lufia song
rendered absolutely silent while plain `.spc` files stayed fine (measured: disk `.spc` render rms 0.040+, ROM
route rms 0.000000, peak 0 with the committed build).

Fix: `decodeLufiaSpc` treats an all-zero shadow block as the synthesized-image case and takes the drivers'
song-start constants (L1: MVOL 0x48, EVOL 0x40, EFB 0x30, EDL 4, FIR preset 3, FLG enabled, EON = 0xFF minus
every bit-7 header entry; L2: MVOL 0x70, EVOL base 0x49, EFB 0x50, EDL header+$19, FIR preset 0, EON 0), and
names the source `"LufiaN song-start constants (synthesized image)"`. A real snapshot always has the block
populated (the load routine writes MVOL/EVOL before the game can run) so its behaviour is unchanged. Measured
after: ROM route rms 1430 / peak 7358 (audible), disk `.spc` unchanged.

Pinned in `tests/lufia_spc.cpp`'s ROM section: the decoded `mainVolume` must be 0x48/0x70 and the ROM-route
render's energy/peak must be non-zero — both fail on the silent build.
