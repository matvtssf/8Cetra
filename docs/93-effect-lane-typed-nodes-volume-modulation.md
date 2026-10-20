# 93 — Typed nodes for the level and modulation tabs (Volume, Pan/Panbrello, Tremolo, Vibrato, Pitch)

**Status:** design of record for the Effect-Lane round of 2026-10-19 (second half). Interface-only round: the
Player and the codecs are out of scope; the one core change in scope is the lane MODEL (interrupted fades and
depth slides must be truncated, so the interface never draws a destination that never happened).

The user's asks, verbatim (one message, three points):

> 1. Volume: "There's a volume tab, each node should have a shaped node for the different kinds of volume
> settings in that tab, and we can have information on the left pane explaining what kind of node it is (fade
> up volume ramp or fade up expression ramp or whatever). Currently the volume tab in our project seems to put
> everything in one tab which is probably not a good thing. I'm thinking the next step ... is to figure out how
> to effectively separate that."
> 2. Modulation: "We need to do the same thing with the nodes in Panbrello / Pan ramping as well as the
> Tremolo ... I'd also like the user to be able to click one of the nodes to see what type of node it is and
> its settings in the left pane. The envelopes also need to show the pan LFO shape in the envelope. We also
> need to do the same for the Vibrato tab.. and the pitch tabs."
> 3. Priority: "right now I'm focused on the interface" — imported-song fidelity is a later pass.

This note is deliberately one document for all five tabs, because the point of the round is that they share
ONE node vocabulary, ONE glyph vocabulary and ONE left-pane registry. Splitting the note per tab would be the
second taxonomy the user's own "same thing" wording forbids.

---

## 1. The provenance gate decision: canonical typing (v1), extended

docs/91 made the decision for the Volume tab and it still holds: **typing is canonical, not provenance.**

* A node's kind comes from the opcode the model actually stores, never from a guessed source command.
* AKAO PS1 has exactly three native level events (`0xA3`, `0xA8`, `0xA9`) and **no volume-ramp opcode**; the
  same is true of the modulation family: the canonical model has `0xAA/0xAB` pan set/ramp, `0xBC/0xBD/0xBE`
  pan LFO arm/depth/off, `0xB4/0xB5/0xB6` vibrato, `0xB8/0xB9/0xBA` tremolo, `0xA4`/`0xDA`/`0xDB`/`0xD8`/
  `0xD9`/`0xC0`/`0xC1`/`0xA5-0xA7` pitch — and every import lands in those bytes.
* Therefore an imported volume fade is an **ExpressionRamp** (`docs/91`), an imported FF4 pan fade is a
  **PanRamp** of `0xAB` events, and an FF5 pan LFO is the canonical arm/depth/off trio. The pane states that
  the model is FF7-shaped and that a baked Super Famicom source means the canonical event is the importer's
  translation, not the source opcode; it does **not** invent "FF6 $C5" labels.
* **v2 (a per-event provenance tag)** remains a separate, unclaimed increment: it would need a model
  extension (an `Event::origin` byte or bake table), every importer changed, and the export bytes proven
  unchanged. Not this round. What the user asked for by example is satisfied by v1: a "fade up volume ramp"
  is recognisable because a fade node's DIRECTION is derived and displayed; a "fade up expression ramp" says
  expression because that is the sink the canonical opcode writes.

## 2. One shape vocabulary, one taxonomy

The vocabulary is `akseq::edit::NodeShape` (`core/include/akseq/edit/node_shape.h`), introduced by this round
so the Volume tab (docs/91) and the four modulation tabs draw from the same enum. `LevelNodeShape` is now an
alias, which is why the volume glyph code and its 131 tests did not have to be rewritten:

| shape | meaning | used by |
|---|---|---|
| `Set` | a value holds from this tick (pan set, depth set) | Volume, Pan, Tremolo, Vibrato, Pitch |
| `RampUp` / `RampDown` / `RampFlat` | a finite fade; direction DERIVED from current vs target, never written into the kind | Volume, Pan, depth slides, crossfade |
| `Default` | the driver's tick-0 state, read-only | Volume |
| `Cut` | an interrupted fade's cut point: arithmetic, read-only, never a landing | Volume, Pan, Tremolo, Vibrato, Pitch (new this round) |
| `Arm` | a modulator switched ON and running until its Off; carries delay/rate/form/depth | Pan LFO, Tremolo, Vibrato |
| `OneShot` | a pitch slide: delay + length + amount; holds no level after landing | Pitch |
| `Off` | the command that switches a modulator off | Pan LFO, Tremolo, Vibrato, Pitch portamento |
| `Step` | a settings change inside an armed region (depth/rate update) | Pan LFO, Tremolo, Vibrato |

