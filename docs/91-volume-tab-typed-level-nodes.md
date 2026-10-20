# 91 — The Volume tab's typed level nodes

**Status:** design of record for the Effect-Lane round of 2026-10-19, implemented in two verified increments
(core model/registry/tests, then the Qt view). The user's request, verbatim:

> "There's a volume tab, each node should have a shaped node for the different kinds of volume settings in
> that tab, and we can have information on the left pane explaining what kind of node it is (fade up volume
> ramp or fade up expression ramp or whatever). Currently the volume tab in our project seems to put
> everything in one tab which is probably not a good thing. I'm thinking the next step … is to figure out
> how to effectively separate that."

The measurement and carrier research behind this note is the report in §2; the code it lands in is
`core/include/akseq/edit/level_nodes.h`, `core/src/edit/level_nodes.cpp`, the Volume page in
`ui/effect_rack_view.cpp`, and `tests/level_nodes.cpp`.

---

## 1. The problem, stated in the model's own terms

`EffectKind::Volume` is **one lane** built from **two independent controllers** that multiply:

```
effective level = volume x expression / 127        (volume_lane.h:3-5; player.cpp implements the same)
```

and a third native event that ramps one of them. The canonical format therefore has three *kinds* of level
event, not one:

| Opcode | Meaning | Shape in a lane |
|---|---|---|
| `0xA3` Volume | the track's own channel level | a step (set) |
| `0xA8` Expression | the multiplier on top of it | a step (set) |
| `0xA9` ExpressionFade | `(length, target)`: slide expression | a ramp |

`volumeLane()` already computes those points correctly, including the two derived points that are not
settings at all: the driver's tick-0 state (127 x 127, no operand) and the **cut point** where a later event
interrupts a fade in flight (interpolated level, no operand — the user-reported fix recorded in
`volume_lane.h:13-32`). `effectLanes()` then merges the two operands into one `EffectPoint`
(`effect_lanes.cpp:404-426`). The tab drew that merged curve, so a 0xA3 and a 0xA8 on the same tick were one
dot with two invisible operands, and every breakpoint looked alike.

## 2. What the drivers actually carry (the measured table)

The table below is the ground truth for the taxonomy and for the left pane's export sentence. Sources:
`docs/77-driver-effect-matrix.md` §1 (cross-driver chart), `docs/81-instrument-standard.md` (instrument
sinks), `docs/27` (FF4 volume envelopes), and the importers/encoders named in the last column.

| Family | Channel volume | Expression | Volume fade | Instrument level |
|---|---|---|---|---|
| PS1 AKAO V1 (ff7) | `0xA3` | `0xA8` | `0xA9` len+target | FF7 drum kit attenuation (native, docs/81) |
| PS1 AKAO V3 (ff8/ff9) | `0xA3` identity | `0xA8` identity | `0xA9` identity | region volume / drum attenuation (native) |
| SNES V1 (ff4) | `$F2` `(len16, volume)`, len 0 = set | **the same `$F2` cell** | `$F2` len != 0 | `$DC` software level program; GAIN envelope |
| SNES V3 (ff5) | `$D2` | (no separate cell: `$D2` is the one per-track volume) | `$D3` len+target | sample-directory slot |
| SNES V4 (ff6) | `$C4` | (no separate cell: `$C4` is it) | `$C5` len+target | `$DC` loads SRCN/tuning/ADSR |
| NES 2A03 | envelope patterns (`$E0-$EF` / `$E1-$EF`) | the envelope IS the level over time | none (frame-stepped) | one fixed voice per channel |

**So "volume ramp" vs "expression ramp" does not exist as a canonical distinction.** AKAO PS1 has no
volume-ramp opcode at all; every imported volume envelope is baked into `0xA8`/`0xA9` by the importer:

| Source command | Becomes | Where |
|---|---|---|
| FF4 `$F2` fade=0 | `0xA8` (plus an `0xA8 0` anchor when the driver volume is unset) | `akao_snes_v1.cpp` (measured, docs/27 §7) |
| FF4 `$F2` fade != 0 | `0xA9` | same |
| FF4 `$DC` level program | `0xA3`+`0xA8` at one tick, then one `0xA9` per monotonic run | same |
| FF5 `$D2` / `$D3` | `0xA8` / `0xA9` | `akao_snes_v3_convert.cpp` |
| FF6 `$C4` / `$C5` / `$F4` | `0xA8` / `0xA9` / `0xA3` | `akao_snes_v4_convert.cpp` |
| NES channel level | `0xA8` (attack) or `0xA9` (else), plus one `0xA3 127` per track head | `nes_to_akao.cpp` |

