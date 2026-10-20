# FF7 AKAO driver research — the "Anxious Heart" extra voices

**Status: research only.** Nothing in `core/`, `app/`, `ui/`, `tools/` or `tests/` was changed for this
document. It records what the driver does, what our sequencer and the standard rippers leave out, and
what implementing it would take — to be picked up later, when it is safe to touch playback.

Fixture: `FF7PSF\104 Anxious Heart.minipsf` (tag title `Anxious Heart`; comment lists Sector 8 City /
Train Graveyard / Nibelheim / Kalm Town (Post Meteor)).
Libraries: `FF7PSF\Final Fantasy 7.psflib`.
Oracles used: this project's own `build-ui\tools\psfinfo.exe`, the PSF SPU Player, and the VGMTrans
source tree. Commands and raw output are reproduced below; a claim is tagged `[V]` when a command
produced it, `[C]` for a secondary source, `[?]` for a hypothesis.

---

## 1. The short answer

**The effect is not an effect unit. It is voice layering — the driver keys up a second SPU voice for
each note, on a second articulation drawn from the same instrument family.**

`104 Anxious Heart` sends this on every one of its five string tracks, at tick 0: `[V]`

```
+0x51    op F4  OverlayVoiceOn         tick 0     primary 84  secondary 83
```

`0xF4` is the AKAO *overlay voice* opcode. It takes two articulation (program) numbers: the track's own
voice and a **second, concurrent voice**. Its companions `0xF6`/`0xF7` set and fade the balance between
the two. `[V]` — operand names are VGMTrans's own
(`AkaoSeq.cpp`, `case EVENT_OVERLAY_VOICE_ON`): *"Program Number for Primary Voice"* / *"Program Number
for Secondary Voice"*.

So where our sequencer, VGMTrans's MIDI export and most rippers show **one** voice per string track,
the driver sounds **two**: `primary = articulation 84`, `secondary = articulation 83`.

**And you were right about what the second one is.** Articulation 84 is articulation 83 passed through a
**low-pass filter and stored in the bank as its own sample** — the same waveform, delayed ≈2 samples,
flat to about 2 kHz then rolling off to −14 dB above 6 kHz, with the two correlating at **+0.936** once
the delay is removed (§4). So the second voice is a **filtered copy of the sample**, exactly as you
described from listening. The only refinement is *where* the filtering happens: it was done at authoring
time and baked into the bank, not applied by the chip — because the PS1 SPU has no per-voice filter to
set (§4).

**It is not detune.** Both articulations declare the *same* base pitch (`0x1702`), so the two layers sit
at identical pitch. What separates them is **timbre**, not tuning. `[V]` §5.3.

The song then **crossfades between the two layers continuously** via `0xF6`/`0xF7`, which is what makes
the pad seem to breathe. That automation is completely absent from every ripper (§3).

---

## 2. What the sequencer and the rippers show, and why

| | shows |
| --- | --- |
| our `--voice-trace` (today) | **5 note-ons** in the first 2.2 s — one per string track, art 84 only |
| the driver (per `0xF4`) | **10** — art 84 *and* art 83 for each of the five |
| VGMTrans | applies the primary program and **drops the secondary** |

The reason is not a bug in the decoders: the *bytes* are decoded correctly everywhere. Our own player
applies `0xF4` as a program change for the primary operand and explicitly does not model the second
voice — `core/src/play/player.cpp:702`, and VGMTrans does the same at `AkaoSeq.cpp:1378`:

```cpp
case EVENT_OVERLAY_VOICE_ON: {
  parentSeq->bUsesIndividualArts = true;
  const uint8_t artNum  = readByte(curOffset++);   // Program Number for Primary Voice
  const uint8_t artNum2 = readByte(curOffset++);   // Program Number for Secondary Voice
  ...
  addProgramChangeNoItem(artNum, false);           // <- only the primary is acted on
```

**"Half the channels" is literal and structural**: the second layer is a second voice on the same
channel, and every implementation we know of drops it. `docs/11-open-work.md` §11.20.2 had already
concluded this was a "no-op" *for the primary* — which is true, the primary is already in force — but
the audible half is the secondary, and that is exactly the missing voice.

---

## 3. What the song actually contains

`psfinfo --disasm "FF7PSF\104 Anxious Heart.minipsf"` `[V]`

```
sequence    : +0x1C0000 (vma 0x801D0000)
id / size   : 10 / 0x7A4
reverb type : 4
ppqn        : 48
track bits  : 0x0FFFE0 -> 15 track(s)
events      : 1293   notes: 286
termination : 0 at EVENT_END, 15 at a loop point, 0 unresolved
```

Fifteen tracks. Their tick-0 setup:

| track | program | pan | `F4`? | what it is |
| --- | --- | --- | --- | --- |
| 1 | 84 | 35 | **`F4 84 83`** | strings |
| 2 | 84 | 50 | **`F4 84 83`** | strings |
| 3 | 84 | 64 | **`F4 84 83`** | strings |
| 4 | 84 | 80 | **`F4 84 83`** | strings |
| 5 | 84 | 94 | **`F4 84 83`** | strings |
| 6 | 47 | 20 | | |
| 7 | 47 | 20 | | |
| 8 | 46 | 100 | | |
| 9–15 | 18 | 64 | | |

**The five string tracks are a single string section spread across the stereo field**: pans 35, 50,
64, 80, 94 walk steadily left to right, and their first notes at tick 0 form one sustained chord. `[V]`

```
--voice-trace 0 2.2:
  trk  tick    sec   frame  program  art  spuStart  spuLoop   pitch   key
    1      0   0.000       0      84   84   0x680E0   0x691F0  0x0F59    65
    2      0   0.000       0      84   84   0x680E0   0x691F0  0x0920    56
    3      0   0.000       0      84   84   0x680E0   0x691F0  0x05C0    48
    4      0   0.000       0      84   84   0x680E0   0x691F0  0x03D6    41
    5      0   0.000       0      84   84   0x680E0   0x691F0  0x01EB    29
```

Five pitches — F4, A♭3, C3, F2, F1 — one C minor-ish voicing stacked across five octaves, panned
across the field. That is the string pad's *breadth*. The `F4` layer is its *depth*.

### The balance automation

Alongside `F4`, track 1 carries `F6` and repeated `F7` fades: `[V]`

```
+0x54  op F6  OverlayVolumeBalance      tick 0     value 32
+0x56  op F7  OverlayVolumeBalanceFade  tick 0     length 180  target 96
+0x65  op F7  ...                       tick 180   length 12   target 64
+0x6F  op F7  ...                       tick 192   length 24   target 96
+0x76  op F7  ...                       tick 216   length 168  target 32
```

VGMTrans gives the arithmetic: `primary_percent = (127 - balance) * 100 / 256`,
`secondary_percent = balance * 100 / 256`. `[V]` Note what that means for these values — balance 32
gives the **primary** ~37% and the **secondary** ~12%; balance 96 gives the primary ~12% and the
**secondary** ~37%. Since the primary here is the *low-passed* art 84 and the secondary is the *bright*
art 83, the automation is **riding the bright layer up and down against the filtered one** while the
part itself plays on. That is what makes the pad seem to breathe, and it is entirely absent from every
ripper. `[V]`

Applying that at tick 0: `F6 32` sets a starting balance of 32, then `F7 length 180 target 96` fades to
96 over 180 ticks, `F7 length 12 target 64` back to 64, `F7 length 24 target 96` up again, and
`F7 length 168 target 32` returns to where it started — a **384-tick cycle**, which at the opening tempo
(15330, ≈71.3 BPM, 17.53 ms/tick) is roughly 6–7 s; the tempo itself changes at ticks 192 and 384, so the
exact seconds vary. `[V]` The pattern repeats for the whole song, and tracks 2–5 carry their own copies
of it, so all five string layers breathe together.

---

## 4. The two articulations: measured, not assumed

`psfinfo --bank "FF7PSF\104 Anxious Heart.minipsf"` reports **99 articulations**. `[V]`

| art | SPU start | SPU loop | unity | fine | ADSR `ar dr sl sr rr am sm rm` |
| --- | --- | --- | --- | --- | --- |
| 83 | `0x065010` | `0x066120` | 66 | +28 | `0 15 15 127 5 1 3 3` |
| 84 | `0x0680E0` | `0x0691F0` | 66 | +28 | `0 15 15 127 5 1 3 3` |

Identical unity key, identical fine tune, identical envelope, and identical **loop offset**
(`loop - start = 0x1110` = 273 BRR blocks for both) — **but different absolute addresses**. Each
articulation's record occupies exactly **781 blocks = 12,496 bytes = 21,868 samples at 44.1 kHz
(0.496 s)**: the distance between consecutive articulation start addresses is `0x30D0` for both 83→84
and 84→85, and 21,868 is exactly what `psfinfo --audition-raw` writes to `083.wav`/`084.wav`. `[V]`
(`scratch/ah_research/brr_span_check.py`) Two independent methods agreeing on that length is what makes
it the authoritative figure. An independent check by `bank-verifier` decompressed the library itself and
decoded both regions with a **from-scratch ADPCM decoder, reproducing both WAVs bit-exactly
(21868/21868 samples, max difference 0)** — so the span and the decode are both corroborated. `[V]`

**They are separately stored.** 272 of the 781 block headers differ and only **1087 of 12496 bytes
(8.70%)** are identical between the two spans. `[V]` Art 84 is not a pointer into art 83's data.

### But it is the same waveform — and this is the part that matters

