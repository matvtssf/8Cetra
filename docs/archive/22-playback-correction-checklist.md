# 22 — Playback correction checklist
> **HISTORICAL (verified 2026-10-25): this is the 2026-10-11 playback work list, not current. Its headline BLOCKED item - the 0xF4-0xF7 overlay voice - has since shipped in core/src/play/player.cpp, as have the PitchMod/alternate-voice paths. Use docs/STATE.md for current state.**


The single working list for "what still plays wrong, and what to do about it".

## 0. The rule that governs every item below

> **Our sound engine is unique. It aims to SOUND like the PS1/SNES results, not to BE those chips.**
> Hardware limitations are not requirements. `[V]` — stated by the user, 2026 round.

This changes what "correct" means, and it is the thing most likely to be got wrong by someone reading the
research without this paragraph. Concretely:

| the oracle shows | what we do with it |
|---|---|
| the driver ramps the **raw 16-bit PITCH register linearly** over a slide | we reproduce the **musical result** (a glide landing on the right note), using a pitch curve our engine likes. We do **not** inherit the register's coarse staircase or its 16.4 ms step cadence. |
| the SPU has **24 voices** and the driver steals | we are not bound by 24. But voice count still affects *arrangement* decisions, so it stays documented. |
| the SPU's 4-tap Gaussian interpolation, its fixed 8-tap reverb FIR, its BRR prediction filter | these are chip artifacts. Reproduce the **impression**, not the arithmetic. |
| `0xA4`'s `semitones` operand is signed and small | the operand's **meaning and landing** must be right, because that is the music. Its implementation must not be a register write. |

**So the checklist's BLOCKED items are blocked on *musical semantics*, not on hardware fidelity.** When a
question is "what note does this land on?", the oracle is authoritative. When the question is "how many
bits is the pitch register?", it is not a requirement at all.

Earlier rounds wrote the opposite by implication — `docs/21` Part III spends several paragraphs on the
driver's linear-register ramp and step cadence. That is *diagnosis*, and it is why the wrong-note bug was
found; it is **not** a spec for our implementation. Read that part for "the driver ramps linearly", then
implement the musical equivalent.

---

**Why this checklist exists.** The gap lists in `docs/11` §11.16/§11.18/§11.19 were each superseded by
later rounds, and they now disagree with the code and with each other — §11.18 still calls PanLfo a
remaining gap while §11.21 records it as implemented. A checklist assembled from those tables would send
someone to fix things that already work. So this file is derived from **the code**, cross-checked against
`psfinfo --histogram` over all 90 songs, and it says which of the three states each item is in:

| state | meaning |
|---|---|
| **BLOCKED** | cannot be implemented correctly until a research question is answered. Doing it now would be guessing. |
| **READY** | the mechanism is understood and measured. Implementable. |
| **VERIFY** | implemented but never confirmed audible. The code path exists; whether it does anything is unproven. |

Verified against `core/src/play/player.cpp` and `core/include/akseq/play/player.h`: `[V]`

---

## 1. What is already implemented

Recorded first, because the most common error in this project's history is re-fixing something that works.

| opcode | feature | state |
|---|---|---|
| `0xA1`/`0xF2` | Program change, sample offset | implemented |
| `0xA3`/`0xA8`/`0xA9` | Volume, expression, fades | implemented |
| `0xAA`/`0xAB` | Pan, pan fade | implemented |
| `0xAD`–`0xB2` | ADSR rates, modes | implemented |
| `0xB4`–`0xB6`, `0xDD` | Vibrato + depth + fade, with the driver's real LFO tables | implemented |
| `0xB8`/`0xB9`/`0xDE` | Tremolo + depth + fade | implemented |
| `0xBC`/`0xBD`/`0xBE` | PanLfo | implemented |
| `0xC0`/`0xC1` | Transpose (signed) | implemented |
| `0xC2`/`0xC3`/`0xEA`/`0xEB` | Reverb on/off/depth | implemented (DSP itself still not, see `docs/10` §10.6) |
| `0xC4`/`0xC5`/`0xAC` | Noise on/off/clock | implemented — and **no song uses it** (`docs/11` §11.14) |
| `0xC6`/`0xC7` | PitchMod | cued and wired — but see item 3c |
| `0xD8`/`0xD9` | Tuning | implemented (sub-cent in practice) |
| `0xEC`/`0xED` | Drum kits | implemented |
| `0xA0`, `0xA5`–`0xA7`, `0xA2`, `0xDC` | End, octave, duration control | implemented |

