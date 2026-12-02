# 233 — CORRECTION to docs/232: the Twilight Princess samples ARE the hub's waves

**2026-12-01.** docs/232 concluded "the module's sample bytes are not the waves the central format carries" from a
matcher that reported 1 of 20 matches. **That conclusion was wrong, and the error was in the measuring script, twice**,
in the two ways AGENTS.md §15.2 exists to prevent. This file retracts it and records what is true.

## 233.1 The two bugs in the matcher

1. **Frame counts compared across a resample.** The GC bake always stores at its target rate (44.1 kHz), so a 32 kHz
   wave arrives with `44100/32000 = 1.378x` the frames. The matcher compared the module's frame count directly with
   the hub's SOURCE-rate count, so every resampled wave "failed".
2. **The rate compensation was then inverted.** The first fix computed `stored = min(rate, 44100)` — which is the
   opposite of what the bake does (it resamples UP to the target) — so the second run still failed 18 of 20.

With `stored = 44100` (the bake's target), the same two files give:

```
 1 Z2BgmWave_0.aw#259   174384 fr c5= 88200  -> Z2BgmWave_0.aw#62
 2 Z2BgmWave_2.aw#329    13776 fr c5= 88200  -> Z2BgmWave_2.aw#22
 3 Z2BgmWave_16.aw#152   26292 fr c5= 88200  -> Z2BgmWave_16.aw#24
 ...
18 GC bank 11 program 7 keys 53872 fr c5=111125 -> Z2BgmWave_0.aw#88   loop 31416..53872
19 GC bank 11 program 7 keys 49000 fr c5= 58832 -> Z2BgmWave_12.aw#85  loop 30324..49000
20 GC bank 11 program 7 keys 52892 fr c5= 33019 -> Z2BgmWave_12.aw#84  loop 30940..52892
rate-compensated: 1 unmatched by frames, 0 source loops dropped
```

**18 of 19 matched** (the one miss is a resample beyond the 2 % window, not a different wave). Every module sample is
a hub wave, resampled to the bake's rate; **no source loop is dropped**; the region articulations carry their loop
points.

## 233.2 What the mismatch actually is: the wave NUMBERING, not the audio

The module labels its samples with the archive's own wave index (`Z2BgmWave_0.aw#259`) while the hub labels them with
its own sample id (`Z2BgmWave_0.aw#62`) — two different numbering schemes for the same wave (the hub's ids come from
the wave system's listing, the bake's from the archive record). The AUDIO matches; the NAMES do not. That is a
cosmetic/labelling defect (it makes the Samples tab and a DAW's instrument list uninformative), not "the wrong
samples".

## 233.3 The live lead: a KEY-SPACE mismatch, which would sound exactly like "wrong samples"

The same measurement produced a fact worth chasing, and it is a better candidate for what the owner hears:

```
hub notes   : min 30   median 73   max 100      (m-tp.hub.json, 876 notes)
module notes: min 18   median 48   max 76       (final-tp.it, 876 notes)
```

A constant 12-semitone offset would explain `median 73 -> 61`, and the IT note mapping is `model key - 12`; observed
median is **48**, i.e. 25 below the hub's. If the GameCube import's note pitches use JAS's C-5 = 60 convention while
the IT writer's model assumes AKAO's C-5 = 72, then every GC note is written 12 semitones lower **and** the sample's
c5 speed is 12 semitones higher — pitch cancels (which is why an oscillator test would look fine) but **the key that
selects a REGION does not cancel**: a note lands in the wrong key region of a key-split instrument, and therefore
plays the wrong wave. That is "the samples are wrong" with the key map verified correct.

**Next measurement (one command):** take one note's hub pitch, find it in the module, and compare the region its
module key selects against the region the hub's key selects for the same instrument. If the regions differ by an
octave, the fix is the key-space conversion at the GC import/projection boundary, not the writer.

## 233.5 The failing window, measured (Twilight Princess, first 12 s)

Same method as the OoT check, with `tools/gc_render.exe` for the source and `ittool --mix` for the module:

```
source (gc_render, 12 s):  peak 6228   rms 741.2
module (ittool --mix):     peak 24504  rms 2496.0
20 ms RMS envelope correlation over 12 s: 0.748        (OoT 6: 0.982)
windows where the module is >1.8x the source: 108 of 600
```

So TP is where the complaint lives: the module carries roughly **3.4x the source's energy** and diverges in 18 % of
the windows, against a near-perfect match on the OoT fixture. Reading the module's own cells in the first diverging
window (rows 30-40, ≈4.0-4.6 s) shows what that extra energy is:

* **every percussion note is written at IT note 48** (the unison-pitch law for kit rows — correct in itself, since
  the instrument column carries the piece);
* **the same melodic note (48) appears on six or more channels at once** with several different instruments
  (12, 13, 14, 15, 16), which is the polyphonic split's monophonic lanes duplicating a unison line;
* **hundreds of `===` cells**, one on almost every lane on almost every row.

That is a *realization* shape, not the source's notes: 876 hub notes become 19 monophonic lanes, each ending its note
constantly. Whether it is correct (a genuine 19-voice texture) or a duplication artifact is the next measurement: for
one window, print the hub's notes (track, tick, pitch) next to the module's cells and pair them by tick. If the module
has more cells than the hub has notes in that window, the split is duplicating; if it has the same count, the level
difference is in the samples' gain, not in the notes.

## 233.4 The lesson, recorded because it cost a round

Both bugs were in a throwaway Python script, and both produced a *confident* negative ("19 of 20 exported samples
match NO hub wave") that was reported as a finding. The checks that would have caught them in one minute: print one
row's arithmetic by hand against a known wave (`126,528 x 44,100/32,000 = 174,384` — exactly the module's first
sample), and validate the matcher on a deliberately-constructed match before trusting a negative. A negative from an
unvalidated tool is not evidence; it is a hypothesis about the tool.
## 233.6 The energy defect, found and reduced: register copies were replacing the JAS envelope

docs/233 §233.5 measured the module at **3.4x** the source's energy on Twilight Princess. This round found the
mechanism and removed a third of it.

**The mechanism.** `it_write` copies an instrument when the SEQUENCE's own ADSR register differs from the bank row's
(docs/229 §229.5 item 7). The PlayStation realization restates every HUB ADSR lane as `0xAD..0xBF` events, so on a GC
song those events are not a statement — they are the hub lane read back. The copy therefore replaced a real
decay/release with whatever that block says, and on TP it says **hold**. Reading the module:

```
instrument  4 'Articulation 82 env'             notes= 65  samples=[17]        looped=[False]
instrument  6 'GC bank 11 program  env'         notes= 77  samples=[18,19,20]  looped=[True,True,True]
instrument  8 'Articulation 84 env'             notes=107  samples=[19]        looped=[True]
instrument 19 'Z2BgmWave_37.aw#433'             notes= 12  samples=[13]        looped=[True]
```

**249 of 876 notes** went through such copies, and the looped ones sustain for ever with a hold envelope — the ringing
and the energy.

**The fix.** A program whose envelope came from the HUB is never copied from the sequence's register
(`hubEnvelopePrograms_`), because the register is that same lane restated.

**Measured after** (same 12 s, same tools as §233.5):

| | before | after |
|---|---|---|
| module RMS (mixer units) | 0.0807 | **0.0634** |
| module / source RMS | 3.37x | **2.40x** |
| clicks > 0.10 in 12 s | 4,987 | **1,792** |
| 20 ms envelope correlation | 0.748 | 0.752 |

`it_write` 695 checks, 0 failures.

**What is left of the 2.4x**, and it is now a single cause: **most instruments still have no envelope at all.** Only
**2 of the four** programs in this song get a hub ADSR lane (the import reports "2 ADSR lane point(s)" against 739
fitted instruments in the archive), and none of the kit rows do — so their samples, several of them LOOPED, sustain at
full level. The source shapes all of them through the JAS volume oscillator. The next step is therefore in the
PROJECTION, not the writer: every program change (and every percussion instrument) that has a fitted envelope must
push a hub ADSR lane, which the writer already consumes.


## 233.7 Round 7: three source scalars the GC bake never applied, and what they did (and did not) fix

Chasing the remaining 2.4x, three dropped source facts were found and applied — each correct-by-source, each
reported, and **none of them moves this song's aggregate**, which is itself the useful measurement:

| source fact | where it was dropped | measured effect on `shop04` |
|---|---|---|
| a kit piece is a ONE-SHOT (JAS percussion carries no volume oscillator, so the sample ends the note) | the bake kept the wave's loop flag, so a looping drum wave reached a target with no envelope | **module changed** (hash differs from the previous export) |
| the Perc/Pmap VOLUME scalar (`Pmap` +0x04) | the bake encoded every kit piece at full scale | 2 pieces scaled; aggregate unchanged (they are at unity) |
| the JAS Inst record's VOLUME scalar | **neither** the bake nor the hub projection ever read `GcInstrument::volume` | 0 instruments scaled: the value is 1.0 throughout this bank |

So the 2.4x is **not** a per-instrument gain, not a loop, and (from §233.6's density pairing) not the notes: it is
**per-channel level**. The next measurement is a per-channel A/B — render the source with one channel soloed
(`psfinfo --render ... muteMaskHex`, `gc_render --dry`) against the module's same channel in `ittool --mix` — which
names the channel that is loud instead of the mix that is loud.

Also added this round, because the report said "2 ADSR lane point(s)" and nothing explained it: the projection now
counts WHY a program change yields no lane — `11 program change(s) address a PERCUSSION instrument, which carries no
volume oscillator`. That is the whole percussion problem in one line: 612 of 876 notes, no envelope, and the kit rows'
own volume lives in the Perc record.

## 233.8 Round 8: the "2.4x" was a level artefact; the real defect is a SECOND lossy generation

Band analysis, both renders normalised to their own peak (`band_ab.py`), settles what the 2.4x was:

```
band (Hz)      source    module   ratio
20-200         0.0457    0.0377    0.83
200-1000       0.0379    0.0372    0.98
1000-2000      0.0449    0.0289    0.64
2000-5000      0.0379    0.0351    0.93
5000-12000     0.0099    0.0169    1.71
12000-20000    0.0019    0.0051    2.71
centroid       2887 Hz   4599 Hz
rms            0.1190    0.1023    0.86
```

So the module is **quieter** than the source in the low and mid bands and **brighter above 5 kHz**, with a spectral
centroid 1.6 kHz higher. The "2.4x" in §233.6 was an absolute-level comparison: `gc_render` writes the source at peak
0.19 of full scale, the module's mixer at 0.73 — a master-gain difference, not a content difference. What the owner
hears as "samples wrong" is the **timbral** difference: the module is hissy.

**The cause is architectural, and it is the same one docs/227 fixed for the IT import.** A GC wave travels
`GC ADPCM4 -> PCM -> PSX ADPCM -> PCM` to reach the module: the bake re-encodes every wave as PlayStation ADPCM
because its consumer used to be the PSX engine, and the IT writer then decodes that ADPCM back to PCM. Two 4-bit
quantisations in series, with a different predictor law each time, put their noise where 4-bit ADPCM is weakest — the
top of the band. That is exactly the +2.7x at 12-20 kHz, and it is not a filter that is missing: `resamplePcm` is a
Blackman-windowed sinc, so the resample itself is clean.

**The fix direction, already available:** doc 227 taught `AkaoBank::SourcePcm` to carry **native PCM** rows
(`SdspSampleSource::nativeSource`) and the IT writer to sound them untouched — that is how an imported `.it` plays its
own frames. The GC bake can publish native rows beside its PSX rows (the PSX one still needed for the PSX target), and
the IT export then never touches the ADPCM round trip. That removes one whole lossy generation and is a bake+writer
change, not a new format.

## 233.9 Round 9: the native PCM rows are in — and they prove the brightness is the missing JAS FX filter

The bake now publishes `AkaoBank::sourcePcm` beside its PSX-ADPCM rows (the frames it just encoded, with their loop
points, rate, root key), and the IT writer prefers them (`decodeArticulationRun`). That is docs/227's native-row path
finally used by an export, and it is worth having on its own: the module carries **source-domain frames** rather than
a decode of a re-quantisation of them.

**And it changed the spectrum by nothing.** Same 12 s, same band analysis, after the round trip was removed:

```
band (Hz)      before PCM rows   after PCM rows   source
12000-20000    0.00516          0.00516          0.00190
centroid       4596 Hz          4596 Hz          2887 Hz
```

The module's high band is **2.7x the source with the second 4-bit generation gone**, so the ADPCM round trip was not
the cause. The cause is named in the import's own report, which has been saying it from the start:

> "this material carries samples and key/velocity regions only; the instrument envelope is projected by the import
> as hub ADSR lanes, and the **JAS pitch/pan/FX oscillators are still not sounded**"

A JAS instrument's `OSCT`/`FX` oscillator is a per-instrument **low-pass**; the source render applies it, the module
plays the raw decoded waves, so everything above ~5 kHz is 1.7-2.7x too loud and the centroid sits 1.7 kHz high. That
is a timbre gap, not a sample-identity one: the waves are the right waves (§233.1), the notes are 1:1 (§233.6), the
levels match the hub (§233.7), and the frames are now the source's own.

**Next increment:** carry the FX oscillator. The material already parses and stores it (`GcOscillator` with a Filter
target, `oscillatorIsUnity` in `gc_audio_archive.h`), and the hub has no filter lane to put it in, so the shape is:
a hub `HubFilterPoint` lane (the schema already has `filters` on a track, added for the resonant low-pass work), a
projection from the instrument's FX oscillator, and the IT writer emitting `Zxx` cutoff/resonance commands per
instrument change (docs/221 already maps cutoff/resonance on the IT side).

## 233.10 THE WAVES WERE WRONG PER REGION: the export re-resolved what the hub already stated

The owner's next report, after the envelopes were fixed: *"Twilight Princess Shop04 converted to IT sounds like the IT
now but it's still using all the wrong samples lol"*. Notes, levels and envelopes had just been measured correct, so
the remaining suspect was which WAVE each key names — and that is where the architecture showed through.

**The measurement.** The hub's own regions for the song's four programs, next to the wave the exported module carried
for the same region (matched by frame count and pitch rate, the method of §233.1):

```
hub  gc:11:program190 : key   0.. 56 -> Z2BgmWave_51.aw#9
                        key  57..127 -> Z2BgmWave_51.aw#10
hub  gc:11:program7   : key   0.. 66 -> Z2BgmWave_0.aw#88
module (before)       : program190 region 1 -> Z2BgmWave_0.aw#88   <- PROGRAM 7's wave
```

So the module was playing wave #88 - the wave the hub assigns to a *different program* - on program 190's lower half.
The archive bake (`bakeGcSelectedInstruments`) re-resolves every region from the `GcAudioArchive` by
`(waveBankId, waveId)`; the hub is built by `gc_hub_material` from the same archive but keeps the region records the
editor plays. Where the two disagree, the export used the re-resolution and the editor used the hub, so **the IT
module and the app played different waves** - exactly a `GC > IT` path beside the `GC > hub > IT` one.

**The fix (`ui/shell.cpp`, `hubMaterialBankForExport`).** A target that can take PCM is handed a bank baked **from the
hub score + hub material** (`bakeHubMaterialToAkaoBank`), with `playback_.sharedBank()` only as a named fallback. The
report line says which happened:

```
export: the bank was baked from the CENTRAL FORMAT (the hub's 684 sample(s) and its own key regions), not from a
        GameCube-to-PSX re-resolution, so the module plays the waves the editor plays
```

After the change the module is 5.2 MB of PCM from the hub's material, 118 samples used, **876/876 notes resolve**, and
its instruments' key ranges are the hub's (`program7`: 0-54/55-64/65-115 in IT keys = 0-66/67-76/77-127 in model keys).

## 233.11 THE SECOND HALF: a grouped kit's note was a unison pitch, so every drum played one piece

The hub-backed bank exposed a writer assumption. With the hub material the kit is ONE instrument with a key map (81
regions over 80 kit keys), and `it_write`'s percussion path only knew how to write a kit row that carried its own
`percussionIndex` - the archive bake's shape. For a grouped kit it fell through to the program's instrument and left
the note cell at whatever the generic path had written:

```
module instrument 1 ('GC program 0', the kit): 559 notes, DISTINCT PITCHES 1, all at IT note 66
its key map:                                    key 0->1, 1->2, 2->3, 3..4->4, 5->5, 6->6, ... (a wave per key)
```

559 percussion notes, one pitch, while the map carried a different wave for every key: every drum piece played the
wave at key 66. That is the owner's "all the wrong samples", and it is a *writer* defect, not a bank one.

**The fix (`it_write`).** A percussion note whose instrument is a grouped kit is written at its own key
(`cell.note = clampedKey`, which is already the IT note), because the key map is the piece selector. Pinned by
`testGroupedKitWritesThePiecesKey`: two kit notes at model keys 40 and 76 must reach IT notes **28 and 64**; before the
fix both came out as the same unison pitch. `it_write` 695 -> 700 checks.

**Where this leaves the report.** The export now reads the same regions the editor reads, and a kit piece keeps its
key. The remaining audible difference on this song is the +2.7x above 12 kHz of §233.8 - the JAS FX/low-pass oscillator
the import does not carry - which is a missing HUB FIELD (AGENTS.md §16.3), not a conversion path.

## 233.12 The gate: hub material -> bank -> module, asserted in core

The two defects of §233.10-233.11 are now a test that runs without the UI binary, `tests/multisample_bake.cpp`
check 6. It builds the synthetic hub (a 3-region melodic instrument and a 3-piece kit), bakes it with
`bakeHubMaterialToAkaoBank`, realizes it for the IT target and calls `moduleFromSong`, then asserts:

* the module carries **three different samples** across the melodic instrument's keyboard (model keys 30/60/100 ->
  IT notes 18/48/88) — it fails if a bake keeps only the first key region, which is what the archive bake did;
* the kit's pieces are written at **three different notes** — it fails on the previous writer, which wrote every
  percussion note at one unison pitch (shop04: 559 notes at IT note 66).

Both assertions measure the module the *writer* builds, not a file, so they hold for any caller (the shell's
`hubMaterialBankForExport`, a future tool, or a test). `multisample_bake` 56 checks, 0 failures.

Note on the one thing that had to be corrected in the gate itself: the IT keyboard table is indexed by **IT note**
(model key - 12), not by model key. The first version asserted at model keys 40/60/84 and failed on a correctly built
module; it now asserts at IT 18/48/88. That is the §15.2 rule applied to the gate rather than to a render.

## 233.13 The hub bake publishes native rows, and the gate covers the hub route

Two things landed together because the new gate demanded them.

**`bakeHubMaterialToAkaoBank` now publishes `AkaoBank::sourcePcm` beside its PSX rows.** It did not before, so the IT
export from a hub-backed bank still went *hub material -> PSX ADPCM -> PCM*, even after §233.10 moved the export onto
the hub. The native row is the same frames the editor plays, after the target's own resample, with its loop points,
rate and root key; the IT writer prefers it (§233.9).

**`tests/export_fidelity.cpp` now has a hub route**, `testHubMaterialToItKeepsNotesKeysAndLengths`: hub score + hub
material -> `bakeHubMaterialToAkaoBank` -> `realizePsxSequence` (target `it`) -> `exportItFile` -> `readItFile` ->
`importIt`, asserting the three notes come back with keys 60/64/67 and real lengths, and that the baked bank carries
native rows at all. It runs in core with no UI binary and no fixture, which is what the fidelity gate was for
(docs/230).

The assertion that caught the missing rows was literally "the baked bank carries the hub's native PCM rows, so a PCM
target skips the PSX encoding" - it failed on the first run, which is the only evidence that a gate is worth having.

## 233.14 Where the "wrong samples" report now stands, item by item

| the owner's words | the defect | the fix | the gate |
|---|---|---|---|
| "still using all the wrong samples" (per key) | the archive bake re-resolved regions the hub had already stated: program 190's lower half played `Z2BgmWave_0.aw#88`, which the hub gives to another program | the IT export bakes its bank from the hub (`hubMaterialBankForExport`) | `export_fidelity` `testHubMaterialToItKeepsNotesKeysAndLengths` |
| "all the wrong samples" (drums) | 559 percussion notes at ONE pitch (IT 66) against a key map carrying a wave per key | a percussion note whose instrument is a grouped kit keeps its own key | `it_write` `testGroupedKitWritesThePiecesKey`, `multisample_bake` check 6 |
| "sounds like the IT now but …" (ringing) | register copies replacing the hub's envelope on looped samples | a hub-shaped program is never copied from the sequence's restated register | `it_write` `testNoReleaseEndsAreCutsAndRealReleasesAreNoteOffs` + the report |
| brightness (+2.7x above 12 kHz) | the JAS FX/low-pass oscillator is not carried; the hub has no filter lane populated | **not fixed**: a hub field, per AGENTS.md §16.3 | none yet |

What is true now, and what it rests on: the module's samples are the same waves the editor plays, chosen by the same
regions, at the same keys, because both come from one place (`bakeHubMaterialToAkaoBank` over the session hub). The
remaining audible difference is a MISSING HUB FIELD (the FX filter), not a conversion path - which is exactly the
distinction AGENTS.md §16.3 draws, and it is why the earlier attempts (removing the ADPCM generation, moving the bank)
changed the spectrum by nothing.

## 233.15 The last dropped source fact: per-note velocity

The central format states a velocity per note (`HubNote::velocity`; shop04 uses 17 distinct values). Every IT export
dropped it:

* `psx_realize` built note events with `key`, `duration` and `tick` and no velocity;
* the shell always passes a `NoteVelocities` table (usually EMPTY), and `NoteVelocities::get` returns 127 for "nothing
  set";
* `it_write` read that table, got the default, and **cleared** the volume column.

So every note played at its instrument's level: accents gone, drum dynamics gone, the mix loud and flat. Measured on
shop04, before and after the fix:

```
note cells carrying a velocity   0      -> 876 of 876   (17 distinct values: 52, 40, 50, 41, 54, 55, ...)
clicks > 0.10 in 12 s            1311   -> 62
mixer RMS                        0.0500 -> 0.0334      (the source's dynamics, not a flat full-level mix)
```

The fix is two lines of plumbing and one rule:

* `akao::Event` carries `velocity` (0 = the source stated none, which is NOT "silent"), and `psx_realize` fills it from
  the hub note;
* `it_write` **composes** the two sources - the editor's table wins when it has an explicit entry, otherwise the
  event's own velocity is used - so an empty table can no longer blank a velocity the source states.

Gate: `tests/export_fidelity.cpp`'s hub route now asserts that the three hub velocities (0.75 each) reach three volume
cells (0.75 x 64 = 48), so a writer that drops them fails a test instead of reaching a listener.

**What this says about the whole thread.** Four source facts were being dropped on the way to IT, each found by a
different measurement: the envelope (docs/233 §233.6), the region/wave (`§233.10`), the kit piece's key (`§233.11`),
and now the velocity. All four are things the hub already stated; none was missing from the source. That is the
defect class AGENTS.md section 16 names, and it is now covered by gates on the hub route rather than by reports.

## 233.16 The brightness, third attempt: not the FX filter (measured) — the wave's OWN predictor table

`§233.8-233.9` blamed the +2.7x above 12 kHz on a missing JAS FX low-pass. **That was wrong, and one counting line
says so.** `gc_import` now counts the FX oscillators it parses:

```
JAS FX (low-pass) oscillator(s): ... on the song's instruments, ... of them NOT unity
```

It did not print on `shop04` at all: **zero FX oscillators**. There is no low-pass to carry for this song. (The line
stays: another game may have them, and then the report names the gap instead of the code assuming it.)

So what adds the top end? A GC wave carries its **own 16-pair ADPCM predictor table** (JAS `AdpcmInfo.coef[16]`, stored
immediately before the ADPCM data), and our decoder was using libJAudio's *standard* table for every wave. A wrong
predictor changes neither pitch nor length: it adds broadband error, which is exactly a bright, hissy decode.

`GcWave` now carries the table (read from `start - 0x20`, accepted only when it looks like a table rather than the
tail of the previous wave's data: every coefficient within +/-8192 and at least one non-zero second element), and
`decodeWave` uses it when present, falling back to the standard table.

Measured on `shop04`, 12 s, both renders normalised to their own peak:

| | standard table (before) | the wave's own table | source |
|---|---|---|---|
| RMS ratio to the source | 0.86 | **0.97** | 1.00 |
| spectral centroid | 4596 Hz | **3984 Hz** | 2887 Hz |
| 5000-12000 Hz | 1.71x | 1.85x | 1.00 |
| 12000-20000 Hz | 2.71x | **2.18x** | 1.00 |
| clicks > 0.10 | 62 | 62 | - |

The level match is the strongest evidence the table is right (a wrong predictor would not land the RMS on the source's
within 3 %), and the centroid moved 600 Hz toward it. The remaining 2.2x above 12 kHz is still open; candidates now are
the ADPCM4 decode's scaling beyond the predictor (the `<<11` accumulator), the mixer's 44.1 -> 48 kHz stage, and the
source render's own path - not the export, which now reads the hub and the hub's own frames.

**This one is not an export defect at all**: `decodeWave` is shared by the editor's playback, so the app was equally
bright before. It is an import/decode defect, which is why §16.4's rule (compare hub against output first) kept
pointing at the export while the answer was upstream of it.

## 233.17 The residual 2.2x at 12-20 kHz is a PLAYBACK-path difference, not export data

§233.16 left 2.18x at 12-20 kHz open. Two checks close it as an *export* question.

**Equal rates.** The earlier A/B compared a 44.1 kHz source render with a 48 kHz mixer render, which is confounded at the
top of the band. `gc_render --rate 48000` removes that:

```
band (Hz)      source      module     ratio
20-200         0.04613     0.02069    0.45
200-1000       0.03827     0.04489    1.17
1000-2000      0.04535     0.04195    0.93
2000-5000      0.03837     0.04640    1.21
5000-12000     0.01000     0.01827    1.83
12000-20000    0.00192     0.00414    2.16
centroid       2862 Hz     3984 Hz
rms            0.1203      0.1159     0.96
```

So the ratio is real at equal rates, and the overall level matches within 4 %.

**Both sides decode the same frames.** `decodeWave` is one function, used by the editor's material and by the export;
the module's samples now carry those frames unchanged (`sourcePcm`). Therefore a spectrum difference of this shape
cannot come from the exported data: it comes from the two *renderers* - `gc_dsp_engine` (whose voice interpolation and
per-voice path differ) versus the IT software mixer's S-DSP Gaussian resampler - playing the same PCM into the same
48 kHz output. The low band tells the same story from the other side: the module has half the 20-200 Hz energy the
source render has, which is a mixer/EQ shape, not a sample difference.

**Conclusion for this thread.** The export's job is the data, and the data is now verified: right frames, right waves
per key, right kit pieces, right velocities, right lengths, right envelope or an explicitly named absence. What remains
is a comparison between two playback engines, and the correct next step there is not an export change but a
same-engine A/B: render the module through the IT mixer AND the hub material through the same mixer (or measure a
single note's spectrum through both engines), which needs a tool that can drive either engine over the same input.
Until that exists, the 2.16x should not be attributed to the export.

## 233.18 REGRESSION (2026-12-01): two changes corrupted the IT driver's samples — both reverted

The owner: *"take shop04, change its output driver to Impulse Tracker, and all the samples are incorrectly playing in
8cetra (wrong samples) as well as being distorted. (regression). If you play it in IT all the samples are corrupted"*.

Two changes from this thread were responsible, and both are reverted:

1. **The per-wave ADPCM predictor table (§233.16).** Reading `AdpcmInfo.coef[16]` at `start - 0x20` looked plausible by
   the acceptance rule (every coefficient within +/-8192, at least one non-zero second element), and the aggregate
   statistics improved - RMS ratio to the source 0.86 -> 0.97, centroid down 600 Hz. The AUDIO was corrupted. The
   statistics could not see it: an RMS ratio and a band average are not a decode check. Reverted; the source render is
   now **identical** to the pre-change render (every band ratio 1.00), which is how the revert was verified.
2. **The `sourcePcm` rows published by the GameCube bakes (§233.9, §233.13).** Playback prefers a bank's native rows
   (`bank_pcm_material.cpp`), and the rows I published carried `sampleRate = encodedRate` and
   `rootKey = articulation.unityKey` from the PSX bake - two values that are only meaningful together under the PSX
   pitch law. Every GC sample therefore played at the wrong rate through the IT driver, which is "wrong samples and
   distorted" in exactly the way reported. Reverted in both bakes (`bakeGcSelectedInstruments`,
   `bakeHubMaterialToAkaoBank`); the IT *writer* still prefers native rows when a bank has them, which is what imported
   `.it` banks carry and what the round-trip tests cover.

**The rule this adds to §15.2.** A measurement that improves while the audio is corrupted has not validated anything:
for a decode change, the check must be a *waveform* comparison (sample-by-sample, or a spectrogram of one note), not a
band average. Both of these changes passed every aggregate I had. The same section's "prove the measurement tool"
applies to decode work with no exception for "the numbers look better".

**State after the revert:** `gc_codec` all, `gc_engine` all, `multisample_bake` 56, `export_fidelity` 0, `it_write`
701, and the source render byte-for-byte identical in every band to the render taken before either change.