Comparing the two rendered samples directly, with a lag sweep
(`art8384_final.py`, on psfinfo's own WAVs): `[V]`

```
  lag  -4 (-0.0907 ms): +0.821852
  lag  -3 (-0.0680 ms): +0.908870
  lag  -2 (-0.0454 ms): +0.935950   <- BEST
  lag  -1 (-0.0227 ms): +0.890757
  lag  +0 (+0.0000 ms): +0.777914
  lag  +2 (+0.0454 ms): +0.456225

  aligned at lag -2:  gain B/A 0.7627   residual after gain  -9.07 dB
                      correlation +0.935950   => 87.6% of B's variance explained by A

  controls:  art 83 vs art 44 (unrelated) : +0.035
             art 83 vs phase-randomised A : +0.048
```

**Art 84 is art 83, delayed by about 2 samples (≈45 µs), gained down to 0.763, and low-passed.** 88% of
its variance is explained by art 83 once the delay and gain are removed. The two controls rule out a
coincidence. `[V]`

So the user's description was right in substance: the second voice **is** a copy of the same sample with
a low-pass filter on it. What is not true is that the *chip* does the filtering — the filtered copy was
**made offline and shipped in the bank as its own sample**, which is why it has its own start address,
its own BRR encoding and 91.3% different bytes.

### The filter, measured

Relative frequency response of art 84 against art 83, aligned and at unity gain (`art8384_final.py`): `[V]`

```
   band (Hz)          B/A dB      relative to the 500-1000 Hz body
      20-200          -1.97
     200-500          -1.72
     500-1000         -0.12         0.00   <- reference
    1000-2000         -0.61        -0.49
    2000-3000         -3.24        -3.12
    3000-4000         -6.37        -6.25
    4000-5000         -8.86        -8.74
    5000-6000        -11.58       -11.46
    6000-8000        -14.16       -14.04
    8000-11000       -14.92       -14.81
   11000-16000       -13.23       -13.11
   16000-22051       -10.34       -10.22
```

**Flat to about 2 kHz, then a steady roll-off: −3.1 dB by 2–3 kHz, −6.3 dB by 3–4 kHz, −8.7 dB by
4–5 kHz, and −14 to −15 dB above 6 kHz.** That is a gentle first-order-ish low-pass with a corner near
2–3 kHz and a shelf around −15 dB — exactly the "copy with a low-pass filter" the ear reports. `[V]`

> **What this means for implementation.** Because the filtered layer is a *stored sample*, honouring
> `0xF4` is not a DSP task: it is playing a second articulation on a second voice. We do not need a
> filter, and we should not add one — doing so would double-apply the low-pass.

> **Correction, recorded rather than quietly fixed — two errors in this round's own probing.**
>
> 1. An earlier probe measured each articulation's span as 273 blocks by stopping at the first block
>    whose header low bits were `0b11`. Across art 83's real 781-block span that pattern is
>    `{0: 12, 1: 4, 2: 580, 3: 185}`, so it fires by block 2 and truncated the sample to 84 samples. The
>    12,496-byte span comes from address spacing between consecutive articulations, corroborated by
>    `--audition-raw`'s own output length.
> 2. The follow-up probe then reported a zero-lag correlation of **−0.026** and "two different
>    recordings". **That was wrong**, and the cause is identified: the in-house decoder emitted the
>    **low nibble before the high nibble** of each BRR byte, whereas the SPU (and psfinfo) emit the
>    **high nibble first**. The buggy decode matched psfinfo's own WAVs on only 0.2% of samples. The
>    conclusion above rests on the **psfinfo WAVs**, which `bank-verifier` independently reproduced with
>    its own decoder, not on that buggy path.
>
> `effect-namer` reached the correct mechanism conclusion but from band-share figures computed on the
> buggy decode, so its absolute dB figures and its "art 83 is quiet / art 84 is loud" framing are
> superseded by the table above; its `N`-flag and terminology findings are unaffected.
>
> The lesson is the one this project has recorded before: **an in-house decoder is a suspect, and a
> measurement that cannot be cross-checked against a second implementation should not carry a
> conclusion.** Here the second implementation was already sitting in the same toolchain.


### Why there is no filter to reproduce

**The PS1 SPU has no per-voice low-pass filter and no per-voice filter register at all.** Verified
against psx-spx's SPU register map: per voice there are eight 16-bit registers (`VOLL`/`VOLR`, `PITCH`,
`SSA` start address, `ADSR1`, `ADSR2`, `ENVX`, `LSAX` loop address) plus six 1-bit flags (key-on,
key-off/release, noise enable, reverb enable, pitch-modulation enable, `ENDX`) — and that is the whole
per-voice surface. `[V]` <https://psx-spx.consoledev.net/soundprocessingunitspu/> A voice can play a
sample, play noise, or pitch-modulate the voice above it; there is no delay line, no LFO and no cutoff.
psx-spx's phrase "programmable ADSR envelope *filter*" means an **amplitude** envelope. `[V]`

The only filter-like structures in the chip are the fixed 4-tap Gaussian interpolation (applied
identically to every voice, with no coefficient register), the BRR per-block 2-bit prediction filter
(which lives in the **sample data** and is baked in at authoring time), and the global 8-tap reverb FIR
(one unit, per-voice *send* only). `[V]` None of them can make one layer 13.9 dB darker than the other.

So the tonal difference must come from the sample data or the envelope — and here it is unambiguously
the **sample data**, because the two articulations carry byte-identical ADSR fields. `[V]`


---

## 5. The four questions answered

### 5.1 Is it a second voice per note? Yes.

`F4 <primary> <secondary>` on all five string tracks, plus `F6`/`F7` balance automation controlling the
mix between them. Ten voices where we play five: the band plays **articulation 84** as its primary and
**articulation 83** as the secondary — and since art 84 is the low-passed copy, the *primary* is the
dull layer and the *secondary* is the bright one. `[V]`

### 5.2 Is it a copy of the sample with a low-pass filter?

**Yes — that is exactly what it is.** Art 84 is art 83, delayed ≈2 samples (≈45 µs), gained to 0.763, and
low-passed: at the aligned lag the gain-free correlation is **+0.936** (87.6% of variance explained) and
the residual after removing the gain is **−9.07 dB**, with a relative response that is flat to ~2 kHz then
rolls off to **−14 to −15 dB above 6 kHz**. §4. `[V]`

**The one correction to the intuition:** the *chip* does not do the filtering. There is no per-voice
filter on the SPU to set (§4, "Why there is no filter"). The low-passed copy was produced offline and
**stored in the bank as its own sample** — that is why it has its own start address and 91.3% different
BRR bytes. So the effect is a filtered copy, and the filter lives in the data, not in a register.

**And there is a ≈45 µs delay between the layers, which is not detune.** They run at the same pitch; art
84's waveform simply begins about 2 samples later. That is an inter-voice phase offset, and it is the
one thing here that *is* chorus-like in the physical sense (two copies of a signal offset in time) even
though the offset is fixed rather than modulated. See §5.3.


### 5.3 Is it detuned? No — and it was worth measuring.

"Detune" would require the two layers to sit at different pitches. They cannot, from this data:

- both articulations declare the same base pitch `0x1702` (`psfinfo --bank` reports unity 66 / fine
  +28 for both); `[V]`
- a voice's SPU pitch is derived from the articulation's base pitch and the note key, and both layers
  are given the *same* note key on the *same* track; `[V]`
- no `0xD8`/`0xD9` Tuning or `0xA4` PitchSlide or `0xC6` PitchMod event appears on tracks 1–5. `[V]`
- the two samples' own loop bodies autocorrelate to the **same** fundamental period, **lag 61 =
  723.0 Hz for both**, so the recorded pitch matches too. `[V]` (`w4_loopbody_probe.py`)

So the layer adds **timbre, level and a fixed phase offset**, not beating. Any "width" comes from the
section layout and the pan spread, not from a modulated chorus.

**Terminology, made precise, because the two layers are offset in time.** A *fixed* offset between two
copies of one signal is **comb filtering** (a fixed set of notches), not flanging — flanging is the same
thing with the delay *swept*. Since the SPU has no per-voice delay, the offset here is a property of the
stored samples, and it is only ≈45 µs = 2 samples. At 44.1 kHz a 2-sample offset puts the notch spacing
at ≈22 kHz, so the notches sit at or above the audible band: this is **not** audibly a comb filter. The
audible difference between the layers is the low-pass, not the phase offset. `[V]` for the offset and the
arithmetic; `[C]` for the terminology.

> **One link is still inferred, not read.** That the driver gives both voices the *same* `PITCH`
> register value follows from the identical articulation metadata, but it has not been observed on
> hardware. §9, step 9 is the reading that settles it.


### 5.4 Then what is the effect called?

| | |
| --- | --- |
| **Name to use** | **layered voice doubling with a low-passed copy** — short form **filtered-layer doubling** |
| **Driver's own vocabulary** | overlay voice / alternate key-on (`0xF4`); the mix control is an *overlay volume balance* (`0xF6`/`0xF7`) |
| **Mechanism** | the `0xF4` secondary voice plays **art 83** alongside the primary **art 84**; both are the same string sample at the same pitch and with byte-identical ADSR, but art 84 is a **low-passed copy made offline and stored as its own sample** |
| **Your description** | "the extra channels use a copy of the sample which has a low pass filter set to it" — **verified correct**, with one refinement: the filter is in the sample data, not a chip register |
| **Explicitly not** | a chip filter, a DSP effect, chorus, flanging, phasing, or detune |

On the naming question the research ended up disagreeing with the initial, more cautious suggestion of
"spectral layering". That phrase was chosen to avoid asserting a *copy*, on the belief that the two
articulations were different recordings. They are not — art 84 correlates with art 83 at **+0.936** once
its ~2-sample delay is removed. **"A copy with a low-pass filter" is the literal mechanism**, and the
documentation should say so; the only correction needed is *where* the filtering happens: at authoring
time, into the bank, not on the chip during playback. `[V]`

So the honest one-line answer to the question that started this: **it is a filtered copy of the sample
playing on a second voice, crossfaded against the original — a layer, not an effect unit.** `[V]`



---

---

## 6. How the effect actually works — and where it belongs in the editor