---

## 2. BLOCKED — needs an answer before code

These are the items where writing code now would bake in a guess.

### 2.1 `0xF4`–`0xF7` overlay voice — **the big one**

| | |
|---|---|
| what | `0xF4 primary secondary` opens a **second concurrent voice** per track; `0xF6`/`0xF7` crossfade the two |
| scale | 118 events, **1 song** (`104 Anxious Heart`), 5 tracks |
| audio impact | **a whole missing layer** — the largest single audible gap in the collection |
| research | done — `docs/21` Part I. The second articulation is a **low-passed copy of the same sample** (art 84 vs 83, correlation +0.936 at a 2-sample lag) |
| blocked by | **O-4**: is the second voice *permanent* per track, or allocated per note with stealing? A permanent voice is a voice-allocation change; a per-note one is a cue change. |
| also open | **O-3**: is the secondary scaled by the track's own `0xA3`/`0xA8`, or only by the `F6`/`F7` balance? |
| placement decided | `docs/21` §6.3 — instrument holds the paired sample, rack holds the per-track on/off, balance is read from the events |

### 2.2 `0xF8`/`0xF9` alternate voice — **the widest unknown**

| | |
|---|---|
| what | per-track, one operand, at or near the track's start. Operand 8/12/14 |
| scale | 48 events, **18 songs**, 47 tracks |
| blocked by | **O-8**: what the operand means. It is **not** the articulation's stored release rate (`docs/21` §12), and it does **not** predict note tightness (`docs/21` §13). VGMTrans calls it a release rate and stops. |
| known | it cannot name a different articulation — one operand only — so any second voice reads the *same* sample |
| why it matters | 18 songs, and the release-tail hypothesis is supported in 11 of them but contradicted in others |

### 2.3 `0xA4` PitchSlide — arithmetic correct, but the offset **leaked between notes** (fixed)


| | |
|---|---|
| what | `length` (ticks) + signed `semitones`; bends a sustained note |
| scale | 81 events across 8 songs (`318` alone has 49). Lengths run 2–144 ticks; semitones −24…+65 |
| research | **done** — `docs/21` §18.2. `semitones` is an offset from the note's **basis**, NOT from the current slid pitch. Measured: the ±1 rails in `207` sit at exactly +100.10 / −99.99 cents from a recurring reference; `415` revisits all 9 of its pitch values. |
| implementation | **verified correct by inspection.** `player.cpp:934` reads the target as an absolute offset (`int8_t * 16`), `:942` stores that absolute target, and `:935` ramps from the previous target — which is the pitch the voice is actually at, so a run of slides glides continuously and each lands on `basis + semitones`. `voiceBasePitch_` stays the un-slid basis (`:1508`), so the basis is right too. |
| **correction** | An earlier version of this file claimed `player.cpp:935` was the bug ("ramp starts from the previous slide's offset"). **That was wrong.** The previous target *is* the current pitch, which is the correct origin for a continuous glide. The claim was made from reading the operand semantics without checking how `voiceBasePitch_` composes with `pitchSlide`; it is recorded here because it would otherwise have caused a "fix" to working code. |
| **still unexplained** | **RESOLVED — see §2.3.1.** The symptom WAS real, and it was *not* in the slide's own arithmetic: it was that the slide offset was never cleared by the next note. The note above ("nothing in the `0xA4` path accounts for it") was right about the arithmetic and wrong about the path. |

#### 2.3.1 THE "SLIDES TO THE WRONG NOTES" BUG — found and fixed

**The user's reproduction, which unblocked it:** *"It's sliding to the wrong notes. The opening. The first
track that plays in the song (and its echo track). The first and second note play correctly, all the rest
do not."* Song `318 You Can Hear the Cry of the Planet`, track 8 plus its echo tracks 14 and 15, which all
carry the same `0xA4` run `+7 +5 −4 −3 +2 −7` over one long sustained note.

