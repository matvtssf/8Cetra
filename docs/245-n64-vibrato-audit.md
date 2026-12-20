# 245 — N64 vibrato / pitch-LFO audit: Gerudo Valley's vibrato and the missing Vibrato tab

**Date:** 2026-12-20 · **Status:** OoT/MM/SM64 sequence vibrato carried; compact-family instrument vibrato
measured and left open (§245.5).

The owner, in two messages:

> "Can you audit the N64 drivers to ensure vibrato or pitch LFO is supported? Gerudo valley in the game
> sounds like it has vibrato but it sounds like we're not using it"

and, after the first build played it:

> "Gerudo valley has vibrato now but I don't see a tab for it, is the vibrato set in the instrument or is
> it in the sequence? If it's in the sequence we need a tab for it in the sequencer tab. If it's in the
> instrument then we need vibrato settings in the instrument tab"

**The answer for Gerudo Valley: it is in the SEQUENCE** — a channel-scope command (`0xD8 vibdepth`) in
Ocarina of Time sequence 94 (the app's member 68, blob `seq_95.aseq`). The instrument carries none of it.
So the Vibrato tab belongs to the sequencer's Effect Rack, and it is what this round made appear (§245.3).

---

## 245.1 Where the vibrato lives — measured on the user's OoT (Rev A) ROM

`psfinfo --n64-import <rom> 94` with a per-channel command dump (the probe read the decoded `MmlCommand`s):

* **32 vibrato commands, every one `0xD8 vibdepth`** — channel 0: 24 sites, ticks 2196..7362;
  channel 1: 8 sites, ticks 6720..7362. Operands are **0 or 3**.
* **No `0xD7 vibfreq`** -> the channel's rate stays at the driver's initial `0x800`
  (OoT `seqplayer.c` channel init; `vib->rate = 0x800`). At the fixed tick-call clock
  (179.5 calls/s = `maxTempo 10770 / 60`, docs/166 §4.3) that is **5.609375 Hz**.
* No `0xE3 vibdelay`, no `0xE1`/`0xE2` gradients, no `0xEC vibreset`.
* depth byte 3 -> internal depth 24 -> `d = 1 + 24/4096`, and the OoT law
  (`effects.c Audio_GetVibratoFreqScale`) makes the frequency multiplier swing between `d` and `1/d`
  about the note: **peak-to-peak = 2400·log2(1 + 3/512) = 20.23 cents**.
* The pattern: a long note starts with `vibdepth 0`, **12 ticks later `vibdepth 3` turns vibrato on**,
  and the next note's onset writes 0 again (e.g. ch0 ticks 2196:0, 2244:3, 2388:0, 2436:3, ...).

**Corpus census** (every sequence of the three EAD AudioSeq ABIs, every decoded vibrato site):

| game | sequences with vibrato | vibrato sites | commands used | depth byte range |
|---|---|---|---|---|
| OoT (109 real sequences) | 47 | **2,839** | `0xD8` only | 0..8 (0×985, 1×570, 2×591, 3×481, 4×138, 5×68, 6×4, 7×1, 8×1) |
| MM (123) | 63 | **2,188** | `0xD8` only | 0..9 (0×795, 1×321, 2×425, 3×431, 4×133, 5×69, 6×7, 7×2, 8×1, 9×4) |
| SM64 (35) | 1 (seq 12) | **81** | `0xD8` only | 0..9 (0×20, 1×10, 2×12, 3×8, 4×17, 5×2, 6×7, 7×4, 9×1) |

So the whole music corpus uses **only the depth command at the default rate**: no `vibfreq`, delay,
gradient or reset site exists in it. The full command set is nevertheless mapped (§245.3).

---

## 245.2 Before this round: counted and dropped

`n64_import.cpp` counted the vibrato kinds into `stats.vibratoEvents` and its report line read
"counted and not converted ... OoT/MM's unit law is unstated". Nothing was written to the model and
nothing reached the hub; the N64 target (`N64Renderer` -> `SdspEngine`) reads `ScheduleTrack::vibratos`
and saw an empty lane, so the note played flat. The EffectRack's Vibrato row is `inUse` only from the
model's `0xB4`/`0xB5` events (`effectRack`, `effect_lanes.cpp`), so there was **no tab** either.

The unit law was in the decompilations all along (OoT/MM: zeldaret/oot
`src/audio/internal/effects.c` `Audio_GetVibratoFreqScale` / `Audio_GetVibratoPitchChange`; SM64:
n64decomp/sm64 `src/audio/effects.c` `get_vibrato_freq_scale` / `get_vibrato_pitch_change`, the curve in
`data.c` `gVibratoCurve`):

```
per Audio_ProcessNotes call:  time += rate_internal;  index = (time >> 10) & 0x3F
OoT/MM: curve = 64-entry sine table; multiplier bounded by d and 1/d, d = 1 + depth_internal/4096
        depth_internal = vibdepth*8  ->  a SINE of +/-1200*log2(d) cents  ->  p-p = 2400*log2(1+v/512)
SM64:   curve = gVibratoCurve folded into a -120..120 triangle
        ratio = 1 + (depth_internal/4096) * (2^(p/127) - 1)          (asymmetric in cents)
rate_internal = vibfreq*32  (default 0x800 = vibfreq 64)
update clock, fixed in real time:  OoT/MM 179.5 calls/s (maxTempo 10770/60);  SM64 240 calls/s
```

## 245.3 The fix: model events, the N64 law in the projection, the Vibrato tab

1. **`n64_import.cpp` `buildN64VibratoEvents`** turns the channel's vibrato state into the canonical
   model's own **`0xB4 Vibrato {delay operand, rate operand, shape}`** + **`0xB5 VibratoDepth {depth byte}`**
   events, on every track the channel became. The operands are the **source's own N64 bytes**
   (`vibdelay` / `vibfreq` / `vibdepth` values). The `shape` operand doubles as the family selector:
   **0 = OoT/MM 64-entry sine, 1 = SM64 folded triangle**. Only changes are emitted (an arm when the
   rate/delay/shape changed, a depth point when the byte changed), so the rack lane has no duplicates.
   Mapped: `VibratoFreq` (0xD7), `VibratoDepth` (0xD8), `VibratoDelay` (0xE3), the two linear gradients
   (0xE1/0xE2, carried at their target value — the hub has no vibrato ramp lane; `vibratoRamps` counts
   them and the report says so), `VibratoReset` (0xEC -> rate 0).
2. **This is what makes the Vibrato tab appear.** `effectRack()` marks the row `inUse` from the
   `0xB4`/`0xB5` events; the tab's lane is the `0xB5` depth points (`effect_lanes.cpp`
   `case 0xB5: VibratoDepth`). Gerudo Valley's track now shows two points per gesture (0 -> 3), and the
   usual node edit (`applyRackNodeEdit` -> `setControlEventOperand` on the 0xB5 operand) changes the
   depth byte; `applyModelChange` calls `refreshSessionHubProjection` -> `projectToHub`, which
   re-applies the N64 law, so the edit is what plays. No shell/UI file changed: the tab comes from the
   model events a real document carries.