FF4's `$F2` and FF6's `$F4` both land as `0xA3`; FF4's `$F2` fades, FF5's `$D2` and FF6's `$C4` all land as
`0xA8`; all three fades land as `0xA9`. **The model keeps no per-event provenance**: `Sequence::driver` is
`Akao` or `Nes` only (`akao_seq.h:166-169`), SNES imports do not set it, `Event` has no tag field, and the
only SNES-origin mark is the S-DSP echo state (`Sequence::snesEcho.present`).

## 3. The decision: canonical typing (v1) now, provenance (v2) recorded as a separate increment

**v1 — implemented here.** Node kinds are derived from the canonical opcodes only:

| Kind | Opcode | Shape | Read-only? |
|---|---|---|---|
| `VolumeSet` | 0xA3 | filled square (step) | no |
| `ExpressionSet` | 0xA8 | filled circle (step) | no |
| `ExpressionRamp` | 0xA9 | direction triangle pair: start handle + landing handle | no (length / target) |
| `DefaultLevel` | — | hollow ring at tick 0 | yes |
| `FadeCut` | — | hollow cross at an interrupted fade's cut | yes |

A `0xA3` and a `0xA8` on the same tick are **two nodes**, never one merged point: the node list is index-for-
index paired with `volumeLane()`'s points, which already keeps one point per event.

An imported volume fade is therefore **an ExpressionRamp**, which is exactly what the canonical model and
every export target can address — not a lie, a format fact. The left pane states the provenance it actually
has: on a model carrying `snesEcho.present` it says "Super Famicom import: volume fades are stored as
expression fades (0xA9); the model keeps no per-event source command".

**v2 — not implemented, recorded here.** To say "Volume fade (FF6 `$C5`)" per node, the model needs one
byte of provenance on `Event` (a `VolumeOrigin` enum: SNES master volume / track volume / volume fade /
envelope program / NES channel level / baked instrument volume / none), stamped at the emission sites in
§2. Two costs are budgeted rather than discovered later: `baseEventCopy` in `akao_effect_map.cpp` copies a
WHITELIST of fields (a new field must be added there), and the ff4/ff5/ff6 encoders must explicitly ignore or
use the tag. Encoded bytes and export output must not change, which is why it is its own verified increment.
Extending `SourceDriver` with `Snes` would be the wrong lever: the output drivers gate on
`driver == Akao` to refuse foreign opcodes.

## 4. Export outcomes, per target generation

The left pane says what the selected node's event becomes for the **running output driver**. The outcome is
per SNES *generation*, not one generic "baked", because the writers measured in the SPC encoders differ:

| Node event | ff7 | ff8/ff9 | ff4 (V1) | ff5 (V3) | ff6 (V4) | NES writer |
|---|---|---|---|---|---|---|
| `0xA3` VolumeSet | native | native | `$F2` (`a*2`) | `$F8` | `$F4` | — |
| `0xA8` ExpressionSet | native | native | **`$F2` (distinction lost)** | `$D2` | `$C4` | — |
| `0xA9` ExpressionRamp | native | native | `$F2` only when the fade is at the tick being written; otherwise **dropped + counted** | `$D3` | `$C5` | — |

This is `LevelExportOutcome {Native, Baked, BakedOrDropped, Dropped, DerivedOnly}` in
`level_nodes.h`. The NES row exists because the enum should be honest for a driver this build cannot write
yet, not because the session can select one.

## 5. What the tab now does (the view, increment 2)

* The **effective curve stays exactly as it was** — same breakpoints, same segments, same `0..127` scale —
  because it is the audio's number. Typed nodes are drawn ON it: one glyph per event, shaped and coloured by
  kind, with the effective y from the same `(volume x expression)/127` the line uses. The generic breakpoint
  dots are SUPPRESSED on this page, because the typed glyph replaces them (two marks for one breakpoint
  would read as two nodes).
