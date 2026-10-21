# 115 — Effect-lane tabs: the ADSR tab, the Pan LFO merged into Pan, and the Pan tab's zoom fixed

**Status:** implemented and verified 2026-10-20. Three asks, one message. This note is the round of record; the
driver-coverage half of the round is `docs/114-effect-tab-coverage.md` (item 3).

The user's words, verbatim:

> OK we need to add more tabs for the effect lane.
> -ADSR
> -Fix the Pan LFO tab (I'm not sure we need a pan lfo tab, we can amalgomate it into the Pan tab and then just
> update the node to show Pan LFO. We need to fix the view for the pan tab when LFO is used because it's not
> zooming in and out, my guess is it thinks it's in the pan lfo tab but it's displaying in the pan tab. Corridors
> of Time is the best check for this)
> -Do a quick check for every input driver and see if we're missing any effect tabs we need.

The short answer to item 3 is in `docs/114`: the rack was missing **one** driver-carried per-track effect tab,
**ADSR**, and nothing else is "needed now" (fine tuning is a Pitch-tab annotation, not a tab). The rest of this
document is items 1 and 2.

---

## 1. The Pan LFO tab is gone; the Pan tab carries the pan LFO

### 1.1 What was actually wrong

Measured on `304 Corridors of Time.spc`, track 6 (the user's own check), `build-ui/ui/akseq-qt.exe` before this
round: the rack offered **seven** tabs — Main, Tempo, Markers, Volume, Pan, Echo, **Pan LFO** — and the Pan LFO
tab drew a blank page reading *"no Pan LFO values on this track"* (`--selftest-ui`: `page 6: tab='Pan LFO'
lanes=0 values='no Pan LFO lane on this track'`). The pan LFO nodes already existed on the **Pan** page
(`page 4: tab='Pan' ... arms=1 steps=1`), because docs/93 increment 2 had put `PanLfoArm`/`PanLfoDepth`/`PanLfoOff`
into `effectNodes(EffectKind::Pan)`. So the second tab was a duplicate that could never show anything: the pan
LFO has no lane of its own (it is drawn as a band on the pan lane), and the page's lane lookup finds no
`EffectKind::PanLfo` lane in `effectLanes()`. The user's read — "we can amalgamate it into the Pan tab" — was
exactly right.

Seven tabs, one of them structurally empty, is not a cosmetic problem: a tab that opens on "no values" for a
track that clearly has pan LFO events (its Pan page draws them) reads as a broken page.

### 1.2 The change (core)

* `EffectKind::PanLfo` is **removed**. `EffectKind::Pan` is the one pan parameter; its rack row now says
  `inUse = panSeen || panLfoSeen` and `on = panSeen || panLfoOn`, so a track whose only pan-related events are
  `0xBC`/`0xBD`/`0xBE` still gets exactly one Pan tab.
* `effectKindName(EffectKind::Pan)` is "Pan"; there is no "Pan LFO" name left to render.
* `effectLanes()` still returns the Pan lane for a pan LFO track: `0xAA`/`0xAB` points as before, marked banded by
  the `0xBC`/`0xBD`/`0xBE` state. NEW: a track with pan-LFO events but **no pan command at all** gets a synthetic
  lane at the driver's centre (64) whose points open/close the band at the LFO's own transitions. The synthetic
  points carry offset `0xFFFFFFFF` (no event behind them) and are only built when the walk saw no `0xAA`/`0xAB`,
  so a track with real pan points keeps exactly the point list it had.
* `effectOnEvents(EffectKind::PanLfo)` / `effectOffEvents(...)` are removed with the kind. The rack's insert
  controls do not consume them today (no UI caller), and "add a pan LFO" is not a single switch anyway: `0xBC`
  carries a rate and a form. Nothing the user could reach has been removed.
* The node sink is **kept**: `EffectNodeSink::PanLfo` still groups the three opcodes for the pane and the export
  sentence, and is not a tab. `EffectNodeKind::PanLfoArm/Depth/Off` are unchanged, so their names and
  explanations still resolve — the nodes now simply appear only where they belong, on the Pan page.

### 1.3 The change (view)

* The per-effect pages are built from `effectRack()`'s `inUse` list, so the removed kind removes the tab with no
  view special-case. A Pan page's typed-node layer already draws the pan-LFO glyphs; the LFO mini-scope (the
  shaped band) is drawn from the same `effectNodes_` arm list, so the merged page now shows the pan LFO shape
  *and* the pan line together, which the split tabs never could.