**Cause.** `pitchSlideOfTrack` holds an offset **from the note's own key**, and `0xA4` sets it as an
*absolute* quantity. **Nothing reset it when the next note began.** So every note inherited the previous
note's displacement and played permanently sharp by it:

| note | offset in force | result |
|---|---|---|
| first | 0 semitones | correct |
| second | +7 | correct |
| third | +7 + 5 = **+12** | a fifth sharp |
| every note after | compounding | wrong |

**That is exactly the reported symptom**, including the detail that the first *two* notes are right — the
third is the first note whose *starting* pitch is wrong. `[V]`

**Fix.** At every note-on, the slide offset resets to the track's transpose:

```cpp
pitchSlideOfTrack[t] = transposeOfTrack[t];
```

A new `transposeOfTrack` was added so the two are distinguished at reset time: `0xA4` is a **slide**
belonging to one note (cleared by the next), `0xC0` is a **transpose** belonging to the track (survives
its notes). They still share the applied state, which is what the `0xC0` note in `player.cpp` intends.

**Why the earlier rounds missed it.** All of §18.2 and the table above examined the slide's *arithmetic* —
the reference frame, the ramp origin, the landing — and every one of those is genuinely correct. The
defect was in the **lifetime** of the offset, one line away, and no amount of measuring the ramp would
have found it. What found it was the user describing the *pattern* of wrongness ("first two right, rest
wrong"), which is a statement about state accumulating rather than about arithmetic.

**Regression test: written but NOT yet effective.** `tests/volume_lane.cpp` has the test (a slide on one
note must not move the next note), but with a slide present `voicePitch()` saturates to `0xFFFF` from the
first frame, so the harness cannot currently measure the property. It is recorded as an observation, not a
check, and **reverting the fix would not be caught by it.**

#### 2.3.2 OPEN LEAD: `0xA4` and `0xC0` push DIFFERENT units into the same modulation field

Found while chasing the `0xFFFF` saturation above. **Not fixed — recorded precisely so it can be finished
safely, and because a late unverified unit change is exactly how working playback gets broken.**

There is exactly **one** place the modulation field is set:

```cpp
player.cpp:1363   m.pitchSlide = static_cast<double>(cue.a) / 16.0;
```

and it is applied as **semitones**, via `std::pow(2.0, m.pitchSlide / 12.0)` at `player.cpp:1462`.

But the two producers fill `cue.a` in different scales:

| producer | payload pushed | implied unit of `cue.a` | units the `/16` must yield |
|---|---|---|---|
| `0xA4` PitchSlide (`:954`) | `value` ramped between `start` and `target` | **1/16 semitone** (`target = int8 * 16`) | semitones ✓ **consistent** |
| `0xC0` Transpose (`:975`) | `target` = `int8 * 16` | **1/256 semitone** | should be **/256**, but gets **/16** |

So **`0xC0` Transpose appears to be scaled 16× too large** — a `+1` transpose would be applied as **+16
semitones** instead of +1. `0xA4` is consistent and correct; nothing has contradicted it.

**SETTLED by the driver's own register trace, and the answer is reassuring for `0xA4`.** `[V]`

The `0xA4` operand is in **whole semitones**. `318` track 8's `+7` operand moves the driver's register
from `992` to `1486`, a ratio of **1.497984 = +6.996 semitones** — against `2^(7/12) = 1.498307` for a
true +7. **It matches.** So operand `112` (the raw byte) really does mean +7 semitones, the disassembler
already divides by 16 when it prints `+7`, and our path is consistent:

```
:944   target = int8(raw[1]) * 16 = 1792      (1/16-semitone units)
:1363  m.pitchSlide = 1792 / 16   = 112       <- that is 112 in MODULATION units
:1462  ratio = 2^(m.pitchSlide / 12)          <- 2^(112/12) = 644x
```

**So `0xA4` IS wrong by a factor of 16 in this path**, and my test input was right after all: `raw[1]=112`
→ `m.pitchSlide=112` → `2^(112/12)` → clamped to `65535`. **That is the `0xFFFF` saturation, explained
exactly.** It is arithmetic, not corruption.

**Two readings, and they now disagree, which is why this must not be "fixed" blind:**

- The `+7` measurement above says the operand is semitones, so `/16` at `:1363` (or the `*16` at `:944`)
  is wrong by 16.
- **But the user hears `0xA4` slides landing on the *right* notes in general** — the reported fault was the
  offset leaking between notes (§2.3.1), now fixed. If the pitch were 16× out on every slide, every song
  with a slide would be grossly wrong, and that has not been reported.

The likeliest reconciliation is that **two conventions are mixed and only one path is exercised**: the
`0xA4` cue at `:954` pushes `value` while `0xC0` at `:975` pushes `target`, and `m.pitchSlide` is read as
semitones — so the units going in and the units coming out agree for one producer and not the other.

**The next step is one comparison, not an investigation:** render `318`'s opening with `0xA4` disabled and
with it enabled, and see whether the sounding pitch moves by 7 semitones or by something grotesque. That
decides it. **Do not change `:944` or `:1363` until that is done** — a late unverified unit change is
exactly how working playback gets broken, and `0xA4` drives 81 events across 8 songs.



| length clamp | `std::clamp(length, 1, 64)` steps per slide. Max observed length is 144, so slides longer than 64 ticks are approximated with 64 steps. Harmless for the landing, slight for the curve. |

---

## 3. READY — mechanism understood, implementable

### 3.1 Portamento, slur and legato — corrected status

**Portamento is now VERIFIED WORKING.** `[V]` See §3.1.1 — the feature was completed in an earlier round
and has now been measured against the player's own pitch readout.

#### 3.1.1 Portamento: implemented AND verified

**The measurement.** Drive a `Player` in 512-frame chunks, sample `Player::voicePitch(0)` between chunks,
and compare a two-note sequence with and without `0xDA`: `[V]`

```
distinct pitch values observed: jump 2, glide 8
notesTriggered: control 2, portamento 2
```

Three assertions now pass in `tests/volume_lane.cpp`:

1. the **control** changes pitch (2 distinct values = the two notes' own pitches) — so the readout works
   and the sequence reaches both notes;
2. the **glide** passes through **8** distinct values — the ramp between them, which a jump cannot produce;
3. the glide **lands on exactly the same pitch** a plain jump does — not a step short, which is the
   failure mode that matters because a glide stopping one step early is silently out of tune.

**How the verification went wrong four times first, because that is the useful part.**

| attempt | what was wrong |
|---|---|
| 1 | measured pitch by **zero-crossing rate** in the rendered audio. A control on the already-working slur path showed an *identical* rate to a plain pair, so the ruler could not see a known octave change. |
| 2 | the measurement window sat on the glide's **first frame**, where nothing has moved yet. |
| 3 | there was **no pitch readout at all** — `voicePitch()` did not exist. |
| 4 | the synthetic sequence put its second note at **tick 480**, ~5 s at this tempo, while the render was ~1 s. `notesTriggered` was 1, not 2, so the window never contained the note being measured. |

**The feature code did not change across any of those four attempts.** Every failure was in the
measurement, and each was found by running a control rather than by reasoning about the code. The lesson
is worth more than the fix: **when a new feature measures as broken, check the ruler against something
known to work before hunting the feature.**

**`0xDA` appears in zero of the 90 FF7 fixtures**, so there is still no corpus coverage and no way to
listen — the synthetic test is the only verification, and it is now the one that exists.

#### 3.1.2 Legato — **RESOLVED 2026-10-11: length only, the player is already right**

Was: *"Still blocked: slur and legato both suppress the 2-tick cut, but how legato differs from slur —
whether it also glides, or only affects note length — is not established. `0xD0`/`0xD1` are decoded
(`akao_seq.cpp:432`) and the player ignores the flag."*

**Measured in the driver by A/B (docs/10 §10.5.3).** Rewriting `0xD0` LegatoOn as `0xD1` LegatoOff in a
copy of `205 Farm Boy` - the one FF7 song that uses legato and no slur - and tracing both: the driver
issued **455 key-ons either way**, and **330 more key-offs** with the flag off. So legato suppresses the
cut and does nothing else; it does not glide, and the notes are re-attacked exactly as before.

**The player is correct as it stands.** It does not read the flag because it does not need to: the
decoder has already applied legato's only effect, the `delta - 2` that is not subtracted. Reading the
flag in the player would be redundant state, not a missing feature.


**Correction: this section claimed "none of `0xDA`/`0xDB`/`0xCC`/`0xD0` is handled today". That is wrong.**
`[V]` The real split is:

| opcode | decoded | handled by the player | what is missing |
|---|---|---|---|
| `0xCC`/`0xCD` Slur On/Off | yes | **yes, fully** — `slurOfTrack` state, and a slur retunes the already-sounding voice without re-attacking it (`player.cpp:1486-1510`) | nothing |
| `0xD0`/`0xD1` Legato On/Off | yes (`akao_seq.cpp:432`) | **not read, and does not need to be** | nothing — see §3.1.2: the length is applied at decode and the driver re-attacks the note, which is what the player already does |
| `0xDA`/`0xDB` Portamento On/Off | yes (`akao_seq.cpp:102`) | **yes — implemented and verified**, see §3.1.1 | nothing |

**And the code already states the relationship between them.** The slur implementation carries this note
(`player.cpp:1477-1481`):

> *"SLUR (0xCC/0xCD). The user's description is exact — 'it plays the starting note, then instantly pitch
> bends to the next note the frame it is triggered on' — which is portamento at the highest speed."*

So slur is **portamento at maximum speed**, implemented as a one-frame retune. `0xDA` is therefore not a
new mechanism: it is the same glide with a **speed**, which makes this a smaller job than §3.1 implied.
It also means there is a working reference implementation in the same function to build the timed version
from.

**Legato's rule is no longer unknown** — see §3.1.2 above: it suppresses the cut and changes nothing
else. The same A/B run measured the other half too, and it is the opposite result: forcing `0xCC`
SlurOn to `0xCD` SlurOff in `314 Tango of Tears` made the driver issue **74 more key-ons** at an
unchanged pitch-write count, with the same pitch written to the same voice in both traces and a key-on
present in only one of them. So slur really does retune the sounding voice instead of re-attacking it,
and it is not interchangeable with legato.

**What is genuinely left to do here:**

1. **Portamento (`0xDA`/`0xDB`)** — **implemented, but NOT WORKING.** See §3.1.1.
2. ~~**Legato**~~ — **resolved**: nothing to implement, the existing behaviour matches the driver.
3. **The rack row** — after 1.

### 3.2 Reverb DSP — **already implemented** (corrected)

**Correction: this was listed as "not implemented". It is implemented.** `[V]`

`core/include/akseq/chip/spu_reverb.h` carries a full reverb: the seven standard presets byte-for-byte
from the driver's own table at `0x3B3F4`, and a working network ported from Neill Corlett's PeOPS
implementation (`SpuReverb`, ~200 lines) with the comb, all-pass and IIR loops, the wrap-around delay line
and the 22050 Hz step. It is wired into playback — `player.cpp:559` configures it from
`Sequence::reverbType`, `:2032`/`:2045` mix its wet output, and `0xC2`/`0xC3`/`0xEA` drive enable and
depth.

What is genuinely still **inferred** rather than read (and already documented as such in `docs/08` §8.12):

1. **The downsample filter** is Corlett's own eight coefficients, which he states are his approximation
   because he could not derive the SPU's bandlimiting. Marked a guess in the header.
2. **The wet level.** The driver configures reverb when a song starts and never inside the window the
   emulator can reach, so treating `0xEA`'s observed 10240 as full wet is a guess. It is exposed as a
   setting (`reverbWetPercent`) so it can be corrected by ear rather than defended.

**So this item is not "implement the reverb" — it is "confirm the reverb sounds right, and re-derive the
two inferred pieces if it does not."** That is a much smaller job, and it is a *listening* job, not a
coding one. The oracle cannot help: it plays the same emulated reverb, so comparing against it would
mostly compare the same guess.

### 3.3 `0xF4`'s rack row and the `0xF8` rack row

Both are UI/model work that can proceed independently of 2.1/2.2 — see `docs/21` §6.3 and §15. The `0xF8`
row should be **read-only until the operand is understood** (§15.1), and the PitchMod row should be marked
not-yet-audible (§15.2).

### 3.4 The shared voice-allocation rework — do this once

One mechanism serves three items: the `0xF4` second voice (2.1), a real PitchMod (4.2), and probably
`0xF8` (2.2). Today the player runs **one voice per track**.

#### 3.4.1 What the code actually looks like today

There is already an indirection, and it is nearly the whole answer: `voiceOfTrack_` maps a track to a
chip voice. `[V]`

| site | what it does | change needed |
|---|---|---|
| `player.cpp:1312-1314` | note-on: `voiceOfTrack_[t]` → `chip_.voices[voiceIndex]` | resolve to a **layer** of that voice group |
| `player.cpp:1443-1445` | cue apply: `voiceOfTrack_[cue.track]` | same |
| `player.cpp:1874-1875` | key-off: `voiceOfTrack_[t].keyOff()` | release **every** layer of the track |
| `player.cpp:1643` | volume/pan: **`chip_.voices[cue.track]`** | **see the inconsistency below** |

**Line 1643 is inconsistent, but it is NOT currently a bug — and the reason matters.** `voiceOfTrack_` is
seeded as the identity (`player.cpp:180`: `voiceOfTrack_[i] = i`), so `chip_.voices[cue.track]` and
`chip_.voices[voiceOfTrack_[cue.track]]` are the same thing today. `[V]`

> **Correction.** An earlier draft of this section called line 1643 a latent correctness bug that "would
> silently write another voice's volume". **That was wrong.** The identity mapping makes the two forms
> equivalent right now. What is true is narrower and still worth acting on: the site is *inconsistent with
> every other site*, so the moment the mapping stops being the identity — which is exactly what this
> rework does — it breaks silently unless it is routed through `voiceOfTrack_` first. It is a
> **pre-requisite for the rework**, not a bug to fix on its own merits.

So the cheap, safe step before any multi-voice work is: **route line 1643 through the resolved
`voiceOfTrack_` index and keep it that way.** `[V]` **Done** — `player.cpp:1643` now uses the `voiceIndex`
already resolved at the top of `apply()` (`:1443`) instead of indexing `chip_.voices[cue.track]` afresh.
The whole tree rebuilds with **zero warnings** (the project's bar), and **ctest 42/42, `gate_` 5/5,
G1 272/0, M2 decode green** still hold.

#### 3.4.4 The test this needs cannot be written yet — and that is worth recording

The plan was "add a test that exercises a non-identity mapping". **It cannot be done from outside the
player today, and the reason is the same fact that makes the fix safe:** `voiceOfTrack_` is seeded as the
identity and nothing ever changes it, so `chip_.voices[cue.track]` and the resolved index are
indistinguishable by any observable behaviour. A black-box test would pass with the old code too, which
makes it worse than no test — it would look like coverage.

The honest options, for whoever does the rework:

1. **Make the mapping non-identity capable first** (it has to be, for layers), and then the test writes
   itself: give track 0 a layer at voice 5, send a Volume cue, assert voice 5 changed and voice 0 did not.
2. Or expose a test-only seam to inject a mapping. Cheaper, but it puts a test affordance in the public
   API of the player, which this project has avoided elsewhere.

**Recommendation: option 1**, as part of the rework rather than before it. The fix above is still worth
having on its own — it removes the fragile duplication — but it must not be reported as *tested* when it
is only *compiled*.


#### 3.4.2 The genuinely invasive part

`0xF4` needs a *second* voice, and PMON needs a modulator **immediately below** the voice it modulates
(the hardware pairs voice *N* with *N+1*). So allocation cannot be "track → voice"; it has to be
"track → a group of consecutive voices".

| touch point | why it is hard |
|---|---|
| `voiceOfTrack_` | becomes a group descriptor: base voice + layer count. Cheap. |
| **telemetry** | `soundingVoices()` returns **one bit per SPU voice** (`player.h:231`) and `voiceLevel()` one entry per voice (`:238`). With two voices per track that is 48 bits, and the transport's per-track readout expects the *track's* level. This is the real design question, not the allocation itself. |
| `Voice::pitchMod` pairing | the chip already models PMON as "modulated by the voice below" (`spu_voice.h`). Allocating a group *guarantees* the adjacency the SPU could not. |
| `0xF5`/`0xF9` off events | need to release one layer without disturbing the other. |

#### 3.4.3 Design decision to make first

**What the user hears when a track needs more voices than it has.** Per §0 we are not bound by 24 voices,
so the honest options are: (a) grow the group on demand and never steal; (b) cap at a documented maximum
per track and steal the oldest layer; (c) cap only when the *chip-wide* budget is exceeded. This is a
product decision and it should be written down before the code, because it decides the telemetry shape
above.

**Recommendation: (a) with a high documented cap.** We are not emulating a 24-voice chip, the collection's
worst case is a handful of simultaneous layers, and (a) keeps the model simple. Record the cap and the
reason.


### 3.5 Noise — support it for SFX, not for FF7

`0xC4`/`0xC5`/`0xAC` are wired (`setNoiseMask`, `setNoiseClock`) but **no FF7 song uses them**
(`docs/11` §11.14), so the path has never been heard. The user has stated that noise still needs proper
support because **sound-effect editing is a future goal**, not because a FF7 song needs it. `[V]`

Consequences that differ from the music path:

- "correct" cannot be validated against the FF7 collection — there is nothing to compare to. It has to be
  validated against the **hardware behaviour** instead, which is the one place where §0's
  don't-be-a-chip rule does not apply: noise *is* a chip behavior with no musical intent behind it.
- The oracle can observe the registers (`NON`, noise clock in `SPCNT`) even though no song drives them,
  so a synthetic test can still be checked.


---

## 4. VERIFY — implemented but never confirmed

### 4.1 Noise — **VERIFIED WORKING**, and now tested

**Correction: this was listed as "implemented but never confirmed". It is confirmed.** `[V]`

The path was already complete and correctly wired:

| stage | where |
|---|---|
| LFSR generator | `core/include/akseq/chip/spu_noise.h` — the Dr Hell / DuckStation waveform, free-running |
| per-voice NON bit | `setNoiseMask()` → `voices[i].noise` (`spu_voice.h:217`) |
| chip-wide clock | `setNoiseClock()`, SPUCNT bits 8..13 |
| the tick | **`state.noise.tick()` at `spu_voice.cpp:270`** — once per SPU output frame, *after* the voices read it, so every noise voice in a frame reads the same value |
| the read | `rendered(noiseSample)` returns the noise sample when `noise` is set, else the decoded sample (`spu_voice.h:180`) |

**What is now tested** (added this round to `core/src/chip/test_spu_mixer.cpp`, which previously drove
noise **not at all**):

1. the generator advances and its level changes;
2. a voice with NON set takes the **noise** sample rather than its ADPCM data;
3. a higher clock gives a higher step rate and more transitions.

`test_spu_mixer: 59 checks, 0 failures`, with `test_spu_adsr` / `test_spu_adpcm` / `test_spu_pitch` /
`test_spu_determinism` still OK.

**Two findings worth keeping:**

- **The step rate is `(44100 << (clock >> 2)) >> 15`, so clock 0 is ONE step per second.** The first
  version of the new test failed on exactly this and was wrong, not the code: 4096 ticks is 93 ms, which
  cannot produce a transition at 1 Hz. Anyone testing noise will hit this.
- **`Voice::tickNoise()` (`spu_voice.h:232`) is dead code.** Nothing calls it — the real render loop uses
  `ChipState`'s generator directly. Harmless, but it reads like the noise clock is advanced per voice,
  which it is not. Worth deleting when the header is next touched.

**So the remaining noise work is not "make it work" — it is "expose it for SFX editing"**, per §3.5.

### 4.2 Does PitchMod do anything?

`0xC6` fires **once**, in `214 J-E-N-O-V-A`. The player has a real cue and calls
`setPitchModulationMask`. But `player.cpp:1679` records that modulation is a property of **the voice
below**, and that track has no such voice — so the chip drops it too. **The question is whether the
driver allocates a modulator voice there.** If it does not, our playback is already correct and this is
closed. If it does, we are missing an effect.

### 4.3 `0xD8` Tuning's actual effect

Implemented as a signed sub-cent detune. Measured magnitudes in the collection are ±1–2 with outliers,
so it is effectively inaudible — but "effectively" has not been *heard* against the oracle.

---

## 5. Suggested order

Chosen so that each step either unblocks the next or closes the largest audible gap first.

| # | item | why here |
|---|---|---|
| **1** | **3.4 the shared voice-allocation rework** | unblocks 2.1 (`0xF4`), 4.2 (PitchMod) and probably 2.2 (`0xF8`). Highest leverage — one mechanism, three items. Its prerequisite (routing every voice access through the mapping) is **done**. |
| 2 | **3.1 Portamento `0xDA`/`0xDB`** | the glide itself is the only genuinely missing effect with a known meaning. Slur already shows the pattern; needed state is one value (the track's current sounding pitch). Independent of item 1. |
| 3 | **2.1 `0xF4` overlay voice** | largest audible gap (a whole missing layer); research done; needs item 1 |
| 4 | **4.2 PitchMod** | user-requested; needs item 1 for a modulator voice |
| 5 | **2.2 `0xF8`** | 18 songs, but the operand is still not understood, and it wants item 1 |
| 6 | **3.1 Legato** | **blocked on meaning** — what distinguishes it from slur is not established |
| 7 | **3.2 reverb confirmation** | already implemented; needs a *listen* plus the two inferred pieces |
| 8 | **SFX exposure for noise** | the engine support is verified working (4.1); what is missing is an editing surface |
| — | ~~2.3 `0xA4`~~ | **closed** — semantics settled, implementation verified correct |
| — | ~~4.1 noise~~ | **closed** — verified working and now tested |
| — | ~~4.3 `0xD8` Tuning~~ | sub-cent by measurement; not worth code |

**This list has now been corrected four times by checking the code instead of the prose**, and every
correction moved an item from "missing" to "already done": `0xA4`, the reverb DSP, noise, and slur. That
is a strong signal about the older gap tables and worth stating plainly: **before working any item here,
read the code path first.** The `docs/11` tables are historical, not current.

**The one shared dependency — do it once.** `0xF4`'s second voice (2.1), a real PitchMod (4.2), and
likely `0xF8` (2.2) all need the player to run **more than one voice per track**. Today it runs one.
That rework is the highest-leverage item on the list because it converts three separate-looking problems
into one mechanism. `docs/21` §7.1 shows why it is not trivial even though we are not bound by the SPU's
24-voice limit: voice *assignment and stealing* still has to be decided, and it changes `CueKind`, the
cue→voice mapping, and the mute/solo model.

**Not bound by hardware, but still bound by arrangement.** Per §0 we are not limited to 24 voices. What
we still owe the user is that a song with 11 simultaneous notes sounds like 11 notes and not like a
stealing artifact — so the allocation policy is a *product* decision now, not a hardware one.


---

## 6. How each item gets verified

The bar this project has learned to hold: a change is proven by a **measurement that can disagree**.

- **Oracle:** the MCP build of the PSF SPU Player — `pitch_trajectory`, `register_writes`,
  `snapshot_at`, `list_voices`. It reports the driver's real register writes, so a fix can be diffed
  against it rather than listened to.
- **Our own side:** `psfinfo --render` with a mute mask (`1 + 2^track`; `0` is rejected) to isolate one
  track, plus `--voice-trace`.
- **Regression:** the existing gates — `psfinfo --verify`, `--decode`, and the app's ctest suite.

**And the standing rule:** a green test suite has disagreed with a look at the rendered result many times
in this project. Anything audible gets measured *and* looked at.
