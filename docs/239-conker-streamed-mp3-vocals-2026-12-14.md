# 239 — Conker's Bad Fur Day: the streamed MP3 vocal tracks

**Round 2026-12-14.** The owner's report:

> "sequence 63 ... sounds like it's missing the vocal music, but the vocal may be streamed from the game
> during that sequence.. if it is, is it possible to implement its importation?"

and, after listening:

> "sequence 63 in the rom is The great mighty poo" ... "this song has multiple loop points depending on
> where you are in the boss battle, so don't let it trick you. I'm just wanting the vocals to play
> (currently they don't)." ... "add it as a track ... have the samples in the sample list / instrument
> list? we also need to import that CC26/27 value in the track so that people can export this to IT or
> MIDI/SF2 if they want"

## 239.1 What the song is, and where the vocals live

The app's row titled **"Sequence 63"** was ROM compact sequence **66** (the Great Mighty Poo /
Sloprano). The titles were shifted by three because `buildConkerSet` reassigned blob names by input
index after `buildSetImage` had sorted the blobs by kind (all Sequence blobs first, the three setup blobs
last). Removing that assignment makes every title equal its ROM sequence index: the Poo song is now
**"Sequence 66"**, and Rock Solid is **"Sequence 61"** (the earlier `docs/220 §9` note calling it 58 was
the same display shift, not the ROM index).

The vocal **audio is not in the sequence**. The sequence is the instrumental; it carries five
CC27/CC26 trigger pairs. `n_cspctrl.c` makes CC27 the player's `major`, and CC26 calls
`__conker_audio_1263C(major * 100 + value, 0x7fff, 0x40)` — full volume, centre pan. The adapter resolves
that resource id in asset bank **0x16** and starts the streamed MPEG decoder.

| trigger time | CC27 | CC26 | resource | frames | MPEG frames | embedded cue records | duration |
|---:|---:|---:|---:|---:|---:|---:|---:|
| 29.250 s | 2 | 39 | 239 | 418,752 | 727 | 0 | 18.991 s |
| 95.8875 s | 2 | 40 | 240 | 209,664 | 364 | 0 | 9.509 s |
| 105.8625 s | 2 | 41 | 241 | 210,816 | 366 | 0 | 9.561 s |
| 167.1879 s | 2 | 42 | 242 | 450,432 | 782 | 19 | 20.428 s |
| 220.3862 s | 2 | 38 | 238 | 270,144 | 469 | 0 | 12.251 s |

The streams are MPEG-2 Layer III, 22,050 Hz, mono. Stream 242 carries 19 lip-sync records: after any
frame whose copyright bit is set, the game's reader skips one NUL-terminated record. A normal decoder
cannot know that convention — dr_mp3 read only 3.2 s of stream 239 before the records were stripped,
and the full 18.991 s after they were.

The sequence's four loop sections (38880→69600, 94560→125280, 159840→190560, 215520→246240 source
ticks) are **phase loops selected by the boss fight**, not one song loop. The model can carry only one
song loop, so when a streamed vocal trigger lands after the first section the import omits the song
loop and plays the linear timeline; the report names this. Every vocal trigger is then reachable.

## 239.2 What landed

| piece | where |
|---|---|
| dr_mp3 (public domain / MIT-0), vendored once | `third_party/dr_mp3/` |
| trigger extraction, cue-record strip + frame walk, MP3 decode to mono PCM, `ConkerMp3` blob | `core/{include/akseq,src}/codec/n64/conker_mp3.*` |
| set image carries only the referenced streams as `ConkerMp3` blobs (4-byte resource id + original stream bytes); titles now match ROM indices | `core/src/codec/n64/conker_format.cpp`, `n64_set.*` |
| import: each stream's PCM becomes a raw16 bank sound, its own bank row and program; its trigger becomes a note at the mapped tick on **its own named track** | `core/src/codec/n64/conker_import.cpp`, `conker_import.h` |
| vocal rows are named `MP3 <id> CC27=<major> CC26=<minor>` and resolve to the `MP3` samples in the Sample/Instrument lists | same + `ui/shell.cpp` (`n64InstrumentModelFromBank`: drums now key off `percussionIndex`, not `program >= 64`) |
| report: triggers / resolved / carried / missing / failed, plus the phase-loop bypass | `conker_import.cpp` |

The import adds **five model tracks** (one per streamed resource, monophonic per track) with the
trigger tick, key 60, velocity 127, and a gate equal to the clip or the next trigger (a later trigger
cuts the previous clip, as the game does). The trigger value is carried as the selected program/sample
and in the row/track name; the raw CC26/27 is not written as an exported MIDI CC because IT/MIDI/SF2
cannot execute an external MP3 trigger — the actual audio is exported as ordinary samples and notes.

Measured on the US ROM:

* bank and model for sequence 66: **80 bank rows/samples** (75 instrumental + 5 vocal), **48 model
  tracks** (43 instrumental + 5 vocal), **4,641 notes** (4,636 + 5), 1,559,808 vocal PCM frames;
* app report: `streamed audio: 5 trigger(s), 5 resolved stream(s), 5 clip(s) carried on 5 vocal
  track(s)`; track names `MP3 239 CC27=2 CC26=39` … `MP3 238 CC27=2 CC26=38`;
* Samples tab screenshot: `SAMPLES (80)` with row `075 MP3 239 CC27=2 CC26=39` and its waveform;
  Instruments tab: `MP3 239 CC27=2 CC26=39`, type **MELODIC**, mapped to sample 075;
* shipping IT export: `48 tracks/channels`, 80 samples, 103 patterns, 6,141,448 bytes;
* shipping MIDI/SF2 export: `hub SF2: native N64 VADPCM PCM for 80 sample(s)`, 80 presets/samples,
  pair written (the five vocal rows are not in the six existing drum kits).

## 239.3 Gates

`tests/n64_conker.cpp` gained:

* fixture-free `[3b]`: CC27/CC26 ordering and the resource arithmetic, the `ConkerMp3` blob round trip,
  and the refusal of bytes with no MPEG frame;
* fixture-gated `[7]`: the five referenced streams, their MPEG/PCM/cue counts and durations, the five
  trigger ticks and times, five named vocal tracks and five bank rows, the phase-loop bypass, a real
  N64Renderer render of the isolated first vocal sample (RMS 0.0746, peak 0.2365), and a vocal-only IT
  export carrying five instruments/samples/notes.

Result: `n64_conker` **442 checks, 0 failures**. `verify_area.ps1 -Area n64` ran 22 tests: 20 passed,
2 skipped (`n64_set`, `n64_oot_bugs`), and `n64_playback` failed its pre-existing high-key pitch checks
("key 84/96/108"), the red already recorded in `docs/146`; this round does not touch playback pitch.

## 239.4 Still open

* The game's MP3 player sets a soft filter `(amount 0xA, frequency 0x2AF8 = 11,000 Hz)`; the import
  decodes full-band and does not apply it. At 22,050 Hz that is essentially the Nyquist edge.
* The game's player volume/pan are fixed at `0x7fff` / `0x40`; the rows carry centre pan and unity
  sample volume.
* Only streams a sequence actually triggers are carried into the set; the 453-stream catalogue (and the
  other 448 streams) remains unmodelled.
* Phase-loop switching between boss-fight sections is not modelled; the song plays linearly so the
  vocals are reachable.
* Stream 237 (the "reaction" at ~1:52) is not a sequence trigger and is not imported.
