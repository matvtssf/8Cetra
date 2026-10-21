# 110 — PSX modulation, pitch and slur: measured on the retail drivers, and carried into the model

The user, 2026-10-20: *"playback bug squashing now. We need to measure the LFOs, pitch shift/pitch slides/etc.. If
there's such a thing as slurring in this driver, we need to support it too."*

This document records what was measured on the **real PlayStation drivers** through the PSF-SPU-Player oracle
(headless `psf_spu_trace.exe`, SPU PITCH/VOLL/VOLR/KEYON/KEYOFF register traces), the law each source uses, how
the two PSX importers carry it into the canonical model, and what is still approximate. The FF9 output side of
the same question (what VERSION_3_2 does with `B4/B5/B6`, `B8/B9/BA`, `A4`, `CC/CD`, and the export-base hazard)
is docs/109.

Research artefacts (scratch only, not shipped):
`scratch/pxresearch/impl_sonyseq/MEASUREMENTS.md` + `measure_mod.py`/`summarise_mod.py` + `measure/trace/*.jsonl`
(Sony), `scratch/psxresearch/impl_sntp_lfo/MEASUREMENTS.md` + `harness.py`/`probe.py` + `work/*.psf`/`*.jsonl`
(TOSE), `scratch/psxresearch/impl_ff9writer/` (target, docs/109).

## 1. The answers, family by family

| question | Sony SEQ+VAB (FF5 PSX, FF1 Origins) | TOSE SNTp (FF6 PSX, CT PSX) |
|---|---|---|
| driver LFO? | **None.** No vibrato/tremolo/auto-pan engine; every modulation CC and every NRPN path is inert (§3.2) | **Yes** — four per-frame triangle/square generators: auto-pan (`0xD0/D1`), vibrato (`0xD2/D3`), tremolo (`0xD4/D5`) (§4.2) |
| pitch modulation? | The **bend wheel only**, 14-bit, per-tone range, program-attributed, **instant**, no key-on persistence (§3.3) | Per-note `0x88` tuning (already baked), `0xC0` track offset, and the `0xD6..0xDA` quadratic **pitch slide** (§4.2) |
| portamento? | **None** — CC5/CC65 and the NRPN portamento attributes measured inert | **None** (no such opcode) |
| slur/legato? | **No slur command and no sustain path** (CC64 does not hold notes). The audible "legato" is ADSR release + written overlap (§3.4) | **No slur/note-off/tie/rest opcode.** Legato is gate-vs-gap; a genuinely overlapping note takes a new voice — exactly the overlap lanes already emitted (§4.4) |
| what the importer now emits | periodic bend runs → `B4/B5/B6` vibrato; one-shots → instant `0xA4` steps + `0xD8` fractional residual; **no dropped bend class** | the four LFO/slide engines → `B4/B5/B6`, `B8/B9/BA`, `AA`+`BC/BD/BE`, key offset + `A4` ramps |

## 2. Model vocabulary used (existing commands, no new ones)

| model command | meaning (docs/77 §2, docs/71 §3) | Player | FF9 V3 writer |
|---|---|---|---|
| `0xA4 length, s8 semitones` | pitch slide; resets at every note-on | implemented | identity |
| `0xB4 delay, rate, form` + `0xB5 depth` + `0xB6` | vibrato: delay/rate/shape, depth (bit 7 = coarse ±700 vs ±50 cents) | implemented | identity |
| `0xB8`/`0xB9`/`0xBA` | tremolo: delay/rate/shape, depth, off | implemented | identity |
| `0xAA` pan, `0xBC`/`0xBD`/`0xBE` | pan and pan-LFO rate/depth/off | implemented | identity |
| `0xC0` transpose, `0xD8` fine tuning | per-note/track pitch offset | implemented | identity |
| `0xCC` / `0xCD` | slur on / off | implemented | identity (CD was a drop; docs/109 §2 measured it real) |

The importers replicate every sticky modulation/volume/pan/program state onto **every overlap lane**, exactly as
the existing `A1`/`A3`/`AA`/`C2` bakes, so a punched-up lane starts from the same state as its source channel.

## 3. Sony libsnd (FF5 PSX, FF1 Origins)

### 3.1 Rig
Synthetic Sony SEQ+VAB packs in the real player (`probe_*.psf`, `scratch/pxresearch/sonyseq/player/ff5/`) were
traced while sweeping each controller. 90+ probes; tables in `MEASUREMENTS.md`.