This section answers the design question directly: **is this an effect-rack item, or an instrument
property, and does an instrument need a second sample linked to it?** The short answer is *neither
exactly, and yes*: the pairing belongs on the **instrument**, but the thing that switches it on and
mixes it is **per-track sequence data**, and the balance is a **lane over time**.

### 6.1 The mechanism, end to end

There are three separate pieces, and conflating them is what makes the question feel ambiguous. `[V]`

| # | piece | where it lives | what it is |
| --- | --- | --- | --- |
| 1 | **Two sample records** | the bank | art 84 (the low-passed copy) and art 83 (the original) — two independent 12,496-byte articulations |
| 2 | **The pairing** | **the song's event stream** | `0xF4 <primary> <secondary>` names *both* articulation numbers, per track |
| 3 | **The mix** | **the song's event stream** | `0xF6` sets a balance, `0xF7` fades it — as many times as the track wants |

The sequence of events on each string track is: `0xF5` (off) → `0xF4 84 83` (on: primary 84, secondary
83) → `0xF6 32` (start balance) → repeated `0xF7` (fades). `[V]`

So: **the driver holds no instrument-level pair.** It does not know that art 83 and art 84 "go
together". The only place the pairing exists is the two operand bytes of `F4`, written out once per
track that wants it. The bank records for 83 and 84 share *nothing* that expresses a relationship —
different start addresses, different loop addresses, and `bank-verifier` found **all 99 start addresses
and all 99 loop addresses in the bank distinct**, i.e. no linking structure anywhere. `[V]`

### 6.2 It is per-track, and the automation proves it

The strongest evidence that this is per-track state rather than a global or instrument-level setting is
that **each of the five tracks carries its own independent overdub-balance schedule**: `[V]`

| track | `F6` start | its own `F7` fade schedule |
| --- | --- | --- |
| 1 | 32 | tick 0 len 180→96, 180 len 12→64, 192 len 24→96, 216 len 168→32, … |
| 2 | 32 | tick 0 len 180→96, 180 len 12→64, 192 len 24→96, 216 len 168→32, **516, 528, 564, 576** |
| 3 | 32 | tick 0 len 180→96, …, **384 len 180→96, 564, 576, 600** |
| 4 | 32 | tick 0 len **192**→96, **192 len 192→32, 384 len 192→96, 576 len 192→32** — a different rhythm entirely |
| 5 | 32 | tick 0 len 180→96, …, **384 len 180→96, 564, 576, 600** |

Track 4 is the proof: it does not use the 180/12/24/168 shape the others do; it runs 192-tick fades on
its own timetable. A global or instrument-level setting cannot produce five different schedules.
**Whatever the driver maintains, it maintains it per track.** `[V]`

The `0xF5 OverlayVoiceOff` immediately before each `0xF4`, and the `0xF5`/`0xF9` off-opcodes existing at
all, point the same way: there is a per-track on/off state to clear. Where exactly the driver keeps that
state, and whether the second voice is allocated per note or permanently, is **not** established — see
O-4.

### 6.3 So: effect rack, or instrument?

**The rack is the wrong home, and the reason is structural rather than aesthetic.**

The rack is defined as a **status view over a single track's existing events**
(`core/include/akseq/edit/effect_lanes.h:199-231`): one row per effect, `inUse` and `on` read *from the
events* so the rack and the audio cannot disagree. It adds an effect by writing the effect's own
control event. That model breaks on `0xF4` for two reasons: `[V]`

1. **`0xF4` takes two operands that are *not* a state value.** To insert "turn the overlay voice on" the
   rack would have to choose *which* secondary articulation to use. That is not a toggle; it is a
   reference to another instrument.
2. **The rack has already anticipated this class of problem and defined the honest answer.** Its own
   contract says an effect the format cannot switch on or off with a single- or two-operand control
   event "yields an **empty** list rather than a guess"
   (`effect_lanes.h:222-224`). `0xF4`'s second operand is an instrument reference, so under the rack's
   own rule it should contribute **no insertable event**.

However — and this is the part worth getting right — **the balance is genuinely lane-shaped.** `0xF6`/
`0xF7` behave exactly like the volume and pan fades the rack already tracks: a value over time, per
track, expressed as breakpoints. `effect_lanes.h` even records that `0xF4`'s primary program already
participates in its `programInForce` helper (`effect_lanes.h:232-234`). So the overlay voice is *visible*
in this machinery but is not *addable* through it.

**Where the decision currently stands (recorded for the later round):**

| concern | reason | decided placement |
| --- | --- | --- |
| **Which second sample** | it is a reference to another articulation | the **instrument** — our model already carries a sample list (§6.4) |
| **On/off for this track** | it is per-track; the five different `F7` schedules prove it | the **rack**, per track — a Music-tab switch |
| **Balance over time** | `0xF6`/`0xF7` are value-over-time, per track | **not a lane** — derived from the `F7` events and read from the rack |

Two notes on this placement, because they are not obvious and a later round will otherwise re-litigate
them:

1. **The rack is the right home even though `0xF4` cannot be inserted as a bare toggle.** The reason is
   that the rack already carries a precedent for an effect whose on-event needs information the rack
   alone does not have: `EffectKind::SampleOffset` (`effect_lanes.h:242-246`) has to be told
   `programInForce`, and its contract says a caller that has not looked the program up gets an **empty**
   list rather than a wrong one. `0xF4`'s secondary articulation is the same shape of problem with a
   different lookup, so it is an extension of an existing pattern, not a new concept. The rack's rule
   about yielding empty rather than guessing is what makes this safe.
2. **But the pairing must be settable somewhere the user can reach it**, and that is the instrument pane
   — because the rack cannot invent an articulation number, and the instrument is what owns sample
   assignment. So the rack row should be **disabled with an explanation** until the track's instrument has
   a second sample, rather than silently writing `F4 <program> 0`.

**Derived, not stored.** The balance should **not** become a fourth thing to maintain: the `F7` events
are already in the sequence, so the rack reads them the same way its `on` flag is read from the events
today (`effect_lanes.h:205-207` — the rack and the audio cannot disagree because both read the bytes).
Storing a balance in a side table would create a second source of truth for a value the file already
carries, which is the failure mode the rack's own design note was written to avoid.


### 6.4 The good news: our model already supports the instrument half

The user's instinct — *"we would have to link a second sample to that instrument"* — is **already
possible in the model, with no new concept.** `[V]`

`core/include/akseq/config/instrument_model.h:64` defines:

```cpp
std::vector<int> samples;   // SAMPLE IDS assigned to this instrument, in order
```

That list exists precisely because FF8/FF9 need many-to-one instrument→sample assignment
(`instrument_model.h:12-15`), and it is **already persisted** to the manifest as
`instrument.<program>.samples` (`core/src/config/instrument_model.cpp:241-248`). Instruments are created
with a single default sample (`instrument_model.cpp:147-149`) and the default is elided from the file —
so "unmodified" and "one sample" are one state.

**Which means the feature the user described is an *already-modelled* one being used for a new purpose.**
An instrument whose `samples` list holds two entries is exactly "this instrument is played as two
layers". Nothing new is needed to *store* it.

What is missing is the **semantics**, and they are not the semantics that list currently has. A
multi-entry `samples` list today means "this instrument assigns these samples" (many-to-one, for later
Akao versions). Here it would need to mean "voice 1 plays sample A, voice 2 plays sample B, and they are
mixed by a balance". Those are different statements, and quietly reusing one for the other would be the
kind of conflation `instrument_model.h` was written to undo. **The later round should decide explicitly
whether to add a distinct `matchingSample` / layer field, or to give the `samples` list the layer
meaning — and record which.**

### 6.5 What a user would actually do in the tool, and the honest caveat

Modelling the direct route ("instrument carries its paired sample, track switches the layer on") has a
property worth stating plainly, because it will bite:

> **If the pairing is edited on the instrument, it does not change the file.**

An Anxious Heart that already carries `F4 84 83` has the pairing **in its bytes**. Changing "program 84's
second sample" in our instrument pane would change what our player does and change nothing in the
exported PSF, because the PSF is driven by the event's two operands. So the pairing edit is only
*sound* for content where we also write the `F4` event — i.e. for a **new** song we author, or when the
user explicitly asks us to write the overlay events. For an existing FF7 song, the accurate reading is:
*the song already decided this; the instrument pane shows it, and the track is where it is changed.*

That asymmetry is the real answer to "where does it belong", and it is why the placement in §6.3 is
split rather than picking one home:

- **instrument** = which sample the second voice reads (authoring intent — the user's instinct, and it is
  supported today);
- **rack** = whether this track's overlay voice is on, as a per-track switch on the Music tab;
- **derived from the events** = the balance over time, read from the `F7` events rather than stored.

**On the last two points.** A `Music`-tab switch is preferred over an arrangement-row badge because
arrangement rows are already carrying modulation badges and a second lane of chrome there competes with
the notation. The rack is the transport's existing "what is this track running" surface, which is what a
per-track on/off state is. And because the balance is *read* rather than *stored*, a user who switches the
overlay voice off does not need the existing `F7` data rewritten — the `on` flag and the audio continue to
agree, which is the property the rack's design note asks for.

**And none of it will be audible until the player can run two voices per track** — §6.6, item 2. The
model and the UI can be made correct before the audio is, but a user who "employs the effect" today would
hear one voice, because `core/src/play/player.cpp:702` applies only the primary program. That gap should
be closed first or the feature will look broken.

### 6.6 The implementation list

Everything the audio path would need, so §6's design answer has a concrete counterpart. **No code was
changed.**

1. **`CueKind` for the secondary voice.** The player needs a `0xF4` cue that sets *two* articulations
   for the track, not one. Today `case 0xF4` pushes a single `CueKind::Program`
   (`core/src/play/player.cpp:702`).
2. **Voice allocation: the player must be able to run two voices per track.** This is the real work.
   The header note in `player.cpp` already flags that the player does not model concurrent voices.
