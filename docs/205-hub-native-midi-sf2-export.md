# 205 — The hub-native MIDI/SF2 export

**Round:** 2026-11-16. **The user's law, twice:**

> "The output midi/sf2 should not be baked from individual output drivers, but from the main central hub
> format that the internal import from uses."
>
> "The output midi/sf2 should not be baked from individual output drivers ... basically it's whatever the
> internal central hub is. Mid/sf2 output should be its own target."

This round replaced the sequence-and-`InstrumentModel` writers that drove the MID/SF2 tab. Both files are now
built from `hub::HubScore` — the same document every input driver already projects into — through one plan
(`exporter::HubExportPlan`) that both writers read, so the pair cannot disagree about a patch number.

## 205.1 The two Twilight Princess failures it fixes

The user's report: *"twilight princess soundfont exportation isn't playing the correct voice samples and some of
the octaves are off."* Measured on TP `shop04.bms` (song 139 of the user's GC disc image) through the shipping
import, against `scratch/tpfix/tp_shop.hub.json` (the session's own central document):

* **The MIDI's kit program and the SF2's kit preset were numbered by different laws.** The MIDI wrote the
  *ordinal* of a drum row among the drum rows sharing a GM note (`computeDrumKitPreset`: 0, 1, ...), while the
  SF2 wrote the row's own document program (slot) — so channel 10 sent program 1 while bank 128 carried kits at
  0 and 3. A player answered the program change with a different preset (or none), which is exactly the
  "wrong voice samples" symptom. Both writers now take the SAME `HubExportVariant::patch`: the plan assigns it
  once.
* **A key-selected kit was transposed by its key.** The SF2 zones wrote the sample's original pitch as the root,
  so TP's kit (keys 12..127) played its pieces four octaves down / two octaves up. The engine's own law
  (`sdsp_engine.cpp`, docs/194 §194.7) is: the key selects WHICH piece, and the piece sounds at unity times its
  `pitchRatio`. The SF2 writer now splits each key-selected region into one zone per key with
  `overridingRootKey = key`, which is what "some of the octaves are off" was hearing.

After the fix, the exported pair and the hub agree exactly (measured):

| | old export | this round |
|---|---|---|
| SF2 kit presets (bank 128) | programs 0 and 3 | programs 0 and 1 |
| MIDI channel-10 program changes | 0 and 1 | 0 and 1 |
| channel-10 PC with a preset | PC 1 had none — the wrong kit | every PC resolves |
| kit zones whose root is not their key | every kit zone (keys 12.., root 60) | none: 232 zones, root == key |
| melodic preset envelope generators | none | attack/decay/sustain/release on both |
| MIDI key/velocity multisets vs the hub | drifted | equal (876 notes) |

`4 presets, 876 notes, 12 program changes`; the two kits' 232 zones all have `root == key`; the voice mapping
(hub region key → sample id) matches each of the four used hub instruments zone-for-zone, and this was
re-measured on the SHIPPED binary (`dist\8Cetra\8Cetra.exe`), not only on the development build.

## 205.2 The plan: one patch space, both writers read it

`core/include/akseq/export/hub_export.h` declares the contract; `core/src/export/hub_export.cpp` builds it and
writes the MIDI; `core/src/sf2/sf2_export.cpp` writes the SF2 half.

1. The instruments a track's program timeline names are collected in first-use order. Melodic instruments are
   numbered from 0 in **bank 0**; drum instruments from 0 in **bank 128** (the two spaces are independent, as in
   MIDI). `HubExportVariant::patch` is the number both files use.
2. A note selects the program change in force at its start tick (the hub's own "last change at or before" law),
   and the envelope lane and vibrato lane in force at that tick. When either lane changes inside the song, the
   note selects a **separate preset variant** carrying that envelope/LFO — so automation becomes another preset
   instead of being lost. Variants past MIDI's 128 programs reuse slot 127 and are counted.
3. Zones come from the hub instrument's regions. Regions are sorted and clipped to non-overlapping key spans
   (an SF2 player takes the last matching zone). A region whose sample id is not in the document is dropped and
   counted, never aliased onto a neighbour.

## 205.3 The MIDI file

| Hub field | MIDI |
|---|---|
| `starting.ticksPerQuarter` | SMF division (unchanged, so ticks are the hub's own) |
| `timing.tempoMap` / `meterMap` | meta 0x51 / 0x58 on track 0 |
| `timing.loop` | `LOOP_START` / `LOOP_END` marker events (option) |
| `tracks[].name` | meta 0x03 track name |
| `notes[]` start/duration | note on/off at the same ticks |
| `notes[].velocity` | MIDI velocity 1..127 (`translateVelocity`; off = flat 100) |
| `notes[].pitch` (fractional) | key = round(pitch), the cents ride the pitch wheel |
| `notes[].slurred` | extends the sounding note and moves its pitch, instead of a retrigger (option) |
| `programs[]` | program change on the track's channel; percussion on channel 10 |
| `slides[]` | a pitch-wheel ramp from the sounding pitch to `endPitch` over `durationTicks` |
| `vibratos[]` | CC1 depth ramps (modulation mode) or sampled bend events (wheel mode) |
| `controls[]` volume | CC7, or CC11 when the point carries a fade and `volumeSlidesToExpression` |
| `controls[]` expression | CC11 (fades ramped) |
| `controls[]` pan | CC10 (`-1..1` → 0..127, 64 centre) |
| `controls[]` reverb send | CC91 (`effectsToGmCc`) |
| ADSR lanes | not in the MIDI: they are baked into the SF2 presets |

The pitch wheel's range is written as RPN 0 (CC101/100/6/38) at the start of every melodic channel and every
bend is scaled by it. The default is 12 semitones; the modal offers 1..96. A slide or slur that would leave the
range is clamped and counted, or retriggered (slurs), never silently dropped. A drum note is not bent: the key
is the piece.

When a song has more than fifteen melodic parts, the extra tracks share a channel (FF8's 26 tracks do). A shared
channel's program, bend and controllers are interleaved by the player, so the writer restates the patch before
every note on a shared channel and the bend at every note start; measured on FF8 102 Balamb Garden: 958 notes,
891 program changes, and the note/key/velocity multisets still equal the hub's, with every program resolving to
a preset.

**Vibrato, both options.** *Modulation* (default): at the lane's tick CC1 is 0, then ramps to the lane's depth
across `delayTicks` — the sequence's delay fades the depth in — and the SF2 carries the lane's rate in Hz
(`freqModLFO`). A General MIDI synth's modulation ceiling is about 50 cents, so CC1 is scaled by
`min(1, depth/50)` and the report names the ceiling. *Pitch wheel*: the LFO itself is sampled into bend events
(depth peak-to-peak → ±depth/2 around the sounding pitch, delay applied as a fade, eight samples per cycle),
which is exact and needs no synth support.

## 205.4 The SF2 file

* One **preset** per variant at `(bank 0 melodic | bank 128 drum, patch)`.
* One **instrument** per variant whose zones are the hub regions:
  * key range, sample, `initialAttenuation` from the region volume, pan when the region states one;
  * `overridingRootKey` = the sample's own root for a melodic region, or **the key** for a key-selected kit
    piece (unity);
  * `coarseTune`/`fineTune` = the PCM row's own cents + the region's JAS `pitchRatio` (1200·log2 ratio) — the
    multiplier that was in the hub but had never reached a file;
  * the region's loop mode from the decoded PCM row.
* **Envelopes** (`envelopesIntoSf2`): attack/hold/decay/sustain/release generators from the hub ADSR lane in
  force at the note, in SF2 timecents and centibels. A PSX/S-DSP `sustainDecaySeconds` at full sustain is baked
  as a decay of that length to silence. An exponential *attack* cannot be stated by the SF2 volume envelope
  (linear-in-dB) and is named in the report.
* **LFO** (modulation mode only): `freqModLFO` from the lane's `rateHz`, `delayModLFO` 0 because the fade is the
  MIDI's CC1 ramp.
* **PCM** comes from the session, not from a driver bake: the native GC/Wii decode by index, or the bank
  articulation each `psx:smp:N` names (`sf2::decodeBankArticulationPcm`). Only the samples the song's presets
  reference are written, keyed by `HubSample::id` — a zone can never be handed a neighbour's audio.

## 205.5 The options, their persistence, and the popup

The MID/SF2 tab carries one **MIDI / SF2 Options...** button and one summary line; the eight choices live in
`MidiSf2OptionsDialog` (a separate popup — the user: *"I don't want a scrolling modal so if it makes more sense
to add these extra options to another popup modal, feel free"*). They are stored in `akseq-settings.txt`:

| Key | Meaning |
|---|---|
| `midiSf2Vibrato` | `modulation` or `pitch_wheel` |
| `midiSf2BendRange` | pitch-wheel range in semitones (1..96) |
| `midiSf2SlursToWheel` | slurs become a bend on the sounding note |
| `midiSf2SlidesToWheel` | pitch slides become wheel ramps |
| `midiSf2Envelopes` | bake the hub ADSR into the SF2 presets |
| `midiSf2Velocity` | hub velocity → MIDI velocity |
| `midiSf2VolumeSlides` | level fades as CC11 expression |
| `midiSf2GmEffects` | the other lanes to General MIDI controllers |
| `midiSf2LoopMarkers` | `LOOP_START`/`LOOP_END` |

The Export modal's header sentence follows the selected tab (it used to describe PSF/SPC while the MID/SF2 or
WAV tab was open).

## 205.6 Every input driver, through one path

The pair is written for every family whose session carries a hub: FF7, FF8, FF9, FF5-PSX, FF6-PSX, FF1-PSX,
CT-PSX, FFX, XG, CT-DS, FF3-DS, FF4-DS, NDS, N64, GC/Wii JAudio, Impulse Tracker, and the MIDI import (whose own
adapter fills the hub). Measured round on 2026-11-16, each exporting a `.mid` + `.sf2` that parses and re-imports:

| Source | Presets | Samples | Zones | Notes |
|---|---|---|---|---|
| TP shop04 (GC) | 4 | 114 | 237 | 876 |
| Wind Waker (GC, JAI v1) | 6 | 16 | 21 | 319 |
| FF7 101 The Prelude | 6 | 6 | 6 | 2821 (7 slurs baked) |
| FF7 120 Still More Fighting | 12 | 13 | 16 | 3644 (5 kit keys, 666 slurs baked) |
| FF5 101 | 12 | 10 | 12 | 1644 |
| N64 01 Title Theme | 12 | 7 | 12 | 424 |
| FF8 102 Balamb Garden | 44 | 26 | 44 | 958 (26 tracks, shared channels) |
| FF9 103 Bonds of Sea and Fire | 27 | 13 | 27 | — |
| FFX 102 In Zanarkand | 9 | 9 | 9 | — |
| NDS CT 101 Presentiment | 30 | 19 | 30 | — |
| NDS FF3 02 Prelude | 31 | 26 | — | 562 (10 transposes folded) |
| NDS FF4 102 Prelude | 27 | 21 | — | 1746 (12 transposes folded) |
| Impulse Tracker export | 50 | 28 | 49 | — |
| FF6 101a | 4 | 4 | 4 | — |
| CT-PSX 102 | 21 | 10 | 20 | — |
| FF4 01 The Prelude | 8 | 3 | 7 | — |
| Lufia 01 Departure | 14 | 13 | 13 | 9 kit zones at unity |
| Lufia II / SD2 / RD / SD3 / SMRPG | — | — | — | all project and export (SD3 8 presets, SMRPG 26 with kit rows) |
| Xenogears PSX (`xgpsx`) | 27 | 13 | — | 1038 |
| FF1-PSX / FF12 (`ff1psx`) | 56 | 60 | — | 1107 |
| FF5-PSX | — | 16 | — | 1600 |
| MIDI import 110 Fighting | 19 | 13 | 19 | 1401 (89 slurs baked) |

The Wii path is the one input family whose SF2 half can still be refused: its stereo RWAR waves are refused by name
by the Wii ADPCM decoder (docs/197 §197, 20/69 waves in that BRSAR), so a song whose bank carries one has no PCM
to write. The export states exactly that ("the song's samples could not be decoded, so there is no SF2 half") and
still writes the MIDI. That is the input codec's documented gap, not an export fallback.

FF7's The Prelude has four tracks whose hub states no program at all (the projection has no change for them);
they export with no program change and the report counts them. That is the document's own statement, not a
guessed instrument.

## 205.6a Drum kits: the hub had none, so FF7 drums exported as a piano

The first hub-native FF7 exports measured 509 notes with no instrument on three tracks of `120 Still More
Fighting` — the drum part. The cause was upstream of the exporter: **the hub had no representation of AKAO's
`0xEC` drum kit at all.** The Player resolves a kit from the overlay's five-byte records
(`Sequence::drumKits`, decoded at import), and the IT writer already used them, but the projection ignored
`0xEC`, so its notes projected with no program and every target played a melodic default there.

Fixed in `hub/akao_projection.cpp`:

* `0xEC` resolves its overlay target to a decoded kit and projects a **hub program change to a Drum instrument**
  (`psx:kit:<target>`); `0xED` restores the melodic program that was in force. A track that is ever on a kit has
  `voiceKind = "percussion"`.
* The kit instrument carries one region per USED record at the selector key `24 + record` (the key the Player
  reads: the octave is ignored), the record's articulation sample, its attenuation as the region volume, its pan,
  and its own `relUnityKey` as a region **pitch ratio** so the engine's unity drum path sounds the record's pitch
  whatever key was played. `drumRecords` states the same facts.
* A note on an unused record stays a note with no matching region — silence, exactly as the Player treats it —
  and is counted in the projection report.

The SF2 writer follows: a kit zone's `overridingRootKey` is `key + sampleRoot - relUnityKey`, so an AKAO kit
piece (FF7 record 24 with `relUnityKey` 71 on a sample rooted 72) sounds at 71 while a JAS kit piece with no
record simply plays at its sample's root. Measured on the FF7 battle export: one kit instrument, five keyed
zones, roots 25/39/31/38/45 for keys 24/29/30/33/34 — the records' own pitches — and the channel-10 program 0
selecting that bank-128 preset.

The PSF open route decoded the sequence directly and never called `Sequence::decodeDrumKits` (only the FF7
driver's own `read` did), so a song opened from a `.minipsf` had an empty kit table. `shell.cpp` now makes the
same call on the image the events index, which is what let the battle export find its kit.

## 205.6b Transpose: the hub's pitch is the SOUNDING pitch

The Player keeps a track's `0xC0` transpose as a per-track offset and applies it to every later note at render
time (`player.cpp`: `transposeOfTrack` through the pitch cue). The hub's `HubNote::pitch` is defined as the
sounding pitch — so a projection that stored the written key left the transpose out of the document, and every
hub target (the engines and both export files) played the untransposed key. Measured on FF7 103 Mako Reactor: 5
transpose events. `akao_projection.cpp` now tracks the offset (whole semitones plus Lufia's sixteenth-of-a-
semitone second operand) and folds it into the notes, and the projection report counts the events. A synthetic
test pins both directions: +12 transpose puts a key-60 note at 72, and a `0xC0 0` puts the next one back at 60.

## 205.6c Slurs on a live part

The same battle export baked 666 slurs into wheel moves (60 retriggered because the move leaves the wheel's
range). A slur extends the still-sounding note-off to the new note's end and bends from its key to the new
pitch, which is what "one voice, retuned" means; the hub's 3644 notes become 2978 attacks, and the difference is
exactly the slur count. The option turns it off for a literal, one-attack-per-note file.

## 205.7 The hub fields this round added

Two facts the central format had in memory but not in a document, both needed by an export that reads a stored
hub (`.8ct` HUB0):

* `HubRegion::pitchRatio` is now serialised as `pitch_ratio` (optional on read, neutral 1.0 when absent). It was
  in the struct, absent from every hub file, so a stored document lost the JAS pitch multiplier.
* `HubNote::slurred` (optional `slur`, default false) records a note that continues the previous voice. The PSX
  projection fills it from the driver's `0xCC`/`0xCD` state — the same flag the decoder already used to keep the
  slurred note's full length.
* `HubTrack::panLfos` is now serialised as `effects.pan_lfo` (optional on read). The engine sounded these lanes
  and no stored hub carried them. The MIDI export also writes an active pan LFO as CC10 oscillation around the
  track's own pan (8 samples per cycle, the same density as the pitch LFO): measured on FF7 104 Anxious Heart,
  7 lanes at 10.16 Hz / 0.04 depth become CC10 values 62..67 around centre, 5,953 events per lane.

## 205.8 Verification

* `tests/hub_export.cpp` (65 checks): the plan's patch spaces, the kit-at-unity law, the ratio → cents law, the
  MIDI's program/note/velocity/CC/bend content (read back with a byte-level SMF walk *and* the project's own MIDI
  importer), the SF2 (read back with `sf2::importSf2File`), the exact timecents/centibels of the baked envelope,
  the LFO rate in absolute cents, the pitch-wheel RPN for a chosen range, the pitch-wheel vibrato option (no CC1,
  many bends), the no-slur option (one attack per note), velocity translation on and off, and the HUB0 JSON round
  trip of `pitch_ratio` and `slur`.
* The three Twilight Princess symptoms were measured against the session hub, not against the writer's own
  intent: `scratch/tpfix/compare.py` on `tp_shop2.hub.json` + the exported pair reports no program change without
  a preset, equal note/velocity multisets, every kit zone at unity, and each used hub instrument matched to a
  preset zone-for-zone.
* `--export-mid-sf2 <stem>` and `--export-hub <path>` are the headless seams; `--shot-dialog
  export-midi-options` photographs the new popup (wanted 697×430, got 697×445 — nothing clipped, no scroll area).

## 205.9 Still named, not converted

* Tremolo and filter/brightness have no hub lane in schema v1, so no CC is fabricated for them.
* The hub carries no per-note pan or reverb (only track lanes), so a per-note send cannot be baked.
* A vibrato depth above the GM modulation ceiling (about 50 cents) saturates in modulation mode; pitch-wheel mode
  is exact.
* An exponential attack is baked as its time, not its curvature.
* A fast pan LFO becomes thousands of CC10 events (an LFO has to be sampled to exist in MIDI); a slow one is
  cheap. That is the automation's own rate, not an export inefficiency.
* A source family with no hub projection still falls back to the legacy sequence/model writers, and the report
  says so.