* THE SHAPES: filled square = `VolumeSet` (the Volume lane's own green); filled circle = `ExpressionSet`
  (a cool blue that reads against the curve); triangle = a ramp's start, pointing up or down by the DERIVED
  direction; diamond = the same ramp's landing handle; hollow ring = `DefaultLevel`; X = `FadeCut`. A read-only
  node is drawn hollow/faint; a selected node gets a bright ring.
* A **left pane**, in the page's label column, explains the selected node: kind name + derived direction
  ("Expression fade (fade down)"), `t=... level=... vol ... x expr ...`, target/length ("aimed at 20 over
  192 ticks", and for a cut "ran 96 of 192 ticks"), the level program when the node belongs to one, the
  source event (`from 0xA9 ExpressionFade at byte 0x22` / "derived point: no source event"), the kind's
  explanation, and the export sentence for the RUNNING writer. Nothing is prose in the widget: every
  sentence is a catalogue key (en + ja) resolved from the core registry. The kind COUNTS are in the page's
  top strip (`18 nodes: 3 volume set(s), ...`), not repeated in the pane — the ribbon's rack page is short
  and the pane's lines are budgeted for the story.
* **Click** a node to select it; the pane re-words to that node. The default selection is the first editable
  node, so the pane is never empty; a tooltip states the gesture.
* **Level programs:** a run of >= 3 back-to-back ramps (FF4's `$DC` level program, FF5/FF6 swells) is grouped
  in core (`LevelNode::program`/`programLength`) so the view draws one glyph and an `xN` count instead of
  dozens; the curve still uses every node. Threshold 3 is deliberate: a two-ramp swell is an ordinary
  musical move whose two handles should stay visible. A dense lane also enforces a minimum 3 px glyph
  spacing (the selected node always draws), which bounds the glyph count at the smallest zoom.
* **Tremolo** stays its own lane; it is not a level node and is not drawn into this curve (it may later reuse
  the panbrello band idiom for its excursion — the design here does not invent nodes for it).

**Editing and event selection are NOT implemented in this increment.** The model carries the edit handles,
the registry states each kind's rule (`0xA3`/`0xA8` operand; ramp length at the start handle, target at the
landing), and a selected node knows its source byte offset — but the Volume page has never had a drag gesture,
so adding one is a separate verified increment: a set node edits its operand, a ramp edits target and length,
and a "volume ramp" is never inserted because the format cannot author one (the velocity extension set the
precedent: app extensions are render-only side tables, never new sequence bytes). Handing the selected
node's operand byte to the hex viewer's explanation is recorded as a follow-up; the offset is already in the
node, so that wiring is small, but it is a different surface's increment.

## 6. Sub-lanes (not implemented; the next increment)

The honest full separation is three stacked sub-lanes on one time axis — **Channel Volume**, **Expression**
(with its ramps) and **Effective level** (read-only) — so a 0xA3 never looks like an 0xA8. This round keeps
one curve and types the nodes; splitting the bands is the next increment. The same `levelNodes()` data drives both: the
sink field (`ChannelVolume` / `Expression` / `Derived`) says which band a node belongs to, so the split needs
no new model, only layout.

## 7. Increment 2's view, verified by looking

Screenshots taken with the canonical `build-ui/ui/akseq-qt.exe` and inspected (not trusted from a green
test):

* `214 J-E-N-O-V-A` track 4, Volume tab, PSX mode: 18 nodes — 3 volume sets (green squares), 6 expression
  sets (blue circles), 4 ramps (triangles + diamonds), the tick-0 ring; the pane reads the selected
  `Channel volume set` with `t=0 level=127 vol 127 x expr 127`, `from 0xA3 Volume at byte 0x12E2`, its
  explanation, and `export: a native event for FINAL FANTASY VII`.
* the same song with `--output-driver ff4` (SNES mode): the same nodes, and the pane's export sentence
  becomes `FINAL FANTASY IV converts it to its own level command`.
* FF4 ROM import (`--rom "FF4SNES/Final Fantasy IV (Japan).sfc" --snes-song 1`, track 1): six nodes and the
  lane-level provenance line "SNES import: volume fades are stored as expression fades (0xA9); no per-event
  source is kept" — the honest v1 statement, on screen.
* FF5 snapshot `FF5SNES/102 A Presentiment.spc` track 3 (the node-spam case): 54 nodes with a level program
  of consecutive ramps; the header says `level program: 1 consecutive ramps`, the program's interior glyphs
  collapse to one mark, and the page stays readable rather than showing dozens of markers.

The click gesture is a hit test in `LaneCanvas::mousePressEvent`; the headless check exercises the default
selection and the rendered pane (`paneChars`), not a synthetic mouse click — stated because that is the
honest boundary of what was measured.

## 8. Validation

* `tests/level_nodes.cpp`: 131 checks — default node; the same-tick 0xA3+0xA8 pair as two nodes; ramp
  direction/target/length and both handles; the interrupted-fade cut (kind, read-only, interpolated value,
  the target and length it was aiming at); raw-length-0 = 256; the >= 3-ramp program grouping (and that two
  ramps are not a program); the registry's completeness and both locales resolving every key; the
  per-generation export outcomes; `sequenceCameFromSnesDriver`; and the node/point index pairing.
* `tests/volume_lane.cpp` stays green: the lane's own interrupted-fade/combined-tick/tick-0 expectations are
  untouched (the only model addition is `fadeTarget`/`fadeLengthTicks` on `VolumePoint`).
* Screenshots of the Volume page in PSX mode, SNES mode and on an FF4 import, looked at rather than trusted
  from a green test (docs/11 §13.3's lesson: model tests passed while the lane drew nothing).