3. **A balance value and its fade**, from `0xF6`/`0xF7`, applied as a per-layer volume scale:
   `primary = (127 - balance) / 256`, `secondary = balance / 256`. The existing fade machinery (run of
   instant values at ~15 ms spacing) is enough — the same shape as `0xA9`/`0xAB`. `[V]` VGMTrans's
   arithmetic, `AkaoSeq.cpp:1387`.
4. **`0xF8` AlternateVoiceOn is a separate, unknown mechanism** and is used by **18 songs**, not one.
   It must not be folded into this work by assumption; see §7.2.
5. **The voice budget is the real gate, and `0xF8` is where it bites.** Honouring `0xF4` takes Anxious
   Heart from 11 to 15 sounding voices — safe under every counting model. `418 Staff Roll` reaches
   **26** under the key-on model if its five `0xF8` tracks each open a second voice, which is *above* the
   SPU's 24. So the allocation work must include a **stealing policy**, not just a bigger voice array.
   The three models and their disagreement are in §7.1.
6. **Regression risk.** `0xF4`–`0xF7` occurs in exactly one song, so a change to those opcodes alone is
   low blast radius. The voice-allocation rework is the shared dependency and is what `0xF8` would need
   too. Sequence the `0xF4` work first, and gate the allocation change separately.

---

## 7. Is Anxious Heart special? The collection-wide audit

Measured over all 90 songs by event census (`w3_scope/measure2_report.txt`, `histogram_FF7PSF.txt`). `[V]`

| opcode | total events | songs using it |
| --- | --- | --- |
| `0xF4` OverlayVoiceOn | **5** | **1** — `104 Anxious Heart` |
| `0xF5` OverlayVoiceOff | **5** | **1** — `104 Anxious Heart` |
| `0xF6` OverlayVolumeBalance | **23** | **1** — `104 Anxious Heart` |
| `0xF7` OverlayVolumeBalanceFade | **85** | **1** — `104 Anxious Heart` |
| `0xF8` AlternateVoiceOn | **48** | **18** |
| `0xF9` AlternateVoiceOff | **1** | 1 |

**The `0xF4`–`0xF7` overlay family really is one song.** All 118 events are in Anxious Heart, and all
five `0xF4` events are byte-identical — `raw 54 53`, i.e. primary 84 / secondary 83 — one per string
track, each preceded by an `0xF5 OverlayVoiceOff`. `[V]` Nothing else in the collection uses the
mechanism at all, which is why it has stayed invisible for so long: there is exactly one song to notice
it in.

**`0xF8` is a different and much wider mechanism.** 48 events across 18 songs, operand histogram
`{8: 2, 12: 39, 14: 7}`, always at tick 0 except `418 Staff Roll` (tick 16032/16800). 21 of the 48 sit
immediately after a program change. It is *not* the same feature as `0xF4` and must not be assumed to be
(§8, O-8). `[V]`

### 7.1 Voice budget — and why the count depends on the counting model

**The SPU has 24 voices, so "how many would this need" decides whether the feature is even implementable.**
Three different models were used this round and they disagree, so all three are recorded rather than the
most convenient one. `[V]`

| song | tracks | (A) sounding notes, merged spans | (B) key-on list, `--voice-trace` | (B) with `0xF8` tracks doubled | (C) *everything* doubled |
| --- | --- | --- | --- | --- | --- |
| `417 World Crisis` | 24 | **18** | 24 | 24 | 46 |
| `418 Staff Roll` | 20 | 17 | 17 | **26** | 34 |
| `302 Life Stream` | 12 | 11 | — | 16 | 22 |
| `104 Anxious Heart` | 15 | 11 | 11 | 11 | 22 |
| `104 Anxious Heart` **with `0xF4` honoured** | 15 | — | **15** | — | — |

- **(A)** is a sweep-line over each note's `${d}` + last `dur` per track, computed here from the golden
  event dumps (`check_claims.py`). Under (A) **no song exceeds 24**, and the highest peak in the whole
  collection is **18**.
- **(B)** counts key-ons in a tick window from the player's own trace. Under (B) `417 World Crisis` reaches
  **24 exactly**, and `418 Staff Roll` would reach **26** if its five `0xF8` tracks each opened a second
  voice — i.e. **the 24-voice limit is reached and would be marginally exceeded**, not comfortably clear.
- **(C)** is the invalid model: doubling *every* voice needs 46 and is clearly impossible.

**What to take from this.** Honouring `0xF4` moves Anxious Heart from 11 to 15 sounding voices — safe
under every model. `0xF8` is where the budget actually bites. The three models differ because the
semantics of `${d}` versus `dur`, release tails, and whether `0xF4`/`0xF8` open a *concurrent* or a
*replacement* voice are all unsettled (§7.2). **The disagreement is the finding**: the driver must be
allocating and stealing voices, and our player has no such machinery. `[V]` for the numbers, `[?]` for
which model the hardware actually follows.

### 7.2 What the audit does not settle

- Whether the driver's per-track voice is *one* voice or several when many notes overlap — which is why
  §7.1's models disagree.
- Whether `0xF4`'s secondary, and `0xF8`'s alternate, are **concurrent** voices or **replacement** voices
  (the second key stealing the first). Only the concurrent reading increases the count at all.
- Whether `0xF8` opens a second voice at all. The reference implementation records it as `Type::Misc` and
  does nothing (`AkaoSeq.cpp:1413`), and no independent source describes it. Its operand is documented
  there as a **release rate** (0–127); the observed values 8/12/14 sit inside FF7's release-rate range
  (5..18), consistent with that but not proof. `[V]` for the reference, `[?]` for behaviour.

### 7.3 A confirmed factual error in our own source, for the later round

`core/include/akseq/mml/mml.h:164-167` states:

> *"A standalone `0xF8` has no word in BRR890 either and stays raw, which the fixture census confirms
> (`0xF8` is only ever met behind a program change: 48 events, all merged)."*

**The parenthetical is false.** Of the 48 `0xF8` events, only **21** are immediately preceded by an
`0xA1`/`0xF2` program change; the other **27** follow an `0xA8` Expression (12), `0xAD` AdsrAttackRate
(11), `0xB1` AdsrSustainRate (3) or `0xB5` VibratoDepth (1). `[V]` (`check_claims.py`, run over all 90
golden dumps — the totals agree with `psfinfo --histogram`.)

The *parser* is not wrong: `mml.cpp:1163-1184` merges `@NN,depth` only when the author writes the depth,
and a standalone `0xF8` does stay raw. What is wrong is the claim about the data, and it is the kind of
wrong that matters — it was used to justify not giving `0xF8` an MML word. **No code was changed**; this
is recorded for the implementation round. It also strengthens O-8: 27 `0xF8` events sit beside an
envelope parameter rather than a program, which is a hint that the operand is an envelope quantity —
consistent with VGMTrans's "release rate", still not proof.


---

## 8. What is still open

Recorded rather than assumed away.

| # | open question | how to close it |
| --- | --- | --- |
| O-1 | Does the real driver key **both** layers from one note-on, and do the two voices carry the **same** `PITCH` register? | PSF SPU Player voice inspection — §9 |
| O-2 | ~~What is the exact name to use?~~ **Closed** — *layered voice doubling with a low-passed copy* (§5.4) | — |
| O-3 | Is `F4`'s **secondary** voice scaled by the same `0xA3`/`0xA8` volume/expression as the primary, or only by the `F6`/`F7` balance? | driver disassembly; not measured |
| O-4 | Does `F4` allocate a *permanent* second voice per track, or per note with stealing? | driver disassembly; the §7.1 bounds make stealing likely but do not prove it. **Decides the implementation shape** — a permanent second voice is a voice-allocation change; a per-note one is not. Worth settling before any code. |
| O-5 | Do other articulations in the bank form similar bright/dark same-part pairs, and does any other song select such a pair? | bank-wide grouping by unity key + spectral centroid (partly done: `bank-verifier`) |
| O-6 | Does the driver ever key SPU voices 24–31 (noise / FM)? The init writes include key-on masks `0xD8E:0xFFFF` and `0xD8E:0x00FF` (`[V]` docs/10 §10.6.2) | oracle rows above `Vo 23`; not observed |
| O-7 | What does the BRR block header low-bit field actually mean in this bank? Over art 83's 781 blocks it is `{0:12, 1:4, 2:580, 3:185}`, which does not look like a clean four-state flag | driver disassembly, or the SPU's own loop handling |
| O-8 | What does `0xF8` do? 48 events, 18 songs, operand 8/12/14 | driver disassembly; **the largest remaining unknown in this family** |

---

## 9. Confirming it in the PSF SPU Player

The player is GUI-only and cannot be driven programmatically, so this is a human-in-the-loop check to
corroborate §3 and §5.3. Full step-by-step protocol: `scratch/ah_research/SPU-PLAYER-PROTOCOL.md`.

**Decision rule up front — what would confirm the two-voice claim:** at the song's opening chord, a
voice table in which the top line's `active` count is **10, not 5**, and **two voices key together with
the same `Pitch` value**, pairing the five expected pitch registers `0x0F59 / 0x0920 / 0x05C0 / 0x03D6 /
0x01EB`. What would refute it: only five active voices; or two voices at *different* `Pitch` values
(that would be detune); or the "second" voice in `REL`/off with a falling envelope, or with the `N`
(noise) flag set.

Note the player does **not** display sample start or loop addresses, so it cannot by itself prove which
articulation the second voice reads — it can only confirm that a second simultaneous, same-pitch voice
exists. That limitation is stated in the protocol §5.4.


---

## 10. Reproduction

All commands are run from `C:\AI_Work\Akao_Sequencer`. Raw outputs are under
`scratch\ah_research\`.

```powershell
$psfinfo = "build-ui\tools\psfinfo.exe"
$song    = "FF7PSF\104 Anxious Heart.minipsf"
$py      = "C:\Users\I'm Mat Man\.dsh\dsh-runtimes\dsh-primary-runtime\dependencies\python\python.exe"