### 3.2 Everything that is NOT a pitch bend is inert
Measured **0.0 cents pitch and 0 volume change** for: CC1 (including a 0..127 sweep during a held note), CC2, CC4,
CC5 (portamento time), CC64 (damper — the note still key-offs at its written length; it does not hold), CC65
(portamento on), CC76/77, CC84, CC91..CC95, CC121, and every NRPN path the Sony manual documents (mode 0..4
Off/Vibrate/Portamento/both/Reverb, vibrate time/depth, portamento depth/time) — **including with the VAB tone's
`vibW/vibT/porW/porT` patched non-zero**, confirming the manual's "not currently supported" on the retail driver.
RPN 1/2 tuning is inert too.

The two live non-bend controllers:
* **CC11 expression is live and SQUARED** (127/96/64/32/16/0 → VOL 10157/5803/2578/644/161/0, ratios match
  (cc11/127)²; also live mid-note). The importer previously baked it linearly; fixed.
* **RPN 0 (pitch-bend sensitivity) is live**: CC101=0, CC100=0, CC6=12 makes a full wheel move
  +1200/−1200 cents, overriding the tone's range; a program change reloads the tone (override lost).

### 3.3 The bend law (closes docs/100 §4.4's OPEN item)
* 14-bit LSB-first, centre `0x2000`; full scale = the tone's `pbmin/pbmax` semitones; **instant register step at
  the event tick**, never a glide; the SPU quantises sub-cent steps.
* **No persistence into a key-on**: a note keyed after any bend starts at centre (bend-before-note probes). Bends
  are applied to **sounding voices only** — so per-note key baking would be wrong, and the importer no longer does it.
* Attribution is **per PROGRAM of the sending channel**, not per channel: two channels sharing a program both move;
  a voice on a different program never moves; a key-split program's voices move by their own tone ranges.
* A voice keyed on mid-bend is repositioned by the **next** bend event of that program (absolute recompute from
  its key-on pitch).

### 3.4 No slur, no sustain
CC64 (damper) is inert in every way — the voice deactivates at the note's written length (measured 0.226 s), it
does not hold until the pedal is released. Combined with CC5/CC65/CC84/NRPN portamento, the driver has **no form
of slur/sustain/hold**: the audible legato is ADSR release + overlapping written notes, which the model already
preserves (full written spans, overlaps split into lanes). There is also no slur status byte in the format.

### 3.5 Implemented conversion
* Every source bend is classified **inaudible / vibrato / slide**; the totals still equal the source bend count
  exactly. **Dropped = 0 on both corpora** (was FF5 3,987 + FF1 141 events).