**Grouping is by DRIVER SINK, not opcode** (the user's "same thing"): `ChannelVolume`(0xA3), `Expression`
(0xA8/0xA9), `Pan`(0xAA/0xAB), `PanLfo`(0xBC/0xBD/0xBE), `Tremolo`(0xB8/0xB9/0xBA/0xDE), `Vibrato`
(0xB4/0xB5/0xB6/0xDD), `Pitch`(0xA4, 0xDA/0xDB, 0xD8/0xD9, 0xC0/0xC1, 0xA5–0xA7).

## 3. Per-tab node kinds, source opcodes and LAW STATUS

The status column follows docs/32 §2.1 (FF4) and §2.2 (PS1). Where the law is unmeasured the node says so in
the pane; the interface never presents a guess as a measurement.

| tab | node kind | source opcode(s) | settings on the node | status / citation |
|---|---|---|---|---|
| Volume | (see docs/91) | 0xA3, 0xA8, 0xA9 | volume/expression, target, length, direction | measured, docs/77 §1 |
| Pan | PanSet | 0xAA | pan 0..127 (64 centre) | [C]/[M] position, docs/77 |
| Pan | PanRamp | 0xAB (len 0 = 256) | from, target, length, direction | [C], docs/77; law from `docs/24`; **the Player uses a constant-max-side law while FF4's measured law is constant-sum** — converted FF4 pan destinations are less extreme than hardware (known bug, NOT fixed here; stated in the pane) |
| Pan | PanLfoArm | 0xBC (rate, form) | rate, form, delay none on PS1 | pan LFO `rate_law` **[C]+[U]** (docs/32 §2.2: "WRONG AS CODED"; literal Hz vs divisor); shape table [M for staircase, C for table]; FF4 `$D9` delay dropped by the converter (docs/32 §2.1, [U]) |
| Pan | PanLfoDepth | 0xBD | depth 0..127 | depth [C]/[U] (docs/32 §2.2) |
| Pan | PanLfoOff | 0xBE | — | [C] |
| Tremolo | TremoloArm | 0xB8 (delay, rate, form) | delay, rate, form | rate [C]/[U] — Player treats the operand as literal Hz, docs/32 §2.2 calls that wrong; FF4 `$D7`/`$E7` is a one-sided DOWNWARD dip [M] (converted into the canonical arm) |
| Tremolo | TremoloDepth | 0xB9 | depth | depth [C]/[U] |
| Tremolo | TremoloSlide | 0xDE (len, target) | from, target, length | [C]; ramp truncation applies (new) |
| Tremolo | TremoloOff | 0xBA | — | [C] |
| Vibrato | VibratoArm | 0xB4 (delay, rate, form) | delay, rate, form | rate **MEASURED f = 6.53 ± 0.02 / code** (docs/32 §2.2/§3); depth **MEASURED** 10 c p-p at depth 10; FF4's unipolar rising staircase is a `shape 2` approximation the converter does not apply (docs/32 §2.1) — stated as an approximation |
| Vibrato | VibratoDepth | 0xB5 | depth, bit7 = ±700 vs ±50 cents range | depth [M], range bit [C] |
| Vibrato | VibratoSlide | 0xDD (len, target) | from, target, length | [C]; truncation applies |
| Vibrato | VibratoOff | 0xB6 | — | [C] |
| Pitch | PitchSlide | 0xA4 (len, s8 semitones) | delay/length, amount, direction | [C] one-shot; FF4 `$D6`/`$E6` is an ARM re-applied at every key-on (docs/24 §13.11), not a single event |
| Pitch | PortamentoArm/Off | 0xDA / 0xDB (speed byte; 0 ⇒ 0x100) | speed | [C] |
| Pitch | Tune | 0xD8 / 0xD9 | playback multiplier `amount/128`, **not cents** | [C], docs/77 |
| Pitch | Transpose | 0xC0 (absolute s8), 0xC1 (relative s8) | semitones | [C], docs/77 |
| Pitch | Octave | 0xA5 (absolute 0..15), 0xA6 up, 0xA7 down | octave | [C], measured in corpus [M] counts in docs/77 |

**Volume is not redone.** docs/91 landed its split (typed nodes, pane, programs, export outcomes); this round
only moves the shape enum to `node_shape.h` so it is one vocabulary, and later increments reuse the same
glyph painter for the modulation tabs (the volume path keeps its own registry because its export/program
semantics are level-specific).

## 4. The interrupted-fade rule (the in-scope core change)

`volume_lane.cpp` already cuts an in-flight expression fade at the event that interrupts it: the cut point is
read-only, its height is the interpolated level in force, and the fade's target is preserved separately. The
modulation lanes in `effect_lanes.cpp` did NOT do this: `fadePoints()` appended the landing point
unconditionally, so a pan ramp or depth slide that a later event cancelled was still drawn landing late — a
destination that never happened. This round mirrors the volume rule:

* every finite ramp (`0xAB` pan, `0xDD`/`0xDE` depth slides, `0xA4` pitch slide; `0xF7` crossfade for
  consistency) records its start and landing ticks;
* an event of the SAME sink arriving before the landing tick truncates the ramp: the landing point becomes a
  CUT at the interrupting tick with the interpolated value, marked `cut` and read-only;
* the interrupting event then writes its own point as before. A cut node's pane row says the fade was cancelled
  and what it was aiming at; no edit handle is offered.
* `EffectPoint` gains one flag, `cut`; existing fields and their meaning are unchanged, so every existing
  consumer keeps its contract.

The Player is not touched. This is a lane-model correction only, and the new tests construct the interruption
by hand.

## 5. Layout: typed nodes on the existing envelope, and LFO mini-scopes

* Typed glyphs are drawn ON the existing curve/band of each per-effect tab, from the same lane points, so a
  node is always on its own line. The generic breakpoint dots are suppressed on a tab that has typed nodes
  (one point = one mark; the typed glyph carries the kind), exactly as docs/91 did for Volume.
* The glyph vocabulary is shared (see table); colours come from `Theme` only (`effectVibrato`/`effectTremolo`/
  `effectPan`-style tokens already exist; a shared "selected" ring uses `textPrimary`).
* **LFO shapes are drawn as mini-scopes, not flat bands.** Every `Arm` node carries form/rate/depth and the
  region until its `Off`; the region is drawn by evaluating `akseq::play::lfoForm()` (the driver's own table,
  `lfo_forms.h`) across the region at a readable scale:
  * Pan: a BAND about the pan lane's current centre (the existing band becomes the shaped excursion; upper
    and lower envelope sampled from the form; balance kept inside 0..127);
  * Tremolo: a band about the lane's level (volume swing), depth-scaled;
  * Vibrato: a pitch-excursion band.
  When the form index is absent from the build ("shape missing"), or the law is [U], a NEUTRAL band is drawn
  and the pane names the reason and the status. No drawn sine is ever substituted for a form.