& $psfinfo $song                      # container, EXE fields, tags, _lib chain
& $psfinfo --disasm   $song           # event stream  -> scratch\ah_disasm.txt
& $psfinfo --bank     $song           # all 99 articulations
& $psfinfo --voice-trace $song 0 2.2  # what the PLAYER keys on
& $psfinfo --audition-raw $song scratch\ah_research\arts   # each articulation as a WAV
& $psfinfo --histogram FF7PSF         # collection-wide opcode census (§7)
& $py scratch\ah_research\f8_probe.py         # 0xF8 vs note tightness (Part II)
& $py scratch\ah_research\brr_span_check.py   # articulation span, from address spacing
& $py scratch\ah_research\art8384_final.py    # THE art 83 vs 84 verdict (§4)
```

**Sources.**
- VGMTrans `master`, `src/main/formats/Akao/AkaoSeq.cpp` (`LoadEventMap`, `case EVENT_OVERLAY_VOICE_ON`
  at line 1367, `EVENT_OVERLAY_VOLUME_BALANCE` at 1387, `EVENT_ALTERNATE_VOICE_ON` at 1413) and
  `AkaoInstr.cpp` (`AkaoSampColl::parseSampleInfo`, `AkaoRgn::loadRgn`). zlib licence; local copy at
  `scratch/vgmtrans-src/`. `[V]`
- This project's own dossiers: `docs/10-akao-driver.md` (opcode table, reverb, driver init),
  `docs/11-open-work.md` §11.18.1 and §11.20.2 (the overlay family), `docs/20-diagnostic-tools.md`
  (oracle usage and limits). `[V]`
- Nocash `psx-spx`, SPU pages and register map —
  <https://psx-spx.consoledev.net/soundprocessingunitspu/>. `[V]` for the per-voice register list;
  `[C]` for the wider hardware framing.
- Terminology: Wikipedia *Chorus effect* / *String synthesizer*; jsgroth *PlayStation: The SPU, Part 3
  — Reverb*. `[C]`

---

## 11. Teammate findings, and where this round corrected itself

Three independent workstreams contributed, each writing only under `scratch/ah_research/`. Their raw
output and reasoning are in `INTERIM-FINDINGS.md` and `SPU-PLAYER-PROTOCOL.md`. None of them is taken on
trust: every claim quoted here was re-run before being adopted.

1. **`effect-namer` — terminology and the SPU's capability.** Read the SPU register map and established
   that the chip has **no per-voice filter, delay or LFO**, so the "filter" cannot be a playback-time
   effect. That conclusion is adopted verbatim (§4). It also **corrected a claim in the Lead's briefing**:
   art 83 and 84 do *not* share a loop **address**, they share a loop **offset** — which is what
   established that they are two separately stored samples rather than one sample read twice.
   *Superseded:* its spectral figures and its "art 83 quiet/bright vs art 84 loud/dark" framing came from
   the Lead's buggy nibble-order decode, and are replaced by §4's table. Its `N`-flag check and its
   chorus/detune elimination stand.
2. **`scope-auditor` — the collection-wide census.** Produced §7's counts, the full `0xF4`/`0xF8`
   operand listing, and the voice-budget table. It found that `0xF8` is an 18-song mechanism, which
   materially changed §6's sequencing advice. Its independence mattered: the "one song only" claim was
   previously an inference from a single scan.
3. **`bank-verifier` — independent bank verification.** Decompressed the library itself, wrote its own
   ADPCM decoder, and **reproduced both `--audition-raw` WAVs bit-exactly** — which is what first made
   the Lead's decoded-PCM disagreement look like a decoder bug rather than a data fact. It also reported
   a +0.936 correlation at a 2-sample lag and, on the Lead's request, flagged the conflict instead of
   smoothing it over. **That flag is what produced the correct answer.** Its correlation is reproduced
   here at lag −2 (`art8384_final.py`); the two agree once the sign convention for "which signal is
   shifted" is matched.

### What went wrong, and why it is recorded

This round produced **three successive wrong answers about the mechanism** before the right one:

| # | claim | how it was caught |
| --- | --- | --- |
| 1 | art 83/84 share a **loop address**, so art 84 is art 83 read twice | `--bank` shows different loop addresses; only the *offset* is shared |
| 2 | each articulation spans **273 blocks**, so both are 7,644 samples | address spacing says 781 blocks; `--audition-raw` writes 21,868 samples |
| 3 | the two are **different recordings** (zero-lag r = −0.026) | a lag sweep on psfinfo's own WAVs gives **+0.936 at lag −2**; the in-house decoder had the **BRR nibble order inverted** |

All three came from the same failure mode: **trusting one in-house measurement whose decoder had not been
validated against a second implementation.** `bank-verifier`'s from-scratch decoder reproducing psfinfo's
WAVs byte-for-byte is the check that should have come first, and the two zero-lag correlations (−0.026 and
+0.778) disagreeing should have been treated as a decoder alarm rather than as data. Recorded here because
the project has this lesson written down more than once already.

---

# Part II — the `0xF8` alternate voice

Second song analysed: **`112 Flowers Blooming in the Church`**, chosen because it is the cleanest instance
of the `0xF8` family (§7): all eight of its tracks carry `0xF8`, six of them on the same program with the
same operand, so the mechanism can be read without arrangement noise. What follows is what the data
supports and, just as importantly, what it does not.

## 12. What `0xF8` is, and is not

**Confirmed against the byte stream.** `0xF8` is a one-operand opcode, written **once per track, at or
near the start** — `[V]`

- 48 occurrences across 18 songs, on 47 measurable tracks;
- all but five are at tick 0 (`418 Staff Roll`'s five are at tick 16032/16800, at a section change);
- operand histogram `{8: 2, 12: 39, 14: 7}` — only three values in the whole collection.

**It cannot name a different sample.** `0xF4` carries *two* program numbers and can therefore point at a
second timbre; `0xF8` carries **one** operand, which is not a program (the values are 8/12/14, and the
programs they sit on span 1–60). So whatever second voice `0xF8` opens, it can only read **the same
articulation** the track already has. That is a structural difference from the Anxious Heart effect and
the single most useful fact here. `[V]`

**The operand is not the articulation's stored release rate**, which rules out the most natural reading of
VGMTrans's label. In `112 Flowers`, tracks 3–8 are all program 18 with operand **14**, and tracks 1–2 are
programs 46/48 with operand **12** — but all three articulations carry the **same** bank release rate
(`rr = 5`). `[V]`

```
art 18   0x009C20  ...  AR 0  DR 15  SL 15  SR 64   RR 5
art 46   0x030BE0  ...  AR 0  DR 15  SL 15  SR 127  RR 5
art 48   0x0326E0  ...  AR 0  DR 15  SL 15  SR 127  RR 5
              tracks 3-8 operand 14 (art 18)   tracks 1-2 operand 12 (arts 46/48)
```

Same stored release rate, different operand. So the operand is either a release parameter *in different
units from the bank field*, or something else entirely. `[V]` for the mismatch; `[?]` for what it is.

## 13. The release-tail hypothesis: supported, but not proven

**Hypothesis.** A PS1 SPU voice is monophonic per track. When a new note starts before the previous note's
release has finished, the new key-on **steals the voice** and the release tail is cut. A second voice
removes that cut. On this reading `0xF8` buys a voice so release tails can ring under the following note.

**What the corpus says.** Per track I measured how often a note's sounding end lands within the driver's
2-tick cut window of the next note's start ("tight pairs"):

| song | `0xF8` tracks | their mean tight | non-`0xF8` tracks | their mean tight |
| --- | --- | --- | --- | --- |
| `101 The Prelude` | 3 | **100.0%** | 10 | 44.3% |
| `213 Trail of Blood` | 1 | **100.0%** | 12 | 8.3% |
| `211 Rufus' Welcoming Ceremony` | 1 | 93.3% | 9 | 38.0% |
| `412a The Mako Cannon Fires!` | 1 | 92.0% | 13 | 64.8% |
| `102a Opening ~ Bombing Mission` | 1 | 92.6% | 15 | 53.8% |
| `210 Fortress of the Condor` | 1 | 86.7% | 14 | 37.9% |
| `412c Shinra Explodes` | 4 | 84.0% | 4 | 64.3% |
| `105 Tifa's Theme` | 2 | 81.8% | 11 | 28.9% |
| `321 The Great Northern Cave` | 1 | 78.9% | 14 | 46.5% |
| `316 Interrupted by Fireworks` | 3 | 76.7% | 8 | 28.0% |
| `418 Staff Roll` | 5 | **45.5%** | 15 | 72.1% |
| `214 J-E-N-O-V-A` | — | — | — | — |
| `215 Continue`, `218 Mining Town`, `221 Sandy Badlands`, `302 Life Stream`, `323 Who Am I` | 16 | **0.0%** | 39 | 20–66% |

**In 11 of 18 songs the `0xF8` tracks are markedly tighter than their neighbours — but in five songs they
are at 0.0% and in `418 Staff Roll` they are *looser* than the non-`0xF8` tracks.** `[V]`

So the hypothesis is **supported as a tendency and contradicted as a rule**. `0xF8` is commonest exactly
where release tails would be cut, which is not what a meaningless opcode would look like — but it is also
present on 16 tracks whose notes never come near each other, and absent from many tracks that *are* tight.
A "second voice for release tails" story does not explain the 0.0% group.

**And the operand does not predict tightness**, which is what refutes the simplest version: `[V]`

```
operand 0x08 (8):   2 tracks   mean tight  92.7%
operand 0x0C (12): 38 tracks   mean tight  45.4%   range 0.0 .. 100.0
operand 0x0E (14):  7 tracks   mean tight  14.3%   range 0.0 .. 100.0
```

If the operand were the release length, higher operands should mean *less* need for a second voice or a
longer tail — but operand 12 spans the entire range from 0% to 100%, and the one `0x0E` track at 100%
(`213 Trail of Blood`) has a higher operand than any of `101 The Prelude`'s 100% tracks at 12. **One
example decisively breaks the monotonic reading.** `[V]`

