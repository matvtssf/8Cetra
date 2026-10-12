# Converting Final Fantasy NES (2A03) music into the AKAO SNES/PSX system

**Documentation only.** Nothing here is implemented, and no product code was touched. This is the
conversion guide the three format documents build toward: docs/35 (the 2A03 baseline), docs/36
(FF1), docs/37 (FF2), docs/38 (FF3). The target is this repository's sample-playback AKAO
system — the same role the Game Boy import already plays, and wherever the GB import settled a
pattern (channel→track, duty→sample-set, drum kits), this guide reuses that pattern instead of
inventing a second one.

Evidence tags as in docs/35: [V] primary source cited, [D] driver/disassembly reading, [C]
community claim, [U] open, [inference] our own reasoning.

---

## 1. What each side of the conversion is

| | NES (FF1/FF2/FF3) | AKAO target (SNES FF4-form / PSX FF7-form) |
|---|---|---|
| sound generation | fixed waveforms: 4 duties, 1 triangle, LFSR noise, DMC | BRR/SPU samples (docs/12: articulation = sample + ADSR + unity key) |
| volume | 4-bit 0–15 per channel | 0–127 per voice × 128 expression |
| panning | none — mono output | per-voice pan + echo |
| modulation | driver software on a 60 Hz frame budget | driver LFOs: FF4 `D8`/`D7`/`D9`, FF7 `B4`/`B8`/`BC` (docs/32) |
| note encoding | `kL` bytes, 16-entry length table, tick = 2.5/tempo s | `opcode/15 · opcode%15`, PPQN 48, `bpm = 277.78·tempo/256` (FF4, docs/24 §5) |
| loops | counted loops with explicit-destination ends and odd-pass breaks | FF4 `E0/F0/F5` (4 levels), FF7 `0xC8/0xC9/0xCA` (docs/24 §2.1, docs/10 §10.8) |

The timing conversion has a pleasant accident in it: a NES whole note is **96 NES ticks** and an
FF4 whole note is **192 AKAO ticks at PPQN 48** (docs/24 §3 table: `192 144 96 72 64 48 36 32 24
16 12 8 6 4 3`), so **one NES tick = exactly two AKAO ticks** at 1:1 tempo. FF2/FF3's 16-entry
length table maps 1:1 onto the first 15 FF4 durations + one split (the NES triplet-32nd 2 ticks /
triplet-64th 1 tick have no distinct FF4 entries below 3 ticks) [derived from both tables].

Tempo mapping: NES tempo `t` BPM (FF3 direct, FF2 `2·operand`) with tick = `2.5/t` s. At PPQN 48,
`bpm → FF4 tempo operand = 256·bpm/277.78`; `bpm → FF7 period = 60000000/(bpm·48)` (docs/24 §5).
Rounding losses land in `clamped_` with the percentage, per the docs/32 §4 rule.

---

## 2. Channel → track map

| NES channel | AKAO track | notes |
|---|---|---|
| Pulse 1 | track 1 | melodic; program from the duty sample set (§3) |
| Pulse 2 | track 2 | same, independent program |
| Triangle | track 3 | fixed-level sample; no expression data exists on NES |
| Noise (FF3 only in music) | track 4 | drum kit: hi-hat/snare presets + tuned periodic noise (§3.3) |
| Kick (FF3 only) | track 5 | one-shot sample per event (§5) |
| (FF2: no noise/kick) | — | FF2 percussion is ad-hoc SFX outside the music engine (docs/37 §1) |
| FF1 (3 channels) | tracks 1–3 | squares + triangle only; no noise or kick stream exists — the driver's noise support is unused remnants (docs/36 §1) |

FF3's five channels are already five independent event streams (docs/38 §2.1), so the track split
is free; FF2's three streams likewise. No NES channel ever changes what hardware it is — so
unlike a GB conversion there is no channel-merging problem.

---

## 3. Instrument translation, including the "multiple sample assignments" cases