* The Pan header/legend stays "Pan" (`effect.rack` naming is the core's). The LFO nodes' names say
  "Pan LFO (panbrello)" / "Pan LFO depth" / "Pan LFO off" in the left pane, which is the user's "update the node
  to show Pan LFO".

**Verification (Corridors track 6, after the change):** seven tabs — Main, Tempo, Markers, Volume, Pan, Echo,
**ADSR** (the ADSR tab belongs to item 1 of the same round; see §2) — and the new self-test lines read:

```
effect rack pan lfo: panTab=4 panLfoTab=0
effect rack pan lfo: PASS: the pan LFO is not a tab of its own
effect rack pan lfo nodes: arms=1 steps=1
effect rack pan lfo nodes: PASS: the Pan tab carries the pan LFO's typed nodes (arm/step) that the removed tab used to hold
```

---

## 2. The Pan tab's zoom: two separate defects, both measured

The user: *"We need to fix the view for the pan tab when LFO is used because it's not zooming in and out, my guess
is it thinks it's in the pan lfo tab but it's displaying in the pan tab."* The tab-identity guess was wrong — the
page identity was correct. There were **two real defects**, both reproduced on Corridors track 6 before the fix.

### 2.1 Horizontal zoom: the LFO scope was drawn at a fixed pixel scale

`paintLfoScopes()` sampled the driver's form table at **one entry per 9 screen pixels** ("a readable horizontal
scale" from docs/93 §5). That is independent of `pixelsPerTick`, so the shared timeline zoom moved the lane, the
grid and the playhead while the pan LFO wobble stayed exactly the same size. MEASURED before the fix, with
`--zoom 1` and `--zoom 2` on the same track: the PNGs differed over the timeline (337,085 pixels) but the
wobble's **top-plateau count was identical (40 runs at both zooms)** — the wave did not stretch at all. Any pan
LFO drawn that way is a picture of the shape whose width means nothing, and zooming had nothing to act on.

**Fix:** the scope's horizontal scale now comes from **ticks**, from the driver's own rate law, not from pixels:

* `LaneCanvas::ticksPerSecondAt(tick)` converts the song's tempo in force (the `0xE8` map already collected by
  the page) plus `ppqn` into notation ticks per second.
* the form advances `lfoRateHzForCode(rate, form) * loopLength` entries per second — `lfoRateHzForCode` is the
  Player's own function (`core/src/play/player.cpp`), so the drawing cannot invent a different rate law;
* one pixel may span many form entries when zoomed out; the pixel then carries the **band the entries inside it
  span** (min/max) instead of aliasing into a slower-looking wobble. Zoomed in, the band collapses to the drawn
  waveform.
* the LFO's colour is Pan's now (the pan LFO shared the pan palette even before the tabs merged).

**Measured after the fix:** top-plateau runs on the same screenshots — **40 at fit, 21 at ×2** — i.e. the wobble
now halves its cycle count (stretches ×2) exactly when the timeline does. That is the real readback for "the LFO
zooms"; a screenshot comparison is in §5.

### 2.2 Vertical zoom: every per-effect page ignored the rack's zoom control

The rack's bottom-right zoom widget feeds `EffectRackView::setVerticalZoom`; the Main page scaled its lane
heights, but the per-effect page had been pinned to `max(60, height - header - pad)` since the "span envelopes to
full pane height" commit (`ca98797`). MEASURED before the fix: Pan page PNG at rack zoom 1.0 vs 3.0 differed
**only in the 6×24 px zoom widget itself (144 pixels)** — the page was byte-for-byte the same picture. This is
the user's "not zooming in and out" on the page they were looking at; it applied to every effect tab, not just
Pan.

**Fix:** `LaneCanvas::effectBandRect()` is now the ONE statement of the per-effect band's geometry, and it
scales the band about the pane centre by `verticalZoom_` (full pane at zoom 1, so the earlier full-height
request keeps its default look; zooming in enlarges the value axis and clips at the widget edges, zooming out
shrinks the band into the middle). The typed-node hit tests, the glyph layer, the lane paint and the LFO scope
all read that same rect, so they cannot disagree about where the graph is (the left PANE is text-only and takes
no geometry). Two consequences were handled:
* the **value strip is drawn last, on an opaque background**, because at zoom > 1 the taller band slides under
  the header row and used to paint over the counts (the counts stay readable at every zoom);
* `EffectRackView::pageBandHeight(index)` exposes the height the page actually paints at, for the self-test — a
  check that compared the stored zoom number would pass on a page that ignores it.