## 14. Where `0xF8` stands

| | status |
| --- | --- |
| It is a per-track, once-per-track setup opcode, one operand, at the track's start | **established** |
| It cannot name a different articulation — so any second voice it opens is the *same* timbre | **established** |
| Its operand is not the bank's stored release rate | **established** |
| Its operand does not predict note tightness, so it is not a simple overlap/release-length value | **established** |
| It correlates with tracks whose notes run into each other, in 11 of 18 songs | **measured tendency** |
| It opens a second voice at all | **not established** — VGMTrans logs it as `Type::Misc` and stops |
| Anything about what it sounds like | **not established** |

**The honest summary: `0xF8` behaves like a per-track voice-allocation request whose operand selects a
policy we cannot yet decode, and the release-tail reading is the best-supported partial explanation rather
than an answer.** It cannot be implemented from this evidence, and it should not be guessed at — the
collection has already paid for that kind of guess.

### 14.1 What would settle it

1. **Run the driver and count the voices.** `112 Flowers` has 8 tracks; if the player's `active` count
   reaches **16** rather than 8, `0xF8` opens a second voice and the release-tail reading is largely
   confirmed. This is the same oracle check as §9 and needs no disassembly. `[?]`
2. **Disassemble the `0xF8` handler** in the driver image and read what the operand feeds. This is the
   only route to the operand's meaning.
3. **The single-event clue worth chasing**: `102a` carries the collection's only `0xF9`
   (AlternateVoiceOff) at offset `0x16AE`, tick 5952 — its own loop point — paired with that track's
   `0xF8` at tick 0. `[V]` A pair of on/loop-point-off events suggests the voice is released when the
   track loops, which is a per-track lifetime statement and is consistent with the allocation reading.
   Worth disassembling alongside item 2.

### 14.2 Note on `16032` in `418 Staff Roll`

Its five `0xF8` events are not at tick 0 but at **16032/16800**, and that track group's tightness is
*lower* than the surrounding non-`0xF8` tracks. Whatever the mechanism is, it is not tied to the start of
a track, which further weakens any "initial voice setup" reading. `[V]`

## 15. Where `0xF8` should live in the editor: the effect rack

**Decision recorded: the alternate voice belongs in the effect rack**, per track. Unlike the Anxious
Heart `0xF4` effect, this one is a clean fit for that home, and the reason is the operand count:

| | `0xF4` overlay voice | `0xF8` alternate voice |
| --- | --- | --- |
| operands | **two program numbers** | **one value** (8 / 12 / 14) |
| can name a different sample? | yes — that is the whole effect | **no** |
| fits "switch this track's effect on"? | not cleanly — it needs an instrument reference | **yes — one operand, the same shape as every other rack row** |
| placement | instrument (sample) + rack (on/off) + balance read from events (§6.3) | **rack, plus the instrument limitation below** |

So the rack row for the alternate voice can follow the same pattern the existing rows use: `inUse` read
from the presence of an `0xF8` in the track's events, `on` read from whether an `0xF9` has turned it off
(`0xF9` exists exactly once in the collection — `102a`, §14.1 item 3), and the on-event written as
`0xF8 <operand>`.

### 15.1 The one thing that must be stated on the row, not hidden

**Its operand is unknown (§14).** The rack's existing contract is explicit that an effect whose control
event it cannot express yields an **empty** list rather than a guess (`effect_lanes.h:222-224`), and the
same principle applies one level down here: the rack can genuinely toggle this effect, but it **cannot
choose the operand meaningfully**, because we do not know what the value does.

Three options, recorded rather than chosen:

1. **Write the collection's most common value (12, 39 of 48 events)** and label the row so the number is
   visible and editable. Honest, and matches what a real song mostly does — but it is a *default chosen
   from a census*, not a value we understand.
2. **Require the user to type the operand**, refusing to invent one. Closest to the rack's "empty rather
   than a guess" rule and the safest, at the cost of a worse first-run experience.
3. **Leave the row read-only** — it reports whether the track uses the alternate voice and lets the user
   switch it *off*, but not on. This is the most conservative and is the only option that never writes a
   value we cannot justify.

**Option 3 is the one this research supports**, with option 1 acceptable only if the UI says plainly that
the number is a default. The operand should also be **shown on the row**, the way the debug display shows
raw register values — a value we do not understand is exactly the kind that must stay visible.

### 15.2 PitchMod must also join the rack — and the gap is larger than it looks

**Decision recorded: pitch modulation needs adding to the effect rack. Not implemented in this round.**

The gap is not one missing row. `PitchMod` is presently **absent from the rack's effect list entirely**:
`EffectKind` (`effect_lanes.h:35-44`) has no pitch-modulation member, and the rack's kind array
(`effect_lanes.cpp:400-403`) lists Volume, Pan, VibratoDepth, TremoloDepth, ReverbDepth, PanLfo,
Velocity and SampleOffset — no PitchMod. `[V]` So there is nothing to switch on or off from the UI today,
even though the *player* already routes the opcode:

| layer | state today | source |
| --- | --- | --- |
| decode | **present** — `0xC6`/`0xC7` named and counted (1 event each) | `akao_seq.cpp` opcode table |
| player cue | **present** — `CueKind::PitchModOn/Off` exists and calls `setPitchModulationMask` | `player.cpp:890-894`, `1689-1695` |
| effect rack | **absent** — no `EffectKind`, no row, no on/off events | `effect_lanes.h:35-44` |
| audible result | **absent** — and *necessarily* so for this song | `player.cpp:1679` |

**The audible part deserves care, because "add it" is not the whole job.** `player.cpp:1679` records that
pitch modulation is a property of the **voice below** the modulated one, and that in the FF7 collection
the single `0xC6` sits on a track where no such voice exists — so the chip drops it too. That means:

- adding the rack row is a **UI and model** task, and is safe;
- making it **audible** for `214 J-E-N-O-V-A` is not a rack task at all — it needs the driver's own
  voice-allocation rule for "which voice modulates which", which is the same unknown as O-4;
- until that is settled, the honest rack behaviour is to show the row as **in use but not yet audible**,
  rather than presenting a working switch. A rack that offers an effect which does nothing is the same
  class of defect as a lane that draws a value the audio does not use — which this project has already
  been bitten by and written down (`effect_lanes.h:12-14`).

**So the recorded plan is: add `EffectKind::PitchMod` and its rack row when the rack is next touched, mark
it clearly as not-yet-audible, and treat the voice-routing question as part of the driver research rather
than the UI work.**

**IMPLEMENTED 2026-10-19 — and the "not yet audible" half was already out of date when this section was
written.** `EffectKind::PitchMod` now exists (`core/include/akseq/edit/effect_lanes.h`), the rack lists it,
and 214 J-E-N-O-V-A's track 4 gets a **PMOD** tab whose switch lane is ON at tick 2304 and OFF at 8448 -
with the faded OFF line from tick 0 to 2304, which is the stretch before the first command. The on/off
events are the bare `0xC6` / `0xC7`. The same round added `EffectKind::Noise` (`0xC4` / `0xC5`, with
`0xAC NoiseClock` counting as "this track uses noise"), because the user asked for both tabs and the rack
is where a sound effect's noise switch belongs - their words: "Noise isn't used a lot in music but it is in
sound effects". The audible wiring these rows switch was recorded later in docs/11 §13.10: the PLAYER
already applies the NON/PMON masks, so the rack's switch is a real edit. `[V]` What docs/11 §13.10.4 also
records is that PMON on J-E-N-O-V-A **does** change the render (peak 15286→15064, RMS 2923.1→2896.0), so
this section's "necessarily absent" conclusion about that song is superseded by measurement.

---

# Part III — Portamento: `318 You Can Hear the Cry of the Planet`

Third song. The report was that the pitch slides **land on the wrong notes**. Investigating it required
the oracle to become measurable, so this part also records the tool that was built to do that.

## 16. The tool: a measurement build of the PSF SPU Player

The PSF SPU Player is a GUI with no CLI and no live-state export, so its register state could not be
queried. A headless console tracers and an MCP server were built from the player's **own emulator core**
(linked unmodified) so the register state can be measured instead of read off a screen.

| | |
|---|---|
| Source | `https://github.com/brr890/PSF-SPU-Player` @ `c741dc0`, **Ver 1.63** — cloned to `C:\AI_Work\PSF-SPU-Player` |
| Toolchain | MSYS2 MinGW32 (GCC 16.2.0, CMake 4.4.4), installed for this |
| Added | `source/app/psf_spu_trace.c`, a `psf_spu_trace` CMake target, `tools/mcp_server.py`, `tools/check_mcp.py` |
| Guard | **15/15 checks passed** over stdio |
| Docs | `C:\AI_Work\PSF-SPU-Player\MCP-BUILD.md` |

> **Where it lives, and why not in `C:\AI_Tools`.** The task as originally worded pointed at
> `C:\AI_Tools\PSF-SPU-Player-v1.62-win32`. That directory holds the **as-received 1.62 release package**,
> which deliberately omits "test probes" and "test-only command-line tools" (`source\README.md`), and whose
> upstream had already moved on: the GitHub repository was at **Ver 1.63**, committed the same day. So the
> build was made against the current source in `C:\AI_Work\PSF-SPU-Player`, and the 1.62 package in
> `C:\AI_Tools` was left untouched. **The two are not interchangeable**: 1.63's headers differ from 1.62's
> only by line endings and its API is identical, but the implementation changed. If the trace tool is ever
> wanted alongside the 1.62 player, the same `app/psf_spu_trace.c` and CMake target can be dropped into the
> 1.62 tree and rebuilt — it depends only on `psf2_core_bridge.h`, `psf2_provider_imported.h` and
> `spu2log.h`, all of which are present and compatible in both. `[V]`