A NES "instrument" is `(duty/ctrl-1 byte, volume envelope, pitch envelope)` — docs/37 §3 (FF2,
by address) and docs/38 §4 (FF3, by index). There are no instrument records and no samples. The
converter must therefore **synthesize a small sample bank** and express the rest at sequence
level. The GB import precedent applies directly: the Game Boy had the same four pulse duties and
the same "fixed timbre = pick a sample" problem.

### 3.1 The sample bank to synthesize

| NES voice | sample set | why |
|---|---|---|
| pulse duty 12.5/25/50/75% | 4 pulse samples (one per duty), pitched by unity key = the NES period law | 4 fixed timbres; FF3 only uses 3 (`$F5–$F7`, no 75%) |
| triangle | 1 triangle sample, fixed level | docs/35 §1.2: no volume control exists |
| noise, non-periodic | 1 white-noise sample (or S-DSP noise mode; §3.3) | LFSR output |
| noise, periodic (FF3 octaves 2–3) | tuned noise samples, or noise mode + the 50-cent sharp correction | the 93-step loop is ≈50 c sharp [V docs/35 §1.4, D docs/38 §2.6] |
| kick (FF3) | 1 recorded one-shot (§5) | the DAC slam is not synthesizable faithfully |
| FF2 hardware-fade instruments | decay shape lives in the articulation's decay/release | docs/27's GAIN rule |

### 3.2 Where the "instrument" fields go

| NES field | AKAO home | if the target cannot express it |
|---|---|---|
| duty selection | **program change** (`0x40+n`, docs/24 §2) — one program per duty | all targets express it natively |
| volume envelope (FF3 ASR) | articulation ADSR for the simple decay/fade cases; **sequence-level `0xA9` expression fades for the shaped/looping ones** | this is exactly docs/27's already-validated mapping rule (software programs → `0xA9`, hardware GAIN → articulation decay/release) |
| FF2 hardware fade bit (`$F6` `v=0`) | articulation decay, rate `(x+1)/16` s → nearest ADSR rate | docs/27's GAIN-decay precedent; tally the rate-grid loss like docs/32 §4 |
| FF3 note auto-release (3/4 sustain) | sequence-level: emit the release trigger at 3/4 of the note's total length, or shorten the note-on length | FF4 `DE DurationRate` is a percentage-per-track, not per-note — per-note is the 3/4 case only, so a fixed `DE 75`-style track default + per-note overrides where envelopes differ |
| FF2 mid-note envelope changes (ties anywhere, docs/37 §2.2) | sequence-level re-arms between the tied lengths | both targets can express it as separate events; the NES timeline is preserved |
| pitch envelope **selection** (per instrument) | there is no per-articulation LFO in either AKAO target | **convert in sequence**: emit the vibrato/slide commands at each note-on that selects that instrument (§4). This is the main "do the conversion in sequence" case the user anticipated |

### 3.3 Noise → a placeholder program plus the noise flag (FF3; user decision, 2026-10-10)

The user's design, adopted: **every noise instrument imports as a placeholder program** — any SFX
sample or even a sine wave, because the sample is never meant to sound — **and the sequence carries
an explicit noise flag** that the target's generator (or a future one) obeys. The sound comes from
the flag, not the sample.