**Measured after the fix, in `--selftest-ui`:** `effect rack zoom: page 3 band 60 px, zoom 1.00->1.25 75 px,
restore 1.00 60 px  ... PASS: the rack's vertical zoom changes the per-effect page's painted band and restores
it`. The 60 px is the rack pane's available height in the check window; the 25 % change is the rack's own zoom
step.

### 2.3 What zooming in looks like (said plainly)

The value axis is 0..127 and a pan LFO at Corridors' depth swings the full range, so at zoom 1 the wave already
fills the band. Zooming in therefore **crops** the graph at the pane edges — a real zoom (like zooming a
photograph), not an empty gesture. The header strip and the centre guide stay visible; the "127"/"0" gutter
labels move off-pane at high zoom, which is the honest picture of a cropped axis. The `64` centre label remains.

---

## 3. The ADSR tab (item 1)

### 3.1 Why it is a tab at all, and what it shows

The sequence can edit the sounding articulation's envelope field by field: `0xAD` attack rate, `0xAE` decay rate,
`0xAF` sustain level, `0xB0` decay+sustain packed, `0xB1` sustain rate, `0xB2` release rate, `0xB3` reset to the
articulation's fields, and the mode selectors `0xB7`/`0xBB`/`0xBF`. The Player applies them to the voice's
envelope (`core/src/play/player.cpp` `case CueKind::Adsr`), and every SNES input driver's converter already
writes them into the model (FF6/CT v4 `emitSnesSlotEnvelope`, FF5 v3 `$EB-$EF`, FF4 v1's GAIN bake), so the
events were already in the tree with no rack surface at all. See `docs/114` §3.2 for the per-driver census
(FF7 354 events over the 90-song corpus, FF8 182 in 25 songs, FF6 4,585 commands in 36 songs, FF5 341 in
52/67 songs).

The tab is **one lane per track, above three or four typed nodes per command**. It is a **command rail, not a
synthesised envelope**, and that is stated in the pane:

* the eight fields are independent registers with three different widths (0..127 rates, 0..15 levels, 0..7
  modes), so joining an attack rate to a sustain level with a line would draw an interpolation between two
  different parameters. **No connecting curve is drawn** (`isDiscreteEffect(EffectKind::Adsr)`; both the rack
  lane and the separate lanes pane suppress the envelope segment, and keep the point dots);
* each command is a typed node at its own operand's height, with its own registry row, own locale keys (en+ja),
  own law badge and own citation: `AdsrAttackRate`, `AdsrDecayRate`, `AdsrSustainLevel`,
  `AdsrDecayAndSustain` (the one kind carrying TWO values: decay in the low byte, sustain in the high byte, via
  `EffectNode::secondValue`), `AdsrSustainRate`, `AdsrReleaseRate`, `AdsrReset`, `AdsrAttackMode`,
  `AdsrSustainMode`, `AdsrReleaseMode`;
* `EffectNodeInfo::valueMax` carries each field's own range, and the pane prints `value N (0..max)` so a decay
  rate of 3 cannot be read as an attack rate of 3;
* law status is stated: the field VALUES are MEASURED (docs/77 §2 for the opcode semantics, docs/46 §3 for the
  PS1 SPU ADSR registers and rate laws — they are the hardware envelope's own registers), the three mode
  SELECTORS are INFERRED (a code reading of the driver's dispatch, docs/77 §2);
* export sentences are ADSR-specific (the docs/91 wording "converts it to its own level command" would have
  named the wrong machine) and the outcome is **per kind, not per tab**, because the writers' answer is:
  native on every PS1 driver; on ff5/ff6 the six field commands convert (`0xAD`/`0xAE`/`0xAF`/`0xB0`/`0xB1`/
  `0xB3`) while the **release rate `0xB2` and the three mode selectors `0xB7`/`0xBB`/`0xBF` are dropped**
  (their release is the hardwired KOFF; the S-DSP has no mode register), and the pane says "dropped" for those;
  on ff4 the bake folds the fields into the instrument's GAIN envelope and keeps the release as `$DD
  GainRelease`, drops the reset `0xB3` and the release mode, and folds/drops the attack and sustain modes
  (`0xB7`/`0xBB`); FF4 has no ADSR command at all (docs/45);
* `effectOnEvents/OffEvents(EffectKind::Adsr)` are empty: there is no single "switch the ADSR on" event, and
  inventing a whole envelope from the rack would be a musical choice the rack has no business making.

The absolute envelope is deliberately **not** synthesised: it is the articulation's fields (the bank), overridden
one field at a time by these events, and this view holds the sequence, not the bank. A track whose envelope
changes only because it changes INSTRUMENT (`0xA1`) therefore gets no ADSR tab — that envelope belongs to the
instrument and is shown by the Instruments tab. The tab appears only where the sequence itself edits the
envelope, which is the same "only for effects the track touches" rule as every other tab.

### 3.2 Seen on real input drivers

* **Chrono Trigger (SNES, v4-CT), `304 Corridors of Time.spc` track 6** — the converter emits the per-program
  envelope at the program change, so the tab shows **8 nodes**: attack rate, decay rate, sustain level, sustain
  rate, release rate, attack mode, sustain mode, release mode, all at the track head. The page's own readback
  says `nodes=8 sets=8 ... paneChars=540 modelNodes=8`, and the export sentence for the running `ct` writer is
  the ADSR one.
* **Final Fantasy VI (SNES, v4), `102 The Mines of Narshe.spc` track 2** — `2 nodes: ADSR attack rate x1, ADSR
  sustain rate x1`, and the pane reads `export: FINAL FANTASY VI converts the field to its own ADSR command`.
* **FF7 (PS1), `214 J-E-N-O-V-A.minipsf` track 6** — no ADSR tab: that track carries no envelope commands. This
  is correct (the corpus is sparse: 354 ADSR events across 90 songs), and the self-test says "not measured"
  rather than failing.

---

## 4. Item 3: every input driver

`docs/114-effect-tab-coverage.md` is the deliverable: 14 input driver ids audited (ff1/ff2/ff3 NES; ff4/ff5/ff6/ct
SNES; ff7/ff8/ff9 PS1 AKAO; ff5psx/ff1psx Sony SEQ+VAB; ff6psx/ctpsx TOSE SNTp), a per-driver matrix of
"tab-covered / MISSING / out of scope", corpus counts, and an out-of-scope register with a reason per row.

**Verdict:** ADSR was the only missing driver-carried, per-track, audio-effective tab, and this round adds it.
After it, nothing else is "needed now". The one remaining carried-but-invisible family is **fine tuning/detune
`0xD8`/`0xD9`** — and the right shape for it is a Pitch-tab annotation band (docs/93 §7 already deferred it
there), not a new tab. Out of scope with reasons: PS1 side-chains and delayed toggles (zero uses in every
corpus, the Player ignores them), SNES echo volume/FIR/feedback and PS1 reverb presets (song-level or chip-wide),
drum mode, instrument envelopes and octave/transpose (instrument/note data), time signature/tempo fades
(timing), and FF9's 0xE4/0xE5 rate fades (9 events in one song, not imported, no Player handler).

---

## 5. Verification

Everything below was run on this round's tree. The build was made in a separate `build-tabs` tree because a
concurrent session was holding/using `build-ui` (see §6).

| item | result |
|---|---|
| Full build (`build-tabs`, Release/Ninja, Qt 6.12.0, fixture FF7PSF) | 938 targets, zero warnings (`ui/` is `/W4 /WX`) |
| `ctest --test-dir build-tabs` | **138/138 passed, 0 failed** (97.7 s) — the full suite, including the gates the tree had at this commit |
| `tests/volume_lane` | **165/165 checks** — rewritten pan-LFO checks (merged Pan row, synthetic LFO-only lane, no Pan LFO kind), new ADSR rail/rack checks |
| `tests/effect_nodes` | **164/164 checks** — ten ADSR registry rows (names/explanations resolve in en+ja, citations, opcodes, field ranges, laws), the packed 0xB0 second value, the PER-KIND ADSR export outcomes (ff5/ff6 drop the release rate and the three mode selectors; ff4 drops the reset and release mode and folds/drops the two shape modes), tab guard |
| locale build step | `locgen: 1532 keys, en and ja complete` (the build fails on a missing key in either language) |
| `--selftest-ui`, Corridors t6 | `ui self-test: PASS`; the new lines above (`pan lfo` ×2, `adsr nodes`, `zoom` all PASS) |
| `--selftest-ui`, FF7 J-E-N-O-V-A t6 | PASS; no Pan LFO tab; ADSR "not measured" (track has no envelope commands) |
| `--selftest-ui`, FF6 Mines of Narshe t2 | PASS; ADSR page `nodes=2 ... PASS` with the ff6 export sentence |
| Screenshots, LOOKED AT (Corridors t6, rack pane enlarged) | Pan tab: LFO scope + pan line + panbrello node glyphs, seven tabs (no Pan LFO); ADSR tab: 8 typed nodes, the rail sentence, the field's 0..127 range, `law: measured`, the CT export sentence; FF6 ADSR tab: 2 nodes and the ff6 export sentence; zoomed Pan tab at 1.25/1.56: band taller, clipped at the pane edge, header strip still readable |
| Horizontal-zoom measurement | LFO top-plateau runs **40 at fit vs 21 at ×2** (before the fix: 40 vs 40) |
| Vertical-zoom measurement | `effect rack zoom` readback **60 → 75 → 60 px** (before the fix: band height never changed; whole-page diff was 144 px, the zoom widget itself) |

**The teardown exit code, said honestly.** Some runs in this workspace end with exit `-1073740791`
(`0xC0000409`) AFTER printing their full report. This is the app's MCP server shutdown when a second instance
already holds the default MCP port (`mcpPort=60380`): with `mcpActive=0` the identical `--selftest-ui` run
exits **0** (both measured on this build). It predates this round — the pre-round `build-ui` binary showed the
same code on the same check — and it is not in any path this round touched. The verification bar ("every
`--selftest-*` exits 0") is met when the app runs alone; the PASS/FAIL verdicts above are read from the printed
report, which is complete in both cases. Leaving this visible rather than quietly reporting "selftest PASS" for
a run that then aborted.

Known limits, stated rather than hidden:

* ADSR shows the EDITS, not the absolute envelope (the bank is not in this view); a track whose envelope changes
  only through instrument changes has no ADSR tab.
* Vertical zoom on a per-effect page crops the value axis at the pane edges when zoomed in (the graph already
  fills the pane at zoom 1).
* The pan LFO's `0xBC`/`0xBD`/`0xBE` events are viewable on the Pan tab but not editable through it — no node in
  the rack has an edit gesture (selection and explanations only, as in docs/93). The rack's programmatic
  pan-LFO on/off events are gone with the tab; no UI consumed them.
* The check `effect rack pan lfo nodes: arms=1 steps=1` is measured only when the selected track actually uses
  the pan LFO (Corridors t6); other tracks print "not measured" instead of passing vacuously.

## 6. Coordination note

A second session was actively building/verifying the PSX SNTp work in this same working tree during this round
(it held `build-ui/ui/akseq-qt.exe` and was running `ctest --test-dir build-crash`). This round therefore built
and tested in its own `build-tabs` tree and did not touch that session's in-flight files. `build-ui` is rebuilt
and packaged at the end of the round when the lock clears; nothing above depends on `build-ui` for its
measurements, which are all from `build-tabs`' freshly built binaries.

---

## 7. NDS addendum (2026-10-21, docs/121): one reachability fix, no new tab

The Nintendo DS / Nitro input family (`docs/121`) is the first importer whose per-track pitch content can be
ONLY the standing state: SSEQ has no pitch-slide gesture opcode, so an imported DS track's pitch lane is
`0xC0` transpose + `0xD8` tuning events (the DS `0xC4` bend is carried as a whole-semitone transpose plus a
tuning residual — `docs/121` §6.3). That exposed a defect in the work of `f28e180`: the four standing-pitch
typed nodes existed but were unreachable and mis-drawn for exactly that shape.

The fix, item **B0**, is the same three-part shape this document used for the pan-LFO-only lane:

* **reachability** — `effectRack` now marks the Pitch page in use for `0xC0`/`0xC1`/`0xD8`/`0xD9`, not only
  for `0xA4`/`0xDA`;
* **lane** — `effectLanes` synthesises the `PitchWheel` lane from state commands when the track has no
  gesture, with a tick-0 anchor, and its points are the nodes' own lane values;
* **geometry** — a tuning node's operand is a raw byte whose unit is 0.09375 semitones (the FF7 driver's
  octave-exponent register), so the glyph is mapped through that law instead of being drawn as a semitone
  value: raw 250 (int8 −6) is −0.56 st, below centre, not at the top of a ±12-semitone page.

No new `EffectKind`, no new `EffectNodeKind`, no new locale keys: two existing explanation strings were
widened to name both sources (Xenogears SMD and NDS SSEQ), because the pane cannot know which one a `0xC0`
came from. The ADSR tab needed no change either — it already shows the field edits the DS import writes —
but the DS import is the first **software envelope** feeding it whose rates run the OPPOSITE way (DS 127 =
fastest, PS1 field 0 = fastest), which is why `docs/121` §6.3.6 pins the inversion and the field widths as
tests (`tests/nds_import.cpp`), not a comment.
