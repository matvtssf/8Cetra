# 18 — The 21 inventory defects: what the port did with each
> **HISTORICAL (verified 2026-10-25): the Qt port is complete; this is its defect-acceptance ledger. No open work.**


`docs/archive/15-qt-port-inventory.md` §F records 21 defects found by reading `app/main.cpp`. That inventory was
read-only: it found them and fixed nothing. This is the ledger for what the Qt port did with each one.

It exists because "ported 1:1 with no loss of functionality" is not the same as "reproduced faithfully".
Some of these are bugs with observable effects, and copying one across would mean shipping a bug on
purpose. Others became **unrepresentable** once the layout engine and the widget tree owned geometry. Two
the port **fixes**, because the Qt structure cannot express the failure.

Verdicts: **FIXED** (the behaviour is now correct), **MOOT** (the Qt structure makes the failure
inexpressible — with the reason), **GONE** (dead code not carried across, deliberately), **CARRIED**
(reproduced deliberately, because the behaviour is wanted).

| # | Defect | Verdict | Where it stands now |
|---|---|---|---|
| F1 | `g_app.originRect` never written → the origin/provenance field was **unreachable dead code**. The inventory calls this "the single most serious finding" | **FIXED** | `ui/instrument_panel.cpp` — `source_` is a real `QLineEdit` (line 64), labelled with the catalog's `instrument.source` (76), committed on `editingFinished` (116) and written through `InstrumentPanel::commitFields` (386). The feature the Win32 shell could not reach is now usable. Deliberately restored rather than deleted: the model has the field, the Win32 code had all the plumbing, and only the rectangle assignment was missing. |
| F2 | MML Cancel button maintained in two asymmetric branches | MOOT | The four button rects were paint-time state for hand hit-testing. `ui/shell.cpp` has the MML Apply/Cancel as real `QAction`s; a widget has no "state that must be cleared in the other branch". |
| F3 | Effect-lane block nested inside the scrollbar block; banners contradict the code | MOOT | The lanes are their own widget (`ui/effect_lanes_view.cpp`). There is no shared scope for them to be mis-nested in. |
| F4 | Untranslated user-visible text, including the whole modulation modal and new-song dialog | **FIXED** | Q6 completed: zero unlocalized strings remain. Catalog is 351 keys in both `en` and `ja`; `--locale ja --ui-strings` reports `14 of 14 resolved PASS`. |
| F5 | Sentence concatenation in the new-song refusal (`title + " is " + status + "."`) | **FIXED** | `newsong.driver.playable` / `newsong.driver.roadmap` are single catalog sentences with placeholders, per docs/07 §7.3 — the rule the Win32 source itself recorded and then broke. |
| F6 | `drawScrollBar`'s returned thumb rect discarded by all three callers → two implementations of one mapping | MOOT | Qt owns the scrollbars (`QAbstractScrollArea`). There is no drawn-then-re-derived thumb, and `ui/arrangement_view.cpp:98` sets the range from content width, which is the single source of the mapping. |
| F7 | Sample list's name lookup guarded by the bank's articulation count while indexing the model's samples | **FIXED** | `ui/instrument_panel.cpp` resolves through the model (`labelForProgram` / `sample->name`) and states "no sample assigned" explicitly, rather than silently rendering an empty name. |
| F8 | `drawPane`'s return value used inconsistently by four panes; all four callers ignore it | MOOT | Layouts own geometry. `drawEnvelopePane`'s "returns top not bottom" confusion has no counterpart. |
| F9 | `pianoKeyCount` set twice per paint with no purpose | GONE | `ui/keyboard_pane.cpp` computes its key count from the bank on `setBank`, not per paint. |
| F10 | The waveform readout box can invert on a narrow pane (`wave.right - 190 < wave.left + 4`), silently drawing nothing | MOOT | The readout is a laid-out element, not a rect computed by subtracting 190 from the right edge. A layout cannot produce an inverted rect. |
| F11 | `drawEnvelopePane` returns the pane top rather than the content bottom | MOOT | Same as F8. |
| F12 | `instrumentSamplesRect` permanently dead hit-rect | GONE | Not carried. Dead bookkeeping is not a feature. |
| F13 | Instrument/sample panes overflow the tab when `available < 662` — the sample-view pane is drawn past `panel.bottom`, over the transport strip | **FIXED** | Found independently during the UX pass, before this ledger: the details column is a `QScrollArea` (`ui/instrument_panel.cpp`), so an inspector that does not fit scrolls. This was the failure I introduced and then had to fix when minimum heights first collided at a 500px-tall window. |
| F14 | The REVERB badge is dropped rather than shrunk when the rack strip is crowded | CARRIED (intent) | `ui/shell.cpp` anchors the reverb button at the end of a `QHBoxLayout` with a stretch before it, so it shrinks/position-moves rather than vanishing. The *intent* — the badge must not disappear without indication — is honoured; the exact "vanishes when `left <= x+4`" behaviour is not reproduced, because it is the defect, not the feature. |
| F15 | Transport ribbon does not wrap and the reverb button is positioned from the right edge independently → **overlap** between roughly 700 and 900px of client width | **FIXED** | `ui/shell.cpp:246` builds the ribbon as a `QHBoxLayout` with `addStretch(1)`. Layouts do not overlap their children, at any width. |
| F16 | `paintWindow` ignores `ps.rcPaint`; the whole client is repainted and `BitBlt`ed every time | **FIXED** | Qt paints only the invalidated region, and the expensive layer is a `QPixmap` cache keyed on (song, selection, zoom, scroll, size, row height): measured **28.6 ms → 0.52–0.95 ms**. The playhead is the only per-frame paint. |
| F17 | Status-line track numbers mixed 0-based and 1-based for the same key | **FIXED** | The Qt status lines pass `track + 1` consistently for user-facing track numbers. |
| F18 | Duplicated Escape handling in `WM_KEYDOWN`; the second block unreachable | GONE | No `WM_KEYDOWN`; the modulation modal is a `QDialog`, where Escape is the toolkit's. |
| F19 | Misordered/truncated comments (three instances) | GONE | Comments in `app/main.cpp`; not carried. The corresponding Qt code documents its own reasoning. |
| F20 | `driverMenuShown` declared, never read or written | GONE | Not carried. |
| F21 | The arrangement's horizontal scroll has **no upper bound** — `arrangementScrollX` can be wheeled arbitrarily far right | MOOT | `ui/arrangement_view.cpp:98` sets `setRange(0, max(0, contentW - availW))`. A `QScrollBar`'s range is its bound; there is no separate unclamped variable to wheel past it. |

## Summary

* **FIXED — 8:** F1, F4, F5, F7, F13, F15, F16, F17
* **MOOT — 8:** F2, F3, F6, F8, F10, F11, F21 (and F14's vanishing clause)
* **GONE — 4:** F9, F12, F18, F20 (plus F19's comment disorder)
* **CARRIED — 1:** F14's intent, with the vanishing defect deliberately not reproduced

**No defect was carried across unexamined.** Two decisions are worth stating plainly, because both are
places where "1:1" and "correct" disagree:

1. **F1 was restored, not deleted.** The inventory offered two options — restore the provenance field or
   delete the dead code. Restoring is the right call: the model carries the field, the Win32 shell had
   every piece of plumbing except one rectangle assignment, and `names.json` provenance is the kind of
   thing a preservation project exists to record. A port that "faithfully" reproduced F1 would have
   shipped an unreachable feature.

2. **F14's defect is not reproduced.** The original drops the REVERB badge when the strip is crowded and
   gives no indication. Reproducing that exactly would mean reproducing a silent omission. The badge is
   now a laid-out child that the ribbon makes room for.