3. **`akao_projection.cpp`: the N64 law for an `n64` source.** For `sourceDriver == "n64"` the
   0xB4/0xB5 handler no longer applies the FF7 clock/table:
   `rateHz = vibfreq_operand*32 * callsPerSecond / 65536` (179.5 or 240 by the shape selector);
   `delayTicks` converts the `vibdelay` operand (`v*16` tick-calls) to model ticks through the tempo in
   force at that tick; `0xB5` depth -> the OoT/MM or SM64 cents formula above. The `HubVibrato` lane
   then reaches the N64 target's `SdspEngine` (sine for shape 0, triangle for shape 1) with
   `delayTicks`, `freeRunning=false` (the driver resets `vib.time` at every note-on).
4. **Export**: `n64_seq_write.cpp` already maps model 0xB4/0xB5 to native
   `VibratoDelay`/`VibratoFreq`/`VibratoDepth`. The operands we write are the source bytes, so a
   re-encoded export now carries the vibrato it plays; the unedited native anchor is unchanged.
5. **Report**: `vibrato: N vibrato command(s) carried as M model event(s) (0xB4 Vibrato + 0xB5
   VibratoDepth, the source's own operands) and projected at the N64 law ... readable and editable in
   the Vibrato tab ...`. Gerudo Valley: 32 commands -> 34 model events (2 arms, one per vibrato-using
   channel, + 32 depth points).
6. **A pre-existing red fixed on the way**: `projectCommon`'s "redundant N64 velocity bake" check
   compared the 0xA8 byte (the SQUARED bake, `round(127*(v/127)^2)`) to the raw note velocity, so it
   only ever matched v=127 and the Player applied the square twice for every other note
   (`tests/n64_import [11g]` was red at HEAD `52daae00`). The comparison now also accepts the baked
   value. (Measured: `n64_import.exe` at HEAD = 608 passed / 1 failed; after = 646/0.)
7. `SdspVoiceView` gained an additive `vibratoCents` diagnostic (the swing the track lane applied on
   the last frame), so the engine check measures the pitch-LFO offset itself rather than guessing it
   from PCM zero-crossings (whose interpolator noise was 15 cents on its own).

## 245.4 Verification

* **`tests/n64_import.cpp` [11h]** builds the Gerudo pattern (vibdepth 0 at tick 0, 3 at tick 12):
  asserts the model has one 0xB4 arm (delay operand 0, rate operand 64, shape 0) and two 0xB5 depth
  points (0 at tick 0, 3 at tick 12), that **`effectRack(model, 0)` has VibratoDepth inUse** and
  `effectLanes` gives the Vibrato lane two points (the tab the owner could not see), and that the hub
  lane is `rateHz = 2048*179.5/65536 = 5.609375`, `depthCents = 2400*log2(1+3/512) = 20.23`,
  shape 0, not free-running. SM64 variant: 7.5 Hz, triangle shape 1, the asymmetric curve's span.
  Full command set: vibfreq 32 -> 2.8047 Hz, vibdelay 2 -> 17 model ticks at 120 BPM, gradient at its
  target, reset -> rate 0/depth 0. `n64_import` **646 passed, 0 failed**.
