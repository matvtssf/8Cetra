# 147 — LFO scope paint performance, and thinned measure numbers at a zoomed-out ruler

Round: 2026-10-24 (late night). Two user reports in the same message:

> "if I have a song that renders an LFO like vibrato or anything, it slows the interface down, is there any
> way to optimize that?" … "when you zoom really deep in it has to render the LFO line on screen and the more
> depth and speed there is, the longer it takes to render on screen and the performance slows down when it
> tries"

> "we should definitely work on the sequencer header measure numbers to only show certain groups of numbers so
> when someone zooms out the numbers don't all get mashed together"

The user later said the exact song could not be recalled — "stop, I will have to let you know when I see it
again" — so this round optimises the MEASURED cost in the one painter that draws an LFO line
(`LaneCanvas::paintLfoScopes`, the Vibrato / Tremolo / Pan tabs of the effect rack and the same lanes on
Main), rather than a specific fixture. Every number below is from `build-ui\ui\akseq-qt.exe` on this machine.

## 1. The LFO scope: where the time actually went

MEASURED on `FF7PSF/408 Hurry, Faster!.minipsf`, track 11 (the heaviest vibrato/tremolo track in the FF7
fixture set: 19 vibrato arms and 14 tremolo arms on one track), Vibrato tab:

| what | before | after |
|---|---|---|
| `rackPaint` for the pathologically heavy arm set (5 visible arms, one 83-px arm) | 11.86–12.85 ms | **4.92 ms** |
| the per-pixel sampling loop itself (timed inside the function) | 8–10.5 ms | **0.02 ms** |
| one antialiased 83-point edge polyline | 4.06 ms | 0 (aliased: 0.7 ms) |
| the closed filled polygon (upper edge + reversed lower) | 7.2 ms for that arm | 0 (vertical strips: 0.8 ms) |

Three separate costs, three fixes:

**(a) Per-pixel scans → O(1).** The old loop called, for EVERY screen pixel of an armed region:
`ticksPerSecondAt` (scanned the whole tempo map), `laneValueAt` (scanned every lane point), `lfoDepthAt`
(scanned the whole node list), and then sampled up to 24 LFO-form entries. Cost therefore grew with
pixels × armed regions × (points + nodes + samples) — which is exactly the user's "the more depth and
speed there is, the longer it takes". All three are step functions of the tick, so they are now monotone
cursors (advance only forward while x grows) and the tempo factor is recomputed only when the tempo changes.

**(b) The form's entry range → a static range-min/max table.** A form is a fixed table (`lfo_forms.h`), so
"the minimum and maximum entry this pixel covers" is a static range query. One sparse table per form (head
entries and the doubled loop, built once, cached in a 16-entry array) answers it in O(1), including across
the loop wrap. This replaces the 24-sample approximation with the exact band of entries the pixel spans —
same picture, or slightly more honest at a zoomed-out scale.

**(c) The fill and the edges → no self-intersecting polygon, no antialiased stroke.**
The band used to be filled as one closed polygon (upper edge then reversed lower edge). A fast LFO at a
zoomed-out scale makes the two edges cross many times, and QPainter's antialiased scanline fill of that
self-intersecting shape cost 7.2 ms for ONE arm. It is now a 1-pixel vertical strip per column (adjacent
columns merge into the same filled band), which is linear in pixels. The outline polylines are drawn with
`Antialiasing` OFF: measured 4.06 ms → 0.7 ms for the worst 83-point edge, and at 1-pixel width the
difference is not visible in a screenshot (A/B screenshots: scratch/verify/lfo-perf/crop-AA-on.png and
crop-AA-off.png).

Unrelated to the scope itself, the remaining ~4 ms of that page's paint is the lane curve/glyphs; the LFO
scope is no longer its dominant cost.

## 2. Measure numbers thin out when the ruler is zoomed out

Both sequencer rulers (the arrangement's pinned header and the notation's ruler) used to draw a number at
every measure regardless of spacing. Zoomed out, one measure can be ~8 px wide, so the numerals overlapped
into a smear.

`akseq::ui::measureLabelStride(pixelsPerMeasure)` (ui/timeline_scale.h) picks the smallest power of two whose
on-screen spacing is at least 34 px: stride 1, 2, 4, 8 … A label is drawn where `(number - 1) % stride == 0`,
so measure 1 is always labelled and the labels come in groups (1, 5, 9, 13 at stride 4; 1, 9, 17 at 8). A
last-resort overlap guard (the previous label's right edge) covers a metre change or a four-digit number.
The tick lines are untouched — only the numerals are thinned.

Looked at: at fit on 408 Hurry Faster! the labels are 1, 3, 5, … (stride 2 at ~33 px/measure); zoomed in 6×
the same ruler labels every measure (18, 19, 20, 21 …). The notation ruler thins identically. Screenshots:
scratch/verify/ruler-thinning/fit.png and zoom6.png.

## Verification for this round

- `build-ui\ui\akseq-qt.exe` builds at `/W4 /WX` (exit 0, zero warnings in ui/);
- the measurements above are from that binary: `--report` prints `rackPaint`, and the per-function timings
  were taken with temporary in-function timers that were removed again before the commit (no trace/bench
  hooks ship in the product code — `grep TEMPORARY ui/effect_rack_view.cpp` is empty);
- screenshots looked at for both changes (scope shape unchanged in the A/B, rulers at fit and zoomed in);
- full ctest + selftests run on the final tree before the commit.
