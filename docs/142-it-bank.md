# 142 — Impulse Tracker (.it): samples → the canonical bank, and the Samples/Instruments model

**Status:** implementation record for the SAMPLE/INSTRUMENT BUILD workstream of the Impulse Tracker round,
2026-10-24. The product code is `core/src/codec/it/it_bank.cpp` against the frozen interface
`core/include/akseq/codec/it/it_bank.h` (docs/83 §2: a driver is a pure function of its input). It consumes
the decoded container (`codec::it::Module`, docs/139) and produces (a) the `play::AkaoBank` the playback engine
sounds, (b) the `config::InstrumentModel` the Samples and Instruments tabs read, and (c) the per-note
program/key resolver the importer calls. It is NOT the container reader (docs/139), NOT the mapping into the
canonical `Sequence` (docs/140), and NOT the `.it` writer (docs/141) — although the writer re-uses this file's
sample packaging law in reverse.

The bank is the project's one `play::AkaoBank` (its sample encoding is PSX ADPCM, the model's stored encoding).
The engine that sounds it is the **session target's**, not a fixed PlayStation one: the shared Player when this
round landed, and the IT target's own software mixer since docs/189 §189.17.

**THE NATIVE MATERIAL (2026-11-30, the user's ff7ac_cloudsmiles click report).** The PSX row is the PSX/SPU
target's; it is NOT what the IT target sounds, and (CORRECTED 2026-12-01) it is not what the `.it` export writes
either — `it_write`'s `decodeArticulationRun` prefers the native rows, so the PSX row is reached only for an
articulation that has none (docs/233 §233.9; AGENTS.md §16). `AkaoBank::sourcePcm` carries the module's own
decoded frames and its own loop points (`loopStart`/`loopEnd`, sustain loop, ping-pong flags) at the sample's
`c5Speed`, with `rootKey = 72` and no rate/loop correction. `buildBankPcmMaterial` hands that to the software
mixer, which skips its PSX-era fades/crossfade/repair heuristics for those rows. The reason is measured: a PSX
repeat address is a 16-byte/28-sample block, so the old source PCM snapped each loop start to that grid (the
user's samples moved by 1–13 frames) and the waveform's phase jumped at every wrap — up to 339% RMS seam step
where the module's own seam is 5–38%. The law, the measured numbers and the verification are docs/227.

**The two user requirements it serves, verbatim** (docs/138 §1):

> 6. all samples should be imported into the sample list, all instruments that use those samples and mapped
>    should be shown in the instrument list

> 8. No reverb is used in Impulse Tracker.

**Fixtures are never committed** (dossier D9). The corpus (`I:\music work`) is read in place, read-only, by
`tests/it_bank.cpp`; the specification tests build `Module` values in memory and need no parser and no files.

Notation: **[M]** = measured by this workstream's test/census; everything else is a format fact or a
code citation. The corpus numbers in §11 are from the final run recorded there.

---

## 0. Sources of truth

| source | what it establishes |
|---|---|
| `codec::it::Module` (docs/139) | the source: decoded canonical int16 PCM at each sample's own `c5Speed`, loop points in frames, the 120-key instrument map, the three envelope types. This file never re-reads `.it` bytes. |
| `core/src/codec/nds/nds_bank.cpp` — `encodeSource`, `planLoopRepeats`, `measureSnr` | the bank transcode law this file follows: PCM → PSX ADPCM through `play::encodeSpuAdpcm`, the per-sample rate fold (`play::rateTuningShift`), the 28-sample loop grid law with body-length targeting, the loop-body repeat search, and the encoder round-trip SNR convention. |
| `core/include/akseq/chip/spu_adpcm.h` | the PSX ADPCM block format: 16 bytes, shift/filter header, 28 samples, `Loop-Start`/`End`/`Repeat` flag bits. |
| `core/include/akseq/play/loop_alignment.h` — `rateTuningShift` | the storage-rate fold: whole semitones → `unityKey`, remainder → `fineTuneCents`. |
| docs/60 §1–2, docs/127 §1 | the 4x pitch-register ceiling (+24 semitones above unity key) and the octave-copy answer: a decimated copy whose `unityKey` is raised by 12/octave, selected by a program change, with the NOTE KEY NEVER TRANSPOSED. |
| docs/131 §6, docs/135 §2 | the octave-copy and stored-rate fold as measured on the SFX bank (copy folds its OWN rate; 14 of 15 solve at 44100). |
| `core/include/akseq/codec/nds/nds_envelope.h` | this project's MEASURED PS1 ADSR segment times (attack 7-bit, decay 4-bit, release 5-bit, sustain level 4-bit) and the sustain-level nibble law. Re-used rather than re-measured: they are facts about the PS1 chip, not about the DS. |
| `core/include/akseq/config/instrument_model.h`, `instrument_standard.h`, docs/12 | the Samples/Instruments model: `Sample`, `Instrument`, `InstrumentRegion`, `InstrumentDrumRecord`, the first-region-wins rule, `InstrumentKind`. |
| ITTECH.TXT (via docs/139 §3–4) | the sample header's own flags and loop points, and the instrument's 120-key map semantics (keyboard note = played pitch, keyboard sample = 1-based sample). |

---

## 1. Shape of the build

```
codec::it::Module
   │
   ├── instruments ──► prepareMap             (120-key map: sample, played note, drum evidence)
   │                     └── adsrFieldsFromEnvelope   (volume envelope → PSX ADSR, §8)
   │
   ├── samples ─────► prepareSample           (mono mixdown, loop choice, tail truncation, ping-pong mirror)
   │                     ├── nativeSourceForSample  (exact frames + module loop points) ──► sourcePcm (IT mixer)
   │                     └── encodePcm         (rate fold, loop-body repeats, encodeSpuAdpcm, SNR)
   │                           └── AkaoArticulation ──► play::AkaoBank  §2–§4
   │
   ├── patterns ────► census (which sample is sounded how high)  §5.2
   │                     └── octave copies ──► more articulations + programs
   │
   ├── resolver tables ──► programFor() / emittedKey()             §6
   ├── config::InstrumentModel                                    §7
   └── ItBankStats + diagnostics + toText()                       §9
```

`buildItBank(module, options)` is one pass with a small number of phases, returns by value, and has one
entry point. It never fails: a sample that cannot be transcoded is counted, named in `diagnostics`, left with
`program == -1`, and the rest of the bank is still built (a 1990s corpus is full of slightly malformed files
and the music must play). `ItBankResult::error` is reserved for a build that could not produce a bank at all;
no corpus file reaches it **[M]**.

---

## 2. The key law

IT's note column is 0..119 = C-0..B-9, and **IT's C-5 is note 60**. The model and every PSF bank are built
around **C5 = key 72** (`AkaoArticulation::unityKey` default 72). Therefore

```
    model key = IT note + 12                       kItNoteModelKeyOffset = 12
    notes 0..119  →  model keys 12..131            kModelKeyMin / kModelKeyMax
```

and a sample with `unityKey = U` sounds at its recorded rate at model key U. The PSX pitch register is
`4096 * 2^((key - unityKey)/12)`; it **clamps at 0x4000 = 4x unity**, so one articulation can reach at most
**+24 semitones above its unity key** (after which notes play flat, pinned — they do not go silent). The
register's floor is 1, i.e. -72 semitones below unity; keys below `U - 72` pin there too. **Both are
counted, never assumed away** (`notesAboveReach`, `notesBelowFloor`).

---

## 3. The transcode law

### 3.1 Source preparation

`prepareSample` produces the mono, loop-shaped frame sequence the encoder wants:

* **Stereo → mono**: a PSX voice is mono, so interleaved L/R frames are averaged (`(L+R)/2`); a stereo sample
  is counted (`stats.stereoMixedDown`, `ItSampleInfo::stereoMixedDown`) and the model row keeps the source
  channel count.
* **Length**: `lengthFrames` bounds the decoded vector; a `pcm` shorter than the header claims is used at its
  shorter length with a diagnostic (the parser already reports this class). A hard per-sample bound
  (`ItBankOptions::maxSampleFrames`, default 4 M frames) stops a malformed file from exhausting memory.
* **16-bit / compressed**: already canonical int16 from the parser; the flags are carried for the report,
  they do not change this file's arithmetic.

### 3.2 The storage rate: a per-sample fold, not a blanket resample

The PSX plays a row at its recorded rate when the register is 0x1000 **only for a row stored at 44100 Hz**.
A row stored at `S` must be retuned by `12*log2(S/44100)` semitones (`play::rateTuningShift`), so IT's
per-sample `c5Speed` — the rate at which the sample sounds at IT C-5 — is folded rather than resampled:

```
    S = clamp(c5Speed, 8000, 44100)          ItBankOptions::min/maxStorageRate (band defaults)
    shift      = rateTuningShift(S)          { whole semitones, cents }
    unityKey   = 72 - shift.semitones        (natural rate happens at IT C-5 = model key 72)
    fineTune  += shift.cents
    storedRate = S                            recorded on the articulation
```

Why this is the better law for a tracker source, measured on the corpus:

* The majority of IT samples are **8.3–32 kHz**: 8,363 Hz alone is the C5 speed of 1,664 of the 9,345 sample
  slots, 32,000 Hz of 983, 44,100 Hz of 580, 22,050 Hz of 303 **[M, header census]**. Storing at the native
  rate means **no resampling at all** for those rows, so there is no resample error and no byte inflation.
* It also puts the register ceiling HIGHER: an 8,363 Hz row lands at `unityKey` 101, so its 4x ceiling is
  model key 125 (IT note 113) — nearly the whole tracker keyboard with **no octave copy**. A row resampled
  to 44.1 kHz would sit at unity key 72 with its ceiling at 96 (IT note 84), which 227 of the 553 corpus
  modules reach past **[M]**. The copies exist for the high-rate rows (a 44.1 kHz sample is the worst case),
  not for the 8 kHz majority.
* The rate is **clamped into [8000, 44100]** because the corpus contains malformed C5 speeds (0 Hz, 256 Hz,
  MHz values). A row outside the band is resampled to the nearest bound (counted:
  `stats.resampledSamples`, `stats.rateClampedSamples`) and the fold is still exact. 2,015 of the 7,590
  corpus rows (26.5%) move this way **[M]**. A `c5Speed` of 0 uses the tracker convention 8,363 Hz.
* `ItBankOptions::resampleTo44100` forces the uniform FF4/FF5/FF6 form (one unity key, extra bytes). Off by
  default; kept for a caller that wants a uniform bank (and exercised by a test).

Rates are never stored above 44.1 kHz: that only lowers the unity key (a worse ceiling) for more bytes.

### 3.3 PSX ADPCM

The encoder is `play::encodeSpuAdpcm`, the one closed-loop encoder in this build (it searches all five
filters × thirteen usable shifts per 16-byte block and keeps the pair with the lowest error measured through
the decoder's own arithmetic). There is **no second encoder in this file**. The measured round trip is the
SNR this build reports: every articulation is decoded back with `play::decodeSpuAdpcm` and compared with the
PCM that went in; silence is the 100 dB convention the other bank builders use. The corpus's worst base-sample
SNR is **16.2 dB** (§11); the test asserts the synthetic sine transcode is above 15 dB.

### 3.4 Worked tuning examples **[M]**

| IT c5Speed | stored rate | unity key | fine tune | register ceiling (model key) |
|---|---|---|---|---|
| 8,363 | 8,363 | 101 | +22 c | 125 (IT note 113) |
| 22,050 | 22,050 | 84 | 0 | 108 (IT note 96) |
| 32,000 | 32,000 | 78 | +45 c (before the loop correction) | 102 (IT note 90) |
| 44,100 | 44,100 | 72 | 0 | 96 (IT note 84) |
| 1,000 (clamped) | 8,000 | 102 | +45 c | 126 |
| 88,200 (clamped) | 44,100 | 72 | 0 | 96 |

The unity key is where the sample plays at its recorded rate: a C-5 row written as model key 72 gets, for the
8,363 Hz sample, the register `4096 * 2^((72-101+0.22)/12) ≈ 777` (the +22 cents are the fold's remainder),
i.e. it consumes ~8,363 frames a second — its own C5 speed. `AkaoBank::pitchFor` is the authority; the test
asserts it equals the register's unity at the unity key and half rate at model key 72 for a 22,050 Hz row.

---

## 4. The loop law

The PSX voice has **one forward loop**, whose start must be a 16-byte ADPCM block (28 samples), and a looped
tone's pitch is its loop body's duration — so the loop and the pitch are one problem. IT has a forward loop,
an optional sustain loop, and ping-pong variants of both; this section states what of that survives.

### 4.1 Forward loops: body length, not nearest start

A forward loop's frames after `loopEnd` are never sounded (IT jumps back at the end), so the source is
**truncated at the loop end** — a byte saving and, more importantly, the only way the encoder's zero-padded
tail is not dead material inside the loop.

The encoded loop start is chosen so the **body's duration** is right, not so it is nearest the source loop
point:

```
    paddedTotal = ceil(encodedFrames / 28) * 28
    idealBody   = sourceBody * (storageRate / c5Speed) * repeats
    loopBlock   = round((paddedTotal - idealBody) / 28)        (clamped into the sample)
    actualBody  = paddedTotal - loopBlock * 28
    loopCents   = -round(1200 * log2(idealBody / actualBody))  →  folded into fineTuneCents
```

Rounding the start DOWN instead (the naive reading) would be wrong by the tail padding as well as the snap;
on the corpus's tiny wavetable loops that turns a perfect two-block loop into three blocks, hundreds of cents
flat. The chosen start is a **phase shift** of the loop (docs/131's term), which is inaudible; the body length
is what the pitch depends on. The residual is reported per sample (`loopPitchCorrectionCents`,
`info.loopPitchCorrectionCents`) and folded so the row sounds at its recorded pitch.

### 4.2 Loop-body repeats: making the body land on the grid

A PSX body can only be a whole number of 28-sample blocks. For a short body (a wavetable cycle) the snap's
relative error is large (a 256-frame body rounded to 252 is **27 cents**), so the body is **repeated** before
encoding: the loop start is untouched and only its body is lengthened with copies of the same periodic
material, so the sustained waveform and the loop's phase are unchanged while the relative grid error falls
with the repeat count. The search:

* starts at `ItBankOptions::maxLoopRepeats` (8), doubles its bound while the encoded body stays under 16,384
  samples (up to 64 copies), and keeps the smallest count whose grid error is at or under
  `minLoopRepeatCents` (2 cents, the audible floor the NDS builder measured) — else the best it found;
* `maxLoopRepeats = 0` disables the extension (a probe/test knob; the residual is then reported, and can be
  large — the test uses exactly that to prove the report is honest).

Examples **[M]**: a 256-frame body aligns exactly at **7 copies** (1,792 = 64 × 28), so its correction is 0
cents; a mirrored 254-frame ping-pong body reaches a **-1.05-cent** residual at 13 copies (the 14-copy exact
alignment is unnecessary — 2 cents is the floor); a 50-frame body with repeats disabled lands at 56 encoded
frames, a **-196-cent** residual which is reported, not hidden.

### 4.3 Ping-pong loops: mirrored forward, counted

The SPU cannot play backwards, but "forward then backward" is the same periodic waveform as a forward loop
over *[forward body + reverse body]*: the loop's **duration stays 2B-2**, so its pitch stays right, whereas a
plain forward loop of the same region would change a short loop's pitch by an octave and a long loop's
timbre by losing the return half. The mirror is built for bodies up to
`ItBankOptions::maxPingPongMirrorFrames` (8,192 frames): a long body that holds many periods is approximated
forward and counted, because doubling a long body's bytes for an effect it does not need is not worth it.

The mirror includes each interior frame once in each direction and excludes the duplicate turning points
(period `2B-2`), which is the same traversal a tracker performs. Every ping-pong loop **is counted**
(`stats.pingPongSamples`, `ItSampleInfo::pingPong`) and the diagnostics name the approximation. Corpus: the
sample headers carry 136 ping-pong flags, but only 63 are on a sample that has both decoded PCM and an actual
loop, and only those are counted as loops **[M]**.

### 4.4 Sustain loops: one loop per voice

The PSX has exactly one loop per voice and no two-phase playback, so IT's sustain loop cannot be forwarded:

* **both loops** → the NORMAL loop survives (§4.1 law); the sustain loop is dropped and counted
  (`sustainLoopsDropped`). This is the right audible trade: the normal loop is what sounds after the key-off,
  and the importer bakes the held part's envelope as events;
* **sustain loop only** → it becomes the voice's loop and is reported (`sustainLoopsAsMainLoop`), because the
  alternative (a one-shot) would cut every held note;
* an invalid loop (start ≥ end, start past the end) degrades to a one-shot with a diagnostic.

The corpus carries 3 sample slots with a sustain loop (header census) **[M]** — the branch is rare but
implemented and tested.

### 4.5 What the loop cannot express

* a ping-pong loop's reverse half on a long body (approximated forward, counted);
* a sustain loop in addition to the normal one (dropped, counted);
* an IT loop that is not "whole sample then loop" — the region is preserved, so the phase relationship
  between the attack and the loop is the source's, but the tail after the loop end is gone by design;
* the encoder's zero padding of the final block (up to 27 frames) is inside a looped sample's body. The loop
  repeat search makes this fraction small (< 1 block per body/repeats), and the pitch residual is folded; a
  loop longer than the repeat cap's reach is reported with its residual rather than silently accepted.

---

## 5. Octave copies and the 4x ceiling

### 5.1 The law

A copy is the same sample **decimated time-wise by 2^k** (content sits k octaves higher), encoded as its own
articulation whose `unityKey` is the base's **+12k** and whose `fineTuneCents` is its own rate fold plus its
own loop correction. At the same written key it asks the register for 1/2^k, so it reaches 12k semitones
higher **while sounding at the same absolute pitch**.

**The note key is NEVER transposed.** Transposing it would corrupt every pitch slide, whose operands are
relative semitones from the note's own key (docs/60 §2 — the same rule the NES fix reads that way). Only the
articulation changes: the copy is recorded as `AkaoArticulation::octaveCopyOf` (base articulation index) and
`octaveShift` (1..k), and `programFor` routes keys to it while `emittedKey` returns the untouched played key.

The copy's decimation uses the same `play::resamplePcm` Blackman-sinc resampler as everything else, **loop
aware**, so the decimated loop seam reads the correct continuation; its loop is then encoded with the §4.2
body-repeat law using `idealBody = baseBody / 2^k`, so a rounding in the decimation cannot masquerade as loop
length.

### 5.2 Which copies are built: the pattern census

Copies are chosen from what the module actually sounds, not from the instrument map's theoretical 120-key
reach:

1. every pattern cell with a note is resolved through the instrument's 120-key map (or, in sample mode, the
   cell's sample column) to `(sample, played IT note)`, and the **highest model key per sample** is recorded;
2. for a sample whose highest sounded key exceeds `unityKey + 24`, the smallest `k` covering it is
   `ceil((maxKey - unityKey - 24) / 12)`, clamped to `ItBankOptions::maxOctaveCopies` (default 4 — enough for a
   96 kHz sample's whole keyboard);
3. **one copy** at that k is appended (it covers every key above the base ceiling, because the register is
   linear in semitones — a lower key simply asks for a smaller step);
4. every high note is re-homed through the resolver, and notes above even the highest copy are counted as
   pinned (`stats.notesAboveReach`) rather than mislabelled.

The copy's program is its articulation index, appended after all base samples (§6.1). This is what keeps the
copy expenditure inside the 128-program space: 37 copies for the whole 553-module corpus.

### 5.3 Measured corpus effect

| measure | value |
|---|---|
| octave copies built | **37** [M] |
| samples that received a copy | 37 [M] |
| high notes re-homed to a copy | **1,232** [M] |
| notes above even the highest copy | **0** [M] |

The corpus's highest sounded note is IT 119 = model key 131; the default `maxOctaveCopies = 4` covers it for
every corpus sample, which is why the above-reach count is zero. A test narrows the option to 1 and a note
needing three copies and asserts the note is **counted as above reach**, not silently re-homed.

### 5.4 Limits

* A key above `unityKey + 24 + 12*maxOctaveCopies` stays pinned at 4x and is counted. With the default of 4
  octaves this needs a base unity key below 59 (a C5 speed above ~88 kHz), which the corpus does not have.
* Copies are derived from the pattern census at build time. A note moved above a sample's ceiling **in the
  editor afterwards** keeps the program the import gave it (docs/60 §6's stated bound, same machinery).
* Upward pitch slides are not accounted for: the copy is chosen from the note's key, so a `0xA4`/`Gxx` that
  raises pitch after the attack can push the register past the chosen copy's reach. No corpus census of IT
  upward slides was made this round (open item).

---

## 6. The program space and the resolver

### 6.1 128 programs, one articulation each

`0xA1 ProgramChange`'s operand is 7-bit in this model (`kMaxPrograms = 128`: `player.cpp` keeps the resolved
program in a `uint8_t`, and the FF7 articulation table is 128 records). So:

* **base** articulations are created in module-sample order, program = articulation index 0..N-1;
* **copies** are appended after the bases, program = articulation index;
* `bank.programMap` is filled **1:1** (program p → articulation p) and `programMapIsPerSong = true`, so no
  `program % articulationCount` rule can land on the wrong sample;
* `ItBankResult::programArtIds` is parallel to the articulations and names the 0-based `Module::samples` index
  each one came from (a copy carries its base's sample index);
* a sample with PCM beyond the program space is reported (`stats.samplesWithoutProgram`) and left out of the
  articulations — never silently dropped from the model (its `config::Sample` row stays, `id == -1`).

The corpus's largest module has 94 sample slots, so the 128-program space is never the practical limit: the
corpus reported **0 samples without a program** and the test exercises the refusal path with 130 synthetic
samples (128 articulations, 2 counted).

The articulation bytes are laid out contiguously in `bank.samples` in articulation order, starting at
`ItBankOptions::spuBase` (0x2000, the PSX importers' base); `bank.spuDest` records it and each articulation's
`spuStart`/`spuLoop` are absolute SPU byte addresses.

### 6.2 The resolver the importer calls

Both are methods on `ItBankResult` and return `-1` for "this cell maps to nothing — keep what the track has":

```cpp
int programFor(int instrument,   // 1-based IT instrument number, 0 = none/sample mode
               int sampleNumber, // 1-based IT sample number, 0 = none
               int key) const;   // WRITTEN IT note 0..119
int emittedKey(int instrument, int sampleNumber, int key) const;
```

`programFor` returns the **bank program to write as `0xA1`**: the base or the octave copy chosen from the
played model key (§5.2). `emittedKey` returns the **model key to write on the note**: the IT keyboard map's
played note + 12 (IT's own transposition law), or the written key + 12 in sample mode. The octave copies never
transpose, so for the overwhelming majority of maps `emittedKey == key + 12`; a transposed instrument map is
what changes it.

Resolution order (stated so a caller can rely on it):

1. `instrument` in range and present, and its 120-key map names a sample at that written key → that sample,
   that played note;
2. otherwise the separate `sampleNumber` column, at the written key (sample mode; also a mixed/defensive
   fallback — a sample column wins when the instrument does not provide one);
3. in a SAMPLE-MODE module (`header.useInstruments == false`) the instrument tables are deliberately empty,
   so the cell's instrument column is treated as a sample number (which is what it IS in that mode);
4. anything else → `-1`.

The tables behind the resolver (`programBySampleKey`, `programByInstrumentKey`,
`playedNoteByInstrumentKey`) are public for a report or a test; `programRanges(sample)` returns the
base+copy ladder and `programForSample(sample)` the base program.

---

## 7. The `config::InstrumentModel` mapping

The user's requirement 6 is exactly this model: the Samples tab lists sounds, the Instruments tab lists the
things the pattern column selects, and the two are linked by sample ids.

### 7.1 Samples — one per module sample SLOT

Every `Module::samples` entry becomes a `config::Sample`, including a header slot with no PCM: the IT sample
list shows those slots too, and losing them would change the sample numbers the pattern column names.
`id` is the bank articulation index when the slot was transcoded, `-1` when it was not (no PCM, transcode
failure, or past the program space). The row carries the name (with a stable fallback: `Sample N`, or the
filename stem), a `source` line naming the IT sample number and its shape (`C5 … Hz`, 8/16-bit, stereo mixed
down, loop kind), and the reported address/pitch fields (`spuStart`, `spuLoop`, `unityKey`,
`fineTuneCents`) copied from its articulation so a view needs no bank.

### 7.2 Instruments — one per module instrument

Every present `Module::instruments` entry becomes a `config::Instrument`:

* `name` (fallback: the filename stem, then `Instrument N`), `source` = `IT instrument N` (+
  `(key-mapped percussion kit)` when the map is kit-shaped, §7.4);
* `program` = the **home program**: the program of the sample the written C-5 key (IT note 60) maps to, else
  the first mapped key's. It is a display/search anchor — the stream's program per note comes from
  `programFor()`;
* `samples` = the distinct sample ids the 120-key map selects, in key order;
* `kind` = `Drum` when the map has kit evidence (§7.4), else `Melodic`;
* `drumNote` = `kDrumNoteAny` for a kit ("percussion, unspecified" — IT has no GM mapping), `-1` otherwise;
* **reverb is never invented**: every region/record uses `reverb = -1` ("inherit") for melodic regions and
  `reverb = 0` ("off") on drum records, because IT has no reverb at all (user item 8; docs/140 §12). No pan is
  invented either: melodic regions leave `pan = -1`, drum records use centre.

### 7.3 Regions — the 120-key map as key ranges

For each instrument, the 120 written keys are walked and cut into **runs of the same `(sample id, transpose)`**;
each run becomes an `InstrumentRegion` whose `lowKey`/`highKey` are the **written keys + 12** (the model's key
space, §2) and whose `sample` is the model Sample id. `InstrumentRegion` has no transposition field (docs/12),
so a transpose change splits a run even when the sample is unchanged: every region is homogeneous, and the
authoritative per-key transposition lives in `ItInstrumentInfo::playedNote` — which is exactly what
`emittedKey()` reads (§6.2). The region's four envelope fields are the instrument's derived ADSR approximation
(§8).

A test asserts the exact ranges for a synthetic two-way split: written keys 36..47 on sample 0 → region
`[48,59]`, written 48..71 on sample 1 → region `[60,83]`, home program 1 (C-5 is on sample 1).

### 7.4 Drum kits — the evidence rule

A tracker makes a drum kit by mapping many written keys to samples at a **fixed played pitch** (the written key
is the kit's index, not a pitch). So the build measures, per instrument: the most common transposition
(`played note - written key`) and the number of mapped keys whose transposition differs from it by more than a
semitone. **Kit evidence = 2 or more distinct samples, 4 or more mapped keys, and at least half the keys
"off" the keyboard's pitch line.** That is a property of the map, measured, not a name guess.

A kit gets `InstrumentKind::Drum`, `drumNote = kDrumNoteAny`, and one `InstrumentDrumRecord` per mapped key:
`key = written key + 12`, `sample` = the sample id, **`relUnityKey` = played note + 12** (the only model field
that can carry per-key tuning — the same shape docs/12 §8 describes for FF7's 12-record kit), `volume = 127`,
`pan = 64`, `reverb = 0`. The same map still becomes regions, so the pane can draw the key map either way.
Corpus: **18 drums-shaped instruments** over the 553 modules **[M]**.

### 7.5 Sample mode — derived instruments

A sample-mode module (`header.useInstruments == false`) has no instrument data; its pattern column IS a sample
number. The bank therefore builds one **derived melodic instrument per sounding sample**: program = the
sample's program, name = the sample's name, one region covering model keys 12..131 and naming the sample, kind
melodic. That is the honest instrument list such a module has (and it is what the user's "all samples in the
sample list" implies for that mode). Corpus: 15 of the 553 modules are sample-mode **[M, header census]**.
If a malformed sample-mode file still carries instrument headers, they are reported and ignored, because the
file's own flag says they are not played.

### 7.6 What the model cannot carry

* **Per-key transposition in `regions`** — the type has no such field; it is in `ItInstrumentInfo` and reaches
  the sequence through `emittedKey`.
* **One envelope per sample, not per instrument** — the bank articulation is per sample, while IT instruments
  can share a sample with different volume envelopes. The articulation takes the envelope of the FIRST
  instrument that maps the sample (deterministic), and the importer's baked envelope events are the authority
  (§8.2).
* **No reverb / no pan data** — stated above; nothing is invented.

---

## 8. The articulation ADSR and the importer split

### 8.1 Deriving four PSX segments from an arbitrary IT envelope

An IT volume envelope is up to 25 arbitrary points that no PSX ADSR register can express. The importer bakes
the curve into the sequence (docs/140 §5); the bank still needs a usable articulation envelope, because a
voice sounds it between baked events and because a bank-only audition has nothing else. `it_bank` derives one
by time, using this project's measured PS1 segment times (`codec/nds/nds_envelope.h`):

| PSX field | derived from |
|---|---|
| attack rate (7-bit, exponential) | time from the envelope's first point to its first peak, scaled by `64/(peak-start)` (the PSX attack always ramps from silence to full), nearest measured attack time |
| decay field (4-bit) | time from the peak to the first sustain point, scaled by `64/(peak-sustain)`, nearest field's measured time **to that sustain level** |
| sustain level (4-bit) | the sustain point's value 0..64 as a linear amplitude: `round(16*v/64)-1`, so 32/64 is nibble 7 (8/16) |
| sustain rate (7-bit) | **127 always** — the register's documented "never ticks" value, i.e. the tracker's sustain HOLD |
| release shift (5-bit, exponential) | time from the sustain point to the first later point at silence (or to the envelope's last descending point), scaled by `64/sustain`; a curve that holds after its sustain point gets a short 47 ms fade and is counted (`envelopeReleasesHeld`) |
| modes | attack/release exponential (the mode the measured tables are for), sustain linear non-decreasing (irrelevant at rate 127) |

The points are sorted into time order first (ITTECH does not require ascending ticks); `carry` was already
normalised to absolute values by the parser, so it needs no action; a FILTER envelope (`Envelope::filter`, a
pitch-envelope flag) is not a volume curve and returns the no-envelope register; a disabled or single-point
envelope returns the no-envelope register. Ticks become seconds with IT's own law,
`tick = 2.5 / BPM`, from the header's initial tempo — the importer owns later tempo changes because it bakes
in ticks.

`adsrFieldsFromVolumeEnvelope(envelope, tickSeconds)` and `noEnvelopeAdsrFields()` are exported so the
importer and the tests derive the same fields the build writes. The no-envelope register is: fastest attack
(rate 1), no decay travel, full sustain, **hold** (rate 127), shortest release — a tracker sample with no
volume envelope attacks instantly, holds, and cuts at key-off.

### 8.2 The split with the importer — the square problem

Baked absolute per-tick levels (the importer's `0xA3` events) **multiply** with the voice envelope. If the
articulation's ADSR already follows the source curve, baking the curve as well would play its square. So the
split, stated in `it_bank.h` and used by docs/140 §5.5:

* the **derived ADSR** is the bank-only fallback: what a raw `AkaoBank` audition sounds, and what stays in
  force for a note whose envelope the importer does NOT bake (e.g. no volume envelope);
* `ItBankResult::transparentAdsrFields` is the **no-envelope register** the importer re-states
  (`0xAD 0xAE 0xAF 0xB1 0xB2 0xB7 0xBB 0xBF`) immediately after each `0xA1` whose note it bakes absolute
  levels for. With the register transparent, the baked events are the only envelope — exact, because IT's
  envelope is evaluated per tick anyway and the model's `0xA3` is a per-tick level;
* the per-sample derived fields are recorded (`ItSampleInfo::adsrFields`), so a later report or the importer
  can compare them with what it baked.

The corpus approximates **5,245 volume envelopes** this way **[M]**; the transparent path is asserted by the
test (`transparentAdsrFields == noEnvelopeAdsrFields()`, and a synthetic envelope yields exactly the expected
fields: attack 44, decay 13, sustain 7, hold rate 127, release 8).

---

## 9. Stats, diagnostics and the report

`ItBankStats` (in the `NdsImportStats` style) counts every class the report needs; the corpus numbers in §11
are its sums:

| field group | fields |
|---|---|
| samples | `moduleSamples`, `samplesWithPcm`, `samplesWithoutPcm`, `samplesConverted`, `samplesWithoutProgram`, `sampleEncodeFailures` |
| instruments | `sampleMode`, `instrumentSlots`, `instrumentsPresent`, `instrumentsMelodic`, `instrumentsDrum`, `sampleModeInstruments` |
| bank | `programs`, `articulations`, `octaveCopies`, `octaveCopiesRefused`, `octaveCopySamples` |
| loops | `loopedSamples`, `pingPongSamples`, `sustainLoopsDropped`, `sustainLoopsAsMainLoop`, `loopRepeatedSamples` |
| rate | `resampledSamples`, `rateClampedSamples` |
| pitch census | `notesScanned`, `notesReroutedToCopy`, `notesAboveReach`, `notesBelowFloor`, `maxModelKeyUsed` |
| bytes/quality | `sourceBytes`, `encodedBytes`, `worstSnrDb`, `meanSnrDb`, `worstLoopCents`, `aramUsed`, `fitsAram` |
| envelopes | `envelopesApproximated`, `envelopeReleasesHeld` |

`diagnostics` are deterministic English facts, one per class of approximation or refusal, and they name the
sample/instrument number: header-only slots, degenerate loops, sustain-loop handling, C5-speed clamps,
resampled rows, ping-pong approximations, octave copies and their refusals, notes above reach, the ARAM
overrun, envelopes that hold, the program space, and the bank summary line. `toText(result)` is a
deterministic digest (counts, diagnostics, per-sample rows, per-instrument rows) used by the test and suitable
for the app's import report; it never includes PCM.

`test`-visible extra rows: `ItSampleInfo` (per module sample: source shape, rates, loop points, repeats,
correction cents, SNR, copies, highest played key, derived ADSR, error) and `ItInstrumentInfo` (per module
instrument: map tables, transposition, kind, drum evidence, ADSR, envelopes).

---

## 10. Limits, stated

* **"All samples imported" has a precise meaning here: every sample with decoded PCM becomes an articulation,
  and every sample header slot becomes a model row.** A slot with no sample data cannot make a sound, so it
  gets no articulation (it would be a silent program consuming the 128-program space), but it is still listed
  with `id == -1` so sample numbers and the list are preserved. Example measured directly:
  `turimed.it` has **94 sample header slots, 21 with PCM, 21 articulations** **[M]**.
* **ARAM is reported, not enforced.** A PS1 bank's sample RAM is 512 KiB; 10 of the 553 corpus modules have
  more sample data than that at native rates. The user's requirement is that every sample is imported, so the
  bank is built anyway, `ItBankStats::fitsAram` is false and a diagnostic says the upload would overrun. The
  NDS builder's alternative (down-shift the storage rate until it fits, folding the rate into the tuning) is
  possible with the same law and is an open item; nothing is silently dropped today.
* **Ping-pong** is approximated (§4.3): mirrored for short bodies (period exact), forward for long ones. The
  SPU has no reverse playback.
* **Sustain loops** are one-phase on the PSX (§4.4).
* **Loop pitch residual**: when not even the repeat search's widened bound can align a body to the 28-sample
  grid, the residual is folded into `fineTuneCents` (the NDS law) and reported; a residual left large by
  `maxLoopRepeats = 0` is a caller's choice and is reported.
* **Octave copies come from the pattern census** (§5.2/§5.4): an editor transposition afterwards is not
  re-derived (docs/60 §6's bound), and upward pitch slides can exceed the chosen copy's reach.
* **A sample shared by instruments with different envelopes** gets the first instrument's approximation
  (§7.6); the importer's bake is the audible authority.
* **A sample longer than `maxSampleFrames` (4 M frames)** is refused with a diagnostic rather than truncated.
* **IT 2.15 compressed samples** are decoded by the parser but do not occur in this corpus (docs/139 §8), so
  the 2.15-compressed → bank path has no real-file coverage; the 2.14-compressed path does, corpus-wide.
* **No reverb is ever written** — no reverb field is set on a bank articulation, region or record; the
  sequence side (docs/140 §12) stays dry too.
* **SNR floor**: the worst base-sample round trip in the corpus is 16.2 dB **[M]** (4-bit ADPCM on noisy or
  transient material); the synthetic test asserts > 15 dB. This is the encoder's measured fidelity, not a
  claim of audio parity with a tracker render.

---

## 11. Verification record (2026-10-24)

**The canonical command** (the shared, locked wrapper; never a bare `ninja`):

```
pwsh -File tools\devbuild.ps1 -Target it_bank -Test "^it_bank$"
→ build exit 0 (zero warnings under /W4 /permissive-), ctest 1/1 Passed
```

**The synthetic suite** (`tests/it_bank.cpp`) builds banks from Modules constructed in memory — sine/saw PCM,
forward loops, ping-pong, 16-bit, stereo, out-of-band C5 speeds, keyboard maps, transposition maps, drum kits,
envelopes, sample mode, and degenerate inputs — and decodes the produced ADPCM back through the real decoder.
It asserts the key law, tuning (register unity at the unity key, half rate at C-5 for a 22,050 Hz row), block
flags (`Loop-Start`, `End+Repeat`, `End+Mute`), loop addresses and body length, the repeat count and its
pitch correction, ping-pong period, stereo mixdown arithmetic, the exact model counts/names/regions/drum
records, `programFor`/`emittedKey` for low/mid/high keys, ADSR fields, the caps and the diagnostics, and every
stats invariant: **220 fixture-free checks**. The corpus section adds **20,233** (9 per module + 2 per
articulation + 2 aggregate tallies). **Total, with the corpus present: 20,453 checks, 0 failures.**

**The corpus**, read in place from `I:\music work` (553 modules, recursive `*.it`), one bank build each:

| measure | value |
|---|---|
| modules walked | **553** |
| parse/build failures | **0** |
| sample header slots | 9,345 |
| slots with decoded PCM | 7,590 (81.2%) |
| base articulations | 7,590 (100% of PCM — 0 encode failures) |
| octave copies | 37 (7,627 articulations total) |
| samples without a program | 0 |
| looped samples | 4,537 (59.8% of PCM) |
| ping-pong loops | 63 |
| notes scanned through the maps | 832,011 |
| notes re-homed to a copy | **1,232** |
| notes above the highest copy | **0** |
| decoded PCM in | 199,745,652 B |
| PSX ADPCM out | 54,211,040 B (27.1% of the PCM) |
| resampled rows | 2,015 (all rate-clamped; 0 forced) |
| worst base-sample SNR | 16.2 dB |
| drum-shaped instruments | 18 |
| volume envelopes approximated | 5,245 |
| modules whose bank exceeds 512 KiB ARAM | 10 (reported, not enforced — §10) |

Without the drive the corpus section prints `SKIP` and the target exits **3** (CTest SKIP); the synthetic
checks always run. Fixtures are never committed.

**A correction to the first committed corpus report:** the summary's two slot tallies were
double-incremented by a `++x += …` report bug (`9,898` / `8,143` printed instead of `9,345` / `7,590`); the
bank's own per-module invariant check (`samplesConverted == samplesWithPcm - encodeFailures -
samplesWithoutProgram`) was already in place and passing, which is how the discrepancy was located. The table
above is the corrected run; the per-module check now runs corpus-wide as part of the 20,453.

---

## 12. Where the code lives

| what | where |
|---|---|
| the frozen interface: options, result, stats, resolver, envelope law | `core/include/akseq/codec/it/it_bank.h` |
| sample prep, loop law, rate fold, copies, model, resolver, report | `core/src/codec/it/it_bank.cpp` |
| the synthetic + corpus gate | `tests/it_bank.cpp` |
| the source container it consumes | `core/include/akseq/codec/it/it_module.h` (docs/139) |
| the bank/articulation/Player types | `core/include/akseq/play/akao_bank.h` |
| the ADSR time tables it reuses | `core/include/akseq/codec/nds/nds_envelope.h` |
| the transcode/law precedent | `core/src/codec/nds/nds_bank.cpp` |
| the Samples/Instruments model | `core/include/akseq/config/instrument_model.h`, `instrument_standard.h` (docs/12) |
| the importer that calls it | `core/src/codec/it/it_import.cpp` (docs/140) |

## 13. Open items

1. **ARAM policy** — 10 corpus modules exceed the 512 KiB PS1 budget at native rates; implement the NDS
   builder's down-shift (rate folded into the tuning, pitch preserved) or accept the report (§10).
2. **Long-body ping-pong** — the mirrored form is exact in pitch but doubles bytes; a byte-budgeted mirror
   (e.g. mirror only the first N periods) is better than either extreme.
3. **Two-phase sustain loops** — a second articulation plus a key-off program change could represent them;
   not worth it at 3 corpus samples this round.
4. **Upward pitch slides through a copy boundary** — the copy is chosen from the note's key; a `Gxx`/`0xA4`
   that climbs past the copy's reach pins. Needs the importer's slide census to decide whether it happens.
5. **Editor re-derivation** — an edited note moved above its sample's ceiling keeps the import's program
   (same bound as docs/60 §6); the editor-side fix would re-run `programFor` over the edited track.
6. **Which sample sets the 16.2 dB floor** — the corpus report prints the worst SNR but not the file/sample;
   naming it in an audit would say whether it is a malformed row or a legitimately hard transient.
7. **IT 2.15 compressed samples** — the parser handles both schemes, but no corpus file uses 2.15, so that
   path has synthetic coverage only (docs/139 §8).

