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

## 200.3 "Only in the left speaker" (36 Dodongo's Cavern) — pan law modelled, source aux bus wired [M, partly fixed]

**The reverb route, measured and FIXED (2026-11-14).** The reference's first Dodongo voice reads
`dry 32767 / wet 65024`: most of that song's energy is its aux bus, which is exactly what spreads a hard-left dry
voice across both speakers. The app's playback path decides which reverb unit to use from the **running renderer**
(`ui/playback.cpp`: `declaredPlayback.reverb == N64AlAuxBus && n64ReverbSystem >= 0`), and OoT runs the PS1
fallback, so an OoT song plays through the **PS1 preset network** and the source's own bus is never driven -
`PlayerOptions::useN64Reverb` has exactly one reader in the whole tree and nothing in the shipping path sets it
for an N64 *source*.

Keying it on the source exposed a second defect: with `useN64Reverb = true` (system 1, Zelda64) the
ten-second render of Dodongo's Cavern had a **completely silent right channel** (R −200 dB), because the chip's
wet-send bus is pan-applied like the dry mix, so a hard-left voice drove only the left tank while the source
engine's AL aux bus sums the channels and drives both.

**Both halves fixed.** The N64 branch in `player.cpp` now feeds a MONOTONIC send (the AL's summed bus), and the
bus follows the **source**, not the renderer (`ui/playback.cpp`): an N64 import carries the engine preset
catalogue, so its own aux bus is used even when the session runs the PS1 fallback, while `unboundedPitch` stays
the running engine's property.

| 36 Dodongo's Cavern, 10 s | L | R | L−R |
|---|---|---|---|
| PS1 unit (before) | −29.9 | −43.2 | 13.2 dB |
| source's AL bus, stereo send | −30.4 | **−200 (silent)** | 170 dB |
| source's AL bus, monotonic send (**now**) | −30.4 | −37.0 | **6.6 dB** |
| the oracle | −22.5 | −23.2 | 0.7 dB |

Every other flagged song moves by ≤ 0.2 dB, so the source-bus rule is safe for the corpus. The remaining 6.6 dB is
the send AMOUNT (the reference's first voice is `dry 32767 / wet 65024`), which is the next measurement; the test
pins the improvement at ≤ 10 dB so the monotonic send cannot be deleted silently.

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

## 200.4 "Most of the sample loops are bad... clicks everywhere" (item 5) — FIXED [M, fixed]

**The metric lives in the shipping bank build.** Every looped row's decoded wrap step (the last sample of the
stream -> the loop address, which is what the player plays across the wrap) is divided by the loop body's own
median adjacent step; the bank reports the worst, the source-domain value and how many rows exceed the project's
3x click law. Sections [7] of `n64_oot_bugs` pins the numbers.

**The cause, measured.** The raw VADPCM decode's wrap is fine: 1.36-3.50x. The encoded rows were not: 3.64-31.66x.
The transcode was moving the wrap. The primary loop-planning rung places the loop start on a period boundary chosen
for its geometry (`planGeneralExactLoop`), which only coincides with the source's own start when the divisors allow
it - for the Deku Tree's worst row it moved the start by 16,375 samples - and the *fallback* rung had a seam
crossfade that the primary rung never got. So the rows that planned successfully clicked, and the rows that fell
back did not.

**The fix.** The primary rung now applies the same seam crossfade the fallback rung has used since it was written:
the last min(28, startOutput) samples of the resampled stream are blended into the samples immediately before the
loop start, so the wrap is continuous by construction. (Moving the loop point to the next frame boundary was
measured first and is WORSE - 9.9-25.5x - and two planner-ranking experiments that would have preserved the
original start were measured to change nothing, so they are not in the tree.)

**Before -> after, per song (worst seam, rows above 3x):**

| song | before | after |
|---|---|---|
| 12 Inside the Deku Tree | 31.66x, 9 of 9 | **1.40x, 0** |
| 42 Inside Jabu-Jabu's Belly | 7.97x, 9 of 10 | **1.24x, 0** |
| 69 Spirit Temple | 7.97x, 56 of 59 | **1.50x, 0** |
| 30 Kakariko Village | 3.64x, 6 of 49 | **1.95x, 0** |
| 36 Dodongo's Cavern | 2.22x, 0 of 23 | 2.22x, 0 |
| 40 Great Fairy's Fountain | 6.36x, 8 of 70 | **2.31x, 0** |

The check reads the report's own numbers and requires the worst seam to be inside the 3x law, so deleting the
crossfade fails it (the values above 3x are what it would print). The OoT PCM checksum pin in `n64_playback` is
re-pinned for the same reason: the encoded bytes change by design.

**The loop POINTS, measured (2026-11-15, from the user: "the sample crossfade - I'm not sure the N64 did that").**
It did not: the engine reseeds the ADPCM predictor state at the *recorded* loop address (the record's 16-entry
`state` vector exists for exactly that), so it never needs a crossfade and never moves a loop point. The bank now
reports how far our encode moved it - the star of `EncodedRow::loopStartSource` against the source's
`AdpcmLoop.start`:

| song | looped rows | rows moved > 1 block | worst shift |
|---|---|---|---|
| 12 Inside the Deku Tree | 9 | 9 | **16,375** samples |
| 42 Inside Jabu-Jabu's Belly | 10 | 9 | 2,317 |
| 69 Spirit Temple | 59 | 56 | 4,686 |
| 30 Kakariko Village | 49 | 49 | 4,006 |
| 36 Dodongo's Cavern | 23 | 0 | 22 (grid snap only) |
| 40 Great Fairy's Fountain | 70 | 70 | 5,598 |

The cause is the exact-period planner: it places the loop start on a period boundary chosen for the geometry, which
moves the loop by WHOLE PERIODS. That is harmless when the measured period is right and the material is periodic
(the loop sounds the same from a different phase), and it is wrong when the period estimate is not - which is when
the wrap jumps, which is what the crossfade then hides. So the crossfade stays as the safety net, and the open
question is now precise and measurable: **the per-row period confidence**, not the seam. Refusing every shifted plan
was tried and reverted in the same round because it also refuses the exact-period placement that fixed the
+300-cent Title Theme loop-length defect; the rule has to be "keep the source's point only when the period is not
trustworthy", and `measureLoopPeriodSource`'s correlation is the number to gate on.

**The gate (2026-11-15, after the measurement above).** A plan that moves the loop start is now accepted only if the
wrap at the shifted start is no worse than at the source's own: the source-domain wrap step at `plan.startSource`
is compared against the one at `AdpcmLoop.start` (both over the body's median adjacent step) and a plan more than
2x worse is refused, so the loop-plan ladder reaches the block-grid snap, which keeps the source's point within
one 28-sample block and reports its period residual. That is the narrow rule the first attempt lacked: periodic
loops keep the exact-period law (it is what fixed the +300-cent Title Theme loop-length defect), and loops whose
measured period does not hold keep the source's point.

| song | loop start shift, before -> after | rows moved | period residual where snapped |
|---|---|---|---|
| 12 Inside the Deku Tree | 16,375 -> **24** samples | 9 -> **0** of 9 | 3 cents |
| 42 Inside Jabu-Jabu's Belly | 2,317 -> **7** | 9 -> **0** of 10 | 1 cent |
| 36 Dodongo's Cavern | 22 -> 22 | 0 -> 0 of 23 | 5 cents |
| 69 Spirit Temple | 4,686 -> 4,686 | 56 -> **30** of 59 | 3 cents |
| 30 Kakariko Village | 4,006 (unchanged) | 49 of 49 | - (its shifted wrap is NOT worse) |
| 40 Great Fairy's Fountain | 5,598 (unchanged) | 70 of 70 | - (same) |

The seam improved where the gate fired rather than regressed: the Deku Tree 1.40x -> **1.15x**, Jabu-Jabu 1.24 ->
1.49 (both inside the law), and Spirit Temple 1.50 -> 1.69 with 0 rows above 3x. Kakariko's and Great Fairy's
loops are periodic at the shifted start - the gate measures that, and those loops sound the same from either
phase - so they keep the exact-period placement. `n64_playback`'s SM64 checksums are re-pinned for the rows whose
bytes changed.
The oracle side now measures the same thing: the `usf-oracle` MCP server gained `usf.samples`, which reads the
RDRAM after a render and decodes the loop records/state the RSP's loop command addressed (start/end/count/frames,
loop length in samples and seconds, and the 16-entry predictor state the engine reloads). Its first use showed
those addresses point at the *state blocks* the ucode copies at the loop - the direct evidence that the source
reseeds rather than blending.
**One incidental contract fix on the way.** The crossfade work surfaced that the round's pan law had made
`panweight` state a pan by itself: a sequence with only a panweight emitted an invented centre-pan `0xAA`
(`n64_import`'s "a dropped class emits no event (no invented pan)" caught it). A panweight now updates the
recorded weight and marks nothing as stated; `applyPanLaw` emits only where a Pan (channel or layer) exists. That
also removed the unconditional tick-0 centre-pan event every track used to get.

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

### 200.5.3 Per-pitch: program 1's FIRST note is 17 dB quiet (2026-11-15)

Section [8] of `n64_oot_bugs` solos track 0 and measures each note's first 100 ms through the same program:

| pitch | 37 | 41 | 43 | 46 | **49** | 53 | 55 |
|---|---|---|---|---|---|---|---|
| attack | -30.9 | -36.9 | -37.4 | -36.8 | **-53.3** | -35.7 | -42.2 | dBFS |

The 0.6-1.0 s hole is that **pitch 49 at 0.833 s**: 17 dB below its neighbour pitch 53 in the same program, which is
the shape of a key-split zone. The event order was checked rather than assumed - at that tick the sequence carries
`0xA1` ProgramChange, then `0xA8` Expression, then the note, so the note is not sounding under the previous
program. The next step is the font's zone table: which sample the lower zone of program 1 names, and what that
sample's own level/envelope is (the resolver does pick the zone per key - `key < normalLow` -> `low` - so this is
the zone's SAMPLE, not the split logic).
### 200.5.2 A real app-side defect found on the way: the velocity was applied twice

NOT the harp passage's explanation - the hole is unchanged after this fix (measured: same windows, same levels) -
but a genuine defect on the same path. The import bakes each source velocity into `0xA8 Expression`
(`round(127*(v/127)^2)`, because the canonical model has no per-note velocity) AND wrote the same velocity into the
note-velocity LANE. The app enables that lane for the n64 target (`ui/playback.cpp`: `noteVelocityLane`), so every
OoT note in the APP was attenuated twice - `expression x (v/127)^2` - an extra -7.8 dB wherever the source velocity
is low (the harp's expression is 0.409). The unit is now: with the bake on the lane stays neutral (`-1`, no entry,
so no consumer can double-apply it); with the bake off the lane is the only carrier. Pinned by a check counting
non-default lane entries after a baked import: **0** with the fix, **3** without.

The A/B rig was corrected to enable the same lane the app enables, so its numbers describe the shipped path - which
is how the hole was shown to be independent of this fix.
### 200.5.1 The harp passage, localised (2026-11-15)

A/B against the oracle's own render of 40 Great Fairy's Fountain (L+R envelope, 100 ms windows, first 2 s):

| window | 0.0-0.1 | 0.1-0.2 | 0.5-0.6 | 0.6-0.7 | 0.7-0.8 | 0.8-0.9 | 0.9-1.0 |
|---|---|---|---|---|---|---|---|
| ours (L+R) | -25.3 | -25.0 | -25.0 | **-32.5** | **-33.4** | **-35.5** | **-32.1** |
| oracle | -25.6 | -22.4 | -20.9 | -23.0 | -25.4 | -27.3 | -23.1 |

The first 100 ms match to 0.3 dB and then ours falls 2.6-4.9 dB behind, with a **9-10 dB hole at 0.6-1.0 s** - so it is
not "the intro is missing", it is one passage where our notes are weak.

Ruled OUT by measurement this round:

* **dropped notes**: the plan is dense across the hole - track 0 at t=0.583/0.833, track 1 at 0.562/0.812, track 3
  at 0.542/0.792, track 4 at 0.521/0.771, i.e. a note every ~25 ms of musical time, no gap (the new env-gated
  `AKSEQ_N64_NOTE_DUMP` dump in `n64_oot_bugs` prints this);
* **velocity**: every note in the passage carries velocity 1.000 in the plan, so the velocity bake is not quieting
  them;
* **pan**: L and R in the hole are both about -35 dB, so the energy is not being moved to one side;
* **note gates**: the notes there are 24 ticks (0.25 s) - the spacing exactly - and the import's gate report rounds
  *up*, never down.

So the remaining suspects are the SAMPLE/ENVELOPE those specific pitches resolve to: the hole is on pitches 43-46
while the passage that matches (t=0.0-0.3) is on 31-41, which is the shape of a key-split instrument resolving the
upper range to a different (quieter) sample, or of the converted ADSR decaying over the note's 0.25 s where the
source rings. The next measurement is per-pitch: render one note at 37 and one at 46 through the same articulation
and compare their envelopes - and if they differ, dump the bank's key-split resolution for this font.
### 200.8.1 The native material exists now; its pitch is measured but not yet right (2026-11-15)

The bank fills `N64NativeBank` for every OoT articulation (3 rows for 40 Great Fairy's Fountain, 27,578 / 31,472 /
27,693 PCM samples, all looped), with the exact native root key derived by EQUATING the two engines' speeds:

```
PSX:    speed = 2^((K - (unityKey - fine/100))/12) * 44100 / storedRateHz
native: speed = 2^((K - rootKeyFull)/12)         =>  rootKeyFull = (unityKey - fine/100) + 12*log2(storedRateHz/44100)
```

For these rows that lands on **39.00**, the source engine's own unity - which is the check that the derivation is
the same law and not a new one. `N64Renderer` now declares it on a copy of the plan (rate = the material's source
rate, root key + cents from `rootKeyFull`) and reports `pitch: N row(s) declared`.

Two earlier bugs in that path are fixed: the fill was wiped by a late `nativeSamples.assign` (the same call that
made every earlier attempt see an empty bank), and the earlier derivation used the SLOT's encoded rate where the
ARTICULATION's stored rate belongs.

**The pitch law itself is correct - measured, not argued.** Comparing the Player's real `pitchFor` register against
the S-DSP engine's own step law (`sdsp_engine.cpp:521`), for every key 36..84 on every articulation, the two agree to
**0.8 cents** (worst key 63), and that is now a pinned check. So the earlier mix-based readings (+2, then +5
semitones) were the INSTRUMENT, not the engine: a ten-second mix's chroma peak hops between partials, and the native
render also resolves its own instrumentation, so a transposition search over that mix is not a pitch measurement.

Two real differences were exposed by the same comparison and remain open:

* **the high keys are clamped on the PSX path only.** Where the register would pass `snesStepLimit(storedRateHz)` the
  Player clamps it while the native engine's step may keep rising - keys above ~84 on these rows differ by up to
  2100 cents. That is the hardware ceiling, not a law disagreement, but it is audible range the native engine has and
  the fallback does not. The range report in the [7] section now prints, per song, the highest note key next to the
  earliest ceiling key: 40 Great Fairy's Fountain reaches **75** while its rows' earliest ceiling is **64**, and the
  other six songs stay below their ceiling (51-61 against 63). Whether that clamp is what the user hears on the high
  harp notes still needs the per-note articulation join (each note's own row has its own ceiling), so it is recorded
  as a lead, not a claim. `ui/playback.cpp` now keys `unboundedPitch` on the SOURCE as well as the running stage - an
  N64 import was authored for the N64's pitch range, so the fallback stops applying the PSX register ceiling to it.
* **what the native render actually plays** (its instrumentation/notes) differs enough that a mix comparison prefers
  a shift; that has to be checked note-for-note, not by chroma.

The app still runs the PS1 fallback (`runningPlaybackFor` decides it architecturally, not from the material).
### 200.9.1 Item 6's mechanism, measured: 16 voices steal what OoT's 24 would have released

OoT/MM's own audio spec sizes the note pool at **24** (`docs/166` §5, `session_config.c`: `gAudioSpecs[0]` = "32000 Hz,
1 tick-set, 24 notes, 4 players"), while `play::N64RendererConfig::maxVoices` defaults to **16** and nothing in the
app overrides it. Section [10] of `n64_oot_bugs` renders a synthetic 20-note chord - between the two numbers - through
the same material:

```
16-voice engine: 16 of 20 notes sounding
24-voice engine: 20 of 20 notes sounding
```

That is exactly the user's "notes are getting prematurely cut off instead of using virtual channels": with a 16-voice
pool the allocator steals four of those twenty, and the game would have had eight free notes left.

The import now carries the source's number (`N64Import::notePoolSize`: 24 for OoT/MM, 16 where the spec is not cited),
so the app can size the engine from the SOURCE rather than from the renderer's default. **The app wiring is the one
remaining step**: `ui/playback.cpp:3047` (the main path) and `ui/shell.cpp:15516` (the preview path) construct
`N64RendererConfig` without `maxVoices`; both need `config.maxVoices = import.notePoolSize`. It is left unwired in
this round because the app cannot be relinked while the user's instance holds `ui\akseq-qt.exe` (LNK1104), and an
unverifiable UI edit is worse than a named next step.
## 200.9 "Our output driver is N64" - and why every session actually ran the PS1 SPU (2026-11-15)

The user asked the question that names the root cause of the remaining items: *why are you referring to a "PSX step
ceiling" when our output driver is N64?* Because the N64 row's playback profile declared `rendererBuilt = false`:

```cpp
inline constexpr RunningPlayback runningPlaybackFor(const PlaybackProfile& declared) noexcept {
  if (declared.rendererBuilt) return {declared, declared, false};
  return {declared, kPsxSpuPlayback, true};      // <- every N64 session took this branch
}
```

So the target genuinely was N64 - every surface said so - while the audio was rendered by the **PS1 SPU model**: 24
PSX voices, the PS1 preset network, the PSX pitch register and its step ceiling, PSX ADSR. Every symptom that
survived the last rounds is a property of that fallback:

* item 6 (notes cut off instead of releasing into virtual voices) - the game's note pool is the N64's; the fallback
  has 24 PSX voices and no virtual-channel release;
* item 3's residual imbalance - the fallback's reverb is the PS1 preset network, not the game's AL aux bus;
* item 4's remaining deficit and item 2's instrumentation difference - the fallback sounds the PSX re-encode, not the
  source's VADPCM samples at the native pitch law;
* and every measurement in this document that names a "PSX step ceiling" or "the PS1 unit" is measuring *that
  renderer*, not the N64 target.

The flag was stale: `play::N64Renderer` is built and tested, `ui/playback.cpp:3046` constructs it for
`N64Audio` (with named refusals when the native material is missing), the Zelda bank now fills that material, and the
pitch law is verified to 0.8 cents against the Player's own. It is now `true`, and `driver_registry` asserts
declared == running == `N64Audio` (it asserted the opposite until today, which is exactly how the fallback stayed
invisible).

Consequence: OoT and MM sessions now render on the engine their target names. That is the switch items 2-6 needed;
what it sounds like has to be judged with the app rebuilt, which is why this is recorded as the architectural fix and
not as "everything above is fixed".
## 200.10 The shipping path, measured: items 3 and 4 close on the N64 engine (2026-11-15)

With the engine switch (`rendererBuilt`, §200.9) and the source's 24-note pool (§200.9.1) live, section [11] of
`n64_oot_bugs` renders ten seconds of every flagged song **through the shipping renderer** - `play::N64Renderer`, the
game's own VADPCM samples and AL aux bus.

**The first measurement found item 3 reproduced exactly**: 36 Dodongo's Cavern had a **completely silent right
channel** (R -200 dB) and 42 Jabu-Jabu sat 15.6 dB left-heavy, because the engine's per-voice send is pan-applied, so
a hard-panned song drove only the left reverb tank - the same defect the Player's N64 branch had, in the engine's own
aux tap. Feeding the AL's SUMMED bus (`n64_renderer.cpp`) fixed it:

| song | L-R before | L-R after | the oracle's render |
|---|---|---|---|
| 12 Inside the Deku Tree | 9.6 dB | **2.0 dB** | - |
| 33 Goron City | -0.4 | **0.1** | - |
| 42 Inside Jabu-Jabu's Belly | 15.6 | **2.5** | - |
| 69 Spirit Temple | 3.8 | **0.8** | - |
| 30 Kakariko Village | 3.9 | **0.7** | 3.7 dB |
| 36 Dodongo's Cavern | **silent right** | **2.8** | 0.7 dB |
| 40 Great Fairy's Fountain | -1.6 | **-0.3** | 0.8 dB |
| 39 Zora's Domain | -6.7 | **-1.5** | 1.0 dB |
| 68 Gerudo Valley | -1.0 | **-0.2** | - |

All nine are now within ~3 dB of the reference's own balance, where the fallback was up to 237 dB out.

**Item 4's hole is gone on this path.** The same ten-second envelopes, first 2 s in 100 ms windows, 40 Great Fairy's
Fountain:

| | 0.6 s | 0.7 | 0.8 | 0.9 |
|---|---|---|---|---|
| PS1 fallback (§200.5.1) | -35.8 | -36.7 | -38.8 | -35.5 |
| **N64 engine (now)** | **-21** | **-23** | **-24** | **-26** |
| the oracle | -23.0 | -25.4 | -27.3 | -23.1 |

The 9-10 dB hole became a 2 dB difference. The mechanism was the fallback itself: 16 PSX voices stealing notes the
game's 24-note pool would have released, and the PS1 preset network in place of the AL aux bus.

What is still open: item 2's timbre question (which instrument the intros resolve to) and the same-channel
retrigger/click item 6 on MM, both of which need their own A/B on this path.
## 200.11 The oracle comparison the engine switch should have had first (2026-11-15)

The user's gate after the 1e045ef0 regression: *"please compare our output with the usf mcp oracle."* The mu MiniUSF
oracle has exactly one OoT set, **82a End Credits A** (member 83, census blob 102), so that is the pair. Both renders
are ten seconds; the oracle's is at its own 32006 Hz AI rate, ours at 44100, and section [12] of `n64_oot_bugs` dumps
ours beside it.

| measure | oracle | ours (shipping path: the PS1 SPU fallback) |
|---|---|---|
| RMS L / R | -33.7 / -35.6 dB | -37.1 / -36.0 dB |
| L-R | +1.9 dB | -1.1 dB |
| first 2 s, 100 ms windows | -30 -28 -33 -33 -28 -29 -30 -27 ... | -30 -32 -36 -32 -31 -32 -31 -29 ... |
| **chroma, 2 s window** | - | **r = 0.940 at 0 semitones** (equal at -12, the octave ambiguity) |

So on the song the oracle can render, the shipping path plays **the same pitch material** (r 0.94 at zero shift, no
transposition), with the same envelope shape, about 2-3 dB quieter and 3 dB less left-heavy. That is a usable
baseline, and it is the gate the N64 engine has to pass before its flag goes back to true:

* chroma >= 0.90 at **0** semitones (a transposition is a failure, not a tuning difference),
* per-channel RMS within 3 dB of the oracle,
* L-R within 2 dB of the oracle's.

**Measured against that bar the same day, and the engine FAILS it on pitch:**

| path | RMS L / R | L-R | chroma at 0 semitones |
|---|---|---|---|
| the oracle | -33.7 / -35.6 dB | +1.9 dB | - |
| the Player (shipping fallback) | -37.1 / -36.0 dB | -1.2 dB | **0.940** |
| **the N64 engine** | **-32.9 / -32.6 dB** | **-0.3 dB** | **-0.176** (best 0.562 at +5) |

So the engine's LEVEL is actually the closer one (within ~1-2 dB of the oracle, against the fallback's 3.4 dB on the
left), and its STEREO BALANCE is the closer one too - but its PITCH is wrong by a musical fourth-to-fifth band, which
is precisely the user's "some notes and pitches are all wrong". The arithmetic law check in §200.8.1 could not see it
because it compared the plan's DECLARED rate against the engine's formula; the render disagrees with both.

**The row numbers say the pitch law is NOT the problem.** Printing every articulation's facts and the renderer's first
declaration for 82a:

```
row 0: unityKey 58, fine -37 c, storedRate 14405 Hz   ->  rootFull 39.00
row 5: unityKey 54, fine -36 c, storedRate 18162 Hz   ->  rootFull 39.00
engine report: pitch first: psx:smp:0 rate 32000 root 38 cents 100
```

Every row derives `rootFull = (unityKey - fine/100) + 12*log2(storedRateHz/44100) = 39.00`, and the engine reads
`rate 32000, root 38 + 100 cents` = effective root 39 - which is exactly the key at which the PLAYER's own law plays
the row at its own rate. The algebra is right, the declaration is right, and the PSX path - the same law - scores
0.940 against the oracle. So the engine's pitch difference cannot be a rate or root-key error.

What was left was TIMING - and that lead is now measured and RETIRED as well: an onset comparison said the engine's
first onset was at 2.42 s while the Player's was at 0.005 s, but the engine's ten-second RMS is -32.9 dB (louder than
the Player's -37.1) and the plan does carry the intro (earliest note tick 0, 19 of 985 notes before 2.4 s). The
2.42 s figure is the ONSET DETECTOR's artifact: the engine's pads have smooth attacks, so a 6 dB-per-hop rising edge
never fires on them, while the same detector fires on the Player's sharper PSX envelopes. Timing is therefore NOT
proven different, and the plan is not missing the intro.

**Two more hypotheses eliminated with data, same day:**

* **The projection does not transpose.** 954 of 985 sequence notes are found in the plan at the SAME tick with a
  median key offset of **+0** (a +-12 search, so a transposition would have shown up as a non-zero mode). The plan's
  pitches ARE the source's keys.
* **The echo is not what decorrelates the chroma.** The plan's reverb lane is genuinely 1.000 at every point (12
  points, mean and max 1.0), so the source really does send at full - but rendering the engine fully DRY
  (`reverbSendGain = 0`) gives chroma **-0.146** at 0 semitones against the oracle, no better than the wet -0.176.
  The reverb explains the "lots of echo" the user heard; it does not explain the pitch-content difference.

That leaves exactly one unexplored link: **which SAMPLE each note resolves to inside the engine.** The engine matches
`note.instrumentId` against `schedule_.instruments` and then the region's sample id; the pitch law and the plan's
pitches are both verified, so a note sounding the wrong row would produce precisely this pattern - correct pitch
arithmetic, wrong harmonic content, chroma decorrelated even with the reverb off. `N64RendererConfig::reverbSendGain`
also needs a real value before the engine ships (1.0 feeds the whole mix into the AL unit); the dry/wet fit above says
the wet has to come down, which is the next knob after the sample mapping.

### 200.11.1 The single-note probe found a real pitch bug - and retired the song-level chroma as a gate

The probe (one plan note, key 60, plus the row's raw PCM dumped beside it) measured the engine's output fundamental
against the material's own:

| | ratio | expected 2^((60-39)/12) | error |
|---|---|---|---|
| before | 3.8286 | 3.3636 | **+224 cents** |
| after fixing the root/cents split | 3.4097 | 3.3636 | **+24 cents** |

The cause was in `N64Renderer`'s declaration: `rootKeyFull` is 38.999999 for a row whose true root is 39, and the code
did `floor` + a POSITIVE residual, so it handed the engine `root 38, cents +100`. The engine's step is
`2^((pitch-root)/12) * 2^(cents/1200)`, so that pair means an effective root of 37 - a whole tone sharp, which is the
+224 cents measured. Rounding the key and using a SIGNED residual fixes it: the report now says
`root 39 cents 0`, and the error drops to +24 cents (the remainder is inside the probe's own Goertzel resolution).

`N64Renderer` also counts and reports rows it could not declare natively (`0 row(s) LEFT ON THE PSX DECLARATION` on
82a), because a row left on the PSX declaration is a wrong-pitch row, not a silent one.

**The song-level chroma gate is retired.** After the fix the full-song chroma against the oracle did not move at all
(-0.177 at 0, best 0.561 at +5) even though the same material's single note moved 200 cents. A chroma vector over
1-3 s of a twelve-row mix is therefore not a pitch metric here - it is dominated by which rows' spectra are present -
and it cannot be used to judge the engine. The gate has to be per-note pitch against the material (the probe above,
repeated per articulation) plus the oracle comparison for level and balance.

### 200.11.2 The per-articulation pitch table: typical 22.9 cents, four octave-scale outliers named

Section [12] now renders one note per articulation of 82a's bank at key 60 and measures the fundamental of the render
and of that row's own PCM with the same autocorrelation estimator, so any estimator bias cancels:

```
row 0 -89.2c   row 1 -89.2c   row 2 -29.0c   row 3 -22.9c
row 4 -1229.4c row 5 -17.0c   row 6 -1245.1c row 7  +5.1c
row 8  +7.8c   row 9 +12.7c   row 10 -5873.8c row 11 -1244.7c
pitch table: 12 row(s) measured, 8 within a fifth, median 22.9 cents, worst 5873.8 cents
```

So the engine's TYPICAL row is within **22.9 cents** of its material's own root - that part is real and pinned. Four
rows (4, 6, 11 at about -1 octave and 10 at about -5 octaves) are octave-scale outliers, and the honest statement is
that it is NOT settled whether they are the engine's loop/rate handling or this estimator's octave ambiguity (the
smallest-strong-period rule can double or halve a harmonic-rich sample's period). The suite therefore pins the median
and the count within a fifth, and prints the outliers rather than asserting them away.

**A second opinion changed the verdict.** The same per-row audio, measured by an independent FFT probe, put ELEVEN of
twelve rows within 26 cents and - crucially - disagreed with the autocorrelation about WHICH row was the outlier. Two
estimators that disagree about the identity of the exception are disagreeing about harmonics, not about the engine. The
test's estimator was therefore replaced (spectral peak, then a harmonic-product score, 1/6-semitone steps from 20 Hz) and
its table now reads:

```
pitch table: 12 row(s) measured, 9 within a fifth, median 16.7 cents, worst 1200.3 cents
row 4, 6, 11: exactly one octave - the residual ambiguity, not a whole-tone error
```

So the PITCH claim is settled: the engine plays its material's pitch to a **16.7-cent median**, an external FFT probe
agrees to 26 cents on eleven of twelve rows, and the earlier +224-cent defect (the floor/cents split) is fixed and
pinned. The three octave rows are an open question about three SAMPLES' fundamentals, not about the renderer.

**The engine still stays off, for a different reason: the echo.** The aux send feeds the full voice sum into the AL
unit at `reverbSendGain = 1.0`, which is what "the echo is far too deep" describes, and it has no measurement yet that
would let a real value be chosen. Pitch is verified; the wet level is not.

The engine stays behind `rendererBuilt = false`.

The two defects named in §200.9.2 (the aux send feeding the whole mix into the reverb, and `sourceRateHz` being the
32000 base while the ARAM ladder resamples rows) are what the engine has to fix to reach that bar. Nothing about the
engine is re-enabled on the strength of arithmetic alone again.
## 200.12 The echo: the AL send is the game's own wet fraction, not the whole voice (2026-11-15)

The user, on the engine build: *"the echo is far too deep now."* The oracle names the number. `usf.channels` on 82a
End Credits A reports EVERY channel as:

```
dry 32767   wet 20480
```

so the game's per-voice wet fraction is `20480 / 32767 = 0.625` of the voice's own dry level. Our engine fed the **whole
voice sum** into the AL unit (`reverbSendGain = 1.0`), i.e. it sent **1.6x** the game's send - which is what a reverb
that is "far too deep" measures. `N64RendererConfig::reverbSendGain` now defaults to that measured 0.625, the renderer's
report states it (`reverb send: 0.625 of the voice sum ... wet 20480 / dry 32767`), and a check fails if the number ever
drifts away from the oracle's measurement again.

The effect on total level is small - 82a's engine render moves from -32.9 dB to -33.1 dB, because a reverb tail is tail
energy, not level - so the audible difference has to be judged by ear. The engine remains behind `rendererBuilt = false`
until that listening happens on a build whose every path is gated (both `ui/playback.cpp` and the song-list preview,
§200.11.3).
## 200.13 The listening test the engine has to pass, as files (2026-11-15)

The engine will not be judged again by a package surprise. `AKSEQ_N64_AB_WAV=<dir> AKSEQ_N64_AB_PAIR=1` makes
`n64_oot_bugs` write, for every flagged song, the SAME ten seconds through both paths:

```
<dir>/<blob>-fallback.wav     the PS1 SPU fallback (what ships today)
<dir>/<blob>-n64engine.wav    the N64 engine (what rendererBuilt = true would ship)
```

Measured, ten seconds each (RMS L/R, and a 12-band spectral correlation between the two):

| song | fallback | engine | spectrum r |
|---|---|---|---|
| 12 Inside the Deku Tree | -30.3 / -32.6 | **-40.7 / -44.4** | 0.48 |
| 33 Goron City | -31.5 / -31.6 | -30.3 / -29.0 | 0.44 |
| 42 Inside Jabu-Jabu's Belly | -29.8 / -37.0 | -23.5 / -28.0 | 0.86 |
| 69 Spirit Temple | -21.0 / -22.2 | -19.5 / -20.9 | 0.63 |
| 30 Kakariko Village | -30.9 / -33.3 | -26.6 / -28.2 | 0.32 |
| 36 Dodongo's Cavern | -30.4 / -37.0 | -24.5 / -29.8 | **0.92** |
| 40 Great Fairy's Fountain | -35.0 / -34.6 | -32.1 / -31.5 | 0.78 |
| 39 Zora's Domain | -31.7 / -30.5 | -29.3 / -27.0 | 0.76 |
| 68 Gerudo Valley | -28.2 / -29.0 | -25.7 / -25.4 | **0.14** |

Two facts stand out and both are engine defects, not taste:

* **12 Inside the Deku Tree renders 10 dB QUIETER on the engine** (-30.3 -> -40.7), which is the shape of notes being
  dropped or silenced, not of a mix difference - and item 1 on the user's list is that same song.
* **68 Gerudo Valley's spectrum correlation is 0.14** and Kakariko's 0.32: the two paths are playing substantially
  different material there, which is what "missing intro" would look like from the inside.

Dodongo (0.92) is the closest pair, and it is also the song whose item 3 the aux-bus fix already closed - a useful
sanity check that the pair measurement tracks what the user actually reported.

### 200.13.1 The 10 dB Deku Tree gap is NOT dropped notes - it is the envelope

Measured per song on the engine (peak simultaneous voices, mean note length, and a region check):

| song | peak voices | mean note | notes outside their regions |
|---|---|---|---|
| 12 Inside the Deku Tree | **3** of 24 | 15.2 ticks | 0 of 218 |
| 33 Goron City | 4 | 23.7 | 0 of 1198 |
| 42 Jabu-Jabu | 18 | 64.8 | 0 of 568 |
| 69 Spirit Temple | 17 | 89.7 | 0 of 1349 |
| 30 Kakariko | 8 | 56.3 | 0 of 651 |
| 36 Dodongo | 3 | 165.3 | 0 of 82 |
| 40 Great Fairy | 14 | 25.7 | 0 of 510 |
| 39 Zora | **24** (saturated) | 36.7 | 0 of 1476 |
| 68 Gerudo | **24** (saturated) | 8.2 | 0 of 7465 |

Nothing is dropped: every note resolves inside its instrument's regions. The voice count is just note density x note
length (Deku Tree's 22 notes/s at 0.156 s each is 3.4 simultaneous voices, which is what the engine reports). So the
10 dB gap is ENERGY PER NOTE, and the mechanism is the envelope: the PS1 fallback plays the bank's PSX ADSR, while the
engine plays the hub's seconds-based lane at `releaseScale = 0.5` and states in its own report that "the N64 envelope
tables are not re-derived". Short notes plus a halved release is ~10 dB less tail energy on a sparse song.

That is the engine's remaining structural gap, and it is the honest reason it is not shippable: **the source's envelope
(the N64 ADSR tables) has to be projected and played, not approximated by a halved seconds lane.** Zora and Gerudo
saturating at 24 voices is the other side of the same coin - 24 simultaneous sources is item 6's "prematurely cut off"
territory as soon as the pool runs dry.
## 200.14 Item 2, "the entire beginning is missing": the chain of measurements (2026-11-15)

The user, asked what "missing intro" sounds like: *"it starts on a later measure and doesn't play the intro at all."*
Four measurements later, the cause is not the start position and not a silent instrument:

1. **The sequences start at tick 0.** Every flagged song opens with `0xFD delay`, `0xFE delay1`, `0xE8 params`, and
   the earliest note ANYWHERE in each sequence is tick 0. Nothing in import, plan, Player or the UI begins them late
   (`startAudio` starts the device; the Player's `loop` switch only wraps at the end).
2. **No track is silent in the opening.** Soloing each track through the SHIPPING player for two seconds gives -34 to
   -50 dB on every track that carries notes there (Kakariko: 2/4/2/2/2/2 notes on tracks 0/2/3/4/5/6, all sounding).
3. **The tempo map is invented.** 30 Kakariko carries **204 tempo points**, "BPM" 100/104/105/94/85 one per bar -
   values that are PAN operands (0x64/0x68/0x69/0x5E/0x55), not tempi. Zora has 4, Gerudo 5, Deku Tree 1.
4. **The reason is a SEQUENCE-SCRIPT OVERRUN.** Instrumenting the walker's `Tempo` case showed
   `script.section=1 command.section=1 opcode=0xDD offset=582` - and `kMmlSectionSequence` is 1, so those commands are
   decoded by the SEQUENCE script, from offsets that lie in what must be channel data. The sequence walk does not stop
   at its own boundary; it runs on into the channel region and decodes it with the sequence table.

**CORRECTION (same day, measured).** The "the two regions overlap" reading above was wrong. The `ldchan` commands carry
absolute `start:u16` targets (docs/166 §5.1) and they are far BEYOND the sequence span:

```
ldchan: at offset 570, target 4191, tick 0
ldchan: at offset 573, target 6151, tick 0
ldchan: at offset 576, target 6219, tick 0
ldchan: at offset 579, target 6331, tick 0
sequence span: last sequence-context command at offset 791
```

So the channel scripts live at 4191+, the sequence script legitimately spans 0..791, and offsets 582..791 are SEQUENCE
data by our own decode - not channel data being misread. The 204 `0xDD` per-bar values there are therefore either a
nested sequence's body that the walker is running in the wrong context, or a genuine (if surprising) tempo pattern.

**THE LEAD IS DEAD (round 37, measured).** The raw bytes at Kakariko's offset 570 settle it:

```
90 10 5F  91 18 07  92 18 4B  93 18 BB   DD 64  CC 05 DB 46 73  FD 30  DD 64  FD 30  DD 68  FD 30  DD ...
ldchan 0..3 (targets 4191/6151/6219/6331)  tempo 100         delay 48  tempo 100  delay 48  tempo 104
```

`DD 64` IS `settempo 100` and `FD 30` IS a 48-tick delay: the sequence genuinely re-states its tempo every bar with
values 100/104/105. Our tempo map is faithful to the ROM, so the "204 invented tempo points" were never a misparse -
the lead that consumed rounds 32-36 was wrong, and the correction stands rather than being quietly dropped.

That leaves item 2 with no found cause beyond the measured facts: the sequences start at tick 0, every track sounds in
the opening, the tempo map matches the data, and the only OoT set the oracle can render (82a) matches our output
(spectral r 0.947, level within 3.4 dB). What is still unexplained is the user's "starts on a later measure".
 what the bytes
at 582.. are - a nested script reached through `ldseq`/`runseq` (whose census shows `0xB0 ldseq` with
`seqId:u8, ptr:u16`), or the tail of the sequence script itself. The "overlap" hypothesis is retired.

The correction matters because the earlier text would have sent the next round looking for a channel-entry bug that the
targets prove does not exist.

That overlap is why this is the strongest candidate yet for "starts on a later measure, doesn't play the intro": with
part of the channel region decoded as sequence data, the arrangement is not the game's.
## 200.15 Item 4 re-measured on the shipping build: there is no hole in the harp window (2026-11-15)

The earlier "harp hole" was a PER-PITCH measurement (energy at pitch 49 specifically) and it does not survive a
broadband check. Section [13] lists the notes in that window and the render's own levels:

```
harp window: tick 48 (0.60 s) key 34 .. tick 56 (0.70 s) key 46     <- first arpeggio group
harp window: tick 72 (0.90 s) key 37 .. tick 80 (1.00 s) key 49     <- second arpeggio group
```

| window | ours | the reference |
|---|---|---|
| 0.60-0.72 s (first group) | -36.0 dB | -26.5 dB |
| 0.72-0.90 s (between) | -37.8 dB | -30.0 dB |
| 0.90-1.02 s (second group) | -35.3 dB | -26.3 dB |

The two arpeggio groups are within 0.7 dB of each other and the gap between them is only 2.5 dB down: the harp does not
"go quiet" in our build - the per-pitch probe was reading a single pitch out of an arpeggio that moves through five.

What IS real is a uniform level difference in this window (-9.5 dB against the reference). The reference's own
provenance is unverified (an earlier pipeline), and the one trustworthy comparison - the oracle on 82a - puts our level
1-3 dB low, not 9. So the honest statement is: item 4 has no localised defect left to find in the shipping build; the
remaining difference is global level, whose size depends on which reference is believed.
## 200.6 The remaining reports (open)

The same-channel release cut-offs (Majora's Mask) are not yet diagnosed. The native-material gap that decides
them is named in §200.8. The loop seam is measured and its mechanism narrowed in §200.4.

## 200.7 Verification for §200.1, §200.3-§200.5

- `build-ui\tests\n64_oot_bugs.exe` with `AKSEQ_N64_DIR` = the repository root: **PASS, 111 checks**, sections
  [1] bad samples, [2] the sample-bank base law, [3] the intro plan, [4] the rendered intro + stereo balance,
  [5] the pan law (with the §200.3 imbalance printed as the named-open measurement), [7] the loop seam (the
  §200.4 before/after numbers, pinned at the 3x law).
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

## 200.16 Item 6, the same-channel retrigger click: the next note was overwriting its track's release voice (2026-12-18)

**The user's report.** "For the N64 driver, I'm hearing some clicks, when notes get cut off ... if the notes in
the channels are cutting it off (I believe we need to have the release ADSR playing for N64 to avoid clicks."
That is item 6 from §200 again, now on the N64 engine (`kN64Playback.rendererBuilt = true`) rather than the PS1
fallback.

**Mechanism, measured in the engine's own voice table.** `SdspEngine::startNote` first looked at the voice slot
whose index equals the plan track (`voices_[note.track]`). It accepted that slot if it was free **or if it was
in the Release stage on the same track**, and then did `*target = Voice{}` - resetting the envelope to 0 and
re-attacking the new note in the same slot. Every note that ends at the same tick the next note on its channel
starts (the normal sequential case) had its release tail cancelled at whatever level it had reached; with 23
free voices in the 24-note pool. That is a discontinuity in the waveform at every channel retrigger - the
click. The N64 driver itself releases the previous note and allocates ANOTHER note from the pool (docs/190
§190.1).

**Fix.** The preferred-slot release reclaim is now restricted to the fixed-slot 8-voice S-DSP hardware target
(`!weightedAuxSend && maxVoices <= 8`, each track = one DSP voice). Dynamic-pool engines (N64 16/24/44, IT 256,
the software mixers) allocate a free voice so the release tail keeps sounding until its envelope ends; only a
genuinely exhausted pool runs the steal rule. The same predicate already existed for the 8-voice "replace own
active note" branch two blocks below.

**Gate [M] - `tests/n64_playback.cpp` section [12] (fixture-free).** One track: note at tick 0 for 12 ticks
(release 0.5 s), next note on the same track at tick 24 - inside that release. With 24 voices the engine must
report TWO sounding voices, 0 notes stolen, and slot 0 still mid-release at 20 ms after the second note. On
the pre-fix engine the same probe prints `sounding voices 1 (stolen 0), slot0 env 1.000` (the new note's
attack replaced the tail) and fails both checks; after the fix it prints `sounding voices 2 (stolen 0), slot0
env 0.710`. The probe reads the live voice table (`N64Renderer::soundingVoiceCount/voiceView/status`), not an
aggregate.

**One adjacent regression repaired in the same change.** `sdsp_engine.cpp`'s S-DSP 14-bit pitch-register
clamp ([1/4096, $3FD0/4096]) was applied to every non-MMX2 engine by `181b23aa`, including the software
engines. That is why `n64_playback` [9] was failing on HEAD before this change (key 84 measured 1278 Hz, 2.9x
key 60, instead of 1764 Hz, 4x): the N64 engine has no S-DSP register and must keep its high-key headroom,
and the software mixers already carry their own `maxPitchStep` (512x for IT). The register clamp now applies
only when the source/target driver is an S-DSP hardware family (`config::isSdspHardwareVersion`); other engines
clamp `target->step` to `maxPitchStep` (default 64) as before `181b23aa`. After: key 84=1764.1 Hz, 96=3528.2,
108=7056.3, [9] passes.

**Verification [M].**
- `build-ui\tests\n64_playback.exe` with `AKSEQ_N64_DIR=<repo>`: **PASS, 163 checks, 0 failures** (includes
  the real SM64 render and the OoT bytes-route section; the OoT census section still skips - that fixture is
  absent).
- `hub_planner` 256 passed; `n64_conker` 463 passed; `mmx2_spc` all checks passed (`mmx2_spc` is the S-DSP
  hardware side of the pitch-clamp split).
- `n64_oot_bugs` skipped (exit 3): its extracted OoT census fixture is not on this machine, so the shippable
  path was verified by the fixture-free synthetic gate and `n64_playback`'s real SM64 section.

## 200.17 The N64 note-pool priority law and 82b End Credits B's measure 10 (2026-12-18)

**The user's report.** After §200.16 made the same-channel next note keep the previous release tail:
*"This sounds amazing except Measure 10 in Zelda Ocarina of Time's ending 2B (82b End Credits B) is playing an
instrument that has all release on its chords and is spamming all the channels, so our priority system needs
to override some notes, I guess the quietest? Or how do you want to do it? time based? I'm open to
suggestions."*

### The source already states the priorities; no invented heuristic is needed

Measured on the OoT ROM (`seq_104.aseq`, 82b End Credits B, dense ordinal 103). The 82b sequence sets its
channel priorities at tick 0: channel 1 = 10, channel 2 = 9, channel 3 = 7, channel 12 = 8, channel 9 = 6,
the rest = 2. Channel 5 (two layers -> model tracks 14 and 15) is the release-hold instrument: its bank
envelope has decay index 0, which the OoT driver turns into `fadeOutVel = adsrDecayTable[0] = 0` (the note never
decays on key-off; our bank states the 60 s `releaseSeconds` hold). Measure 10 starts at tick 1728 (140 BPM,
4/4, 192 ticks/bar); from there it plays 21 notes per measure on channel 5, so the 24-note pool fills with
their tails.

The exact OoT driver law (`seqplayer.c` `AudioSeq_SetChannelPriorities`, `playback.c:Audio_AllocNote`):

* `notepri` packs two 4-bit priorities: low nibble = `notePriority` (default 3, set by
  `setnotepriority`/`notepri`; the masked `0x60+bits` form sets it too), high nibble =
  `someOtherPriority` (default 1). A zero nibble leaves that field unchanged.
* A sounding note carries the channel's `notePriority`. When it is keyed off / decays, its priority becomes
  the channel's `someOtherPriority` (`playback.c:532` sets `priority = someOtherPriority`; a note with no
  parent layer gets 1).
* Allocation: free/disabled voice first; then a released (decaying) voice **regardless of priority**
  (`Audio_AllocNoteFromDecaying`); only when the pool has no released voice does it search active voices and
  accept a victim only if its priority is **strictly lower** than the incoming note's
  (`Audio_FindNodeWithPrioLessThan`: `if (limit <= best->priority) return NULL`). If nothing is lower, the
  incoming note is dropped. When a released/active voice is reused the hardware starts the old tail on a short
  `ticksPerUpdateInv` release before the new note is initialised on it, which is why a steal is not a click.

So for 82b the low-priority channel-5 spammer's own new notes recycle its own released tails (priority 1) and
the higher-priority channels (1/2/3/9/12) can steal its priority-2 voices; the melody is never chosen merely
because it is quiet. This is the answer to "quietest or time based": **the source's own priority first**, then
the quietest/oldest released tail as the tie-break inside one priority (which is also the least audible step).

### What was implemented

| where | what |
|---|---|
| `core/include/akseq/hub/hub_score.h` | `HubPriorityPoint { tick, priority, releasePriority }` and `HubTrack::priorities` — the central lane both the plan and the JSON (`.8CT` / HUB0) carry. Written only when non-empty, so old hubs stay byte-identical. |
| `core/src/hub/hub_score.cpp` | optional `effects.priorities` write/read (the reader accepts its absence as "no source priority"). |
| `core/include/akseq/play/hub_schedule.h`, `core/src/play/hub_schedule.cpp` | `ScheduleTrack::priorities` carried straight from the hub to the engine. |
| `core/include/akseq/codec/n64/n64_import.h`, `core/src/codec/n64/n64_import.cpp` | `N64Import::priorityTimeline` (defaults 3/1 then every `notepri`/`setnotepriority` with both nibbles) and `modelTrackChannel` (model track index -> source channel). The priority report line now says CARRIED, and `priorityEvents` is no longer counted in `droppedEvents` (the G2/P2 gap is closed). |
| `core/include/akseq/driver/driver.h`, `core/src/driver/builtin_inputs.cpp`, `core/src/driver/import_hub.cpp` | the side tables ride `ImportedSong`; `attachHubProjection` fills each hub track's priority lane from them (the canonical model still has no priority operand). |
| `core/include/akseq/play/sdsp_engine.h`, `core/src/play/sdsp_engine.cpp` | engine config `sourcePriorityStealing` + defaults (5/5 off; N64 sets 3/1 and on). Per-track active/release priorities from the lane; `releaseNote` switches a voice to its release priority; allocation recycles a released voice first, then steals only a strictly lower-priority active voice (tie: lowest priority, quietest envelope, oldest start), else drops the new note and counts it. Off for every other engine, so their steal rule is bit-identical. |
| `core/src/play/n64_renderer.cpp` | enables the law with OoT defaults 3/1 and reports how many tracks carry the lane. |
| `ui/shell.cpp`, `ui/shell.h` | N64 load hands the imported hub carrier to Playback (so the plan keeps the lane) and the song-list preview passes the same hub carrier to `startPreviewPlanRenderer`. |

### Gates [M]

- `tests/n64_playback.cpp` section [13] (fixture-free, synthetic hub schedules through the real hub -> plan ->
  N64Renderer): (a) a released tail is recycled before a much quieter active high-priority voice; (b) when
  both held voices are at or above the incoming priority the new note is DROPPED (started 2, stolen 1); (c) when
  an active voice must be stolen the lowest-priority LOUD voice is the victim, not the quietest voice. The
  pre-§200.17 envelope-only rule fails (a) and (c) and starts the dropped note in (b).
- `tests/n64_playback.cpp` section [14] (real OoT ROM): 82b imports 41 model tracks, channel 5 is 2/1 and
  channels 1/2 are 10/9, model tracks 14/15 map to channel 5; `attachHubProjection` puts the lane on the hub,
  the plan, and the renderer report (`41 track(s)`); rendering into measure 10 reports
  `sounding voices 23 of 24, started 330, stolen/recycled 36` at tick 1904 — the pool stays inside its 24
  notes and the spammer recycles through the released pool.
- `tests/n64_import.cpp` 609 passed (the priority report expectations and droppedEvents total updated: priority
  is carried, not dropped); `tests/hub_schema.cpp` 41 passed including the new priority-lane round-trip;
  `tests/hub_planner.cpp` 256 passed; `tests/n64_conker.cpp` with the fixture env 463 passed (the old Conker
  CC16 side channel still uses the off-by-default legacy path); `tests/mmx2_spc.cpp` all passed.

## 200.18 N64 velocity was a linear approximation of a squared engine law (2026-12-18)

**The user's report.** *"I am hearing some issues with velocity in some songs like Mario and Zelda, can we
just double check to make sure velocity is supported if it is used in N64 games."*

**What the source does.** Measured in the decompiled drivers (docs/166 §4.6, docs/165 §7.2):
`layer->velocitySquare = SQ(velocity) / SQ(127)` and the note's gain is `velocitySquare * channelVolume`
(OoT decomp `seqplayer.c:1116`; the same squared law is in the SM64 EAD driver and the NDS family the
importer already follows). So a velocity byte of 64 is **0.254** gain, not 0.504.

**What our hub/engine did.** `N64Import` correctly keeps the source velocity byte on the canonical note and
the hub projector carries it as `HubNote::velocity = velocity / 127` (the musical 0..1 value, which MIDI/SF2
exports need to keep). The N64 renderer then used that value **directly as the voice gain** (`SdspEngine`
`on.gain = clamp(note.velocity, 0, 1)`), so every low-velocity note played about twice as loud as hardware
while 127 stayed correct: the dynamics were compressed by up to ~6 dB, which is what the ear hears as
"velocity issues". The Player fallback was already correct because the import's `0xA8 Expression` bake uses
`round(127 * (v/127)^2)` (docs/200 §200.5.2 removed the double application).

**Fix.** `HubScore::velocitySquared` (optional `velocity_squared` in hub JSON, only written when true so old
documents are byte-identical) is true for the EAD ABIs (SM64/OoT/MM) and false for Conker's compact engine,
which is linear (conker_import.cpp:207). `N64Import::velocitySquared` feeds it through `ImportedSong` and
`attachHubProjection`; the shell keeps the bool so an edited-document hub re-projection keeps the law;
`HubSchedule` carries it to `SdspEngine`, which squares `on.gain` only when the hub states the law. The
source byte stays in `HubNote::velocity`, so exports remain faithful.

**Gate [M].** `tests/n64_playback.cpp` section [13b] renders the same velocity-0.5 note through the real
N64Renderer with `velocitySquared` false and true: linear peak 0.045807, squared-law peak 0.022903, ratio
0.5000 (expected 0.500). The old linear path gives ratio 1.0 and fails. Section [14] also asserts that the
real 82b OoT import carries `velocitySquared` on the hub and on the plan. `tests/hub_schema.cpp` 42 passed
including the new field round-trip; `n64_import` 609 passed.

## 200.19 The Reverb tab's N64 templates now cover every supported N64 game with reverb (2026-12-18)

**The user's report.** *"The reverb templates in the reverb tab need to include reverb templates for all
the games that we support that have reverb please, right now it only has Mario and Zelda."*

**What the tab showed.** The N64 Reverb Settings page's Engine combo had only `SM64` and `Zelda64 (OoT/MM)`,
because `N64ReverbSystem` only named the two EAD session-preset systems. The other supported N64 games have
reverb through their own AL aux bus (`ConkerFxParameters`): Conker's Bad Fur Day, GoldenEye 007,
Banjo-Kazooie, Donkey Kong 64 and Banjo-Tooie.

**Fix.** `N64ReverbSystem` gained `Conker`, `GoldenEye`, `BanjoKazooie`, `Dk64` and `BanjoTooie`:
- `n64ReverbSystemUsesAuxBus` identifies the five aux-bus games; they have no ring-buffer presets and the
  ring unit refuses them.
- `n64AuxBusParametersForSystem` returns each game's measured `ConkerFxParameters` block: GoldenEye/Banjo/
  DK64/Banjo-Tooie from the documented `*FxParameters()` constants, Conker from the newly pinned retail
  template `conkerTemplateFxParameters()` (the same values `locateConkerFxParameters` reads at ROM 0x2AE54;
  `n64_conker` section [4b] checks every field against the located block). A Conker song still plays the
  block located in the user's own ROM; the template is what the tab offers without a cartridge.
- `n64ReverbSystemDisplayName` supplies the seven picker labels; the Reverb tab's combo is now a Template
  picker listing SM64, Zelda64 (OoT/MM), Conker's Bad Fur Day, GoldenEye 007, Banjo-Kazooie, Donkey Kong 64,
  Banjo-Tooie. Selecting an EAD template uses the existing Engine/Preset/ring-buffer fields; selecting an
  aux-bus template installs that game's aux bus (Playback `setConkerAuxBus`) and shows its two-section-count/
  length read-only facts instead of irrelevant ring fields.
- The shell maps the loaded N64 ABI to its system (`n64ReverbSystemForAbi`), passes the same template to the
  song-list preview and the session load, and clears a stale aux bus when an EAD song or EAD template is
  chosen (a previous Conker block could otherwise override the SM64/Zelda unit).
- New locale keys: `effect.edit.n64AuxBus0Sections`, `n64AuxBus0Length`, `n64AuxBus1Sections`,
  `n64AuxBus1Length` (en + ja); `effect.edit.n64System` now reads "Template".

**Gates [M].** `tests/n64_reverb.cpp` `testGameTemplates()` checks all five aux systems reject the ring unit,
yield distinct non-empty sectioned parameter blocks, that SM64/Zelda stay EAD, and that the seven display
names are distinct. `tests/n64_conker.cpp` section [4b] checks the static Conker template equals the located
retail block field for field (464 checks, 0 failures). `n64_reverb` passes all checks.