* The left column of a per-effect page holds the pane: kind name (+ derived direction for a ramp), tick and
  value(s), target/length for a ramp, delay/rate/form/depth for an arm, the region's tick span, the source
  opcode and byte offset (or "derived"), the kind's explanation, the export sentence for the running target,
  and the **MEASURED / INFERRED / UNMEASURED** badge with its citation. The kind COUNTS stay in the page's top
  strip (as docs/91 learned: the ribbon page is short).
* Clicking a node selects it and seeks the playhead to its tick (a readback of "which event is this"); the
  pane re-words. The rack keeps ONE tab per in-use effect — no tab per sub-kind.
* Locale keys: `effect.node.<kind>.name` / `.explain` and shared `effect.node.law.*`, `effect.page.*` keys in
  `locales/en.txt` + `locales/ja.txt`; the core registry holds keys, not words. Colours in `theme.cpp/.h`
  only. No emoji.

## 6. Honest non-goals (said in the pane, not hidden)

* FF4's pan law is constant-sum while the Player's is constant-max-side; converted destinations are less
  extreme than hardware. Known, NOT fixed here (the user's own note) — the Pan pane says so when the session
  target is a SNES family and the sequence came from one.
* The Player reads tremolo/pan-LFO rate operands as literal Hz; docs/32 §2.2 flags that as wrong. The pane
  shows the model's number and marks the law INFERRED/UNMEASURED; the Player is not changed.
* FF4 vibrato is a unipolar rising staircase (shape 2) and the converter still asks for shape 0 without depth
  correction; the Vibrato pane names that as an approximation for SNES-family sources.
* Imported-song fidelity is a later pass; nodes describe the MODEL, which is the source of truth this round.

## 7. Increments landed so far

**Increment 1 — Volume extension (commit `3d3955f`).** docs/91's Volume split already existed; this round moved
its shape vocabulary into `core/include/akseq/edit/node_shape.h` and made `LevelNodeShape` an alias of `NodeShape`,
so the Volume page's glyphs, registry and 131 checks are unchanged while the modulation tabs share one taxonomy
instead of growing a second. The volume glyph switch gained an explicit default for the modulation-only shapes.

**Increment 2 — Pan / Panbrello (this commit).**
* **Core**: `core/include/akseq/edit/effect_nodes.h` + `core/src/edit/effect_nodes.cpp` — `EffectNodeSink`
  (Pan, PanLfo, Tremolo, Vibrato, Pitch), `NodeLaw` (Measured/Inferred/Unmeasured), `EffectNodeKind` (PanSet,
  PanRamp, PanLfoArm, PanLfoDepth, PanLfoOff), `EffectNodeSettings` (delay/rate/form/depth with -1 = "the
  command does not carry it"), an `EffectNode` carrying shape/tick/value/target/length/offset/readOnly/region,
  a registry of locale KEYS + law status + citation + canonical opcode, `effectNodes()`, and
  `effectNodeExportOutcome()` (PS1 native; ff4/ff5 bake pan and pan LFO; **ff6 drops pan LFO**, docs/77 §1;
  NES drops). `effect_lanes.h` gained `EffectPoint::cut` and `effect_lanes.cpp` now TRUNCATES an interrupted pan
  ramp into a read-only CUT at the interrupting tick (mirroring `volume_lane`), so the lane never draws a pan
  position the audio never reached. `tests/effect_nodes.cpp` (52 checks) pins the kinds, ticks, ramp pairs, the
  interrupted-ramp cut (value 87 on 64→120 over 240 at tick 100, read-only), the panbrello arm/depth/off region,
  the settings (-1 delay for PS1's `0xBC`), the registry keys in en+ja, the law statuses (pan set measured; pan
  LFO rate INFERRED, because the Player reads it as literal Hz and docs/32 §2.2 says that is wrong) and the
  export outcomes.
* **View**: generic typed-node layer in `LaneCanvas` (glyphs on the same curve as the lane, generic dots
  suppressed), a left pane whose every sentence is a catalogue key (kind, tick/value, target/length, settings,
  region, source opcode+byte or "derived", explanation, LAW BADGE with citation, export sentence for the running
  writer), click-to-select, and the pan LFO drawn as a MINI-SCOPE from `lfo_forms.h`: the signal path
  `base + form·depth` filled to the centre line, not a flat depth bar and not a swapping band (the first
  attempt criss-crossed on square forms). The strip counts the kinds. `EffectRackView::pageEffectNodeReport()`
  gives the headless check a widget readback; `--selftest-ui` prints and PASSes "effect rack pan nodes" with
  counts that account for every node (`sets+ramps+arms+steps+offs+cuts == nodes`), a rendered pane, and
  `modelNodes` agreeing.
* **Screenshots looked at**: 104 Anxious Heart track 9 (PanLfo rate 12, form 1, depth 5) — the square wave
  scope is visible about the centre line, the arm/step glyphs and the pane's law/export sentences fit; 103 Mako
  Reactor track 12 — 234 typed pan-ramp nodes (starts as triangles, landings as diamonds) along the pan lane,
  with the strip reading "Pan set x2, Pan fade x232".
* **A real bug found while wiring the page**: a ramp followed by an event at/after its landing tick never had
  its LANDING node emitted (only interrupted ramps got a cut, completed middle ramps vanished), so the node
  list said 119 while the lane had landings. `emitPanLanding` now closes a ramp exactly once — landed or cut —
  and the page/selftest counts agree. The same rule is reused for the remaining sinks.
* **Note**: the fixture corpus has no expanded-view pan ramp interrupted before its landing tick, so the CUT
  glyph itself is exercised by the hand-built core test (and by the same shared glyph code every tab uses),
  not by a screenshot; that is stated rather than implied.

**Increment 3 — Tremolo (this commit).** `EffectNodeKind` gains TremoloArm (`0xB8`: delay, rate, form —
three real operands), TremoloDepth (`0xB9`), TremoloSlide (`0xDE`: length + target, cut when interrupted, same
rule as a pan ramp) and TremoloOff (`0xBA`). `extractTremolo` opens a region at the arm and closes it at the off
(or end of track), syncs the arm's displayed depth to the `0xB9` in force (a song writes both on the same tick,
so the arm's initial 0 must not read as "depth 0"), and the UI path from increment 2 draws it automatically:
kind counts in the strip, glyphs on the lane, the pane's settings/region/law/export, and the SAME mini-scope
generalised to any Arm node (the tremolo/vibrato lane draws a DEPTH PARAMETER, so the scope draws the form at a
readable depth-scaled amplitude around the lane value instead of pretending the parameter is the modulated
level; the pane carries the numbers and the INFERRED badge because the Player reads the rate as literal Hz —
docs/32 §2.2). Screenshot: 301 Cosmo Canyon track 1 (arm delay 24, rate 1, form 6, depth 60, region to end of
track) — the staircase form is visible about the centre line and the pane fits name/settings/region/source/
explanation/law/export. `tests/effect_nodes.cpp` grew to 75 checks (arm settings + region, a depth slide landing
at 248, an interrupted slide cut at 200 with interpolated 50, ff6 converts tremolo rather than dropping it,
tab-guard dispatch).

**Increment 4 — Vibrato (this commit).** `EffectNodeKind` gains VibratoArm (`0xB4`: delay, rate, form),
VibratoDepth (`0xB5`: the depth PLUS bit 7's wide/narrow cents range, carried in `EffectNodeSettings::depthRange`
and shown on the same settings line to save a ribbon line), VibratoSlide (`0xDD`, cut when interrupted) and
VibratoOff (`0xB6`). The extraction mirrors tremolo but its registry rows are `NodeLaw::Measured` for the arm
and depth — docs/32 §2.2/§3 has measured this family (rate `6.53 ± 0.02`/code, depth ~10 c p-p at depth 10) —
which is the first tab where the law badge reads MEASURED. The scope's readable amplitude scale became a square
root of depth/127 so the corpus's typical depths (8–15) are visible instead of a few pixels; the drawing never
claims a unit it does not have (the pane carries the numbers and the badge). Screenshot: 214 J-E-N-O-V-A track
4 (three arms at delay 96/rate 1/form 6/depth 10, narrow cents range) — the pane fits name, merged settings
(with range), source, explanation, `law: measured (docs/32 §2.2/§3)` and the export sentence.
`tests/effect_nodes.cpp` grew to 95 checks (arm operands and synced depth/range, region to 0xB6, slide landing,
interrupted 0xDD cut with interpolated 50, Measured law pin, ff6 bakes vibrato).

**Increment 5 — Pitch (this commit).** `EffectNodeKind` gains PitchSlide (`0xA4`: length + signed semitones),
PitchReset (a DERIVED read-only node at a note-on that clears the accumulated slide offset — docs/21 §17.1),
PortamentoArm (`0xDA`, speed 0 means 0x100) and PortamentoOff (`0xDB`). `extractPitch` accumulates the operand
as a DELTA (the bug docs/21 records: reading it as an absolute target drew every later slide wrong), cuts an
interrupted slide into a read-only CUT exactly like the other ramps, and emits the reset node when a note-on
actually clears a non-zero offset. A derived node has no event to export, so `effectNodeExportOutcome` answers
`DerivedOnly` for it; the event-backed gestures export native on PS1 and are converted by every SNES writer
(docs/77 §1) — NES drops.

**THE PITCH-TAB DECISION the brief asks for (§3 deliverable):** only the PITCH GESTURES are typed nodes on the
lane: the one-shot `0xA4` slides and the `0xDA`/`0xDB` portamento state. Octave (`0xA5`–`0xA7`), transpose
(`0xC0`/`0xC1`) and fine tuning (`0xD8`/`0xD9`) are ANNOTATIONS, not lane nodes, because their units are not
semitone excursions of this bipolar ±12 lane: octave is a count, tuning is a playback multiplier `amount/128`
(NOT cents, docs/77 §1), and transpose is a constant offset. Drawing them on the slide lane would put marks at
y-positions that do not mean what the lane means; they are named here and left for a later annotation band. The
Pitch page's y mapping is the existing PitchWheel lane's own bipolar ±12 scale, so a slide glyph sits ON its
line. Screenshot: 102a Opening ~ Bombing Mission track 11 (256 slide nodes and 127 derived resets after loop
expansion) — the selected slide's pane reads name+direction, `t=958 value=0`, source `A4 PitchSlide at byte
12DA`, the DELTA explanation, `law: inferred (docs/77 §1; docs/21 §17.1)` and the native export sentence.

## 9. Round complete

All five increments are verified and pushed: Volume extension (`3d3955f`), Pan/Panbrello (`17d2124`), Tremolo
(`fc5cc95`), Vibrato (`1bff0b6`) and Pitch (this commit). The Volume split from docs/91 was extended, not
redone; every modulation tab now shares one node vocabulary, one glyph vocabulary, one pane registry and one
mini-scope implementation, and `tests/effect_nodes.cpp` grew from 52 to 114 checks across the five increments
(hand-built sequences: every ramp landing and every interrupted-ramp CUT, arm settings, regions, derived reset,
en+ja keys, law statuses, export outcomes, tab guards).

Verification for every increment: zero-warning build, full `ctest` (read `ctest -N`, not a stale count), all
`--selftest-*` exit 0, `--ui-strings` en+ja, a screenshot LOOKED AT, and explicit-path commits.