* Periodic run → `B4` (rate from the measured event period; form from the run's own levels: 1 square / 9
  triangle / 6 sine) + `B5` (exact inverse of the Player's measured depth law) + `B6` at note end.
* One-shot movement → **instant `0xA4` steps of length 1** per whole semitone crossed + `0xD8` tuning for the
  residual on the Player's attainable 6.25-cent grid (worst case ~3.1 cents). Sub-semitone gestures are therefore
  carried instead of dropped.
* RPN 0 parsed as channel bend sensitivity (cleared by program change); `0xD8` reset before each note (measured: no
  carry-in); CC11 squared law fixed and mid-note re-baked at its own tick.
* Corpus: FF5 56/56 — 150,951 events / 63,795 notes / 16,117 bends → inaudible 4,551, vibrato 10,060, slide 1,506,
  carried as A4 838 + D8 910 + B4 arms 1,164 (159 square runs). FF1 36/36 — 113,576 / 46,987 / 2,245 bends → A4
  120 + D8 103 + B4 arms 256 (7 square runs).

### 3.6 Residual approximations
`A4` is whole semitones and `D8` is a 6.25-cent grid (the wheel resolves ~0.02 cents); the target `B4/B5` law is
asymmetric as measured on FF7 (+1.0/−0.5 semitone for a 100-cent source), so a symmetric source wobble renders
slightly asymmetric; a streamed-bend "vibrato" has no real LFO period, so its form/rate come from the run's shape;
a channel that never selects a program behaves inertly for bends in the driver while the importer assumes default
program 0 (unobservable in both corpora).

## 4. TOSE SNTp (FF6 PSX, CT PSX)

### 4.1 Rig
The driver only runs inside the real PSF lib, so complete synthetic packs (1-record SNTp bank, sample id 44 from
the library table, tune word `0x3C00` so key 60 = PITCH 4096) were patched into the staged FF6 101a overlay and
traced. All four modulators update **once per driver frame** (register updates exactly 735 samples ≈ 60 Hz; the
provider timer is ~4% fast per docs/103, so laws are stated on the 60 Hz clock).

### 4.2 The measured laws
* **`0xD2/0xD3` vibrato** — triangle ±L, step D per frame; pitch offset = phase/4096 semitones ⇒ amplitude ±L/4096
  st (measured: L=`0x100` → ±6.3 c, `0x400` → ±25.1 c, `0x1000` → ±100.1 c); rate 15·D/L Hz (period 4L/D frames;
  `0x400`/`0x40` = 0.94 Hz). D ≥ 2L bounces every frame ⇒ 30 Hz two-step square (FF6 `313`: L=`0x1F4`,
  D=`0x1FFF`, measured PITCH alternates ±12.2 c).
* **`0xD4/0xD5` tremolo** — triangle accumulator between +min(D, 0x7F−volume) and −D, added to track volume before
  the pan/volume law; measured VOLL 3775..1855 at D=`0x40`/V=`0x7F` (127..63 of 127); rate
  30·|R|/(min(D,V)+min(D,0x7F−V)); at/above range ⇒ 30 Hz square.
* **`0xD0/0xD1` auto-pan** — triangle between pan endpoints `(arg&0x7F)+1` and `(arg>>7)+1`; pan = phase>>6; rate
  30·|D|/((hi−lo)<<6); fast ⇒ 30 Hz square. Source pan law measured: one side full, quiet side = 60·pan−65 linear
  below centre / 60·(0x81−pan)−65 above.
* **`0xD6..0xDA` pitch slide** — start S (`D6` signed, `D9` raw, `DA` negated), target T frames (`D7`, resets
  progress), speed V (`D8`); the engine adds offset(x) = (2V·x(1−x)+S·x²)/256 semitones to every sounding voice,
  x = progress/T, last update at x=(T−1)/T. Measured finals: S=`0x400`, T=`0x100` → +3.97 st; S=`0x200` → +1.97 st;
  S=`0xFE00` → −2.01 st; S=`0x400`/V=`0xFE00` dips −0.5 st mid-slide, ends +4 st.

### 4.3 Implemented conversion
* Vibrato → `0xB5` depth (solved through the model's asymmetric ±law incl. bit 7 coarse) + `B4` (delay 0, rate code
  on the 243.75 Hz model clock, form 9 triangle / 1 square) + `B6` at the source's stop tick.
* Tremolo → `0xB9` depth, `B8` (delay 0, rate, form), `BA`; auto-pan → `AA` centre + `BD` depth, `BC`, `BE`.
* Pitch slide → a **per-note key offset** (whole semitones at the onset) plus `A4` integer-semitone ramps that are
  relative to that onset offset (the model's slide resets at every note-on, the source's track offset does not);
  per lane; ≤24 segments/note; duration T frames → ticks via T·BPM/75 at the start tempo.
* Counters: `stats.autoPanCommands` / `vibratoCommands` / `tremoloCommands` / `pitchSlideCommands` carry the source
  commands (FF6 34/20/28/0, CT 355/2/0/0), and `droppedEvents` falls by exactly that set (FF6 334→252,
  CT 585→228). Census unchanged: FF6 85 / 206,649 / 78,752; CT 75 / 141,469 / 84,517; 0 unknowns.

### 4.4 Legato/slur
There is **no slur/legato/note-off/tie/rest opcode** in SNTp (all 128 jump-table entries named, docs/102 §7.1), and
the oracle proves it audibly: a gate-48 note followed at 48 ticks (abut) / 24 (overlap) / 72 (rest) shows the first
note keying off at its own gate end, an overlapping second note taking a **new voice**, and a rest releasing — i.e.
overlap is genuine two-voice polyphony, which is exactly what the importer's overlap lanes already emit. Nothing to
port; no counter needed.

### 4.5 Residual approximations (all named in per-song diagnostics)
Depth/rate operand rounding; the source's `0xD2` phase reset is not modelled (model restarts at last key-on);
tremolo model swing is symmetric while the source clips at the volume ceiling; the model pan LFO is a balance while
the source only attenuates one side; `0xD0`=0 freezes pan mid-triangle in the source while the model holds centre;
`0x84` writes inside an active sweep (CT 102/311) are inaudible in the source but used as the model base; slide
quantises whole semitones (≤0.5 st at an onset, ≤1 st per step), tempo change inside a traversal uses the start
tempo; a slow small-depth triangle turning-point −100-cent oracle quirk is excluded/documented (no corpus song hits it).

## 5. What the FF9 target does with it

The model commands above are written to VERSION_3_2 as identity bytes (`A4`, `B4/B5/B6`, `B8/B9/BA`, `AA`,
`BC/BD/BE`, `C0`, `D8`, `CC`) and the FF9 importer preserves them; **`0xCD` was a named drop and is now identity**
(docs/109 §2: dropping it let a converted slur run to the end of a track). Slur is **real** on V3_2 — a following
note retunes the sounding voice with no KEYOFF/KEYON; `CD` clears the flag; a rest clears it; the flag is latched at
the note's onset. That corrects docs/104 §1.4's earlier negative result, which was measured in document 119 whose
slur path is pruned.

**Export-base hazard (docs/109 §8-§9):** an FF9 document's text is pruned to the code paths/data its own song
uses, so a base document may not carry a command or a vibrato form the converted song needs (105 has form 5 only
and AD/B1/B2/BB width 0; 416 is the only corpus user of `A4`/`B8`; 315 lacks AD/B1/B2/BB). This round implemented
the measured base-capability rule: the model form is translated to a form the base actually renders, a form with
no audible match is dropped with a named diagnostic, and a dead command (`A4`, `CC`/`CD`, ADSR setters) refuses
the export naming the command and base (suggesting `416 Final Battle`); a zero-filled fixture base and a null
capability pointer keep the old byte-identical output. So a converted song's vibrato now sounds on the default
105 base (measured 73.9 cents after translation, 0.0 before), and a song with slides/slurs over 105 gets a named
refusal instead of exported silence. The source-side laws here are independent of that rule.

## 6. Verification

* `tests/ps1seq_import.cpp`: **224 checks, 0 failures** — new fixture-free sections [3b] (inert CC/NRPN produce zero
  modulation and 7 counted drops; RPN0=12 gives an instant +12-semitone A4 vs +2; a 25-cent gesture becomes A4+D8
  reproducing 25 c; square/triangle run forms; 6-semitone one-shot ramp sums exactly with no drops) and [3c] (real
  Player render: pitch register 4096→4597 = +200.4 c for a +2-semitone bend; vibrato swing 158.6 c).
* `tests/sntp_import.cpp`: **2,724 checks, 0 failures** — new section [2b] pins exact events/ticks/operands for all
  four modulators + a mid-slide key-bake case; corpus assertions pin carried totals and a modulation-vocabulary
  invariant; Player render proves 168 c vibrato sweep vs 1.5 c steady, and a 400-cent slide rise.
* FF9 chain: `psx_to_ff9_conversion` **86 checks** (FF5/FF1/FF6/CT linearised identity); FF6 102/106 and CT 102/201
  round-trip every key/gate with the new commands present.
* Full `ctest` and every `--selftest-*` are re-run in the integration round; see the commit body.

## 7. Named limits

* Source-side approximations are listed per family above; none of them is a silent drop — every carried/approximated
  class is counted and named in `stats.diagnostics`.
* The FF9 export's audibility of these commands depends on the chosen base document's pruned runtime tables
  (docs/109); the export-side capability rule is the follow-up for that, not a source-law gap.
* Sony's wheel resolves far finer than the model's 6.25-cent grid; the residual is quantified, not hidden.
* The Sony driver has no LFO/slur at all, so "supporting" it for FF5/FF1 means faithfully reproducing the absence
  (bend-only modulation, ADSR+overlap legato), which the report below the diagnostics states.

## 8. Change log

* 2026-10-20 — round opened by the user's request; Sony libsnd and TOSE SNTp measurement + implementation landed;
  see docs/109 for the VERSION_3_2 target-side measurement and the export-base capability question.

## 9. Correction (2026-10-20, round 4): the B4 rate law and slurs under a vibrato

The user heard FF5 PSX and reported two things the first implementation got wrong: *"The vibrato is missing
except for that one weird spot in Silent Beyond"* and *"the slurs aren't playing … there isn't even a pitch bend
parsed and the vibrato is erroring out during the parts where there's supposed to be slurs."* Both were real:

1. **The B4 rate code ignored the wave form.** The Player's law is
   `hz = (6.25 * 39) / (code * loopLength(shape))` (`player.cpp` `lfoRateHzForCode`; loop lengths from
   `play/lfo_forms.h`: shape 1 square = 2 entries, shape 9 triangle = 16, shape 6 sine = 39). The importer used
   `code = 6.25 / hz` for every shape, which plays a square run ~19.5x too fast and a triangle run ~2.4x too
   fast. A two-level streamed vibrato therefore rendered as ~61 Hz roughness instead of ~4.5 Hz: the vibrato was
   inaudible everywhere except where the source's own extremes happened to be slow enough to still be heard.
   `vibratoRateOperand(hz, shape)` now uses the shape's own loop length.
2. **Vibrato vs slur was decided by "any direction change".** A slur gesture in this format is a bend up and
   back (one reversal); a held bend dithers by a few wheel units every 40–80 ticks. Under the old
   `directionChanges >= 1` rule both became a B4 vibrato whose depth was the whole run's peak-to-peak — the
   slur disappeared and the vibrato sounded like a warble. Detection is now RATE-based: a vibrato needs
   `>= 4` reversals with a mean half-period `<= 30` model ticks. Everything else is carried event by event
   as A4/D8 movement, so a slur is always a pitch bend the user can see.
3. **A vibrato on a moving centre** (the Silent Beyond ending: a ramp up to +0.85 st, a 1.7 s hold with dither,
   a ramp back) is now decomposed: a least-squares trend is carried as A4/D8 and only the residual oscillation
   as B4/B5. Before this the whole gesture was one B4 arm per note and there was no A4/D8 at all.

Measured effect (`psfinfo --psx-import`): 218 The Silent Beyond `a4=78 → 192`, `d8=77 → 223`, the four
B4 arms in the ending passage drop to 9 smaller arms over the whole document and the ending now carries pitch
bends; 103 Four Valiant Hearts' 25 vibrato runs now arm B4 at the triangle law for ~4.5 Hz and the B5 depth
produces the source's ±10-cent swing (oracle PITCH alternates 3438/3458 every ~110 ms). FF1 Origins keeps 90 B4
arms (6 square runs). Guards in `tests/ps1seq_import.cpp`: `[3b2]` pins the 103 rate/depth and the 218 ending
A4/D8, case (f) pins the triangle rate through the 16-entry loop, case (h) pins that a single up-and-back bend is
a slur with no B4, case (i) pins the slur-under-vibrato decomposition.

* 2026-10-20 — round 4: the user's follow-up on FF5 PSX (vibrato rate law, slur gestures, vibrato on a moving
  centre); docs/110 §9, tests [3b2] + cases (f)(h)(i).