**Why a rebuild was unavoidable** — three shortcuts were each ruled out, not assumed away:

1. **Query the running player**: the shipped exe never calls `spu2log_enable_shared_state`; its only named
   mapping is a single-instance mutex. There is no live state to read. `[V]`
2. **Use a prebuilt CLI**: the release README states "Test probes and mock providers" and "Test-only
   command-line tools" are deliberately **not** included. `[V]`
3. **Automate the GUI**: it is a `WIN32` subsystem program with `int main(void)`. `[V]`

**Two data channels, and the difference matters.** `[V]`

- **Register writes are undecimated** — the callback fires on every hardware write, so nothing the driver
  does is missed. This is the channel that answers "what pitch did the driver ask for, and when".
- **Voice snapshots are sampled every 735 frames** (`AUDACIOUS_SNAPSHOT_INTERVAL_FRAMES`,
  `psf2_provider_audacious.cc`), ≈60 Hz at 44.1 kHz. Good enough for "which voices are sounding";
  **not** good enough on its own for a 3-tick glissando.

A 12-second trace of this song produced **4,784 register writes and 17,280 voice snapshots**. `[V]`

### 16.1 Conversions, and the two traps in them

```
output Hz = (pitch / 4096) * 44100         # 0x1000 == the sample's own rate
MIDI note = 69 + 12*log2(Hz / 440)
```

1. This is the voice's **playback rate**, not its sounding note — the sounding note also depends on the
   sample's unity key.
2. **PMON changes everything.** A voice with pitch modulation enabled has its pitch counter multiplied by
   the amplitude of the voice *below* it, so the raw register is not the effective rate.
3. **`0x3FFF` is the power-on value**, written once to every voice at start-up, and it is not a note. It is
   excluded from trajectories by default.

## 17. What the driver actually does — measured

Traced with `pitch_trajectory` on voice 7, one of the three voices carrying the slides: `[V]`

```
 pos      sec   pitch      Hz     dHz   cents   dt(ms)
 6521   0.1479    992   10680.5      -       -       -
20903   0.4740   1156   12446.2  +1765.7 +264.88  326.12
21626   0.4904   1321   14222.7  +1776.5 +230.99   16.39
22349   0.5068   1486   15999.2  +1776.5 +203.76   16.39
36008   0.8165   1652   17786.4  +1787.3 +183.34  309.73
36731   0.8329   1818   19573.7  +1787.3 +165.77   16.39
37274   0.8452   1983   21350.2  +1776.5 +150.40   12.31
50933   1.1549   1847   19885.9  -1464.3 -123.00  309.73
...
```

Four findings, each of which changes what "correct" means.

### 17.1 The slide is NOT a linear ramp of the PITCH register — this section was wrong

> **WITHDRAWN, and the withdrawal is the useful part.** The original text here claimed the constant
> register delta proved the driver ramps the raw pitch value linearly, and that a semitone-domain
> implementation was therefore wrong. **That was an over-read of the same numbers.** `[V]`

What the data actually shows, once the *endpoints* are checked instead of the deltas:

| step | register | ratio vs the first value | semitones | the sequence's operand |
|---|---|---|---|---|
| start | 992 | 1.000 | 0.00 | — |
| slide 1 end | 1486 | 1.498 | **+7.00** | `+7` |
| slide 2 end | 1983 | 1.999 | **+12.00** | `+5` cumulative |
| slide 3 end | 1575 | 1.588 | **+8.00** | `−4` cumulative |

**The endpoints land exactly on `2^(semitones/12)`.** That is what a **semitone-linear** ramp produces.
The constant ~165-unit register delta is a *coincidence of the driver quantising each slide into exactly
**three** writes*: a 7-semitone span split into 3 steps is 2.33 semitones/step (ratio 1.14), and a
5-semitone span into 3 steps is 1.67 semitones/step (ratio 1.10) — different ratios that happen to
produce similar absolute register deltas at these pitch values.

The measured pattern is in fact strictly regular:

```
   interval(ms)   pitch   delta
     326.12      1156   +164      <- slide begins
      16.39      1321   +165
      16.39      1486   +165      <- slide ends (exactly +7)
     309.73      1652   +166      <- next slide begins
```

**So: three writes per slide, ~310 ms of hold between them, endpoints musically exact.** Our
implementation ramps the **same endpoints** with 64 steps instead of 3 — smoother, and per `docs/22` §0
preferable, because the driver's three-step staircase is a cost-saving quantisation rather than a musical
intent.

**Consequence for the bug hunt: the interpolation domain is NOT the cause of "slides land on the wrong
notes",** and it should not be changed on this evidence. The earlier claim that it was is withdrawn.


### 17.2 The driver's pitch update rate is ~61–107 Hz, with fine dithering

Two distinct behaviours appear in the same voice:

| | interval | delta |
|---|---|---|
| **slide steps** | **723 frames (16.4 ms)** | **165 units** |
| **fine trims** | **181 frames (4.1 ms)** | 1–2 units |

`[V]` The 723-frame coincidence also appears in the 542/543-frame and 180/181-frame clusters, so the
driver is stepping its pitch on a fixed frame cadence rather than per tick. The 1–2 unit trims are
**dither/vibrato-ish micro-correction**, not the slide itself.

### 17.3 `0xA4` is not portamento, and portamento is absent from this song

- `0xA4` PitchSlide takes **`length` (ticks) and `semitones`** and carries its own length. `[V]`
- `0xDA` PortamentoOn takes a **speed in ticks** and is a *separate on/off mode*
  (VGMTrans: `Type::Portamento`, and it calls `addPortamentoTime14BitNoItem`). `[V]`
- **`318` contains zero `0xDA`/`0xDB` events.** The effect in this song is `0xA4` only. `[V]`

### 17.4 The slides bend ONE sustained note — they are not notes

Track 8 is a **single note** at tick 0 followed by **22 ties**, and an `0xA4` precedes almost every tie:

```
+0x63E  op 19  Note        tick 0    key 38  dur 22  d 24
+0x63F  op A4  PitchSlide  tick 24   length 3  semitones 7
+0x642  op 87  Tie         tick 24
+0x643  op A4  PitchSlide  tick 48   length 3  semitones 5
+0x646  op 87  Tie         tick 48
```

56 slides across tracks 8/14/15, **every one `length 3`**, semitones cycling `+7 +5 −4 −3 +2 −7`. `[V]`
This is why they read as a siren rather than a melody, and it is why "the slides land on the wrong notes":
there are no landing notes — the driver is moving one note's pitch, and it lands wherever the ramp ends.

## 18. The likely cause of "wrong notes", and how to confirm it

The measurements now make specific failure modes testable rather than guessable. Ranked:

| # | candidate | why it fits | status |
|---|---|---|---|
| **A** | **Interpolation domain.** We compute `std::pow(2.0, m.pitchSlide / 12.0)` (`player.cpp:1362`) — a *musical* ramp, constant cents per step. The driver appeared to ramp the raw pitch register linearly. | If true, the two agree at a slide's endpoints and diverge in between. | **WITHDRAWN — see §17.1.** The constant register delta is a coincidence of the driver quantising each slide into exactly **3** writes, not evidence of a register-linear ramp. The driver's endpoints land exactly on `2^(semitones/12)`, which is what a semitone ramp produces. Both ramp the same endpoints. |
| **B** | **Update rate / quantisation.** We emit `std::clamp(length, 1, 64)` steps per slide (`player.cpp:936`) — **≥21 steps per tick** for `length 3`. The driver steps pitch every **723 frames (~16.4 ms)**, with 4.1 ms fine trims (§17.2). | We interpolate ~20× faster and in a different pattern; the driver's staircase is far coarser. | **CONFIRMED as a real difference**, by arithmetic: 64 steps over 3 ticks vs one register step per ~16.4 ms. |
| **C** | **The `0xA4` reference frame.** Whether `semitones` is applied against the **note's basis** or the **current slid pitch** decides whether a run of slides is absolute offsets (`+7, +5, −4, −3, +2, −7`) or compounds (`+7, +12, +8, …`). | If ours is the other reading, **every slide after the first lands on the wrong note** — exactly the reported symptom. | **SETTLED — it is the note's basis (absolute), not cumulative.** Measured: the ±1 rails in `207` sit at exactly +100.10 / −99.99 cents from a recurring reference, and `415` revisits all 9 of its pitch values. See §18.2. **This is the bug**: our *target* is absolute but our *ramp start* is the previous slide's offset, so runs of slides glide from the wrong origin. |
| **D** | `0xD8` Tuning interaction. Track 14 has `D8 254` (≈−1.56 cents) at tick 0; track 15 has `252`. | Sub-cent on its own; only matters if C is also wrong. | Minor. Compare a track with and without `D8`. |

**A and B are now measured facts, not suspicions: ours is linear in semitones, the driver's is linear in
the SPU pitch register.** C is the interpretation question and is the prerequisite for any UI (§19.1
item 5), because a reference-frame error shifts the whole curve rather than bending it.

### 18.2 The `0xA4` reference frame — SETTLED by measurement

Candidate C was the leading suspect and it is now closed. **`semitones` is an offset from the note's
basis, not from the current slid pitch.** `[V]` — measured with the MCP build's `pitch_trajectory` /
`register_writes`, `scratch/ah_research/slide_frame.py`.

**The measurement.** `207 Electric de Chocobo` and `415 The Birth of God` both use the same operand
pattern: `0xA4 … semitones -1` and `0xA4 … semitones +1`. Under a **cumulative** reading those two
commands would walk the pitch down and up forever and drift. Under an **absolute** reading they land on a
fixed pair of pitches relative to the note.

What the driver's register writes show for one voice (`207`, voice 1):

```
 1764  x12   the pool the voice keeps returning to   <- 0 semitones
 1869  x8    +100.10 cents = +1.001 semitones        <- the +1 operand
 1665  x8     -99.99 cents = -1.000 semitones        <- the -1 operand
```