* The AKAO SNES V1 target supports this natively — its command set already has `EC NoiseOn` /
  `ED NoiseOff` **and** the frequency command `DF NoiseFreq` (1 operand, docs/24 §2). So FF3's
  noise channel converts as: program change (placeholder) + `EC` + `DF <freq>` + the converted
  FF3 envelope/volume. **`DF`'s operand scale is [U]** — whether it is the DSP NOCT (0–31)
  directly or an index into a driver table is settled by reading the FF4 driver's `$DF` handler
  (docs/24's disassembly); the master format carries the NES period code either way.
* **The periodic rows are the one caveat.** Octaves 2–3 select the 93-step LFSR loop — a *tonal*
  buzz. The flag+`DF` path puts noise at the right clock but the S-DSP LFSR is non-periodic, so
  the pitch of the buzz is lost. Two recorded options: (a) accept it and tally (the default, per
  the user's "all noise instruments" rule), or (b) keep the short synthesized periodic sample for
  exactly those rows (the previous plan's refinement) — a per-row fidelity choice, not a format
  change.
* **FF7 target — CORRECTED 2026-10-10 (the user challenged the earlier claim, and the user was
  right): FF7's AKAO VERSION_1_0 has native noise and pitch-modulation commands.** This
  repository's own decoder table has `0xC4 NoiseOn` / `0xC5 NoiseOff` / `0xC6 PitchModOn` /
  `0xC7 PitchModOff` / `0xAC NoiseClock` (1 operand, chip-wide SPUCNT bits 8..13) plus the delay
  variants `0xCE/0xCF` and `0xD2/0xD3` (`akao_seq.cpp:56-95`); the player implements the NON/PMON
  masks and the chip-wide noise generator, known-answer tested (`player.cpp:813-833`,
  `spu_noise.h`, `test_spu_mixer.cpp`), and the FF4→FF7 mapping `EC/ED→0xC4/C5`, `EE/EF→0xC6/C7`,
  `DF→0xAC` **already exists** (`akao_snes_v1.h:125-133`). An earlier version of this document
  claimed FF7 "has no noise commands" — that was written from memory of the music census, not
  from the code, and it was wrong. Why the music-only view hid it: docs/08 §8.3's census over the
  90 songs records **zero** `0xC4/0xC5/0xAC` events and exactly **two** `0xC6/0xC7` events — the
  driver supports the flags, the music sequences barely touch them (the user's hypothesis), and
  the noise-using material is the SFX side, which is not in the psflib.
* So FF3's noise channel converts to FF7 **natively**: placeholder program + `0xC4` +
  `0xAC NoiseClock` + `0xC5`, with the converted FF3 envelope/volume. Two honest narrowings, both
  tallied: FF3's 14 noise-period codes collapse to the SPU noise clock's five effective rates
  (`spu_noise.h`'s `kNoiseFreqAdd` model — `clamped_`), and the periodic rows (the 93-step tonal
  buzz) are not expressible by the native noise on **either** target — both the S-DSP and SPU
  LFSRs are non-periodic — so the synthesized-periodic-sample option (docs/39 §3.3's caveat)
  remains the fidelity choice for exactly those rows.
* **Surface area is small**: exactly four FF3 music tracks carry a noise stream — Fanfare
  (`aa5f`), Battle (`aba6`), This is the Last Battle 3 (`b9ba`), Boss Battle (`bf61`) — plus the
  SFX-format tracks. FF1/FF2 have none.
* **Pitch-mod travels with it**: `0xC6/0xC7` (+ `0xD2/0xD3` delays) — the master format gains
  both flag events together. FF4 sources already use them, the two FF7 music events prove the
  format carries them, and the editor lanes exist for both (docs/40 Phase 5).

### 3.4 Note length: LEGATO, not slur — and only where the target has the command (IMPLEMENTED 2026-10-11)

A NES note sounds its whole written span: the driver re-writes the channel's registers per note
(`$4000` duty+volume, `$4002/$4003` period), which restarts the channel's envelope **and** applies the
volume the macro asks for at that instant. AKAO's default is the opposite — a note byte sounds for
`delta - 2` unless slur or legato is in force (`akao_seq.cpp:276`,
`tools/vgmref/vgmref_akao.py:363`) — so an import that says nothing about it loses the tail of every
note (≈16 ms at the NES frame law this import uses).

Of the two switches that suppress that cut, **only legato is right here**, and the user's request was
exactly that: *"all 2A03 imports should have legato (not slur) mode enabled if the output driver
supports it ... This will make the NES songs sound a bit more authentic"* (2026-10-11). Measured on the
FF7 driver by A/B (docs/10 §10.5.3): **legato leaves the attack alone** (`205 Farm Boy`: 455 key-ons
with the flag on *and* off, 330 more key-offs with it off) while **slur removes the re-attack**
(`314 Tango of Tears`: 74 more key-ons with slur off). A voice that is never re-attacked never applies
the `0xA3 Volume` the landing writes at each note — which is precisely the pair of defects ("ADSRs seem
to have notes releasing when release should be instant", "I'm not hearing any volume expression set
for the macros") that had made this codec open tracks with `0xCD SlurOff` in the first place. Slur was
never the fix; it was the cut's cost being paid in the wrong currency.

So `nes_to_akao.cpp` opens every non-empty track with `0xD0 LegatoOn`, gives every note its full
duration, and closes the mode with `0xD1 LegatoOff` **before** the terminator — and the decision is a
**capability of the output driver**, not a constant in the importer:

| driver | `legatoMode` | why |
|---|---|---|
| FF7 (AKAO VERSION_1_0) | **yes** | `0xD0`/`0xD1` are in its opcode table and it honours them (docs/10 §10.5.3) |
| the SNES AKAO V1 line (FF4/5/6) | no | `akao_snes_v1.cpp`: "V1 has no slur or legato command" |
| FF8/FF9 (VERSION_3_1/3_2) | no | from VERSION_3_0 the note byte carries its own length, so there is no cut for legato to suppress |
| the 2A03 rows (FF1/2/3) | no | they are SOURCES; this field is about what an output format can do |

The flag lives on `config::MusicSystemDriver` (`config/driver.h`), the importer reads it through
`NesTargetOptions::legatoMode` (whose default *is* the running driver's answer), and a target without
the command falls back to the old `0xCD SlurOff` and puts the cost in the tally — "every note sounds
2 ticks shorter than its written span".

**Do not "just emit it and let the driver ignore it".** That alternative was considered and rejected on
evidence this repository already owns: an unknown opcode is harmless to *this project's decoder* and not
to the driver. docs/10 §10.5.3's method note measured twelve slur bytes of Tango of Tears rewritten as
`0xF3` — "unknown meaning, but harmless" in docs/02 — turning the song's 93 key-ons into 22, while the
file still decoded to the same events. Hence a capability flag and a fallback, not blind emission.

---

## 4. Modulators: the docs/32 rows for FF2/FF3 (and FF1, pending docs/36)

docs/32 §9 adopts the PS1 common LFO types 0–15 as the base shape vocabulary. The NES drivers
have no shape indices at all — every modulator is software — so each NES row is a **mapping** to
the closest base shape, with the loss stated. The badge rows are recorded in docs/32 §9 and drawn
on the regenerated chart.

### 4.1 FF2/FF3 vibrato (looping pitch envelope) → `B4`/`D8`

| docs/32 field | value for FF2/FF3 | evidence |
|---|---|---|
| kind | vibrato_pitch | [Q] docs/37 §3.2, docs/38 §4.1 |
| rate | half-periods of 3–6 frames → **8.3–16.7 Hz per ±swing**, i.e. LFO `f = 60.0988/(2·halfFrames)`; typical 5–7.5 Hz | derived from [Q] frame tables + [V] 60.0988 Hz |
| depth | ±1 period unit typical (±6.8 cents each side at A440, doubling per octave up) — **period-linear, not cents-linear** | [Q] + derivation in docs/38 §4.1; the 2× discrepancy vs [Q]'s own ±3.3 c figure is flagged [U] there |
| delay | the leading `+0:N` entry → N frames | [Q] |
| shape | **square in period space** → base set **shape 01** (bipolar square); growing-depth envelopes → the ramp family **08/0A** | [Q] envelope dumps |
| polarity | bipolar around the note's period | [Q] |
| composition | additive on the period register; **never crosses `$100` boundaries** — centre-drift and stopped-slide artifacts are real in the source and are *lost* (not reproduced) in the conversion; record them as `dropped_` with the note | [Q], both engines |

Conversion law: FF7 `B4` depth is relative cents (docs/32 §2.2) — for a period-linear source the
converter must pick the cents depth **per note register** (emit `B5` at note-on for wide-range
tracks), or accept the pitch-dependent error and tally it. FF4 `D8` is unipolar-up (docs/32
§2.1): a bipolar square source maps to **shape 2's behaviour inverted** — i.e. the conversion is
docs/32 §1.1 case 2 (half depth + offset is impossible on D8; the honest result is `not_expressible`
for exact polarity, expressible with the same +D/2 mean error FF4's own vibrato has).

### 4.2 Slides

* FF3 `$F8` hardware sweep → nearest FF4 `D6 PitchSlideOn` (semitones over a length) or FF7
  `A4`; the sweep's %-per-half-frame law (docs/38 §2.5) is finer than `D6`'s semitone law, so
  tally the rate/direction loss; `s=0` "one octave per update" maps to `D6` ±12 st.
* FF3/FF2 one-shot pitch-slide envelopes (e.g. FF3 envelope 4/8, FF2 `$BEF9/$BEFB`) → `D6`/`A4`
  one-shot slides, length = the envelope's total frames.
* The `$100`-boundary stopped-slide artifact (both engines) is not reproduced — `dropped_`.

### 4.3 Tremolo (FF3 only; FF2 has none in data)

FF3's tremolo is a looping sustain/release modification table (docs/38 §4.2): depth up to the
full envelope volume, rate 2-frame (30 Hz) at the fastest, and the offset is **unipolar-down**
(it subtracts from a decaying level). → FF7 `B8` (bipolar multiplicative): docs/32 §1.1 case 2 —
half depth, and the level offset is absorbed by the articulation's sustain level; FF4 `D7`: same,
plus `D7`'s own unverified rate law (docs/32 §2.1 `[U]`) means FF4-target tremolo rates are
`tally: undetermined_` until measured.

### 4.4 Pan

No pan LFO can exist — the NES is mono (docs/35 §3). The schema records this as the source row
`not_expressible (source has no pan)` rather than as a target gap; the conversion sets pan centre
everywhere and never emits pan events.

---

## 5. The FF3 kick: synthesis recipe for a sound that has no sample

FF3's kick is `$4011 = $FF` then `$00` in the same video frame — a full-scale DAC pulse pair
(docs/38 §3). **Project decision (2026-10-10): nothing may be recorded from the originals, so the
kick is synthesized in the application itself** — this section is the recipe; the earlier
"record from emulation" recommendation is superseded.

1. **Control signal**: a rectangular pulse in the DMC level — 0 → 127 → 0 — held for the width
   `W` between the two register writes. The writes are 36/8319 (during the tick's script
   processing) and 36/81BF (the same frame's APU-update pass), so `W` is bounded by one video
   frame (≤ 16.6 ms) and realistically ≈ **0.3–1.5 ms** (a few hundred to a couple thousand CPU
   cycles of intervening work) [D timing structure + inference for the exact width]. `W` is the
   recipe's one calibration knob; ship the default at ≈0.8 ms and keep it a named constant.
2. **Through the mixer model, not around it** [V https://www.nesdev.org/wiki/APU_Mixer]: the
   audible signal is `tnd_out = 159.79/((1/((tri/8227)+(noise/12241)+(dmc/22638)))+100)` — with
   the other channels silent that is a 0 → ≈0.57 → 0 full-scale step pair; with triangle/noise
   sounding, the same formula **compresses them for the pulse's duration** (the ducking). A bank
   builder that renders the pulse through this formula gets the snap for free; a later fidelity
   step can render concurrent channels through the same formula to get the ducking as a
   sidechain.
3. **Through the output filter chain** [V APU Mixer]: first-order high-pass at **90 Hz**, another
   first-order high-pass at **440 Hz**, first-order low-pass at **14 kHz** — the 440 Hz high-pass
   is what turns the DC pulse into the tight double transient with the low thump tail.
4. **Result**: a procedurally generated one-shot (generated at import time by the bank builder,
   not a shipped asset), stored as the kick articulation's sample in the docs/12 shape.
5. **Verification without a reference recording**: the gate asserts the *model*, not a waveform —
   the synthesized pulse's parameters (dmc weight 22638, the three filter cutoffs, `W` within the
   derived bounds) must match this section, and the rendered spectrum must show the expected
   double-transient + low tail. A listening check against the game remains the human's call; the
   automated gate can only pin the model.

The same recipe is the fallback for any NES timbre that resists sample-bank synthesis — but only
the kick *requires* it, and everything else in the bank is generated from the waveform laws (§3).

---

## 6. Loop information: model, conversion, and the editor

### 6.1 What the three engines have

| | FF1 | FF2 | FF3 | FF4 (target-side reference) | FF7 (target-side reference) |
|---|---|---|---|---|---|
| loop open | `$D0` (infinite) / `$D1–$D7` (counted) — **the pointer follows the command** | `$F7 nn` / `$F8–$FB` (n = 2–5) | `$FB nn` | `E0 count` (0 = infinite) | `0xC8` |
| loop close | **none** — the command sits at the body's END and carries the destination | `$FC xx yy` (explicit dest) | `$FC xx yy` | `F0` | `0xC9 count` (0 = 256) |
| nesting | none (a counted loop inside `$D0` is the one exception) | 1 level | 2 levels | 4 levels | 4-deep decoder stack |
| break | none | `$FD xx yy` odd-pass | `$FD xx yy` odd-pass | `F5 count,dest` LoopBreak | — (`0xCA LoopAgain` = ×2) |
| end | `$FF` global (only the Ending track uses it) | `$FF` global + resume-previous-track | `$FF` per channel | `F1` | `F1` |
| count semantics | **`$Dn` body plays n+1 times** (the count is repeats; `Music_LoopCode` sets n then jumps) | counter decremented then tested | counter decremented then tested | driver stores `count+1` (docs/24 §2.1) | `0xC9` operand is a real count, 0 = 256 (docs/10 §10.8) |
| gotcha | one counter per channel; loop data inline | ends-as-if/else, subroutine emulation [Q] | same [Q] | songs may never reach `F1` (docs/24 §2.1) | the old "operand always 0" misread cost three rounds (docs/10 §10.8) |

### 6.2 The model to store (and show in the sequence editor)

Record loops as **edges, not ranges**, because all three NES engines (and FF4's `F5`) allow an
end/break whose destination is not its own begin:

```
per track:
  loops[]      : { beginOffset, count }          // the $FB/$F7
  loopExits[]  : { endOffset, destOffset, kind }  // kind = repeat | oddBreak | goto
  songLoop     : { beginOffset }                  // the outer loop the song returns to
```

This generalises the repository's FF7 model (`Track::loops`, `loopPoint`, `loopEnd` — docs/10
§10.8) with the two things NES data adds: **explicit destinations** on every exit and the
**odd-pass break**. Playback unrolls exactly as the FF7 player already does (docs/10 §10.8: the
decoder does not unroll, the player does, and the timeline shift is carried past the loop end).
In the editor, the representation that falls out is one highlighted region per `loops[]` entry
with its count badge, plus arrows for `loopExits[]` — the same visual the transport already needs
for FF4's infinite loops (docs/24 §2.1's Prelude has no `F1` at all).

### 6.3 Conversion to the AKAO targets

* Counted loop → FF4: `E0 count` … `F0` (1:1 for FF2/FF3's `FB/F7`+`FC` when the destination
  is the begin); FF7: `0xC8` … `0xC9 count` — with FF7's 0 = 256 semantics, an *infinite* NES
  loop converts as docs/24 §"infinite FF4 loop" already prescribes: **one pass plus the loop
  point, `0xC9` operand 1**, and the sequencer's Loop toggle repeats it.
* **Count semantics must be normalised first**: FF1's `$Dn` plays the body **n+1 times** (n is
  repeats — docs/36 §2.2), while FF4's `E0 count` stores `count+1` internally (docs/24 §2.1) and
  FF7's `0xC9 count` counts plays (docs/10 §10.8). So FF1 `$Dn` → FF4 `E0 n` → FF7 `0xC9 (n+1)`;
  assert the normalised play count in the gate rather than trusting any single engine's operand
  meaning.
* FF1's loop command sits at the body's **end** (a jump-with-counter), so converting to FF4/FF7's
  open…close shape is a restructure: emit `E0`/`0xC8` at the pointer target and `F0`/`0xC9` where
  the `$Dn` was.
* Odd-pass break (`$FD`) → FF4 `F5 count,dest` is the near-exact analogue (jump once the count is
  reached); FF7 has no counterpart → **duplicate the sequence**: emit the loop body twice, with
  the odd-pass material appended to the first copy, and tally `folded_` ("odd loop break became
  duplicated sequence", with the byte cost). This is the user's "do the conversion in sequence"
  rule applied to control flow.
* FF2's resume-previous-track has no AKAO home and no standalone-song meaning — record it, don't
  convert it. And FF2's **sq1-pitch-envelope RAM alias** (docs/37 §3.2) means the *source data*
  for sq1 vibrato is unreliable: the converter should read sq2's vibrato as the lead line's and
  record sq1's pointer as `dropped_` when it collides, rather than emitting a vibrato the original
  hardware never played.

---

## 7. The loss/tally table (converter contract)

| source feature | FF4 target | FF7 target | tally |
|---|---|---|---|
| NES note runs to the next channel write (no gap) | **no legato command**: the ordinary `delta - 2` cut stands, and slur is NOT used instead (it would keep the span by removing the re-attack that applies the volume macros) | **`0xD0 LegatoOn`**: the full written span, re-attack intact (§3.4) | one entry on a target without `legatoMode`, naming the 2-tick cost |
| 4-bit volume 0–15 | scale ×8.5 | ×8.5 | `clamped_` (quantisation ±0.5 NES unit) |
| period-linear vibrato depth | not_expressible exactly (FF4 absolute-register up-only) | expressible per-note register; pitch-dependent error if one depth is used | `folded_` with the cents at the arm register |
| vibrato square shape | FF4 has no shape operand (docs/32 §2.1) | `B4` shape 01 | `folded_` (shape chosen) |
| growing-depth vibrato (FF2 ×2) | re-arm `D8` per stage | re-arm `B4/B5` per stage | none (sequence-level) |
| `$100`-boundary artifacts | lost | lost | `dropped_` with note |
| tremolo unipolar-down | `D7` case-2 mapping | `B8` half-depth + sustain offset | `folded_` |
| hardware sweep `%`-law | `D6` nearest semitones/length | `A4` | `clamped_` with the ratio |
| odd loop break | `F5` | duplicate body | `folded_` |
| noise channel (FF3) | placeholder program + `EC`/`ED` + `DF` (native noise) | **native**: placeholder program + `0xC4`/`0xC5` + `0xAC` NoiseClock; clock 14 codes → 5 SPU rates; periodic rows not expressible on either target | `clamped_` (clock collapse; both targets) / sampled periodic rows remain the fidelity option |
| FF2 mid-note env changes | re-arm between ties | re-arm | none |
| mono | pan centre | pan centre | none |
| kick DAC slam | procedural one-shot (synthesized through the mixer+filter model, §5) | same | none (§5) |
| FF2 resume-previous-track | record only | record only | `dropped_` |

---

## 8. Sequencing (documentation first — NOT IMPLEMENTED)

Following docs/32 §5's pattern and the repository's D10 (every format claim gets an oracle-backed
test):

1. **This document set** (35–39) is the reviewable prose; nothing is implemented.
2. A `driver.h`-style registry for the three NES drivers (tick law, length table, channel count,
   envelope table addresses) — asserted, with sources beside the constants, exactly like
   `config/driver.h`.
3. Decoders per game walking docs/36–38's tables, with the shared-data traps (docs/38 §1.1,
   docs/37 §1) represented as shared channel blobs.
4. The converter emitting the §2–§6 mappings with the §7 tallies wired to the existing counters
   (`akao_snes_v1.cpp:562-615` pattern).
5. Gates: per-game known-answer sequences (hand-transcribed bars), a rendered-output comparison
   against an NSF/ROM emulation of the same bar (the NES oracle; the same role Mesen plays for
   FF4), and loop-edge round-trips. The FF3 kick gate asserts the §5 recipe: the *model* (mixer
   formula, filter cutoffs, pulse width bounds) — there is no recorded reference, by decision.

## 8. THE MAPPER: A NES IMPORT CAN MAP ONTO THE OUTPUT DRIVER'S BANK

**Until this round a NES import could only REPLACE.** `openNesSong` synthesized the 2A03 voices and handed them
to the Player, and the comment said exactly that — *"THE NES BANK IS SYNTHESIZED PER VOICE, so there is no
mapping modal here"*. The user asked for the other half of the SNES path's deal:

> *"FF1/2/3 only ever replaces, can we enable the mapper for it too? (and also the closest match defaults should
> be the specs listed below)"*

and the spec: pulse 12.5 → moog, pulse 25 and 75 → prophet, pulse 50 → bsine, triangle → tri5, kick → kick.

### 8.1 The defaults are data, PER OUTPUT DRIVER

`core/include/akseq/codec/nes/nes_mapping.h` holds one table per driver, keyed by the driver's stable id. The
user's own reason for it:

> *"I dunno this might have to change when we add more drivers, which means we'll have to build into our
> instrument manifest defaults for each output driver we start supporting"*

A driver with no table yields an empty program map, which is what keeps replace mode the behaviour of every
driver this build ships no defaults for. The FF7 table, with the name each number was chosen by so a reviewer
can check it against the manifest:

| NES voice | FF7 program | name |
|---|---|---|
| pulse 12.5 | 3 | moog |
| pulse 25 / 75 | 2 | prophet (the name appears twice, 2 and 11; the first is used) |
| pulse 50 | 1 | Bsine |
| triangle | 21 | triS — the spec's "tri5" is this instrument, spelled with an S |
| kick | 64 | kick |
| noise / noise (periodic) | 0 | Sine Wave Mid — see below |

### 8.2 The noise channel: mapped, with a "noise" checkbox

The user first ruled it out —

> *"noise shouldn't have to be mapped by the way, it should stay the sine wave with the noise flag enabled"*

— and then refined it:

> *"nah let it be mapped. You can put a little noise checkbox beside the instrument they choose and keep it
> enabled"*

So the noise voices ARE mapper rows (defaulting to the driver's own sine, program 0) and their rows carry a
**noise** checkbox, checked. Checked (the default, and what every import did before) the codec emits
`0xC4 NoiseOn` / `0xAC NoiseClock` as it always has, so the target's noise generator replaces the mapped
sample's data and the chosen instrument is the voice it is built around. Unchecked, those two events are
dropped and the mapped instrument plays as an ordinary tone; `NesTargetTally::noiseFlagsDropped` counts it.

### 8.3 What an import does now, and what was measured

`openNesSong` prepares the FF7 image and the target catalogue (the modal's OUTPUT column), then offers
`InstrumentMappingDialog` with one row per 2A03 voice, the driver table's program as that row's PREFERRED
choice — a row with one is not marked as a name match, because it was a decision rather than a similarity
guess. The dialog's **Replace Soundbank** button keeps the synthesized bank, which is the old behaviour.

A check cannot click a modal, so `AKSEQ_NES_MAP=1` takes the table itself — the same decision a user makes by
accepting the dialog on its defaults. Measured through the real import path, FF3 song 42 mapped:

| | programs in the export | track rows |
|---|---|---|
| replace (default) | 28 / 14 / 1 / 76 … (the NES bank's own numbers) | 2A03 voices |
| mapped | 2 / 1 / 3 / 0 … (the FF7 catalogue) | `Sine Wave Mid`, `prophet`, `triS`, `Sine Wave Mid`, `kick` |

`tests/nes_to_akao.cpp`'s mapper section (124 checks, 0 failures) compares every default by NAME against
`FF7PSF/instruments.json`, covers all sixteen instruments of all eight voices, counts the offered rows (8,
two of them flagged for the checkbox), measures both checkbox states on the emitted `0xC4`/the tally, and
asserts that a driver with no table offers nothing and defaults to nothing.