### 9.1 Correction (2026-10-20, round 5): the flute at 4:55.53 and the quantisation dither

The user: *"the flute at track 1 measure 108 4:55.53 is freaking out and playing incorrect notes."* Correct, and the
notes themselves were right — the pitch was wrong. The long note (source tick 205560, key 79) holds centre for
~0.7 s, then ramps once, holds and returns. The sequence dithers its bend register there (8191/8193, then
11592/11692 — 100-unit steps every 80 ticks). Round 4's classifier counted that 100-unit quantisation as
oscillation, and the "moving centre" it carried was a least-squares line over a run that spans several gestures;
the line drifted toward the upcoming ramp and put the note a major third sharp at its start, then kept climbing
while the source held still. Measured on the model: A4 steps of +3/-2/+1/-1 and a B4 arm with depth raw 0x90
(~±150 cents) at the note-on.

Fixes in `sony_seq_import.cpp`:

* reversal detection has a deadband of 4% of the wheel (~164 units), above the sequences' 100-unit quantisation;
  a held bend therefore reads as a slur, not a vibrato;
* the oscillation's depth is the MEDIAN half-swing between consecutive reversals, not the run's global
  peak-to-peak (a run may contain ramps and holds; the global range reported the ramps as depth);
* the moving centre is a LOCAL LINEAR fit whose window is one cycle derived from the MEDIAN reversal spacing
  (median, not mean: the streams oscillate in bursts, and the mean spacing made the window long enough to see a
  ramp before it started).