* **`tests/n64_playback.cpp` [9b]** a one-note sine through `N64Renderer` with a HubVibrato lane point
  at the measured law: `SdspVoiceView::vibratoCents` swing **20.23 cents p-p**; the same plan without
  the lane: **0.00**. So the lane actually modulates the N64 engine.
* `ctest -R "^n64_"` with `AKSEQ_N64_DIR`: **22/22 pass** (n64_set / n64_oot_bugs keep their
  pre-existing fixture SKIPs).
* `psfinfo --n64-import <OoTRevA.n64> 94`: `vibrato: 32 vibrato command(s) carried as 34 model event(s)`.
* The export round-trip is structural (0xB4/0xB5 -> VibratoDelay/Freq/Depth with the source
  operands); the writer's own gates stay green.

## 245.5 The rest of the N64 driver family — the audit table

All N64 input shares the `n64` driver id; the ABI differs:

| family | where vibrato lives | our status |
|---|---|---|
| OoT, MM (EAD AudioSeq / MML) | **sequence**, channel-scope `0xD7`/`0xD8`/`0xE3`/`0xE1`/`0xE2`/`0xEC` | **CARRIED** this round (corpus uses only 0xD8) |
| SM64 (EAD AudioSeq / MML) | **sequence**, same six commands, own curve + 240 calls/s | **CARRIED** this round (1 song, 81 depth sites) |
| Conker, GoldenEye, Banjo-Kazooie, Banjo-Tooie, DK64 (Rare compact-sequence player) | **instrument** (bank) only | parsed, **NOT carried** (named gap below) |

**Compact family — measured.** Their player is Rare's `n_csplayer` lineage. Its controller dispatch
table (`__n_cspControls[93]` in the Conker decomp) has **no vibrato controller at all** — 7 volume,
10 pan, 16 priority, 26/27 MP3, 30 notify, 32 instrument-major, 33/34/35 filter, 64 sustain,
65 surround, 91/92 fx. So a compact sequence cannot set a channel LFO; the vibrato is a property of
the **instrument record** (`ALInstrument` bytes 8..11 = `vibType, vibRate, vibDepth, vibDelay`; our
`ConkerInstrument::vibrato[4]` parses exactly these). The Rare oscillator (`osc.c` in the decomp):

* only `vibType == 0x80` is vibrato (1 = tremolo; other types do nothing);
* `osc_init` returns 0 — **no oscillator event, no vibrato — when `vibDelay == 0`**;
* period = `259 - vibRate` audio frames at 60 Hz (i.e. `60/(259-vibRate)` Hz);
* wave = sine scaled by `_depth2Cents(vibDepth) = 1.0309929847717^vibDepth` cents;
* start delay = `vibDelay << 14` microseconds; `value = alCents2Ratio(sin * depth)` per frame.

Bank census (instruments with `vibType != 0` and delay>0 / all instruments):

| bank | instruments | vibType set + delay>0 | tremType set | note-ons on a vibrato instrument (fixture imports) |
|---|---|---|---|---|
| Conker BFD | 170 | 0 | 0 | 0 |
| GoldenEye 007 | 75 | 2 | 2 | six songs, 36/40/54/64/92/166 note-ons |
| Banjo-Kazooie | 86 | 4 | 0 | 0 in the fixture song imported |
| Banjo-Tooie | 119 | 9 | 0 | two songs, 33 / 73 note-ons |
| DK64 | 95 | 5 | 0 | sixteen songs, 3..598 note-ons |

`conker_format.cpp` reads the four vibrato bytes into `ConkerInstrument::vibrato`, but nothing
consumes them: there is no instrument-level LFO field in the hub (`HubInstrument` has none), no
reader in `conker_import.cpp`, and the instruments tab has no vibrato settings to show. **So for the
compact families the answer to the owner's question is "in the instrument" — and that support is the
open item, not part of this round's landed fix.** The measured prevalence above says it is real
audible content in GoldenEye, Banjo-Tooie and DK64.

## 245.6 Open (`[?]`)

1. **Compact-family instrument vibrato** (§245.5): needs a per-note LFO statement in the hub
   (the vibration starts/ends with each note, its rate/depth come from the note's instrument, and the
   delay is per note), then the engine + instrument tab. Not done.
2. **Gradients `0xE1`/`0xE2`** are carried at their target value only; the hub `HubVibrato` has no
   ramp lane (`stats.vibratoRamps` + the report name the sites). No corpus site uses them.
3. **SM64's asymmetric curve** is carried as a symmetric triangle with the measured peak-to-peak
   span (its +9.4 / -4.9 cents at depth byte 3 are not symmetric). No corpus song but seq 12 uses it;
   the sounding modulation is the right rate and depth span.
4. **vibdelay** converts tick-calls to model ticks through the tempo in force at the 0xB4 tick; the
   corpus never uses a delay.
5. **Vibrato depth values in the rack** are the source's depth byte (0..3 etc.), not cents — the
   same number the game's sequence states; the cents reach the engine through the projection.