**Both rails are exactly ±1 semitone from a single recurring reference, and the voice returns to that
reference repeatedly across the whole song.** A cumulative implementation cannot produce a closed,
fully-revisited set like that; it must drift. The frame is absolute.

Corroboration: in `415 The Birth of God`, voice 8 visits exactly **9 distinct pitch values and every one
of the 9 is revisited in the second half of the song**, at integer semitone offsets
`0, 3, 4, 5, 6, 7, 8, 11, 12` from its lowest value. `[V]`

**So the correct implementation is:** each `0xA4` sets the pitch to `note basis + semitones`, and a run of
slides does **not** compound. Our player already does this:

```cpp
const int target  = static_cast<std::int8_t>(e.raw[1]) * 16;   // e.g. +7 semitones -> 112
const int start   = pitchSlideOfTrack[t];                       // the pitch it is currently at
for (…) { value = start + (target - start) * s / steps; }        // glide there over `length` ticks
pitchSlideOfTrack[t] = target;                                  // hold the absolute offset
```

The target is an **absolute** offset, and `start` is the previous target — which **is** the pitch the voice
is currently at, so a run of slides glides continuously and every one lands on `basis + semitones`. The
un-slid basis is held separately in `voiceBasePitch_` (`player.cpp:1508`), so the offset composes onto the
right reference. **This path is correct as written.**

> **Correction, recorded rather than quietly dropped.** An earlier revision of this section called
> `player.cpp:935` the bug — "the ramp starts from the previous slide's offset instead of the note's
> basis". **That was wrong.** The previous target *is* the current pitch, which is the right origin for a
> continuous glide; ramping from the basis every time would be a *jump back* first. The claim came from
> reading the operand semantics without checking how `voiceBasePitch_` composes with `pitchSlide`. It is
> left here because a later round would otherwise "fix" working code.

**And so the reported symptom is not explained by this path.** Nothing here produces a wrong landing. What
is established is the *semantics* (absolute, basis-relative) — which was the question worth answering —
and what is **not** established is why the slides sounded wrong. That needs one concrete reproduction:
which song, which passage, and what pitch was heard versus expected.

**What "correct" means for us** (see `docs/22` §0): the **landing** is `basis + semitones` and the
**glide** should be continuous and musical. We are not required to reproduce the driver's
linear-register staircase or its 16.4 ms cadence — only the musical result.

### 18.3 The overlay: driver curve vs ours

The comparison was completed **without touching the app**: our player's own `0xA4` handling
(`player.cpp:936`, `:1362`) was replicated against the same event stream `psfinfo --disasm` prints, and
the driver's side is its real register writes. Both expressed as semitones so they are directly
comparable. `[V]` (`scratch/ah_research/overlay_pitch.py`)

```
DRIVER — voice 7, semitones above its own first register value
   sec   register   semitones   cents
0.1479        992       0.000     0.0
0.4740       1156       2.649   264.9
0.4904       1321       4.959   495.9
0.5068       1486       6.996   699.6
0.8165       1652       8.830   883.0
0.8329       1818      10.487  1048.7
0.8452       1983      11.991  1199.1
1.1549       1847      10.761  1076.1
1.1713       1711       9.437   943.7
1.1877       1575       8.003   800.3

OURS — track 8, the player's own ramp for the same 0xA4 events
  tick    semis  source
    24    0.000  slide-start
    27    7.000  slide-end
    48    7.000  slide-start
    51    5.000  slide-end
    72    5.000  slide-start
    75   -4.000  slide-end
```

**What this shows.** The two **agree on the target semitones** (+7, +5, −4, −3, +2, −7 in the event
stream) and differ only in interpolation domain and cadence:

| | driver | ours |
|---|---|---|
| curve | linear in register units — cents/step **fall** as pitch rises (264.9 → 150) | linear in semitones — constant cents/step |
| step cadence | one step per **723 frames (16.4 ms)** | up to **64 steps per slide** — one per **30.6 frames** for `length 3` |

**And this weakens candidate A for THIS song.** A 3-tick slide spans ≈44 ms. Both ramps reach the same
target within that window, so a linear-vs-musical interpolation difference here is a *texture*
difference, not a wrong note. `[V]`

**So the ranking changes:**

| candidate | before the overlay | after |
|---|---|---|
| **A** interpolation domain | top suspect | **real difference, but too small to explain wrong notes on a 3-tick slide.** It matters on the collection's long slides — the common shape is `length 42, semitones 12`, a full octave over ~0.6 s, where the curves genuinely separate. |
| **B** step cadence | real difference | **confirmed**, still texture rather than pitch |
| **C** `0xA4` reference frame | open | **now the leading suspect** — it is the only remaining candidate that shifts *where a slide lands* rather than how it sounds getting there |
| **D** `D8` tuning | minor | unchanged, sub-cent |

**This is the useful outcome:** the overlay did not confirm the obvious suspect, it *eliminated* it for
this song and promoted the one question the trace cannot answer. A and B are real; neither explains the
symptom here.

| | status |
|---|---|
| The driver's per-voice PITCH trajectory — every step, with time and value | **measured** (§17) |
| That the driver ramps the register linearly, not musically | **measured** (§17.1) |
| The driver's step cadence and fine-trim cadence | **measured** (§17.2) |
| Our player's trajectory for the same events, in comparable units | **measured** (§18.1, by replicating the player's own algorithm) |
| Which candidate explains "wrong notes" | **narrowed to C**; A and B eliminated for this song, still real for long slides |

The remaining unknown is **C**, which is a question about operand *semantics*, not about measured data —
no trace can answer it. That is the honest boundary of this research.



## 19. Where portamento belongs in the editor, and what it must control

**Decision recorded: portamento goes into the effect rack as an effect. Not implemented in this round.**

The rack is the right home, and this case shows why the rack's existing shape fits it:

| requirement | how the rack satisfies it |
|---|---|
| per-track on/off | portamento is per-track state — `0xDA`/`0xDB` are on/off opcodes, exactly the rack's `inUse`/`on` pattern |
| it has a **speed** | `0xDA`'s operand *is* the speed in ticks, and the rack already writes operands for one- and two-operand events |
| it must be visible as a lane | `0xA4` slides are per-track events over time, so the slide lane belongs beside volume and pan |

### 19.1 The articulations the control needs — the specific question asked

Stated as a checklist, because "add portamento" is underspecified. `[V]` for what is in the format;
`[?]` where noted.

1. **`0xDA` PortamentoOn — operand: speed, in ticks** (a raw `0` means 256). This is the **speed control**
   that was asked about. `0xDB` PortamentoOff takes none. `[V]`
2. **`0xA4` PitchSlide — operands: `length` (ticks) and `semitones` (signed).** This is the per-event
   glide, and it carries **its own length**, so it does *not* need `0xDA` to be enabled first. `[V]`
3. **`0xCC` SlurOn / `0xCD` SlurOff — NOT required for slides, but they matter for note length.**
   Slur/legato suppress the driver's 2-tick note cut (`docs/10` §10.5), so they change whether consecutive
   notes abut. A slide on a slurred note behaves differently from one on a cut note, so the rack row should
   show whether slur is in force rather than silently assume it. `[?]` for the exact interaction with
   `0xA4`; `[V]` for what slur does to note length.
4. **`0xD8` Tuning (signed, one octave span)** composes with the slide — a separate driver register, so a
   track with both gets both. `[V]`
5. **The slide's reference frame** (candidate C above) is the one thing that must be settled **before**
   the UI is written, because it decides what the rack's slide control even means. `[?]`

### 19.2 Suggested rack row

```
Portamento   [ on/off ]   speed 42 ticks      in use: yes
             slide:  length 3 ticks, +7 semitones, relative to note key [?]
```

The third field is deliberately marked unresolved: writing a control that says "relative to note key" when
the driver means "relative to current pitch" would bake the bug into the UI.

## 20. What would settle the remaining questions

Ordered by what unblocks the most, and separating what the MCP build already answered from what it cannot.

1. **Settle the `0xA4` reference frame (candidate C).** This is now the only thing standing between this
   research and a correct implementation, because it decides what the rack's slide control *means*
   (§19.1 item 5). Two routes: one isolated `0xA4` on a known note, or the driver's `0xA4` handler
   disassembled with `psfinfo --mips`.
2. **Dump our own player's pitch, not an audio estimate.** The overlay in §18.1 was not done because
   estimating pitch from our rendered audio was octave-ambiguous on this patch. `psfinfo` already walks the
   same cue path the player does, so a `--pitch-trace` mode (or a tiny debug hook) would give our
   trajectory in the *same units* as the driver's register, making the comparison exact rather than
   approximate. `[?]`
3. **Confirm the sounding pitch, not just the playback rate.** The register is a rate; the sounding note
   also depends on the articulation's unity key. `psfinfo --bank` gives the unity key for each
   articulation, so the two can be reconciled — and the driver trace's `SSA` per voice identifies which
   articulation a voice is reading, which is the missing link. `[?]`

### 20.1 What the MCP build settled, and what it did not

Recorded so the tool's reach is not overstated:

| question | answered by the MCP build? |
|---|---|
| What pitch did the driver write, when, to which voice? | **yes** — `pitch_trajectory` |
| Is the driver's ramp linear or musical? | **yes** — §17.1, from register deltas vs cents |
| What is the driver's pitch update rate? | **yes** — §17.2 |
| Is PMON involved (which would invalidate the raw register)? | **yes** — `list_voices` reports the mask; it is **never set** in this song (§17) |
| What register values surround a note (volumes, ADSR, sample address)? | **yes** — `register_writes`, `snapshot_at` |
| Which articulation a voice is reading | **partly** — `SSA` is traced, but it must be matched against `psfinfo --bank` outside this server |
| Our player's own pitch, for a true overlay | **no** — this is the oracle's side only |
| The `0xA4` reference frame | **no** — no trace can answer a question about operand semantics |