Measured effect on 218: `vibrato=162/b4=12` -> `vibrato=0/b4=0, slide=629`, `a4=132 d8=123`; the flute's
centre window now carries no pitch event before the source's ramp, its note keys are 76,77,76,77,79, and the
ending gestures are carried as A4/D8 staircases (the intended slur). Genuine streamed vibrato is unaffected:
103 Four Valiant Hearts still arms 25 B4/B5 arms at the shape-correct rate (tests [3b2] and cases (f)(h)(i) still
pass). New guards: the flute window / note keys / no-arm check and the channel-6+7 bend-gesture check (2+ tracks,
positive net A4 semitones) in `tests/ps1seq_import.cpp`.

* 2026-10-20 — round 5: the Silent Beyond flute fix (deadband, median leg swing, median-spacing centre); docs/110
  §9.1, tests [3b2] extended.

### 9.2 Correction (2026-10-20, round 5b): the delayed LFO on the held high note

The user after hearing 9.1: *"I hear the slurs on the flute, when it gets high it's supposed to delay slightly
and have an LFO for vibrato."* Correct: the 8191/8193 and 11592/11692 alternation is a STREAMED VIBRATO on a held
centre, not quantisation noise. Modeling it as one run-level gesture cannot express it (the run also contains the
slurs on both sides), so the conversion now detects VIBRATO STRETCHES inside a bend run:

