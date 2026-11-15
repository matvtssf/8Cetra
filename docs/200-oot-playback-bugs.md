# 200 — The Ocarina of Time playback bug list (2026-11-14)

**Status: in progress.** The user listened to the shipped N64 target and reported ten songs and two global
defects. This document records each report, its mechanism, the fix and the measurement — one section per item,
landed incrementally.

The reports, verbatim:

> "in zelda 64, the 69 Spirit Temple song's intro notes are using bad samples There are a number of them. Here's a
> quick bug list you can work through. Most of the sample loops are bad too. I'm hearing clicks everywhere... also
> when notes play in the same channel (like in majora's mask) notes are getting prematurely cut off instead of
> using virtual channels for release causing clicks"

> "12 Inside the Deku Tree: bad intro samples / 69 Spirit Temple: bad intro samples / 42 Inside Jabu-Jabu's belly
> :bad intro samples / 30 Kakariko Village: missing intro / 33 Goron City: bad intro samples (I think it might be
> percussion actually since the guiro is used in the intro and all I'm hearing bad tones. In fact all the samples
> in this song are bad, could be a bank issue?) / 36 dodongo's cavern: only playing in left speaker. it could be
> due to the sounds and music and such being manipulated by the map itself? / 39 Zora's domain is missing its
> intro / 40 Great Fiary's Fountain: there's a couple of harp notes in the intro that go quiet / 56 Kakariko Village
> Orchestral Version missing intro as well as the other. Maybe there's a marker in there that offsets the music say
> when a player is coming out of a house? / 68 Gerudo Valley missing intro"

About the numbering: the song list prints `member N: <title>`, and the census set names each sequence
`seq_<n>.aseq`. The list below is the one this round measured against (the app's own `--n64-rom` member list,
2026-11-14), not the file-name number:

| the user's title | app member | census sequence | model notes |
|---|---|---|---|
| 12 Inside the Deku Tree | 11 | seq 28 | 218 |
| 30 Kakariko Village | 31 | seq 39 | 651 |
| 33 Goron City | 34 | seq 48 | 1198 |
| 36 Dodongo's Cavern | 37 | seq 24 | 82 |
| 39 Zora's Domain | 40 | seq 80 | 1476 |
| 40 Great Fairy's Fountain | 41 | seq 40 | 510 |
| 42 Inside Jabu-Jabu's Belly | 43 | seq 38 | 568 |
| 55/56 Kakariko Village Orchestral | 56 | seq 25 | 567 |
| 68 Gerudo Valley | 69 | seq 94 (see §200.3) | 7465 |
| 69 Spirit Temple | 70 | seq 63 | 1349 |

Reproduce any of them headlessly with:

```
build-ui\ui\akseq-qt.exe --n64-rom <repo>\Zelda64N64 --n64-song <member> --exit-after 15000
```

and the import report prints the bank, the resolved use counts and any refusal by name.

## 200.1 "Bad intro samples" (12, 33, 42, 69) — the sample bank's base was ignored [M, fixed]

**Mechanism.** `buildZelda64Bank` sliced each sample payload at `SampleSpan::bankOffset` **inside the whole
Audiotable segment** instead of at the sample BANK's base plus that offset. OoT's soundfonts name sample banks
0..6 (`SoundfontDescriptor::sampleBankIds`), and only entry 0 and its alias 1 start at offset 0, so every font
whose normal bank is 2/3/5/6 decoded another bank's bytes. The first such sample in the Deku Tree's font failed
with

```
vadpcm: frame 164 predictor page 2 is not below npredictors 2
```

— bank 0's first 1476 bytes happen to be a valid two-predictor VADPCM stream, and the frame after them belongs to a
different sample whose book has more predictors. Every use of the font failed, the bank came out EMPTY
(`0 of 9 resolved`), and the song played with wrong material: the user's "bad intro samples". Goron City, Jabu-Jabu
and Spirit Temple are the identical mechanism (fonts 14, 7 and 16: sample banks 5, 3 and 6).

The correlation is exact: all four failing songs use a font whose normal bank is NOT 0/1 (measured from the ROM's
own `gSoundFontTable` rows: font 4 bank 2, font 14 bank 5, font 7 bank 3, font 16 bank 6), and every song that
built a bank uses bank 0/1.

**Fix.** `SampleSpan::bankBase` now carries the chosen bank's start inside the Audiotable segment
(`resolveSampleSpan`), and the bank builder slices `bankBase + bankOffset`. The bank-relative `bankOffset` keeps
its documented meaning.

**Measured after the fix** (the census set, `tests/n64_oot_bugs.exe` section [1]):

| song | before | after |
|---|---|---|
| 12 Inside the Deku Tree | 0 of 9 uses resolved, bank EMPTY | 9/9, 2 articulations, 1 sample, 264,240 encoded bytes |
| 33 Goron City | 0 of 22, EMPTY | 22/22, 6 articulations, 6 samples, 529,440 bytes |
| 42 Inside Jabu-Jabu's Belly | 0 of 26, EMPTY | 26/26, 5 articulations, 5 samples, 753,568 bytes |
| 69 Spirit Temple | 0 of 66, EMPTY | 66/66, 12 articulations, 7 samples, 1,998,704 bytes |

The cause is pinned separately (section [2] of the same test): font 4's sample resolves to bank 2 with base
`0x3FA9E0`; the payload at that base decodes 42,224 samples, and the same bank-relative offset taken from the
segment start refuses with the exact `frame 164 predictor page 2` error above. That pair fails on the pre-fix code
(`bankBase` is 0 there) and passes now, so the check cannot pass by luck.

## 200.2 "Missing intro" (30, 39, 55, 68) — measured, not yet reproduced [M, open]

The plan is NOT missing the intro. For all four songs the shipped projection schedules notes at **tick 0**
(section [3] of the test prints them with their seconds, pitches, programs and the volume/expression in force),
and a render through the shipped `play::Player` + built bank is audible from the first 100 ms window at
-25..-36 dBFS (section [4]). The reference agrees: `usf_notes` on each miniUSF has a note-on at sample 0 / 0 ms,
and for Kakariko its second note-on (297 ms) matches our planned second note (tick 24 = 0.300 s).

What the A/B DOES show is an instrumentation difference, not a missing section: our Kakariko render's spectral
centroid is ~2,020 Hz against the reference's ~916 Hz (2.2x brighter), and its partials are a harmonic series at
~156 Hz where the reference's are at ~116.7 Hz (a perfect fourth lower) with strong 80/116 Hz content we lack.
That is a sample/program mapping difference, not a timing one, and it is the next item to chase: the candidate is
the OoT program→instrument→sample resolution for key-split and drum rows (`resolveOotUse`), not the intro.

Honest state: the user hears something real here, and this round has only proved it is not the plan's start time
or the intro's absence from the model.

## 200.3 "Only in the left speaker" (36 Dodongo's Cavern) — the pan law modelled, the imbalance measured [M, partly fixed]

**The pan law is now the engine's own.** The importer wrote the channel's pan and the layer's pan into the same
`0xAA` lane, so the channel's pan won by construction and the layer's pan (and the stereo weight) were dropped:

```
channel.pan   = newPan * panChannelWeight;                                  // decomp effects.c:22
layer.notePan = (channel.pan + layer.pan * (0x80 - panChannelWeight)) >> 7; // decomp effects.c:38
```

`mapChannelControls` now records the channel pan/weight timeline, `mapLayerTrack` the layer's own, and
`applyPanLaw` writes their blend per track. `0xDC panweight` is modelled instead of counted as dropped. The
default weight is the sequence's `0x80` (seqplayer.c:286), which is also what the game keeps except for
Ganondorf's Lair (general.c:2950-2961 sets `0x7F`) — measured against the oracle: its own channel state for
Dodongo's Cavern at 1 s is `pan -1.0, vol_l 9282, vol_r 0`, so the source's hard pans really are hard and
"softening" them would be wrong.

**What the report is actually about, measured.** With the law in place the song still plays almost entirely on
the left, and the numbers say why it is not the pans:

| 10 s render, our Player | L | R | L-R |
|---|---|---|---|
| 30 Kakariko Village | -30.9 dB | -33.2 dB | 2.4 dB |
| 39 Zora's Domain | -31.2 dB | -30.1 dB | -1.1 dB |
| 55 Kakariko Village Orchestral | -31.7 dB | -35.7 dB | 3.9 dB |
| 68 Gerudo Valley | -28.3 dB | -29.0 dB | 0.7 dB |
| **36 Dodongo's Cavern** | **-29.9 dB** | **-43.2 dB** | **13.2 dB** |
| the miniUSF oracle's Dodongo's Cavern | -22.5 dB | -23.2 dB | 0.7 dB |

Every one of Dodongo's six tracks has its **first note panned hard left** (`pan -1.00` at tick 0 for all six;
the first pan change is track 1's at tick 720), and only one voice sounds at tick 0: track 0, 48 of the song's
82 notes, pinned left for its whole span. The reference is balanced from the start. So the right-side material
is **late or missing in our plan**, not muted by a pan law — the same class as "missing intro" in §200.2, and
the next thing to chase (note starts vs the reference's own note-on timeline).

## 200.4 "Most of the sample loops are bad... clicks everywhere" (item 5) — measured per row [M, diagnosed]

**The metric now exists in the shipping bank build.** Every looped row's decoded wrap step (the last sample of
the stream -> the loop address, which is what the player plays across the wrap) is divided by the loop body's own
median adjacent step; the bank reports the worst and how many rows exceed the project's 3x click law:

```
bank: loop seam: worst 31.66x the loop body's median adjacent step (source 29.65x, next frame 25.47x) over
      9 measured looped row(s), 9 above the 3x click law
```

Measured on the seven flagged songs (the census set):

| song | looped uses | worst seam | source-domain seam | rows above 3x |
|---|---|---|---|---|
| 12 Inside the Deku Tree | 9 of 9 | **31.66x** | 29.65x | 9 of 9 |
| 33 Goron City | 0 of 22 (percussion-only) | — | — | — |
| 42 Inside Jabu-Jabu's Belly | 10 of 26 | 7.97x | 7.91x | 9 of 10 |
| 69 Spirit Temple | 59 of 66 | 7.97x | 7.91x | 56 of 59 |
| 30 Kakariko Village | 49 of 49 | 3.64x | 3.64x | 6 of 49 |
| 36 Dodongo's Cavern | 23 of 28 | 2.22x | 2.22x | 0 of 23 |
| 40 Great Fairy's Fountain | 70 of 70 | 6.36x | 6.33x | 8 of 70 |

**What the numbers already rule out.** The ENCODED seam equals the SOURCE seam (31.66 vs 29.65, 3.64 vs 3.64),
so the transcode is not adding the jump: the decoded source PCM itself is discontinuous at the loop address. Two
explanations were tested and one is excluded:

* moving the loop point to the next 16-sample frame boundary (where docs/165 §11.4 says the stored loop state
  seeds the hardware's decode) makes it WORSE, not better: the same column reads 25.47x, 16.71x, 13.01x, 20.41x,
  9.92x, 11.15x. So a frame-aligned loop start is not the fix.
* what remains is the difference the measurement names: the hardware decodes the loop frame with the loop
  record's stored state while our PCM holds the LINEAR first-play decode, and only the frames after
  `loop.start/16 + 1` are seeded by the decoder's `useLoopState`. Whether the remaining jump is our decode or the
  material's own periodicity needs the oracle's own wrap (its channel/ADPCM state around the loop) to compare -
  that is the next measurement, and the per-row metric above is what makes it checkable.

## 200.5 "Harp notes go quiet" (40 Great Fairy's Fountain) — the envelope saturates 861x [M, open]

The bank builder's own report for this song names the mechanism:

```
bank: envelopes: 3 row(s) converted by measured time (3 hang-sustain, 3 saturated); worst segment decay
      861.4x wanted (script 137.49 s vs chosen 0.1595 s)
```

The source script asks for a decay of 137.49 s; the chosen PSX decay field delivers 0.1595 s, and the rows end in
`hang`, so the voice falls to its sustain level in a sixth of a second and holds there — the user's "a couple of
harp notes in the intro that go quiet". Measured against the oracle (10 s, 100 ms RMS windows): the two versions
track each other within 1-2 dB up to about 0.9 s, then ours falls to -32..-34 dB while the reference holds
-25..-29 dB.

The next step is the envelope chooser's saturation policy for `hang` rows (the held-decay approximation and the
decreasing-sustain fade ramp both exist, but neither is taken when the wanted decay is long and the hold level is
high). Recorded with its numbers rather than guessed at.

## 200.6 The remaining reports (open)

The same-channel release cut-offs (Majora's Mask) are not yet diagnosed. The native-material gap that decides
them is named in §200.8. The loop seam is measured and its mechanism narrowed in §200.4.

## 200.7 Verification for §200.1, §200.3-§200.5

- `build-ui\tests\n64_oot_bugs.exe` with `AKSEQ_N64_DIR` = the repository root: **PASS, 105 checks**, sections
  [1] bad samples, [2] the sample-bank base law, [3] the intro plan, [4] the rendered intro + stereo balance,
  [5] the pan law (with the §200.3 imbalance printed as the named-open measurement), [7] the loop seam.
- The N64 family re-run green after both changes: `n64_soundfont`, `n64_bank` (403 checks), `n64_import` (580
  checks), `n64_set`, `n64_abi` (73), `n64_seq` (150), `n64_playback` (138, real SM64 ROM + OoT census).
- A/B rig (opt-in, `AKSEQ_N64_AB_WAV=<dir>`): each rendered song is written as a 10 s WAV for comparison with the
  miniUSF oracle's own render; every number in §200.2-§200.4 comes from it.

## 200.8 The named gap that blocks Majora's Mask's release tails



OoT/MM songs currently play on the **PlayStation SPU fallback**: the app's own hardware line says
`playback 'PS1 SPU' (declared 'N64 RSP audio engine', PS1 SPU fallback)`, because `buildZelda64Bank` does not fill
`N64BankBuild::nativeSamples` (the SM64 builder does). That gap is the same one behind §200.3 (the game's own AL
aux bus is what spreads a hard-panned dry voice into both speakers) and behind the same-channel release cut-offs:
the fallback's model is not the game's 24-note pool.

**Held back after measurement (2026-11-14).** The native bank, the renderer hand-over and two different pitch
derivations were built this round and then withdrawn, because the pitch could not be verified. The plan declares
each row at the PSX copy's rate while the native material is the source-rate decode, so the native path needs its
own declaration; the second derivation used the Player's own documented fold
(`U = 39 + 12*log2(44100/storedRate)`, `unityKeyFullForRate`) and computed
`root = (unityKey - fine/100) + 12*log2(encodedRate/44100)`, which lands on `39 - 12*log2(tuning)` - the source
engine's unity with the row's tuning fold - and that is what the built-and-measured attempt declared (first rows:
roots 34.00, 51.00, 39.00, 43.98, 47.00, 39.00, 43.98 for rows whose tunings are 1.335, ~0.5, 1.0, 1.335, 1.335,
1.0, 1.335).

The check that rejected it: the **oracle's own render**, compared by chroma over 10 s with a transposition search
(the same Python that produced the §200.2 numbers). The PlayStation path matches the reference at **0 semitones**
(Dodongo's Cavern 0.834 correlation, Great Fairy 0.724), while the native render's best match is at **+2
semitones** (0.831 and 0.958) - a whole tone high, consistently, on two independent songs. A whole-tone
transposition cannot ship, so the code is out of the tree and the reasoning is in `n64_bank.cpp`'s comment. The
remaining question is precise: the Player's speed from `Voice::advanceTick` (`p/0x1000` source samples per output
sample, `pitchFor` scaled by `kSpuNativeRate/outputRate`) must be written down as an equation together with the
row's stored rate, because the two derivations agree with each other by algebra and disagree with the render.

What is therefore needed to land §200.7: (1) write the Player's step law as one equation including the stored
rate, (2) derive the native root from that equation rather than from the key fold, (3) re-run the chroma
comparison with a ≤1 semitone gate. The comparison machinery exists (this round's opt-in `AKSEQ_N64_AB_WAV`
dump renders the native path to `<song>-native.wav` beside the PlayStation one).