* reversals are tracked on the stream (deadband 4 wheel units, above the LSB dither);
* a stretch is a maximal series of reversals that are FAST (spacing <= 40 model ticks) and LARGE (leg
  half-swing >= 0.003 of the wheel, ~25 units — far above the LSB, below the 100-unit vibrato step);
* the stretch's centre is carried as A4/D8 (local linear fit over one cycle, window from the median spacing);
  its depth is the MEDIAN leg half-swing and its rate the median half-period, so a stretch on a moving centre
  keeps its slur;
* B4 is armed at the note start with the stretch's own DELAY operand and B6 ends at the stretch's end, which is
  exactly the source's delayed LFO (the user's "delay slightly").

MEASURED 218 after 9.2: `vibrato=46, b4=4, slide=583, a4=100, d8=89`; the flute's long note at 4:55.53 arms a
B4 with delay 112 model ticks (~1.6 s, after the ~1.36 s ramp), rate 3, shape 9, depth 9, followed by
PitchSlide/Tuning steps on the slur; tracks 6/7 (the "strings" of the 3:46.87-3:48.22 gesture) carry the whole
A4 staircase. 103 still arms 31 B4/B5 arms (29 triangle, 2 square) and its rendered vibrato check passes.

* 2026-10-20 — round 5b: stretch-based delayed vibrato; docs/110 §9.2, tests extended for the flute arm delay.

### 9.3 Measured against the retail driver (oracle log 4:38-5:27)

The user loaded the real song in the PSF-SPU-Player and asked for a full register log of model **4:38-5:27**,
warning that the driver is a dynamic priority voice system (tracks are not channels). Captured through the MCP
oracle (headless, same emulator core) into
`scratch/psxfix/218_438_527_writes.json`: **30,131 register writes** for trace 289.8-341.2 s, which is model
4:38-5:27 (trace = 0.404 + model x 62.5/60). The log has every PITCH, KEYON/KEYOFF, VOLL/VOLR, SSA, ADSR and
mask write with voice and sample position.

The flute's vibrato (the voice that performs the slur into the held high note) measures as:

* **two register levels ~110 ms apart** - a streamed SQUARE, not a triangle (the leg length is one event);
* cycle ~220 ms, i.e. **~4.5 Hz**;
* peak-to-peak ~20 cents (alternation 8162 <-> 8259 register units);
* it starts **right after the slur reaches the top** and holds for ~2.5 s;
* the slur into the note itself is a 4-step ramp over ~0.16 s.

That settles the wave form: two-level alternation must select LFO_FORM_01 (square, loop length 2), and the rate
operand must be derived through that 2-entry loop. The importer now does exactly that (the shape decision uses the
median LEG LENGTH of the stretch: one event per leg = square, several events per leg = triangle/sine). Measured
after the change: the Silent Beyond flute arms `shape=1, rate=28`, which the Player's law turns into 4.35 Hz -
the source's own rate - with the delay preserved.

* 2026-10-20 - round 5c: square detection from leg length (the oracle's two-level streamed vibrato); 103 Four
  Valiant Hearts also reads square now (its stream is two-level), its rendered swing test still passes. Docs
  §9.3, tests updated (247 checks, 0 failures).
