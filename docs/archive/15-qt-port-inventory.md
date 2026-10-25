# 15 — Qt 6 Port Inventory: every visual function in `app/main.cpp`
> **HISTORICAL (verified 2026-10-25): the Win32->Qt port is complete; this is the acceptance inventory, not work to do. The file it inventories now lives at legacy/win32-shell/main.cpp - app/main.cpp no longer exists.**


**Status:** reconnaissance only. **No source file was modified.** This document is the acceptance
checklist for the Win32 → Qt 6 port: a later port is verified 1:1 against the lists below, and
anything not listed here is a gap in this document, not a permission to drop it.

| | |
|---|---|
| Repository | `C:\AI_Work\Akao_Sequencer` |
| File inventoried | `app/main.cpp` — **9,882 lines**, ~521 KB |
| Line numbers | **exact**, as printed by the reader on this revision (`wc`-style count differs from the `9407` a CRLF-only count gives; the reader's own `total 9882 lines` is authoritative) |
| Colour literals | **190 distinct `RGB(r,g,b)` literals, 324 call sites** (verified by extraction, see §B) |
| Visual functions in scope | 17 (12 named by the task + 5 infrastructure) |
| Fonts created | 11 `CreateFontW` call sites (5 distinct specifications) + 7 stock/child-control font uses |

Where a claim could not be verified from the source, it is marked **UNSURE** rather than guessed.

**Retired as of Q7 (docs/archive/17-qt-migration-plan.md)**: the application is now the Qt shell (`ui/`,
`build-ui/ui/akseq-qt.exe`), so every `app/main.cpp` reference below is the historical record of what
the Win32 shell did and where the port put it — which is this inventory's whole purpose.

---

## 0. Reading map

| Function / helper | Lines | Kind |
|---|---|---|
| `layoutSidebar` | 2042–2091 | geometry (sidebar child-control placement + 2 button rects) |
| `drawScrollBar` | 2276–2305 | drawing (returns thumb rect) |
| `paneRects` | 2348–2369 | geometry (both panes + divider, writes 2 globals) |
| `rebuildArrangement` | 2373–2405 | model→layout (no drawing) |
| `NewSongDlgProc` | 3277–3395 | dialog (child controls, not GDI) |
| `drawSubHeading` | 3845–3849 | drawing (1 label) |
| `drawKnob` | 3906–3971 | drawing (one control) |
| `drawKeyboardPane` | 4210–4355 | pane |
| `drawEnvelopeGraph` | 4367–4422 | graph |
| `drawSampleViewPane` | 4460–4763 | pane (two columns) |
| `drawEnvelopePane` | 4779–4859 | pane |
| `drawInstrumentPane` | 4890–5011 | pane |
| `drawApp` | **5013–7302** (2,290 lines) | the whole paint |
| `drawModulationModal` | 7314–7448 | overlay |
| `paintWindow` | 7450–7473 | double-buffer driver |
| `windowProc` | 7627–9734 | input (owner of every hit-rect read) |

Helper also drawn by `drawApp`, inventoried as part of it because it draws: `drawPane`
(3820–3842, the shared titled-panel frame).

---

## 1. Function-by-function inventory

Legend for item 6 ("writes back rectangles"): **W** = written by the draw code, **R** = read by an
input handler. Any **W** with no **R** is dead geometry and is called out in §F.

### 1.1 `layoutSidebar(HWND)` — lines 2042–2091

**Purpose.** Places the sidebar's one real child control (the `LISTBOX` song/channel list) and, on
the Songs tab only, the two button rectangles drawn by `drawApp`.

**Visual elements.** Draws nothing itself. It *positions*:

| # | Element | Coordinates / computation | Line |
|---|---|---|---|
| 1 | Folder button rect | `RECT{12, kHeaderHeight+8, 162, kHeaderHeight+36}` → `12,34,162,62` | 2058 |
| 2 | New Song button rect | `RECT{12+156, buttonTop, kSidebarWidth-12, buttonTop+28}` → `168,34,256,62` | 2059 |
| 3 | Song list child | `SetWindowPos(list, 12, listTop, kSidebarWidth-24, listHeight)`, `listTop = buttonTop+38 = 72`, `listHeight = min(max(bottom-listTop,60),300)`, `bottom = max(rc.bottom - 34 - 8 - 34, 60)` | 2060–2063 |
| 4 | Instruments/Samples list child | `SetWindowPos(list, 12, kSidebarTabTop, kSidebarWidth-24, max(bottom-listTop-8,80))`, `kSidebarTabTop = 8 + 5*26 + 4 = 142` | 2080–2083 |
| 5 | Off-tab state | `folderRect = RECT{0,0,-1,-1}`, `newSongRect = RECT{0,0,-1,-1}` — deliberately **empty-inverted** so it cannot be hit | 2069–2070 |
| 6 | Sequencer tab | `ShowWindow(list, SW_HIDE)` — no list | 2090 |

**GDI primitives.** None.

**Strings.** None.

**Fonts.** None.

**Writes back.** `g_app.folderRect` (W 2058, R 8498 → `chooseFolder`), `g_app.newSongRect`
(W 2059, R 8502 → `onNewSong`). Also sets the list's window rect, which the click path does not
re-derive — the listbox answers its own `WM_COMMAND` (7697).

**Interaction.** No hover/pressed state. Tab-dependent visibility only.

**Defects.** `listHeight` is capped at 300 on the Songs tab only; on the Instruments/Samples tab the
list runs to the bottom of the sidebar. That asymmetry is deliberate (comment 2050–2055) but is a
layout difference a port must reproduce, not smooth over.

---

### 1.2 `drawScrollBar(HDC, RECT track, int viewport, int content, int offset, bool horizontal)` — 2276–2305

**Purpose.** One custom scrollbar used by both panes; returns the thumb rectangle so the caller can
hit-test it.

**Visual elements, in draw order.**

| # | Element | Coordinates | Colour |
|---|---|---|---|
| 1 | Track fill | the caller's `track` | `RGB(26,29,37)` (2278) |
| 2 | Early-out: if `content <= viewport \|\| span <= 0` the whole track is returned as the thumb and nothing more is drawn | `thumb = track` | — |
| 3 | Thumb fill | `thumbLength = span*viewport/content`, clamped to `>=24` and `<=span`; vertical: `RECT{track.left+2, track.top+pos, track.right-2, track.top+pos+thumbLength}`; horizontal: `RECT{track.left+pos, track.top+2, track.left+pos+thumbLength, track.bottom-2}`; `pos = travel*offset/maxOffset` | `RGB(84,94,116)` (2301) |

**GDI primitives.** `CreateSolidBrush` ×4, `FillRect` ×2, `DeleteObject` ×4. No text, no pen.

**Strings.** None. **Fonts.** None (the *caller's* DC font is left selected).

**Writes back.** Returns `RECT` by value — the returned thumb is **discarded** by both call sites
(`(void)drawScrollBar(...)` at 6554, 7026, 7032); the drag path uses `scrollFromPointer`
(2309–2318) against the *track* instead. So the "what is drawn is what is clicked" contract here is
implemented by the caller storing the track, not the thumb (see §F).

**Interaction.** No hover/pressed/drag visual state — the thumb does not lighten on hover and there
is no pressed state.

**Defects.** See §F #6.

---

### 1.3 `paneRects(HWND) -> Panes` — lines 2348–2369

**Purpose.** The single split calculation for the two-pane view; both drawing and hit-testing call
it, which is the stated reason it exists (comment 2320–2324).

**Visual elements.** None drawn. Computes and **caches**: `panes.arrangement = {kSidebarWidth,
kHeaderHeight, rc.right, split}` (2362), `panes.divider = {kSidebarWidth, split, rc.right,
split+6}` (2363), `panes.notation = {kSidebarWidth, split+6, rc.right, rc.bottom-34}` (2364).

**Clamping.** `split = dividerY`, or `top + (bottom-top)*dividerPercent/100` when `dividerY == 0`;
`low = top+90`, `high = bottom-6-90`; `split = clamp(split, low, high)` if `high > low`; written back
to `g_app.dividerY` (2359).

**GDI primitives / Strings / Fonts.** None (except `GetClientRect`).

**Writes back.** `g_app.dividerY` (2359), `g_app.arrangementPane` (2366), `g_app.notationPane`
(2367). **R:** `arrangementPane` is read at 8435, 8455–8457, 8554, 8584, 9074–9075, 8823;
`notationPane` is read at 6763, 8469, 8536–8537, 8691, 8832. `dividerY` is read/written by the
divider drag (8849).

**Interaction.** None directly; enables the divider drag.

---

### 1.4 `rebuildArrangement(const std::string& title)` — lines 2373–2405

**Purpose.** Rebuilds the arrangement layout, modulation spans, loop regions, slur spans and effect
lanes from the model. **Draws nothing.**

**Visual-relevant constants set here.**

| Value | Line | Meaning |
|---|---|---|
| `options.blockWidth = max(320, 1400)` → **1400** | 2375 | always 1400 (the `max` is a no-op) |
| `options.labelWidth = 240` | 2379 | the arrangement row-label column |
| `rowSelected` re-initialised; first non-empty track selected | 2392–2403 | drives which regions the lower pane draws |

**Writes back.** `g_app.songLayout`, `g_app.modulation`, `g_app.loopRegions`, `g_app.slurSpans`
(via `refreshEffectLanes()`), `g_app.rowSelected`, `g_app.selectedTrack`. All of those are read by
the paint; none is a hit-rect.

**Defects.** `title` is unused — the parameter is explicitly voided at 2404. It is a leftover
signature: harmless, but a port should drop it rather than carry a dead argument.

---

### 1.5 `drawSubHeading(HDC, int x, int y, int right, const char* text)` — 3845–3849

**Purpose.** One quieter section label inside a pane.

| # | Element | Coordinates | Colour |
|---|---|---|---|
| 1 | Label text | `RECT{x, y, right, y+14}`, `DT_LEFT|DT_SINGLELINE|DT_VCENTER|DT_END_ELLIPSIS` | `RGB(122,134,158)` (3846) |

**GDI.** `SetTextColor`, `DrawTextW`. **Fonts.** None created — draws in the DC's currently selected
font. **Strings.** Whatever the caller passes; every call site passes an already-localized
`akseq::loc::tr(...)` result (4497, 4928, 4966). **Writes back.** Nothing.

**Interaction.** None (not a control).

---

### 1.6 `drawKnob(HDC, const RECT& box, int value, int maxValue, bool active, bool typing, const std::string& entry)` — 3906–3971

**Purpose.** The ADSR dial: a ring of 11 ticks, a filled dial, a rim, a needle, a hub and the value
(text or the in-progress typed entry). No label and no frame — the caller supplies both.

**Geometry.** `cx = (box.left+box.right)/2`; `radius = clamp(min((box.right-box.left)/2 - 2, 22), 8, ...)`;
`cy = box.top + radius + 3`. Ticks at `a = (135° + 270°*i/10)`, from `radius+3` to `radius+6`.

**Visual elements, in draw order.**

| # | Element | Coordinates | Colour |
|---|---|---|---|
| 1 | 11 tick marks, `PS_SOLID` width 2 `MoveToEx`/`LineTo` | see above | lit + active `RGB(255,226,150)`; lit + inactive `RGB(126,186,255)`; unlit `RGB(58,66,84)` (3925–3926) |
| 2 | Dial (`Ellipse`, `NULL_PEN`) | `cx-radius, cy-radius, cx+radius+1, cy+radius+1` | active `RGB(72,88,120)`, else `RGB(44,50,66)` (3934) |
| 3 | Dial rim (`FrameRect`) | same box | active `RGB(196,212,244)`, else `RGB(104,116,140)` (3941) |
| 4 | Needle (`PS_SOLID` width 3, hub → tip at `radius-3`) | from `(cx,cy)` | active `RGB(255,236,170)`, else `RGB(190,220,255)` (3951) |
| 5 | Hub (`FillRect`) | `cx-2, cy-2, cx+3, cy+3` | active `RGB(255,236,170)`, else `RGB(190,220,255)` (3957) |
| 6 | Value text (`DrawTextW`, `DT_CENTER|DT_SINGLELINE|DT_TOP`) | `RECT{box.left, cy+radius+3, box.right, box.bottom}`; `"%.d"` when not typing, else the raw entry via `"%s"` | active `RGB(255,236,186)`, else `RGB(198,210,232)` (3968) |

**GDI primitives.** `CreatePen`, `MoveToEx`, `LineTo`, `SelectObject` (pen/brush/NULL_PEN),
`CreateSolidBrush`, `Ellipse`, `FrameRect`, `FillRect`, `SetTextColor`, `DrawTextW`, `DeleteObject`.
`snprintf` into `char text[48]`.

**Strings.** No literals. Draws `value` as a decimal (`"%d"`, 3966) or `entry` verbatim (3964).

**Fonts.** None created — inherits the DC font. **Writes back.** Nothing (the caller's `box` *is* the
hit rectangle: `g_app.adsrFieldRect[i]`).

**Interaction.** `active` (this field is the selected one), `typing` (show the entry instead of the
value). Hover is **not** implemented. Press/drag/typing are driven from `windowProc`
(8199–8221 press, 8708–8735 move, 8904–8912 release, 9275–9308 typing).

---

### 1.7 `drawKeyboardPane(HDC, const RECT& pane, int program) -> int` — 4210–4355

**Purpose.** The 88-key keyboard with per-key sample assignment, and the readout lines beneath it.

**Pane heading.** `drawPane(target, pane, "pane.keyboard", RGB(226,214,170))` (4211) — the accent
colour for `KEYBOARD`.

**Layout constants (literal).** `left = pane.left+10`, `right = pane.right-10`, `keyTop = y+2`,
`keyHeight = 86`, `blackHeight = 86*62/100 = 53`, `baseline = keyTop+86`, `gridTop = keyTop+92`,
`gridHeight = 18`, `sheetWidth = max(right-left,1)`. White keys: `x0 = left + sheetWidth*i/88`,
`x1 = max(left + sheetWidth*(i+1)/88, x0+1)`.

**Visual elements, in draw order.**

| # | Element | Coordinates | Colour |
|---|---|---|---|
| 1 | Pane body | `pane` | `RGB(24,27,34)` (3821) |
| 2 | Pane rim (`FrameRect`) | `pane` | `RGB(46,54,70)` (3824) |
| 3 | Pane heading strip | `{pane.left+1, pane.top+1, pane.right-1, pane.top+17}` | `RGB(33,38,50)` (3828) |
| 4 | Heading text `KEYBOARD` | `{strip.left+7, strip.top, strip.right-7, strip.bottom}`, −12px `FW_SEMIBOLD` | accent `RGB(226,214,170)` |
| 5 | 52 white keys (`FillRect` + `FrameRect`) | as above, `keyTop..baseline` | face `RGB(255,224,150)` when `key == pianoPressedKey`, else `RGB(226,230,238)`; edge `RGB(96,102,116)` |
| 6 | 36 black keys over them | `keyTop..keyTop+53` | face `RGB(180,140,60)` when pressed, else `RGB(24,26,32)`; edge `RGB(10,12,16)` |
| 7 | "C" octave labels (every `key%12==0`, white keys only) | `{box.left, baseline-16, box.right, baseline-2}`, `"C%d"` | `RGB(60,66,80)` |
| 8 | Assignment strip (`FillRect` + `FrameRect`) | `{left, gridTop, right, gridTop+18}` | fill `RGB(18,21,28)`, rim `RGB(40,47,61)` |
| 9 | Sample number per white key (skipped for black keys and when `serving < 0`) | `{x0, gridTop, x1, gridTop+18}`, `"%d"`, `DT_END_ELLIPSIS` | `RGB(255,226,150)` when `serving == panelSample`, else `RGB(150,190,240)` |
| 10 | 1px cell separator inside the strip | `{x1-1, gridTop+3, x1, gridTop+15}` | `RGB(40,47,61)` |
| 11 | Readout line | `{left, gridTop+22, right, +15}` | `RGB(150,162,186)` |
| 12 | Velocity line (only when `hasSamples`) | `{left, y, right, y+15}` | `RGB(126,138,162)` |
| 13 | "one to one" rule line | `{left, y, right, y+15}` | `RGB(122,134,158)` |

**GDI primitives.** `CreateSolidBrush`/`FillRect`/`FrameRect` (via `drawPane` for 1–4), then
`FillRect`, `FrameRect`, `SetTextColor`, `DrawTextW`, `snprintf`, `toWide`, `DeleteObject`.

**Strings drawn (exact).**

- `"pane.keyboard"` → `KEYBOARD` (en.txt)
- `"C%d"` → `"C-1"`, `"C0"` … `"C7"` (4275)
- `"%d"` sample number (4300)
- `"instrument.nomodel"` (4321)
- `"keyboard.noassign"` (4323)
- `"keyboard.drum"` with `{count}` (4327)
- `"keyboard.hint"` with `{count}` (4329)
- `"keyboard.velocity"` with `{velocity}` (4343)
- `"keyboard.one.to.one"` (4352)

**Fonts.** None created in this function; heading font is the −12 `FW_SEMIBOLD uiFace()` created
inside `drawPane` (3831–3833).

**Writes back — CRITICAL.** `g_app.pianoVelocityTop = keyTop` (4228) and
`g_app.pianoVelocitySpan = keyHeight` (4229) — **R:** 8298–8300 (click height → velocity).
`g_app.pianoKeyRect[i]` for every key (4239 white, 4256 black) — **R:** 8295.
`g_app.pianoKeyCount = 0` then `= kPianoKeyCount` (4232, 4265) — **R:** 8293 as the guard.
Also sets `adsrWaveRect`? **No** — that is the sample view's. `pianoPressedKey` is written by
`auditionPianoKey` (audio path), not here.

**Interaction.** `pianoPressedKey` is drawn as a lit key (pressed state). Panel-selected sample is
emphasised. No hover.

**Defects.** See §F #9 (odd `pianoKeyCount = 0` then unconditional `= 88`, harmless but redundant),
and the assignment strip cannot show a black key's sample by design (comment 4292–4293).

---

### 1.8 `drawEnvelopeGraph(HDC, const RECT& box, const std::vector<int32_t>& curve, size_t keyOffAt, int sustainLevel)` — 4367–4422

**Purpose.** The chip's own envelope, plotted column-per-pixel, with a sustain-level guide and a
key-off marker.

**Visual elements, in draw order.**

| # | Element | Coordinates | Colour |
|---|---|---|---|
| 1 | Background | `box` | `RGB(16,18,24)` |
| 2 | Rim (`FrameRect`) | `box` | `RGB(46,54,70)` |
| 3 | Empty state (when `w<=4 \|\| h<=4 \|\| curve.empty()`): `"instrument.env.none"` centred, then **return** | `box` | `RGB(108,116,134)` |
| 4 | Sustain guide line | `{box.left+1, sustainY, box.right-1, sustainY+1}` where `sustainY = box.bottom-2 - min(sustainLevel,0x7FFF)/kEnvelopeMax*(height-6)` | `RGB(52,60,78)` |
| 5 | Curve: one 1×2 column per pixel, value at the START of the slice | `{box.left+c, py, box.left+c+1, py+2}`, `py = box.bottom-2 - level*(height-6)/kEnvelopeMax` | `RGB(150,210,160)` |
| 6 | Key-off marker (only when `0 < keyOffAt < curve.size()`) | `{kx, box.top+1, kx+1, box.bottom-1}` | `RGB(255,140,140)` |
| 7 | Caption `"instrument.env.caption"` | `{box.left+3, box.top+1, box.right-3, box.top+13}` | `RGB(120,132,156)` |

**GDI.** `CreateSolidBrush`, `FillRect`, `FrameRect`, `SetTextColor`, `DrawTextW`, `DeleteObject`.
No pen, no `Polyline` — the curve is built from `FillRect` columns.

**Strings.** `"instrument.env.none"` (4381), `"instrument.env.caption"` (4420). Also draws no
numbers at all: the graph is not labelled with values.

**Fonts.** None created. **Writes back.** Nothing. **Interaction.** None.

---

### 1.9 `drawSampleViewPane(HDC, const RECT& pane, int selected, const AkaoArticulation& art) -> int` — 4460–4763

**Purpose.** Two columns: the bank's sample list plus the selected sample's NAME/SOURCE/GM fields on
the left; the waveform, its loop markers, its zoom buttons and its addresses on the right.

**Pane heading.** `drawPane(target, pane, "pane.sample", RGB(150,210,240))` (4462).

**Layout (literal).** `left = pane.left+10`, `right = pane.right-10`, `bottom = pane.bottom-8`,
heading row `y..y+16` then `y += 18`. `gap = 10`; `totalWidth = max(right-left,120)`;
`listW = clamp(totalWidth*42/100, 200, totalWidth-220)`; `waveLeft = left+listW+10`;
`fieldsH = 3*(14+22)+6 = 114`; list box `{pane.left+4, y, left+listW, bottom-114-8}`;
`rowTop = list.top+18`; `rowH = 16`; `rows = max((list.bottom-rowTop-2)/16, 1)`.

**Visual elements, in draw order.**

| # | Element | Coordinates | Colour |
|---|---|---|---|
| 1 | Pane frame + heading strip + heading `SAMPLE VIEW` | see `drawPane` | body `RGB(24,27,34)`, rim `RGB(46,54,70)`, strip `RGB(33,38,50)`, accent `RGB(150,210,240)` |
| 2 | Head line `"{instrument.sample} {id}  {name}"` | `{left, y, right, y+16}`, `DT_END_ELLIPSIS` | `RGB(232,214,168)` named, else `RGB(148,156,174)` |
| 3 | Sample list background | `{pane.left+4, y, left+listW, bottom-122}` | `RGB(17,20,26)` |
| 4 | Sample list rim (`FrameRect`) | same | `RGB(46,54,70)` |
| 5 | List sub-heading `SAMPLES` | `drawSubHeading(list.left+6, list.top+2, list.right-6, …)` | `RGB(122,134,158)` |
| 6 | Selected row highlight | `{list.left+1, rowTop+row*16, list.right-1, rowTop+(row+1)*16}` | `RGB(44,58,82)` |
| 7 | Row text `"%3d  %s"` (number then name) | `item` with `cell.left += 6` | selected `RGB(255,226,150)`, else `RGB(190,200,218)` |
| 8 | "more below" overflow text | `{list.left+6, list.bottom-15, list.right-6, list.bottom-1}`, `DT_RIGHT`, `"sample.list.more"` | `RGB(120,132,156)` |
| 9 | 3 field labels (`instrument.samplename`, `.source`, `.gmpatch`) | `{fieldLeft, fy, fieldLeft+fieldW, fy+14}`, `fy` steps `14+22+2` | `RGB(122,134,158)` |
| 10 | 3 field boxes (`FillRect` + `FrameRect`) | `{fieldLeft, fy+14, fieldLeft+fieldW, fy+36}` | fill active `RGB(52,62,84)` / idle `RGB(20,23,30)`; rim active `RGB(120,210,160)` / idle `RGB(48,56,72)` |
| 11 | Field values, `"-"` when empty, `"|"` appended while editing | box inset 5px left | active `RGB(255,226,150)` / idle `RGB(198,208,226)` |
| 12 | Waveform background | `{waveLeft, y, right, max(pane.bottom-8-34, y+40)}` | `RGB(14,16,21)` |
| 13 | Loop body shade (when `waveLoopEnd > 0 && > waveLoopStart`) | `{loopFrom, wave.top, loopTo, wave.bottom}` clipped to the wave box | `RGB(26,34,48)` |
| 14 | Zero/centre line | `{wave.left, centre, wave.right, centre+1}` | `RGB(34,40,52)` |
| 15 | Waveform columns, min/max per column, clamped to the box | `{wave.left+c, y0, wave.left+c+1, y1}` | `RGB(126,186,255)` |
| 16 | START marker + label | `{x, wave.top, x+1, wave.bottom}`; label `{x+2, wave.top+1, x+76, wave.top+14}` | `RGB(226,176,96)` |
| 17 | LOOP START marker + label | same | `RGB(120,230,160)` |
| 18 | LOOP END marker + label | same | `RGB(255,140,140)` |
| 19 | Wave readout `"{view} {first}..{last} {of} {zoom} {n}% peak {p}"` | `{wave.left+4, wave.bottom-15, wave.right-190, wave.bottom-2}` | `RGB(120,132,156)` |
| 20 | Empty state `"instrument.nosample"` centred in the wave box | `wave` | `RGB(108,116,134)` |
| 21 | Zoom `+` / `-` / `FIT` buttons — laid out **right to left** from `wave.right-4`, `30×16`, 2px gap | `store = {zright-30, wave.top+2, zright, wave.top+18}` | bg `RGB(40,46,60)`, text `RGB(200,212,234)` |
| 22 | Address line `"START %u (+0x%X)   LOOP %u..%u   {loopkind}   %zu samples"` | `{waveLeft, wave.bottom+4, waveRight, +16}` | loop present `RGB(196,216,240)`, none `RGB(150,158,176)` |
| 23 | Pitch line `"UNITY %d    FINETUNE %+d ct"` | `{waveLeft, y, waveRight, y+16}` | `RGB(150,158,176)` |

**GDI primitives.** `CreateSolidBrush`, `FillRect`, `FrameRect`, `SetTextColor`, `DrawTextW`,
`snprintf`, `SelectObject(GetStockObject(DEFAULT_GUI_FONT))` for the zoom buttons, `DeleteObject`.
No `Ellipse`, no `Polyline`, no `BitBlt` — the waveform is `FillRect` columns.

**Strings (exact + format).**

- keys: `"pane.sample"`, `"instrument.sample"`, `"instrument.unnamed"`, `"pane.samples"`,
  `"sample.list.more"`, `"instrument.samplename"`, `"instrument.source"`, `"instrument.gmpatch"`,
  `"instrument.marker.start"`, `"instrument.marker.loopstart"`, `"instrument.marker.loopend"`,
  `"instrument.view"`, `"instrument.samples.of"`, `"instrument.zoom"`, `"instrument.nosample"`,
  `"instrument.zoom.in"` (`+`), `"instrument.zoom.out"` (`-`), `"instrument.zoom.fit"` (`FIT`),
  `"instrument.start"`, `"instrument.loop"`, `"instrument.loop.none"`,
  `"instrument.loop.endless"`, `"instrument.loop.oneshot"`, `"instrument.samples.count"`,
  `"instrument.unity"`, `"instrument.finetune"`
- format literals: `"%s %d  %s"` (4472), `"%3d  %s"` (4527), `"%s"` (4536), `"%d"` (4300 is the
  keyboard's), `"%s %zu..%zu %s  %s %d%%  peak %d"` (4696), `"%s %u (+0x%X)   %s %u..%u   %s   %zu %s"` (4742),
  `"%s %d    %s %+d ct"` (4756)

**Fonts.** `DEFAULT_GUI_FONT` (stock, 4714) for the three zoom buttons; `drawPane`'s −12 semibold for
the heading; `drawSubHeading` uses the ambient font.

**Writes back — CRITICAL.**

| Field | Written | Read by |
|---|---|---|
| `g_app.sampleListFirst` | 4509 | 8270 (`WM_LBUTTONDOWN` sample-list row → id) |
| `g_app.sampleListRows` | 4510 | 8265 (guard) |
| `g_app.sampleListRect` | 4511 | 8267–8269 (row from y) |
| `g_app.sampleListRowHeight` | 4512 | 8269 |
| `g_app.sampleFieldRect[0..2]` | 4565 | 8241 (sample NAME/SOURCE/GM edit) |
| `g_app.adsrWaveRect` | 4594 | 9084–9086 (`WM_MOUSEWHEEL` Ctrl+wheel zoom) |
| `g_app.waveFirst` | 4610, 4612 | 4598–4613 next paint, 9098/9107 (zoom anchor) |
| `g_app.waveZoomInRect` | 4729 | 8186–8188 |
| `g_app.waveZoomOutRect` | 4730 | 8186–8188 |
| `g_app.waveFitRect` | 4731 | 8179–8182 |

**Interaction.** Selected row highlight; active-field highlight plus a `|` caret glyph; `+`/`-`/`FIT`
buttons have **no** hover or pressed state.

**Defects.** See §F #7 (name lookup guarded by bank count, not list size), #10 (`right-190` readout
box can invert on a narrow pane).

---

### 1.10 `drawEnvelopePane(HDC, const RECT& pane, const AkaoArticulation& art) -> int` — 4779–4859

**Purpose.** Four ADSR knobs with their letters above them, the reduced envelope graph, and the raw
field readouts in the space the user asked to keep.

**Pane heading.** `drawPane(target, pane, "pane.envelope", RGB(180,226,186))` (4780).

**Layout (literal).** `left = pane.left+10`, `right = pane.right-10`, `labelH = 14`, `knobW = 58`,
`knobH = 72`, `knobTop = y+14`. Knob *i* at `x = left + i*(58+6)`. `knobsRight = left + 4*64`;
`graphLeft = knobsRight+10`; `graphW = min(320, max(right-graphLeft-220, 0))`; graph drawn only when
`graphW > 80`. Info column at `graphLeft+graphW+12`, only when `right-infoLeft > 120`.

**Visual elements, in draw order.**

| # | Element | Coordinates | Colour |
|---|---|---|---|
| 1 | Pane frame/strip/heading `ENVELOPE (ADSR)` | `drawPane` | accent `RGB(180,226,186)` |
| 2 | 4 ADSR letter labels (`A`,`D`,`S`,`R` from `kAdsrFields`) | `{x, y, x+58, y+14}`, `DT_CENTER` | selected `RGB(226,240,210)`, else `RGB(126,160,136)` |
| 3 | 4 knobs (`drawKnob`) | `{x, knobTop, x+58, knobTop+72}` | see §1.6 |
| 4 | Envelope graph (`drawEnvelopeGraph`) | `{graphLeft, y+14, graphLeft+graphW, y+14+72}` | see §1.8 |
| 5 | Raw-field line `"ADSR %d %d %d %d %d"` (fields 0..4) | `{infoLeft, y+16, right, +15}`, 16px rows | `RGB(150,168,190)` |
| 6 | Pitch line `"UNITY %d   FINETUNE %+d ct"` | next 16px row | `RGB(150,168,190)` |
| 7 | `"keyboard.one.to.one"` — only when a driver exists and `right-infoLeft > 200` | next 15px row | `RGB(126,138,162)` |
| 8 | Hint `"instrument.knob.hint"` | `{left, knobTop+knobH+1, right, knobTop+knobH+15}` | `RGB(122,134,158)` |

**GDI.** via `drawPane`, `drawKnob`, `drawEnvelopeGraph`, plus `SetTextColor`/`DrawTextW`/`snprintf`.

**Strings.** keys `"pane.envelope"`, `"instrument.adsrraw"`, `"instrument.unity"`,
`"instrument.finetune"`, `"keyboard.one.to.one"`, `"instrument.knob.hint"`; literals
`"%s %d %d %d %d %d"` (4833), `"%s %d   %s %+d ct"` (4838).

**Fonts.** `drawPane`'s −12 semibold; ambient font elsewhere.

**Writes back.** `g_app.adsrFieldRect[i]` for i=0..3 (4802) — **R:** 8200 (`WM_LBUTTONDOWN`
envelope-field hit → drag start). Note `adsrFieldRect` is 8 entries but **only 4 are ever written**;
indices 4–7 stay `{0,0,0,0}` and the press loop only reads 0..3, so this is safe but the array size is
misleading (§D).

**Interaction.** Selected knob lit (`active`), typing state shows the entry. Drag previews update the
graph live via `buildEnvelopeCurveFor` (8720–8727).

**Defects.** Return value `y` (4858) is the pane *top*, not the content bottom — inconsistent with
`drawKeyboardPane`/`drawSampleViewPane`, which return a bottom. The two callers ignore it (5718,
5723, 5728, 5733 all advance `y` from `pane.bottom`), so it is dead — see §F #11.

---

### 1.11 `drawInstrumentPane(HDC, const RECT& pane) -> int` — 4890–5011

**Purpose.** The instrument's own NAME / SOURCE / GM patch on the left, its TYPE switch and the
observed-evidence line on the right, and the GM patch's name.

**Pane heading.** `drawPane(target, pane, "pane.instrument", RGB(232,214,168))` (4891).

**Layout (literal).** `left = pane.left+10`, `right = pane.right-10`, `rowH = 22`;
`rightW = min(max(totalWidth/3, 240), 360)`; `colGap = 14`; `leftW = max(totalWidth-rightW-14, 140)`;
`rightX = left+leftW+14`. GM box `gmW = min(max(leftW/3,90),150)`, `nameW = max(leftW-gmW-8, 80)`.
TYPE box `w = min(max(rightW/2,110),150)`.

**Visual elements, in draw order.**

| # | Element | Coordinates | Colour |
|---|---|---|---|
| 1 | Heading head line `"{PROGRAM} {n}   {hint}"` | `{left, y-2, right, y+12}` | `RGB(150,162,186)` |
| 2 | `"instrument.nomodel"` and early return | `{left, y, right, y+18}` | `RGB(140,148,166)` |
| 3 | Field 0 (name) label + box | box `{left, fieldY+14, left+nameW, fieldY+36}` | label `RGB(122,134,158)`; fill active `RGB(52,62,84)`/idle `RGB(20,23,30)`; rim active `RGB(255,214,120)`/idle `RGB(48,56,72)`; text active `RGB(255,226,150)`/idle `RGB(198,208,226)` |
| 4 | Field 2 (GM patch) label + box | `{left+nameW+8, fieldY+14, left+leftW, fieldY+36}` | same as above |
| 5 | Field 1 (source) label + box | `{left, fieldY+14, left+leftW, fieldY+36}` at `fieldY += 14+22+22` | same |
| 6 | TYPE sub-heading `"instrument.kind"` (text "Type") | `{rightX, typeY, rightX+rightW, typeY+14}` | `RGB(122,134,158)` |
| 7 | TYPE switch box | `{rightX, typeY+14, rightX+w, typeY+36}` | fill drum `RGB(150,86,56)` / melodic `RGB(44,70,58)`; rim `RGB(96,108,132)` |
| 8 | TYPE text `Drum`/`Melodic` | box, centred | `RGB(240,240,240)` |
| 9 | Evidence line (`"instrument.observed.drum"` / `.none`, plus `"instrument.disagree"` when drum-use is observed but the label is melodic) | `{rightX+w+8, typeY+14, rightX+rightW, typeY+36}` | observed `RGB(226,176,96)` / none `RGB(120,130,150)` |
| 10 | GM patch name line (`gmPatchText(patch, true)` or `"instrument.gm.unset"`) | `{rightX, typeY, rightX+rightW, typeY+16}` | assigned `RGB(198,208,226)` / unset `RGB(128,138,158)` |
| 11 | `"sample.list.hint"` pointer line | `{rightX, typeY, rightX+rightW, typeY+16}` | `RGB(122,134,158)` |

**GDI.** via `drawPane` + `drawSubHeading`, plus `FillRect`, `FrameRect`, `SetTextColor`,
`DrawTextW`, `snprintf`.

**Strings.** keys `"pane.instrument"`, `"instrument.program"`, `"instrument.hint"`,
`"instrument.nomodel"`, `"instrument.name"`, `"instrument.source"`, `"instrument.gmpatch"`,
`"instrument.kind"`, `"instrument.kind.drum"`, `"instrument.kind.melodic"`,
`"instrument.observed.drum"`, `"instrument.observed.none"`, `"instrument.disagree"`,
`"instrument.gm.unset"`, `"sample.list.hint"`; literal `"%s %d   %s"` (4898). `"-"` is drawn for an
empty field (4939) and `"|"` while editing (4941).

**Writes back.**

| Field | Written | Read by |
|---|---|---|
| `g_app.instrumentFieldRect[0..2]` | 4929 (inside `drawField`) | 8135 |
| `g_app.instrumentKindRect` | 4968 | 8150–8151 |
| `g_app.instrumentSamplesRect` | **emptied** to `{0,0,-1,-1}` at 5009 | **nothing reads it anywhere** → dead |

**Interaction.** Active field highlight + `|`; TYPE switch is a two-state toggle (drum/melodic) with
no hover.

**Defects.** §F #12: `instrumentFieldRect[3]` never written for the source field's *index 1*? — no,
`drawField(1, …)` writes index 1 correctly (4928→4929 with `field=1`). The real defect is
`instrumentSamplesRect` being a permanently dead hit-rect, and `drawPane`'s return being ignored.

---

### 1.12 `drawApp(HWND, HDC)` — lines 5013–7302

**Purpose.** The entire application paint, except the modulation modal. Sections follow the
`// --- name ---` banners exactly.

#### 1.12.0 Prologue (5013–5026)

Zeroes the two paint products that must not survive a tab switch: `g_app.effectLanePainted = 0`
(5022) and `g_app.pianoKeyCount = 0` (5026). **This is the single most important line in the file for
port correctness**: it is the mechanism by which a tab that does not draw lanes/keys cannot answer a
lane/key click.

#### 1.12.1 `--- sidebar ---` (5028–5037)

| # | Element | Coordinates | Colour |
|---|---|---|---|
| 1 | Sidebar fill | `{0, 0, 268, height}` | `RGB(22,24,30)` (5030) |
| 2 | Body fill | `{268, 0, width, height}` | `RGB(18,20,26)` (5035) |

GDI: `CreateSolidBrush`, `FillRect`, `DeleteObject` ×2. No strings, no fonts, no rects written.

#### 1.12.2 `--- title strip ---` (5039–5071)

| # | Element | Coordinates | Colour |
|---|---|---|---|
| 1 | Header fill | `{268, 0, width, 26}` (`kHeaderHeight = 26+34 = 60`) | `RGB(28,32,42)` (5041) |
| 2 | `SetBkMode(TRANSPARENT)` | — | — |
| 3 | Document title | `{282, 3, width-12, 26}`, `DT_LEFT|DT_SINGLELINE|DT_END_ELLIPSIS` | `RGB(242,244,248)` (5046) |

Title source (5055–5060): `g_app.songTitle`, else the file name, else the literal `"Cetra"` (5060).
Font: `CreateFontW(-17, …, FW_SEMIBOLD, …, uiFace())` (5048–5050). Two fonts are created here:
`titleFont` (−17 semibold) and `smallFont` (−13 normal, 5068–5070) — **`smallFont` stays selected for
everything up to 5776**, i.e. it is the ambient font for the entire tab strip, the Song tab, the
instrument panes and the MML pane.

Strings: `"Cetra"` (literal, hardcoded — should be `app.title`; §F #4).

#### 1.12.3 `--- transport ribbon (docs/09 9.8) ---` (5073–5256)

| # | Element | Coordinates | Colour |
|---|---|---|---|
| 1 | Ribbon fill | `{268, 26, width, 60}` | `RGB(34,39,51)` (5080) |
| 2 | Button height `22`, `buttonY = 26 + (34-22)/2 = 30`, `cursorX = 280` | — | — |
| 3 | `drawTransportButton(w, enabled)` helper: `{cursorX, 30, cursorX+w, 52}`, then `cursorX += w+6` | — | enabled `RGB(58,68,90)`, disabled `RGB(40,45,56)` |
| 4 | **Play/Pause** button, `w = 34` → rect `280,30,314,52`; two bars `{cx-5,cy-6,cx-2,cy+6}` and `{cx+2,cy-6,cx+5,cy+6}` when playing, else a `Polygon` triangle `{(cx-4,cy-6),(cx-4,cy+6),(cx+6,cy)}` with `NULL_PEN` | — | playing `RGB(255,176,96)`, stopped `RGB(150,226,170)` |
| 5 | **Stop** button, `w = 30` → `320,30,350,52`; square `{cx-5,cy-5,cx+5,cy+5}` | — | `RGB(220,128,128)` |
| 6 | Position+tick readout `"{position}    {tick}"` | `{cursorX, 26, cursorX+350, 60}`; `cursorX += 354` | `RGB(226,232,242)` |
| 7 | BPM field (click target; filled only while editing) | `bpmRect = {cursorX-4, 30, cursorX+96, 56}`; text `{cursorX, 26, cursorX+96, 60}`; `cursorX += 100` | editing fill `RGB(58,68,90)`; text editing `RGB(255,226,150)` / idle `RGB(196,206,224)` |
| 8 | Meter readout | `meterRect = {cursorX, 26, cursorX+70, 60}`; `cursorX += 74` | `RGB(168,210,176)` |
| 9 | **Reverb bypass rect computed here but drawn at 7137** | `{width-110, 29, width-14, 57}` | (see 7137) |
| 10 | Loop state (`transport.loop.on/off`), only when the player has a loop | `{cursorX, 26, cursorX+110, 60}`; `cursorX += 114` | looping `RGB(226,196,140)`, not `RGB(126,134,152)` |
| 11 | Snap state (`transport.snap.off/beat/measure`) | `{cursorX, 26, cursorX+110, 60}` | off `RGB(126,134,152)`, else `RGB(180,196,226)` |
| 12 | Selected track's articulation number + name, when a track is selected | `{cursorX+114, 26, cursorX+330, 60}` | named `RGB(226,210,170)`, unnamed `RGB(126,134,152)` |

**Formatted text built here (not drawn, but this is where the strings originate).**
`"%02d:%05.2f"` elapsed (5139) and total (5141); `"%llu"` tick (5146) and last tick (5148);
`"%.2f"` bpm (5151); `"%d/%d"` meter (5196).

**GDI.** `FillRect`, `Polygon` (the only `Polygon` in the file), `SelectObject(GetStockObject(NULL_PEN))`,
`DrawTextW`, `CreateSolidBrush`, `SetTextColor`, `snprintf`, `GetClientRect`.

**Strings.** keys `"transport.position"` (5163), `"transport.tick"` (5164), `"transport.bpm"` (5177),
`"transport.meter.none"` (5192), `"transport.loop.on"`/`"transport.loop.off"` (5218),
`"transport.snap.off"`/`".beat"`/`".measure"` (5227–5229). Literal separators `"    "` (5164) and
`"__"`-style glue are layout, not text.

**Writes back.** `g_app.playRect` (5099), `g_app.stopRect` (5121), `g_app.bpmRect` (5178),
`g_app.meterRect` (5201), `g_app.reverbRect` (5213).
**R:** 8490, 8494, 8506, 8520, 8525 respectively.

**Interaction.** Play button doubles as pause with a different glyph; stop is `enabled = g_app.loaded`
and greys out when nothing is loaded; BPM field highlights and shows `tempoEntry + "_"` while typing;
reverb button has a bypassed (lit) state.

**Defect.** §F #15: the ribbon lays controls out left-to-right with fixed widths and no wrapping; the
reverb rect is computed from `width - 110` while `cursorX` advances independently, so on a narrow
window the readouts and the reverb button **overlap** with nothing to stop them.

#### 1.12.4 `--- the Song tab ---` (5265–5655), guarded by `if (g_app.sidebarTab == 0)`

Plain fields: `left = 282`, `right = sheet.right-14`, `top = 70`, `bottom = sheet.bottom-46`,
`sheetWidth = max(right-left,120)`, `pad = 12`.

| # | Element | Coordinates | Colour |
|---|---|---|---|
| 1 | Folder button (rect from `layoutSidebar`) | `12,34,162,62` | fill `RGB(44,48,62)`, text `RGB(196,206,224)` |
| 2 | New Song button (rect from `layoutSidebar`) | `168,34,256,62` | fill `RGB(44,62,84)`, text `RGB(206,224,250)` |
| 3 | Detail panel background + rim | `{282,70,right,bottom}` | fill `RGB(26,29,37)`, rim `RGB(46,54,70)` |
| 4 | `section(key)` helper: heading + 1px rule, `y += 24` | heading `{panel.left+12, y, panel.right-12, y+14}`, rule `{+12, y, -12, y+1}` | heading `RGB(122,138,170)`, rule `RGB(40,47,61)` |
| 5 | `field(store, x, w, key, value, active)` helper: label + 22px box | label `{x, y, x+w, y+14}`; box `{x, y+15, x+w, y+37}` | label `RGB(126,138,162)`; fill active `RGB(52,62,84)`/idle `RGB(20,23,30)`; rim active `RGB(255,214,120)`/idle `RGB(48,56,72)`; text active `RGB(255,226,150)`/idle `RGB(198,208,226)` |
| 6 | `readout(x, w, key, value, colour)` helper | label `{x,y,x+w,y+14}`, value `{x,y+15,x+w,y+35}` | label `RGB(126,138,162)` |
| 7 | "nothing loaded" line `"song.nothing"` | `{panel.left+12, y+6, panel.right-12, y+26}` | `RGB(120,128,145)` |
| 8 | SONG section: title field + file-name field | `w = max((sheetWidth-24-12)/2,120)`; boxes at `panel.left+12` and `+w+12` | per `field` |
| 9 | Bank/source readout `"{file}   ({bank})"` | `{panel.left+12, y, panel.left+12+sheetWidth-24, y+20}` | `RGB(150,158,176)` |
| 10 | DRIVER section: label `"driver.label"` | `{panel.left+12, y, +96, y+22}` | `RGB(126,138,162)` |
| 11 | Driver drop-down control | `driverDownRect = {valueX, y, valueX+valueW, y+22}` where `valueX = panel.left+12+104`, `valueW = min(max(sheetWidth/3,200),340)` | fill `RGB(24,32,46)`, rim `RGB(58,72,96)` |
| 12 | Driver value `"{title}   [{status}]"` | `driverDownRect` inset 6 left / 20 right | current `RGB(180,226,186)`, else `RGB(226,176,96)` |
| 13 | Chevron `"\x25BC"` (`▼`) | `{driverDownRect.right-18, top, right-2, bottom}` | `RGB(150,162,186)` |
| 14 | **Change** (placeholder) button | `driverChangeRect = {driverDownRect.right+8, y, +92, y+22}` | fill `RGB(44,48,62)`, text `RGB(196,206,224)` |
| 15 | AKAO version line | `{panel.left+12, y, +190, y+16}` | `RGB(150,162,186)` |
| 16 | Channel-allocation line | `{panel.left+12+196, y, panel.right-12, y+16}` | `RGB(196,216,240)` |
| 17 | `"driver.priority.todo"` warning, when the driver declares the effect | `{panel.left+12, y, panel.right-12, y+16}` | `RGB(255,200,120)` |
| 18 | MEMORY section: tracks / channels / ARAM readouts, `colW = max((sheetWidth-24-24)/3,110)` | 3 columns at `panel.left+12`, `+colW+12`, `+2*(colW+12)` | value colours `RGB(198,208,226)`, channels over budget `RGB(255,200,120)` / within `RGB(168,210,176)` |
| 19 | ARAM meter | `{panel.left+12, meterTop, panel.right-12, meterTop+18}` | background `RGB(16,19,25)`, fill over `RGB(198,96,72)` / under `RGB(64,138,104)`, rim `RGB(52,62,80)` |
| 20 | ARAM reading text `"{used} {n} KiB  /  {total} {n} KiB"` | meter inset 6 left | `RGB(226,232,242)` |
| 21 | ARAM breakdown `"{bank} {n} KiB    {driver} {n} KiB (est.)    {opcodes} {n} KiB"` | `{panel.left+12, y, panel.right-12, y+16}` | `RGB(140,150,170)` |
| 22 | Over/under-budget note | same band | over `RGB(255,200,120)` / fit `RGB(150,168,190)` |
| 23 | Two limit lines `driver.limit.channels`, `driver.limit.aram` | same band ×2 | `RGB(126,138,162)` |
| 24 | Derived facts: length, BPM, loop | 3 columns, same `colW` | `RGB(196,206,224)`; loop `RGB(226,196,140)` |
| 25 | Edited/clean state line | `{panel.left+12, y, panel.right-12, y+16}` | `RGB(126,134,152)` |
| 26 | **Driver drop-down menu**, drawn LAST over everything: bg + rim | `menu = {panel.left+12, driverDownRect.bottom+2, +menuW, +all.size()*22+4}`, `menuW = min(max(sheetWidth/2,260),420)`, clipped to `panel.bottom` | bg `RGB(30,34,44)`, rim `RGB(96,116,156)` |
| 27 | Menu items, `22`px each, 2px inset | `{menu.left+2, menu.top+2+i*22, menu.right-2, menu.top+2+(i+1)*22}` | selected `RGB(44,58,82)`; text current-driver `RGB(180,226,186)` else `RGB(206,214,230)` |

**Strings.** keys `"action.folder"` (5302), `"action.newSong"` (5312), `"song.nothing"` (5378),
`"song.section.identity"` (5389), `"song.title"` (5392), `"song.filename"` (5394), `"song.bank"`
(5399, 5542), `"song.section.driver"` (5404), `"driver.label"` (5409, 5544),
`"driver.change"` (5447), `"driver.version"` (5455), `"driver.priority.todo"` (5474),
`"song.section.memory"` (5482), `"driver.score.tracks"` (5486), `"driver.score.channels"` (5488),
`"song.channels.of"` (5492), `"driver.score.aram"` (5497), `"song.aram.used"` (5529),
`"song.aram.total"` (5531), `"song.opcodes"` (5546), `"song.aram.over"` (5559), `"song.aram.fit"`
(5563), `"driver.limit.channels"` (5571), `"driver.limit.aram"` (5575), `"transport.position"`
(5585), `"transport.bpm"` (5588), `"instrument.loop"` (5600), `"transport.loop.none"` (5598),
`"status.edited"`/`"status.clean"` (5607); plus dynamic driver titles/status keys
(`akseq::config::driverStatusKey`, `channelAllocationKey`).
Format literals: `"%.2f s"` (5584), `"%.2f"` (5587), `"%d..%d (%llu)"` (5593),
`"%s %llu KiB  /  %s %llu KiB"` (5528), `"%s %llu KiB    %s %llu KiB (est.)    %s %llu KiB"` (5540).
Literal `"KiB"` (5498) and `"   ("`/`")"` (5491/5494) are hardcoded English/units — §F #4.

**Writes back.** `songFieldRect[0..1]` (5392/5394 via `field`), `driverDownRect` (5413),
`driverChangeRect` (5440), `driverItemRect[i]` and `driverItemCount` (5636–5637), and — outside the
draw — `folderRect`/`newSongRect` are only *read* here.
**R:** `songFieldRect` 7867; `driverDownRect` 7847; `driverChangeRect` 7852; `driverItemRect` 7835.

#### 1.12.5 `--- instrument / sample detail ---` (5656–5738), guarded by `sidebarTab == 1 || == 4`

| # | Element | Coordinates | Colour |
|---|---|---|---|
| 1 | Panel background | `{276, 68, sheet.right-10, bottom-4}` where `bottom = max(sheet.bottom-34-8-34, 60)` | `RGB(26,29,37)` |
| 2 | ENVELOPE pane | `{panel.left, y, panel.right, y+132}` (`envelopeHeight = 132`) | via `drawPane` |
| 3 | INSTRUMENT pane (tab 1 only) | `y+190` tall (`instrumentHeight = 190`) | via `drawPane` |
| 4 | KEYBOARD pane | `y+172` tall (`keyboardHeight = 172`) | via `drawPane` |
| 5 | SAMPLE VIEW pane | `viewHeight = clamp(available-fixed, 150, max(available,150))` | via `drawPane` |

`kPaneGap = 6`; `fixed = instrumentHeight + envelopeHeight + keyboardHeight + kPaneGap*(tab==1?3:2)`.

**Writes back.** `g_app.panelSample` (5688–5691) — **R:** 4303 (keyboard emphasis), 8209, 8242,
8276, 8720 (envelope/sample field editors, waveform). This is a paint-written, input-read value, so a
port must keep the "paint resolves the model selection" ordering.

**Defect.** §F #13: if `available < fixed + 150` the four panes overflow `panel.bottom` — the clamp on
`viewHeight` has a floor of 150 and nothing shrinks the panes above it, so the SAMPLE VIEW is drawn
off the tab.

#### 1.12.6 `--- sidebar tabs ---` (5740–5770)

| # | Element | Coordinates | Colour |
|---|---|---|---|
| 1 | 5 stacked tab rows | `{6, 8+i*26, 262, 8+i*26+24}` (`kSidebarTabHeight = 26`) | active `RGB(46,56,76)`, idle `RGB(28,31,40)` |
| 2 | Active-tab leading bar | `{r.left, r.top, r.left+3, r.bottom}` | `RGB(126,186,255)` |
| 3 | Tab label | `{r.left+12, r.top, r.right-8, r.bottom}` | active `RGB(232,238,248)`, idle `RGB(132,140,158)` |

**Strings.** keys array `{"app.songs", "app.tab.instruments", "app.tab.sequencer", "app.tab.mml",
"app.tab.samples"}` (5747–5748). No literals.

**Writes back.** `g_app.tabRect[i]` (5752) — **R:** 8110.

**Fonts.** `smallFont` (−13) is still selected here; deselected and deleted at 5775–5776.

#### 1.12.7 Nothing-loaded early return (5772–5804)

| # | Element | Coordinates | Colour |
|---|---|---|---|
| 1 | Shade over the body | `{268, 60, width, height-34}` | `RGB(24,27,34)` |
| 2 | Message (`"status.load.failed"` or `"status.empty"`) in `DEFAULT_GUI_FONT` | `{292, 80, width-24, 102}`, `DT_LEFT|DT_SINGLELINE|DT_END_ELLIPSIS` | error `RGB(232,168,168)`, idle `RGB(139,147,163)` |

**Returns** — nothing below this point is drawn with no song loaded. `status.empty` takes `{count}`,
`{folder}`; `status.load.failed` takes `{detail}`.

#### 1.12.8 `--- the MML tab (docs/14) ---` (5806–6178), guarded by `sidebarTab == 3`

Geometry: `mmlBody = {292, 84, pane.right-24, pane.bottom-24}`, then `bottom -= 20` for the status
line; `kMmlStatusHeight = 20`; `kMmlButtonH = 24`, `kMmlButtonW = 78`; `kMmlGutterWidth = 23`.

| # | Element | Coordinates | Colour |
|---|---|---|---|
| 1 | Pane fill | `mmlBody` | `RGB(21,24,31)` |
| 2 | Outline (`FrameRect`) — doubled while editing | `mmlBody`, and `{+1,+1,-1,-1}` when editing | editing+invalid+not-flashing `RGB(120,30,30)`; editing+invalid+flashing and editing+valid `RGB(226,72,72)`; not editing `RGB(46,54,70)` |
| 3 | Button row: `Edit`, or `Cancel`+`Apply` | `{rightEdge-78, mmlBody.top+2, rightEdge, mmlBody.top+22}` | emphasised `RGB(58,74,104)` / normal `RGB(38,43,55)`; text emphasised `RGB(226,232,242)` / normal `RGB(176,186,204)` |
| 4 | Status-line bar | `{mmlBody.left, mmlBody.bottom, mmlBody.right, +20}` | `RGB(26,29,37)` |
| 5 | Status text: `"mml.invalid"` + core detail, or `"mml.editing"`, or `"mml.state.legend"+"      "+"mml.edit.hint"` | `{left+2, top, right-2, bottom}` | invalid `RGB(255,150,150)`, editing `RGB(255,190,150)`, idle `RGB(122,134,158)` |
| 6 | Empty-document text `"mml.nosong"` (`DT_WORDBREAK`) | `{mmlBody.left+8, mmlBody.top+30, mmlBody.right, mmlBody.bottom}` | `RGB(150,158,176)` |
| 7 | Text `ExtTextOutW` per visible row, `Consolas` −13, `FIXED_PITCH` | `mmlTextLeft = mmlBody.left+27`, `y = textTop + row*lineH`, clip `{mmlBody.left+4, y, textRight, y+lineH}`, `ETO_CLIPPED` | header rows `RGB(150,200,255)`, body `RGB(198,206,222)` |
| 8 | `#track N` header row fill | `{mmlVisibleLeft, y, textRight, y+lineH}` | `RGB(30,36,48)` |
| 9 | Playhead token highlight bars | `{mmlTextLeft + col*cellW, textTop + row*lineH, mmlTextLeft + (col+len)*cellW, textTop+(row+1)*lineH}` | `RGB(64,92,138)` |
| 10 | State gutter fill | `{mmlVisibleLeft, textTop, mmlVisibleLeft+23, textTop + visible*lineH}` clipped to `mmlBody.bottom-2` | `RGB(17,20,27)` |
| 11 | Gutter marker text `M` / `S` / `MS` / `-` | `{cell.left+3, cell.top, cell.right, cell.bottom}`, centred | both `RGB(226,140,120)`; muted `RGB(214,96,96)`; soloed `RGB(255,214,140)`; active `RGB(96,150,110)`; silenced-by-someone-else `RGB(90,98,116)` |
| 12 | Gutter leading bar, only when muted or soloed | `{cell.left, cell.top+2, cell.left+2, cell.bottom-2}` | the marker's own colour |
| 13 | Dimmed line for an inaudible track: fill + re-`ExtTextOutW` | `{mmlTextLeft, y, textRight, y+lineH}` | fill `RGB(21,24,31)`, text `RGB(104,112,130)` |
| 14 | Caret, when editing and `mmlCaret >= 0` | `{x, textTop+row*lineH, x+2, textTop+(row+1)*lineH}` | `RGB(255,226,150)` |
| 15 | Real `SCROLLBAR` child (`g_app.mmlScroll`) positioned by the paint | `SetWindowPos(mmlScroll, mmlBody.right-18, textTop, 14, mmlBody.bottom-textTop-2)` | system colours |

**Strings.** keys `"mml.edit"`, `"mml.apply"`, `"mml.cancel"`, `"mml.invalid"`, `"mml.editing"`,
`"mml.state.legend"`, `"mml.edit.hint"`, `"mml.nosong"`; gutter literals `"M"`, `"S"`, `"MS"`, `"-"`
(6117, 6120, 6123, 6126) — these are deliberately untranslated single letters but *are* user-visible.

**Fonts.** `CreateFontW(-13, …, FW_NORMAL, …, FIXED_PITCH, L"Consolas")` (5930–5932). `smallFont`
(−13 `uiFace`) is also still selected underneath, and is restored at 6174 — the MML block is the only
place a *second* font is nested inside an already-selected one.

**Writes back.**

| Field | Written | Read by |
|---|---|---|
| `g_app.mmlFlashOn` | 5839 | 5840 (same paint) |
| `g_app.mmlEditButton` | 5879/5882/5884 | 7894 |
| `g_app.mmlApplyButton` | 5878/5885 | 7898 |
| `g_app.mmlCancelButton` | 5877/5886 | 7910 |
| `g_app.mmlVisibleRows` | 5942 | 9032, 9359 |
| `g_app.mmlScrollMax` | 5943 | 5945, 9039, 9368 |
| `g_app.mmlScrollLine` | 5945/5946 (clamp) | 5997, 6029, 7966, 9041, 9066 |
| `g_app.mmlTextRect` | 5981 | 7956–7962 |
| `g_app.mmlCellWidth` | 5982 | 7958 |
| `g_app.mmlLineHeight` | 5983 | 7961 |
| `g_app.mmlHighlightRect` | 5921, 6015–6021 | 7789–7790 (timer damage) |
| `g_app.mmlTrackHeaders` | 5920 (clear), 6050–6053 | 7932, 8875 |
| `g_app.mmlCaret` | read only here (6163) | written at 7913, 7975, 9197 |

#### 1.12.9 `--- the two-pane view ---` (6180–7035), guarded by `sidebarTab == 2`

Opened `if (g_app.sidebarTab == 2) {` at 6180 and closed at 7035.

**Arrangement pane** (6185–6556): `arrBrush RGB(21,24,31)`; ruler `{arr.left, arr.top, arr.right,
arr.top+22}` `RGB(30,34,44)`; `arrBlockLeft = arr.left + songLayout.labelWidth + 6`;
`arrBlockAvail = max(arr.right-arrBlockLeft-10, 40)`; `blockScale = arrBlockAvail*arrangementZoom/100/blockW`;
`arrX(blockX) = arrBlockLeft + blockX*blockScale - arrangementScrollX`; **`CreateRectRgn` +
`SelectClipRgn`** to the pane (6210–6211, released at 6523).

| # | Element | Coordinates | Colour |
|---|---|---|---|
| 1 | `MEASURES` header label | `{arr.left+6, arr.top, arrBlockLeft-6, rulerBottom}` | `RGB(120,128,145)` |
| 2 | Measure tick | `{x, rulerBottom-7, x+1, rulerBottom}` | `RGB(74,84,104)` |
| 3 | Measure number, `"%s%d"` with a `~` prefix when unlabelled | `{x+3, arr.top, x+60, rulerBottom-8}`, min 30px apart | `RGB(150,158,176)` |
| 4 | Per-track label cell | `{arr.left, y, arrBlockLeft-6, y+row.height}` | selected `RGB(44,54,74)` / idle `RGB(25,28,36)` |
| 5 | Region block | `{arrBlockLeft, y+2, arrBlockLeft + max(blockW*blockScale,8), y+row.height-3}` clipped to `arr.right` | selected `RGB(30,36,48)` / idle `RGB(25,28,36)` |
| 6 | Note blips | `{max(x0,blockRect.left), y+2+blip.top, min(x1,blockRect.right), y+3+blip.bottom}` | selected `RGB(126,186,255)` / idle `RGB(92,106,130)` |
| 7 | Slur arcs, one 1×1 column per x | `{x, midY+arcHeight-lift, x+1, +1}` | `RGB(236,196,120)` |
| 8 | Loop-region frame (`FrameRect`, not filled) | `{startX, y+inset, max(endX,startX+3), y+row.height-inset}`, `inset = 2 + depth*3` | `RGB(96,126,174)` |
| 9 | Loop-region leading edge | `{box.left, box.top, min(box.left+2,box.right), box.bottom}` | `RGB(126,162,222)` |
| 10 | Repeat badge, `"x%d"`, width `8 + strlen*7` | `{box.left+2, box.top+2, min(box.left+2+badgeW, box.right), box.top+16}` | fill `RGB(58,78,110)`, text `RGB(214,228,250)` |
| 11 | Modulation ON badge | `{onX-2, top, onX+3, bottom}` | `effectColour(kind)`: vibrato `RGB(150,226,170)`, tremolo `RGB(226,176,96)` |
| 12 | Modulation OFF notches | `{offX-2, top, offX+3, top+3}` and `{offX-2, bottom-3, offX+3, bottom}` | `RGB(120,128,140)` |
| 13 | Mixer gain track | `{arr.left+168, midY-7, mixRight-14, midY-1}` | `RGB(30,34,44)` |
| 14 | Mixer gain fill | same, `right = left + width*shown/127` | user-set `RGB(126,186,255)` / song-decides `RGB(72,82,100)` |
| 15 | Mixer pan track | `{mixRight-12, midY-7, mixRight, midY-1}` | `RGB(30,34,44)` |
| 16 | Pan centre line | `{centreX, top, centreX+1, bottom}` | `RGB(96,106,128)` |
| 17 | Pan dot | `{dotX-1, top, dotX+2, bottom}` | user-set `RGB(255,214,140)` / song-decides `RGB(120,132,156)` |
| 18 | Mute button (`"M"`) | `{arr.left+6, boxTop, arr.left+21, boxTop+15}` | muted `RGB(214,96,96)` / idle `RGB(38,42,54)`; text muted `RGB(255,236,236)` / idle `RGB(150,158,176)` |
| 19 | Solo button (`"S"`) | `{arr.left+24, boxTop, arr.left+39, boxTop+15}` | soloed `RGB(226,176,96)` / idle `RGB(38,42,54)`; text soloed `RGB(48,36,16)` / idle `RGB(150,158,176)` |
| 20 | Row label `"{n}  {instrument}"` | `{arr.left+46, y, arr.left+162, y+row.height}` | muted `RGB(104,110,126)` / soloed `RGB(255,214,140)` / selected `RGB(240,244,250)` / idle `RGB(150,158,176)` |
| 21 | Arrangement playhead | `{x, rulerBottom, x+2, arr.bottom}` | `RGB(255,96,96)` |
| 22 | Arrangement zoom `−` / `+` (`L"\x2212"`, `L"+"`), `20×(22-4)` | `arrZoomIn = {right-20, arr.top+2, right, +18}`, `arrZoomOut = {in.left-22, …, in.left-2, …}` where `right = arr.right-11-6` | bg `RGB(40,46,60)`, text `RGB(200,212,234)` |
| 23 | Arrangement vertical scrollbar | `{arr.right-11, rulerBottom, arr.right, arr.bottom}` | via `drawScrollBar` |

`mixLeft = arr.left + 6 + 162 = arr.left + 168`; `mixRight = min(arr.right-8, arr.left+6+labelWidth)`.

**Divider** (6558–6569): fill `panes.divider` `RGB(52,60,76)`; grip `{midX-26, divider.top+2,
midX+26, divider.bottom-2}` `RGB(92,104,128)`.

**Notation pane** (6571–7033): `rollTop = nota.top+16`, `originX = nota.left+12`,
`axisW = 48`, `rollViewW = max(nota.right - (originX+48), 1)`. "Fit" resolved at 6579–6582
(`notationZoom = clamp(available*100/rollWidth, 5, 400)`).

| # | Element | Coordinates | Colour |
|---|---|---|---|
| 1 | Seek ruler fill | `{nota.left, nota.top, nota.right, rollTop}` | `RGB(30,34,44)` |
| 2 | Notation measure tick | `{x, rollTop-5, x+1, rollTop}` | `RGB(70,80,100)` |
| 3 | Notation measure number, `"%d"`, min 34px apart | `{x+3, nota.top, x+50, rollTop-4}` | `RGB(140,148,166)` |
| 4 | Pitch axis background | `{originX, rollTop, originX+48, rollTop+rollViewH}` | `RGB(24,27,34)` |
| 5 | Octave row line | `{originX+48, y, originX+48+rollViewW, y+1}` | `RGB(42,48,64)` |
| 6 | Octave label `"C%d"` | `{originX, y-8, originX+40, y+8}`, `DT_RIGHT` | `RGB(111,119,136)` |
| 7 | Bar grid line | `{x, rollTop, x+1, rollTop+rollViewH}` | `RGB(30,36,49)` |
| 8 | Note rectangle | `{x, y, x+w, y+h}` | `parseColour(akseq::view::trackColour(note.track))` — per-track, from the core |
| 9 | Velocity cap (below default only) | `{x, y, x+capW, y+min(h,2)}`, `capW = max(1, w*(127-v)/127)` | `RGB(12,14,18)` |
| 10 | Resize preview outline | `{x, y, x+previewW, y+h}` | `RGB(255,226,150)` (`FrameRect`) |
| 11 | Pitch-drag ghost outline | `Rectangle(x, ghostY, x+w, ghostY+h)` with `NULL_PEN` | `parseColour(trackColour(track))` |
| 12 | Selection outline, 4 `FillRect` strips | top `{x,y,x+max(w,3),y+1}`, bottom `{x,y+h-1,…,y+h}`, left `{x,y,x+1,y+h}`, right `{x+max(w,3)-1, y, x+max(w,3), y+h}` | `RGB(255,255,255)` |
| 13 | Notation playhead | `{playX, rollTop, playX+2, rollTop+rollViewH}` | `RGB(255,96,96)` |
| 14 | Notation zoom `−`/`+`, `18×14` | `notaZoomIn = {right-18, nota.top+1, right, +15}`, `notaZoomOut = {in.left-20, …}` where `right = nota.right-11-6` | bg `RGB(40,46,60)`, text `RGB(200,212,234)` |
| 15 | **Effect lane band**, stacked upward from `laneBottomLimit = nota.bottom - 11 - 4 - (17+3)`, height 96 expanded / 34 collapsed, 2px gap, at most 8 | `{originX+48, top, nota.right-11, bottom}` | band `RGB(16,19,25)`, top edge `RGB(46,54,70)` |
| 16 | Lane label (effect name, from `effectKindName`) | `{left+6, top+2, left+130, top+16}` | `effectColour(lane.kind)` |
| 17 | Lane centre line, one 1×2 column per x | `{cx, cy, cx+1, cy+2}` | `effectColour(lane.kind)` |
| 18 | Panbrello/LFO band, one column per x | `{cx, min(yLow,yHigh), cx+1, max(yLow,yHigh)+1}` | `effectColour/3 + (8,8,12)` (computed, line 6908) |
| 19 | Expanded-lane guide per breakpoint | `{x, top+16, x+1, bottom}` | `RGB(40,48,62)` |
| 20 | Expanded-lane handle, 7×7 | `{x-3, y-3, x+4, y+4}` | `effectColour(lane.kind)` |
| 21 | Breakpoint value, `"%d"` | `{x+7, y-8, x+62, y+8}` | `effectColour(lane.kind)` |
| 22 | Breakpoint tick, `"t%d"` | `{x-20, bottom-13, x+26, bottom-1}` | `RGB(110,120,140)` |
| 23 | Notation vertical scrollbar | `{nota.right-11, rollTop, nota.right, nota.bottom-11}` | via `drawScrollBar` |
| 24 | Notation horizontal scrollbar | `{originX+48, nota.bottom-11, nota.right-11, nota.bottom}` | via `drawScrollBar` |

Track colours come from `akseq::view::trackColour()` → `parseColour()` (879–890); the notation note
colour is therefore **not** a literal in this file. **UNSURE** how many distinct colours that set
contains — it is defined in `core`/`akseq/view/piano_roll.*`, which was **not** in scope for this
inventory and is a gap for §B.

**Strings.** `"pane.measures"` (6220); literals `"%s%d"` with `"~"` (6235), `"%d"` (6614),
`"C%d"` (6650), `"x%d"` (6354), `"%d"` lane value (7009), `"t%d"` (7016), `"M"` (6490), `"S"` (6494),
`L"\x2212"` (6543, 6790), `L"+"` (6544, 6791).

**Writes back.**

| Field | Written | Read by |
|---|---|---|
| `g_app.modulationBadges` | cleared 6246, pushed 6402/6413 | 8589 (`WM_LBUTTONDOWN` badge → open modal) |
| `g_app.loopRegionHits` | cleared 6247, pushed 6367 | 8615 (badge → cycle repeat count) |
| `g_app.trackGainRect[t]` | 6426 | 8558 |
| `g_app.trackPanRect[t]` | 6427 | 8559 |
| `g_app.trackMuteRect[t]` | 6479 | 8654 |
| `g_app.trackSoloRect[t]` | 6480 | 8663 |
| `g_app.arrangementScrollBar` | 6553 | 8449, 8452–8454, 8821–8822 |
| `g_app.arrZoomIn` / `arrZoomOut` | 6533/6534 | 8409–8412 |
| `g_app.notaZoomIn` / `notaZoomOut` | 6780/6781 | 8409–8412 |
| `g_app.effectLanePainted` | 6832 | 8038–8039 |
| `g_app.effectLaneRect[i]` | 6852 | 8041 |
| `g_app.laneHandleRect[i][n]`, `laneHandleCount[i]` | 7004/7005 (expanded lanes only) | 8071–8081 |
| `g_app.laneValuePeak[i]`, `lanePlotTop[i]`, `lanePlotBottom[i]` | 6982–6984 | 8741–8743 (drag) |
| `g_app.notationScrollBar` | 7025 | 8464–8468, 8830–8831 |
| `g_app.notationHScrollBar` | 7031 | 8477–8481, 8839–8840 |

#### 1.12.10 `--- transport ---` (7038–7130)

| # | Element | Coordinates | Colour |
|---|---|---|---|
| 1 | Transport strip fill | `{268, height-34, width, height}` | `RGB(28,32,42)` |
| 2 | History text, `"history %zu back / %zu fwd"`, **drawn with `DrawTextA`** | `{undoRect.left-190, buttonTop, undoRect.left-10, buttonTop+buttonH}` | `RGB(150,158,175)` |
| 3 | Status line (composed from many catalog entries) | `{282, height-26, width-12, height}`, `DT_END_ELLIPSIS` | playing `RGB(140,240,170)` / paused `RGB(154,163,178)` |
| 4 | 6 buttons via `drawButton(right, w, label, enabled, bgOn, fgOn)`, `buttonH = 24`, `buttonTop = height-29`, `buttonGap = 6`, laid out right to left from `width-14` | Export `92`, Export WAV `92`, Export MID+SF2 `116`, Import MID `92`, Redo `62`, Undo `62` | Export enabled `RGB(46,96,64)`/`RGB(220,255,230)`, disabled `RGB(34,37,46)`/`RGB(92,98,112)`; the other five enabled `RGB(44,62,84)`/`RGB(206,224,250)` or `RGB(44,48,62)`/`RGB(205,214,232)`, disabled `RGB(34,37,46)`/`RGB(92,98,112)` |

**Strings.** keys `"action.export"` (7095), `"action.exportWav"` (7100), `"action.exportMidSf2"`
(7103), `"action.importMid"` (7106), `"action.redo"` (7109), `"action.undo"` (7112);
status composition keys `"status.bank"`, `"status.audio"`, `"status.playing"`, `"status.paused"`,
`"status.edited"`, `"status.tickof"`, `"status.hints"` (7068–7074); **hardcoded literal
`"history %zu back / %zu fwd"`** (7121) — untranslated, and the only `DrawTextA` in the file.
Formats: `"%llu"` (7056, 7058), `"%02d:%05.2f"` (7061).

**Writes back.** `exportRect` (7095), `wavRect` (7100), `exportMidSf2Rect` (7103), `importMidRect`
(7106), `redoRect` (7109), `undoRect` (7112). **R:** 8387, 8372, 8377, 8382, 8401, 8396.
`buttonRight` chains from `exportRect.left`, so the six rectangles are laid out **right to left** —
the first drawn is the rightmost.

**Fonts.** `GetStockObject(DEFAULT_GUI_FONT)` is selected for the status line (7127) and restored at
7130; the buttons draw in the ambient `smallFont`? — no: `drawButton` runs *before* 7127, so the
buttons draw in `smallFont` (−13 `uiFace`), still selected from 5071. **This is a real asymmetry**: the
buttons and the status line use different fonts in the same strip.

#### 1.12.11 `--- help overlay (F1) ---` banner at 7132; reverb bypass (7133–7144); effect rack (7146–7243); help overlay body (7245–7300)

The banner at 7132 is misplaced: the code directly under it is the **reverb bypass** (the actual help
overlay is at 7245). Recorded here rather than silently reordered.

| # | Element | Coordinates | Colour |
|---|---|---|---|
| 1 | Reverb bypass button (rect computed at 5213) | `{width-110, 29, width-14, 57}` | bypassed `RGB(150,86,56)`/text `RGB(255,224,198)`, normal `RGB(36,40,52)`/text `RGB(150,158,176)` |
| 2 | Rack heading `L"EFFECTS"` | `{x, stripTop, x+58, stripBottom}`, `x` starts at `268+8 = 276` | `RGB(120,130,150)` |
| 3 | One rack row per effect, `kRowHeight = 17` (`kRackStripHeight`), gap 3, width `34 + len(name)*7 + 18` | `{x, stripTop, x+w, stripBottom}`, `stripBottom = height-34-11-2`, `stripTop = stripBottom-17` | not in use `RGB(30,34,44)`; view-off `RGB(46,42,38)`; on `RGB(44,70,58)`; off-but-present `RGB(58,50,40)` |
| 4 | Rack row label `"{action} {effect}"` where action ∈ `+`, `show`, `stop`, `hide`, `add` | `button` inset 6 left / 4 right | not in use `RGB(126,134,152)`; view-off `RGB(176,150,120)`; on `RGB(196,240,210)`; off `RGB(240,214,168)` |
| 5 | Reverb badge `"REVERB %s  depth 0x%04X  preset %u  wet %d%%%s"`, width `20 + len*7`, right-aligned to `limit = width-14` | `{left, stripTop, limit, stripBottom}` where `left = max(x+10, limit-w)`; emptied to `RECT{}` when it does not fit | on & not bypassed `RGB(38,56,62)`/text `RGB(186,226,240)`; else `RGB(40,34,34)`/text `RGB(196,156,156)` |
| 6 | Help panel | `{308, 90, min(width-40, 1168), 90 + 46 + lines*20}` where `lines = 6+7+4 = 17` → bottom `= 476` | fill `RGB(20,23,30)`; border strips (4 × `FillRect`) `RGB(92,104,132)` |
| 7 | Help title `"help.title"` | `{panel.left+18, panel.top+12, panel.right-18, panel.top+34}` | `RGB(232,238,250)` |
| 8 | Help subtitle `"help.close"` | `{+18, top+32, -18, top+52}` | `RGB(126,136,158)` |
| 9 | Group headings `"help.mouse"`, `"help.keys"` | `{+18, y, -18, y+20}` | `RGB(150,200,250)` |
| 10 | Group lines `help.mouse.1..4`, `help.keys.1..5`, 20px rows, 16px indent | `{+34, y, -18, y+20}` | `RGB(206,212,226)` |

**Strings.** keys `"action.reverb"` (7142), `"help.title"`, `"help.close"`, `"help.mouse"`,
`"help.keys"`, `"help.mouse.1..4"`, `"help.keys.1..5"`; literals `L"EFFECTS"` (7173 — **hardcoded,
untranslated**), `"+"`, `"show"`, `"stop"`, `"hide"`, `"add"` (7183–7186 — **hardcoded, and these are
the rack's action verbs**), `"REVERB %s  depth 0x%04X  preset %u  wet %d%%%s"` plus `"on"`, `"off"`,
`"  BYPASSED"` (7222–7225), `"BYPASSED by the header button"` / `"not bypassed"` (8023, in the click
handler's status).

**Fonts.** `GetStockObject(DEFAULT_GUI_FONT)` for the rack (7166) and for the help panel (7272).

**Writes back.** `rackRowRect[0..7]` + `rackRowKind[0..7]` + `rackRowCount` (7206–7208) — **R.**
8009–8011 (`rackActivateRow`); `reverbBadgeRect` (7229; emptied at 7239) — **R.** 8015.

**Defect.** §F #14: the reverb badge is drawn in the *same strip* as the rack rows, right-aligned,
after the rows have claimed their space. `left = max(x+10, limit-w)` and the guard `left > x+4` means
it **is** suppressed when it would collide — so the collision is handled, but by silently dropping the
badge, which a port must reproduce rather than "fix" by shrinking it.

#### 1.12.12 Close of `drawApp` (7302)

---

### 1.13 `drawModulationModal(HDC)` — lines 7314–7448

**Purpose.** The vibrato/tremolo editor overlay: a heading, the driver's own one-cycle waveform, four
settings with −/+ buttons, a hint and a Close button.

**Geometry (literal).** `w = 440`, `h = 300`, centred on the client: `left = (client.right-440)/2`,
`top = (client.bottom-300)/2`. `m.panel = {left, top, left+440, top+300}`.

| # | Element | Coordinates | Colour |
|---|---|---|---|
| 1 | Panel fill | `m.panel` | `RGB(24,27,34)` |
| 2 | Border, 4 one-pixel `FillRect` strips | top/bottom/left/right of `m.panel` | `RGB(120,150,200)` |
| 3 | Heading `L"%s  -  track %u  -  tick %d"` with `L"Tremolo"`/`L"Vibrato"` | `{left+14, top+10, left+426, top+32}` | `RGB(226,232,242)` |
| 4 | Waveform area | `m.shapeArea = {left+14, top+40, left+w-14, top+150}` | fill `RGB(14,16,22)` |
| 5 | Centre axis (`MoveToEx`/`LineTo`, `PS_SOLID` 1) | `(shapeArea.left, midY)` → `(shapeArea.right, midY)` | `RGB(60,68,84)` |
| 6 | Curve: `MoveToEx`/`LineTo` through one cycle of `LfoForm`, `samples = count-3-loopStart`, `half = (bottom-top)/2 - 4` | `x = left + i/(samples-1)*width`, `y = midY - v/32768*half` | `modulationColour(isTremolo)` — vibrato `RGB(150,226,170)`, tremolo `RGB(226,176,96)` |
| 7 | Fallback `L"shape not carried by this build"` when the form is missing or `count <= 3` | `{left+20, midY-10, left+w-20, midY+10}` | `RGB(200,160,140)` |
| 8 | 4 settings rows, `rowTop = shapeArea.bottom+12 = top+162`, `rowHeight = 26`: label `delay`/`rate`/`shape`/`depth` | `{left+20, y, left+110, y+26}` | `RGB(170,180,196)` |
| 9 | Setting value, `L"%d"` | `{left+112, y, left+190, y+26}`, `DT_RIGHT` | `RGB(226,232,242)` |
| 10 | `−` button | `m.minus[i] = {left+202, y+3, left+228, y+23}` | fill `RGB(44,50,64)`, text `RGB(210,218,232)` |
| 11 | `+` button | `m.plus[i] = {left+234, y+3, left+260, y+23}` | fill `RGB(44,50,64)`, text `RGB(210,218,232)` |
| 12 | Close button | `m.close = {left+w-84, top+h-34, left+w-14, top+h-12}` = `{left+356, top+266, left+426, top+288}` | fill `RGB(52,58,74)`, text `RGB(226,232,242)` |
| 13 | Hint | `{left+16, top+h-34, left+w-96, top+h-12}` | `RGB(140,150,168)` |

**GDI primitives.** `FillRect`, `CreateSolidBrush`, `CreatePen`, `MoveToEx`, `LineTo`, `SelectObject`,
`DrawTextW`, `SetTextColor`, `SetBkMode(TRANSPARENT)`, `swprintf`, `DeleteObject`.

**Strings — ALL HARDCODED, none localized.**

| Line | Literal (exact) |
|---|---|
| 7353–7354 | `L"%s  -  track %u  -  tick %d"`, `L"Tremolo"`, `L"Vibrato"` |
| 7398 | `L"shape not carried by this build"` |
| 7402 | `L"delay"`, `L"rate"`, `L"shape"`, `L"depth"` |
| 7409 | `L"%s"` (label) |
| 7414 | `L"%d"` (value) |
| 7427, 7429 | `L"-"`, `L"+"` |
| 7439 | `L"Close"` |
| 7443 | `L"Escape closes.  Changes apply immediately."` |

**Fonts.** `CreateFontW(-14, 0, 0, 0, FW_NORMAL, …, uiFace())` (7346–7348).

**Writes back.** `m.panel` (7329), `m.shapeArea` (7361), `m.minus[0..3]` (7419), `m.plus[0..3]`
(7420), `m.close` (7433) — all fields of `g_app.modModal`. **R:** 8319 (`inside(m.close) ||
!inside(m.panel)`), 8332 (`inside(m.plus[i])`, `inside(m.minus[i])`).

**Interaction.** Modal: any click outside the panel, or on Close, closes it (8319–8320). No hover or
pressed state on any of the ten buttons. A shape with no waveform shows the fallback text instead.

---

### 1.14 `paintWindow(HWND)` — lines 7450–7473

**Purpose.** Double-buffered paint driver. **Draws no UI of its own.**

1. `BeginPaint` (7452).
2. `GetClientRect` (7455).
3. `CreateCompatibleDC` (7458), `CreateCompatibleBitmap(dc, rc.right, rc.bottom)` (7459),
   `SelectObject` (7460).
4. `drawApp(hwnd, mem)` (7462).
5. `drawModulationModal(mem)` (7465) — **the modal is drawn last, over everything the app drew**.
6. `BitBlt(dc, 0, 0, rc.right, rc.bottom, mem, 0, 0, SRCCOPY)` (7467).
7. Cleanup and `EndPaint`.

**Defect.** The whole client is repainted every time regardless of the update region (`ps.rcPaint`
is ignored) — the comment at 7784–7788 records that this was the cause of a reported freeze and that
the fix was to *invalidate less*, not to paint less. A Qt port gets this for free but must keep
`drawApp` cheap. Also: `WM_ERASEBKGND` returns 1 (9694–9695), so flicker never showed. **§F #16.**

---

### 1.15 `windowProc` — lines 7627–9734 (the owner of every hit-test)

This function draws nothing. It is inventoried because **every recorded rectangle lives or dies
here**, and because item 6 of the brief requires naming the reader of each one. Messages handled:

| Message | Lines | Rects read |
|---|---|---|
| `WM_CREATE` | 7629–7688 | creates the LISTBOX (7635) and the MML SCROLLBAR (7661); sets `trackGain/trackPan` to −1 |
| `WM_SIZE` | 7690–7694 | — (`layoutSidebar`, `clampScroll`) |
| `WM_COMMAND` | 7696–7705 | — (listbox `LBN_SELCHANGE` → `loadSong`) |
| `WM_TIMER` | 7707–7798 | `mmlHighlightRect` (7789); audition + ring-out timers |
| `WM_LBUTTONDOWN` | 7800–8702 | **every click rect**, in this order: driver items 7835, driverDown 7847, driverChange 7852, songField 7867, mmlEdit 7894, mmlApply 7898, mmlCancel 7910, mmlTrackHeaders 7932, mmlTextRect 7956, rackRowRect 8010, reverbBadgeRect 8015, effectLaneRect 8041, laneHandleRect 8076, tabRect 8110, instrumentFieldRect 8135, instrumentKindRect 8150, waveFitRect 8179, waveZoomIn/Out 8186, adsrFieldRect 8200, originRect 8224, sampleFieldRect 8241, sampleListRect 8267, pianoKeyRect 8295, modModal 8319/8332, wavRect 8372, exportMidSf2Rect 8377, importMidRect 8382, exportRect 8387, undoRect 8396, redoRect 8401, arrZoom/notaZoom 8409, arrangement ruler 8437, arrangementScrollBar 8449, notationScrollBar 8464, notationHScrollBar 8477, playRect 8490, stopRect 8494, folderRect 8498, newSongRect 8502, bpmRect 8506, meterRect 8520, reverbRect 8525, notation seek ruler 8538, divider 8546, trackGainRect/trackPanRect 8558, modulationBadges 8589, loopRegionHits 8615, trackMuteRect 8654, trackSoloRect 8663 |
| `WM_MOUSEMOVE` | 8704–8859 | drag state only (`lanePlotTop/Bottom/ValuePeak`, `scrollDragTarget`) |
| `WM_MBUTTONDOWN` / `WM_RBUTTONDOWN` | 8867–8899 | `mmlTrackHeaders` 8875 |
| `WM_LBUTTONUP` | 8901–9017 | drag commits |
| `WM_VSCROLL` | 9022–9047 | MML scrollbar child |
| `WM_MOUSEWHEEL` | 9049–9141 | `adsrWaveRect` (Ctrl+wheel zoom), pane rects |
| `WM_CHAR` | 9143–9324 | — (field editing) |
| `WM_KEYDOWN` | 9326–9692 | `showHelp`, keyboard shortcuts |
| `WM_ERASEBKGND` | 9694–9695 | returns 1 |
| `WM_GETMINMAXINFO` | 9705–9713 | min size `{0,0,668,354}` |
| `WM_PAINT` | 9715–9717 | → `paintWindow` |
| `WM_DESTROY` | 9719–9728 | saves settings |

**Ordering rule a port must preserve.** Controls painted over other content are tested **before** the
content underneath, in the same order they are painted last-to-first: Song-tab controls → MML buttons
→ MML headers → MML text grid → rack → reverb badge → effect lanes → tabs → instrument fields → TYPE
→ waveform zoom → ADSR knobs → origin → sample fields → sample list → keyboard → modal → transport
buttons → zoom → rulers → scrollbars → ribbon → mixer → badges → regions → mute/solo → rows → notes.

---

### 1.16 `NewSongDlgProc` — lines 3277–3395 (with `onNewSong` 3502–3550)

**Purpose.** A real Win32 modal dialog made of child controls, **not GDI**. This is the single
largest structural port decision in the file: nothing here can be ported as a paint routine.

**Dialog window.** Created in `onNewSong` at 3528: class `L"AkaoNewSongDlg"`, title
`L"New Song - Music System Driver"`, style `WS_EX_DLGMODALFRAME | WS_POPUP | WS_CAPTION | WS_SYSMENU`,
size `440 × 220`, centred on the owner (3520–3525), background `COLOR_BTNFACE+1` (3512).

**Child controls, with exact pixel geometry.**

| # | Control | Class / text | Rect `x,y,w,h` | id |
|---|---|---|---|---|
| 1 | Label | `STATIC`, `L"Output music system driver:"` | `20,14,360,20` | — |
| 2 | Driver list | `COMBOBOX`, `CBS_DROPDOWNLIST \| WS_VSCROLL \| WS_TABSTOP` | `20,36,380,220` | 101 |
| 3 | Count label | `STATIC`, `L"Track count:"` | `20,74,120,20` | — |
| 4 | Track count | `EDIT`, `WS_EX_CLIENTEDGE`, `ES_NUMBER`, initial `L"16"` | `142,72,70,24` | 102 |
| 5 | Spinner | `UPDOWN_CLASSW`, `UDS_ALIGNRIGHT \| UDS_ARROWKEYS \| UDS_SETBUDDYINT \| UDS_NOTHOUSANDS`, range 1..64, pos 16 | `0,0,0,0` (aligned by the style) | 103 |
| 6 | Note | `STATIC`, `L"Tracks are the song's own parts. The driver's voice count is a hardware limit and is shown on the Song tab."` | `20,100,380,34` | — |
| 7 | OK | `BUTTON`, `BS_DEFPUSHBUTTON`, `L"OK"` | `215,140,85,26` | `IDOK` |
| 8 | Cancel | `BUTTON`, `BS_PUSHBUTTON`, `L"Cancel"` | `315,140,85,26` | `IDCANCEL` |

**Fonts.** `GetStockObject(DEFAULT_GUI_FONT)` for all seven (3286), applied with `WM_SETFONT`.

**Strings — all hardcoded English, none localized.** `L"Output music system driver:"` (3288),
`L"Track count:"` (3312), `L"16"` (3317), `L"Tracks are the song's own parts. The driver's voice count
is a hardware limit and is shown on the Song tab."` (3339–3340), `L"OK"` (3345), `L"Cancel"` (3350),
`L"Music System Driver"` (3371, message-box caption), `L"New Song - Music System Driver"` (3528,
window caption). The driver combo's items come from the registry via `loc::tr(all[i].title)` and
`loc::tr(driverStatusKey(...))` (3304–3306), separated by three spaces — those **are** localized.
The refusal message at 3365–3370 is built by string concatenation in C++ (title + `" is "` + status +
`".\nOnly "` + default title + `" is currently available."`), which docs/07 §7.3 explicitly forbids.

**Writes back.** No rectangles. State lives in `NewSongDialogState` (3269–3275): `combo`, `tracks`,
`spin`, `selectedTracks` (default 16), `selected`. Read by `createNewSong(state.selectedTracks)`
(3548).

**Interaction.** `BS_DEFPUSHBUTTON` gives Enter → OK; `IsDialogMessageW` (3538) gives Tab and the
spinner's arrow keys; the owner window is disabled while the dialog is up (3533) — a real modal loop
(3536–3541), which is the second structural port decision.

---

## A. Top-level UI regions and the function(s) that draw them

| Region | Drawn by | Lines |
|---|---|---|
| Sidebar column (background) | `drawApp` §sidebar | 5028–5037 |
| Sidebar tab strip (5 vertical tabs) | `drawApp` §sidebar tabs | 5740–5770 |
| Sidebar folder / New Song buttons | `drawApp` §the Song tab (rects from `layoutSidebar`) | 5292–5314 (rects 2058–2059) |
| Sidebar list (songs / channels) | **the `LISTBOX` child**, placed by `layoutSidebar` | 2062, 2082 |
| Title strip | `drawApp` §title strip | 5039–5071 |
| Transport ribbon (play/stop/readouts/BPM/meter/loop/snap) | `drawApp` §transport ribbon | 5073–5256 |
| Reverb bypass button | `drawApp` (rect from the ribbon) | 7137–7144 |
| Song tab (identity / driver / memory / derived) | `drawApp` §the Song tab | 5265–5655 |
| Driver drop-down menu | `drawApp` §the Song tab, drawn last | 5611–5654 |
| Instrument detail panel (tab 1 only) | `drawInstrumentPane` | 4890–5011 |
| Sample view panel (tab 1 and 4) | `drawSampleViewPane` | 4460–4763 |
| Envelope panel (both) | `drawEnvelopePane` → `drawKnob`, `drawEnvelopeGraph` | 4779–4859 |
| Keyboard panel (both) | `drawKeyboardPane` | 4210–4355 |
| Pane bodies/headings for all of the above | `drawPane` (helper of `drawApp`) | 3820–3842 |
| Arrangement / track list pane | `drawApp` §UPPER PANE | 6185–6556 |
| Arrangement ruler (measures) | same | 6213–6241 |
| Arrangement per-track rows, blocks, blips, slurs, loop regions, modulation badges, mixer, mute/solo | same | 6243–6508 |
| Arrangement playhead | same | 6510–6521 |
| Arrangement zoom pair + vertical scrollbar | same | 6526–6555 |
| Pane divider + grip | `drawApp` §THE DIVIDER | 6558–6569 |
| Notation / piano-roll seek ruler | `drawApp` §LOWER PANE (seek ruler) | 6591–6622 |
| Notation pitch axis, octave rows, bar grid, notes, previews, selection | same | 6624–6753 |
| Notation playhead | same | 6758–6768 |
| Notation zoom pair | same | 6773–6793 |
| Effect lanes (stacked band) | same | 6799–7021 |
| Notation vertical + horizontal scrollbars | same (`drawScrollBar`) | 7023–7032 |
| MML pane (outline, buttons, text grid, gutter, highlight, caret, status line) | `drawApp` §the MML tab | 5806–6178 |
| MML scrollbar | **the `SCROLLBAR` child**, positioned by the paint | 5951–5966 |
| Status bar / hint line | `drawApp` §transport | 7070–7130 |
| HUD bar (history counter + button row) | same | 7115–7124 |
| Effect rack strip + REVERB badge | `drawApp` §THE EFFECT RACK | 7146–7243 |
| Help overlay (F1) | `drawApp` §help overlay | 7245–7300 |
| Modulation modal | `drawModulationModal` | 7314–7448 |
| New-song dialog | `NewSongDlgProc` (child controls) | 3277–3395 |
| Nothing-loaded message | `drawApp` | 5786–5804 |
| Double-buffer copy of everything | `paintWindow` | 7450–7473 |

---

## B. Colour tokens

**190 distinct `RGB(r,g,b)` literals across 324 call sites** (verified by extraction; the brief's
"roughly 190 / ~324" matches exactly). Two colour sources are **not** literals in this file and are
therefore not counted:

* `akseq::view::trackColour(track)` → `parseColour()` (879–890) — the piano-roll note colours. **UNSURE**
  of the distinct count: defined in `akseq/view/piano_roll.*`, outside this file's scope.
* `effectColour(kind)` (903–921) — its six values **are** counted below because they are `RGB()`
  literals here.

### B.1 Role groups

| Role | Members (RGB) |
|---|---|
| **Chrome / background (dark)** | `18,20,26` body · `22,24,30` sidebar · `26,29,37` ribbon/panel/scroll track · `28,32,42` header+transport strip · `30,34,44` ruler, mixer track, rack idle · `21,24,31` MML pane/arrangement bg · `24,27,34` pane body, notch, axis · `20,23,30` idle field, help panel · `17,20,26` sample list · `17,20,27` MML gutter · `16,19,25` ARAM meter, lane band · `14,16,21` waveform bg · `14,16,22` modal wave bg · `12,14,18` velocity cap · `10,12,16` black-key edge · `34,39,51` transport ribbon · `33,38,50` pane heading strip · `21,24,31` dimmed MML line |
| **Panel / strip / border** | `46,54,70` (6×) universal 1px rim · `40,47,61` rule + assignment strip · `48,56,72` idle field rim · `52,62,80` ARAM rim · `58,72,96` driver rim · `52,60,76` divider · `92,104,128` divider grip · `60,68,84` modal axis · `92,104,132` help border · `96,116,156` driver menu rim · `120,150,200` modal border · `74,84,104` arrangement ruler tick · `70,80,100` notation ruler tick · `42,48,64` octave line · `30,36,49` bar grid |
| **Text (primary / secondary / dim)** | `242,244,248` title · `232,238,248` active tab · `226,232,242` (6×) readouts/status/help · `206,224,250` new-song/import-export · `205,214,232` undo/redo · `198,208,226` (6×) field values · `196,206,224` folder, button · `190,200,218` list rows · `198,206,222` MML body · `214,228,250` loop badge · `206,212,226` help body · `176,186,204` MML idle button · `150,158,176` (9×) secondary · `150,162,186` heading · `140,150,170` ARAM breakdown · `132,140,158` idle tab · `126,138,162` (6×) labels · `122,134,158` (6×) sub-headings · `120,132,156` · `120,128,145` · `111,119,136` octave labels · `104,112,130` dimmed MML · `92,98,112` disabled button text |
| **Accent — pane headings** | `226,214,170` KEYBOARD · `150,210,240` SAMPLE VIEW · `180,226,186` ENVELOPE · `232,214,168` INSTRUMENT |
| **Accent — selection / focus** | `255,226,150` (9×) selected value, caret, knob lit, resize preview · `255,214,120` (2×) focused field rim · `126,186,255` (5×) active tab bar, gain fill, blips, knob lit · `44,58,82` (2×) selected list row, driver item |
| **Accent — play / transport** | `150,226,170` play triangle · `255,176,96` pause bars · `220,128,128` stop square · `255,96,96` (2×) playhead · `140,240,170` playing status |
| **Semantic — mute / solo** | `214,96,96` (2×) mute button, gutter M · `226,176,96` (5×) solo, tremolo, START marker, observed-drum, reverb-badge? · `255,214,140` (3×) solo text, pan dot, gutter S · `48,36,16` solo button text · `255,236,236` mute button text · `226,140,120` muted+soloed gutter · `90,98,116` silenced-elsewhere gutter · `96,150,110` active gutter |
| **Semantic — drum vs melodic** | `150,86,56` (2×) drum TYPE fill, reverb bypassed · `44,70,58` (2×) melodic TYPE fill, rack "on" |
| **Semantic — ARAM budget** | `64,138,104` under budget · `198,96,72` over budget · `255,200,120` (3×) warning text · `150,168,190` within-budget note |
| **Semantic — queue / flags** | `120,210,160` sample-field focus rim · `168,210,176` (2×) meter, channels OK · `180,226,186` (3×) current driver · `226,196,140` (2×) loop on, loop readout · `196,216,240` (2×) loop present, allocation · `255,150,150` MML invalid · `255,190,150` MML editing · `226,72,72` MML editing outline · `120,30,30` MML invalid outline (flashing, off phase) · `139,147,163` nothing-loaded · `232,168,168` load error |
| **Effect lanes / modulation** | vibrato `150,226,170` · tremolo `226,176,96` · volume `150,200,255` · pan `198,150,236` · reverb depth `120,200,232` · sample offset `230,160,200` · lane dimensioning `GetRValue/3+8, GetGValue/3+8, GetBValue/3+12` (computed, 6908) |
| **Waveform** | ink `126,186,255` · loop shade `26,34,48` · zero line `34,40,52` · START `226,176,96` · loop start `120,230,160` · loop end `255,140,140` |
| **Knobs** | face `72,88,120`/`44,50,66` · rim `196,212,244`/`104,116,140` · tick lit `255,226,150`/`126,186,255` · tick unlit `58,66,84` · needle+hub `255,236,170`/`190,220,255` · value `255,236,186`/`198,210,232` |
| **Envelope graph** | bg `16,18,24` · rim `46,54,70` · sustain guide `52,60,78` · curve `150,210,160` · key-off `255,140,140` · caption `120,132,156` |
| **MML** | pane `21,24,31` · gutter `17,20,27` · header row `30,36,48` · highlight `64,92,138` · caret `255,226,150` |
| **Buttons (generic)** | enabled fill `58,68,90` · disabled fill `40,45,56` / `34,37,46` · small button fill `40,46,60` · text `200,212,234` · export fill `46,96,64` text `220,255,230` · transport-button fill `44,62,84` text `206,224,250` · undo/redo fill `44,48,62` text `205,214,232` |
| **Rack** | idle `30,34,44` / `126,134,152` · on `44,70,58` / `196,240,210` · off-but-present `58,50,40` / `240,214,168` · view-off `46,42,38` / `176,150,120` |
| **Scrollbars** | track `26,29,37` · thumb `84,94,116` |
| **Modal** | panel `24,27,34` · border `120,150,200` · wave bg `14,16,22` · axis `60,68,84` · button `44,50,64` · close `52,58,74` · text `226,232,242`/`170,180,196`/`210,218,232`/`140,150,168`/`200,160,140` |
| **Special** | `255,255,255` note selection outline · `236,196,120` slur arc · `96,126,174`/`126,162,222` loop region frame/edge · `58,78,110` loop badge · `120,128,140` modulation OFF notch |

### B.2 Frequency summary (top of the distribution)

`150,158,176` ×9 · `255,226,150` ×9 · `122,134,158` ×6 · `226,232,242` ×6 · `30,34,44` ×6 ·
`46,54,70` ×6 · `198,208,226` ×6 · `126,138,162` ×6 · `196,206,224` ×5 · `126,186,255` ×5 ·
`226,176,96` ×5 · `126,134,152` ×5 — and a long tail of 1× literals (≈120 of the 190 appear once).

The 1× tail is the porting risk: a Qt theme would be tempted to collapse these. **Each one is a
distinct role in the table above and must be kept distinct unless a deliberate decision is recorded.**

---

## C. Global rectangle / state variables that exist purely for UI

All are fields of `struct AppState` (138–651) on `AppState g_app` (653), except where noted.

### C.1 RECTs written **by a draw function** and read by an input handler (the recorded hit-rects)

| # | Field | Type | Written at | Read at | Hit-tested? |
|---|---|---|---|---|---|
| 1 | `exportRect` | `RECT` | 7095 | 8387 | ✔ |
| 2 | `exportMidSf2Rect` | `RECT` | 7103 | 8377 | ✔ |
| 3 | `importMidRect` | `RECT` | 7106 | 8382 | ✔ |
| 4 | `wavRect` | `RECT` | 7100 | 8372 | ✔ |
| 5 | `undoRect` | `RECT` | 7112 | 8396 | ✔ |
| 6 | `redoRect` | `RECT` | 7109 | 8401 | ✔ |
| 7 | `playRect` | `RECT` | 5099 | 8490 | ✔ |
| 8 | `stopRect` | `RECT` | 5121 | 8494 | ✔ |
| 9 | `bpmRect` | `RECT` | 5178 | 8506 | ✔ |
| 10 | `meterRect` | `RECT` | 5201 | 8520 | ✔ |
| 11 | `reverbRect` | `RECT` | 5213 | 8525 | ✔ (also read at 7137 as the draw guard) |
| 12 | `folderRect` | `RECT` | **2058** (`layoutSidebar`) | 8498 | ✔ |
| 13 | `newSongRect` | `RECT` | **2059** (`layoutSidebar`) | 8502 | ✔ |
| 14 | `tabRect[5]` | `RECT[5]` | 5752 | 8110 | ✔ |
| 15 | `songFieldRect[2]` | `RECT[2]` | 5392, 5394 (via `field`) | 7867 | ✔ |
| 16 | `driverDownRect` | `RECT` | 5413 | 7847 | ✔ |
| 17 | `driverChangeRect` | `RECT` | 5440 | 7852 | ✔ |
| 18 | `driverItemRect[8]` | `RECT[8]` | 5636 | 7835 | ✔ |
| 19 | `driverItemCount` | `int` | 5616 (0), 5637 | 7834 | guard |
| 20 | `instrumentFieldRect[3]` | `RECT[3]` | 4929 | 8135 | ✔ |
| 21 | `instrumentKindRect` | `RECT` | 4968 | 8150 | ✔ |
| 22 | `instrumentSamplesRect` | `RECT` | **5009 (emptied, never set to a real rect)** | — | ✘ **dead** |
| 23 | `sampleFieldRect[3]` | `RECT[3]` | 4565 | 8241 | ✔ |
| 24 | `sampleListRect` | `RECT` | 4511 | 8267 | ✔ |
| 25 | `sampleListFirst` / `sampleListRows` / `sampleListRowHeight` | `int` ×3 | 4509/4510/4512 | 8269/8265/8269 | row math |
| 26 | `waveZoomInRect` | `RECT` | 4729 | 8186 | ✔ |
| 27 | `waveZoomOutRect` | `RECT` | 4730 | 8186 | ✔ |
| 28 | `waveFitRect` | `RECT` | 4731 | 8179 | ✔ |
| 29 | `adsrWaveRect` | `RECT` | 4594 | 9084 (Ctrl+wheel) | ✔ |
| 30 | `adsrFieldRect[8]` | `RECT[8]` | 4802 (only 0..3) | 8200 | ✔ |
| 31 | **`originRect`** | `RECT` | **never** | 8224 | ✘ **dead — always `{0,0,0,0}`, guard `right > 0` never true** |
| 32 | `pianoKeyRect[88]` | `RECT[88]` | 4239, 4256 | 8295 | ✔ |
| 33 | `pianoKeyCount` | `int` | 5026 (0), 4265 (88) | 8293 | guard |
| 34 | `pianoVelocityTop` / `pianoVelocitySpan` | `int` | 4228/4229 | 8298–8300 | click→velocity |
| 35 | `trackGainRect[64]` | `RECT[64]` | 6426 | 8558 | ✔ |
| 36 | `trackPanRect[64]` | `RECT[64]` | 6427 | 8559 | ✔ |
| 37 | `trackMuteRect[64]` | `RECT[64]` | 6479 | 8654 | ✔ |
| 38 | `trackSoloRect[64]` | `RECT[64]` | 6480 | 8663 | ✔ |
| 39 | `arrangementScrollBar` | `RECT` | 6553 | 8449, 8821 | ✔ |
| 40 | `notationScrollBar` | `RECT` | 7025 | 8464, 8830 | ✔ |
| 41 | `notationHScrollBar` | `RECT` | 7031 | 8477, 8839 | ✔ |
| 42 | `arrZoomIn` / `arrZoomOut` | `RECT` | 6533/6534 | 8409–8412 | ✔ |
| 43 | `notaZoomIn` / `notaZoomOut` | `RECT` | 6780/6781 | 8409–8412 | ✔ |
| 44 | `effectLaneRect[8]` | `RECT[8]` | 6852 | 8041 | ✔ |
| 45 | `effectLanePainted` | `int` | 5022 (0), 6832 | 8038–8039 | bound |
| 46 | `laneHandleRect[8][64]` | `RECT[8][64]` | 7004 | 8076 | ✔ |
| 47 | `laneHandleCount[8]` | `int[8]` | 820 (void), 6981, 7005 | 8071 | bound |
| 48 | `laneValuePeak[8]`, `lanePlotTop[8]`, `lanePlotBottom[8]` | `double[8]`, `int[8]`, `int[8]` | 6982–6984 | 8741–8743 | drag math |
| 49 | `modulationBadges` | `vector<ModulationBadge>{RECT, size_t, bool}` | 6246 (clear), 6402, 6413 | 8589 | ✔ |
| 50 | `loopRegionHits` | `vector<RegionHit>{RECT, size_t}` | 6247 (clear), 6367 | 8615 | ✔ |
| 51 | `rackRowRect[8]` | `RECT[8]` | 7206 | 8010 | ✔ |
| 52 | `rackRowKind[8]` | `int[8]` | 7207 | 8011 (via `rackActivateRow`) | ✔ |
| 53 | `rackRowCount` | `int` | 7164 (0), 7208 | 8009 | bound |
| 54 | `reverbBadgeRect` | `RECT` | 7229, 7239 (emptied) | 8015 | ✔ |
| 55 | `mmlEditButton` | `RECT` | 5879/5882/5884 | 7894 | ✔ |
| 56 | `mmlApplyButton` | `RECT` | 5878/5885 | 7898 | ✔ |
| 57 | `mmlCancelButton` | `RECT` | 5877/5886 | 7910 | ✔ |
| 58 | `mmlTrackHeaders` | `vector<MmlTrackHeader>{RECT, int}` | 5920 (clear), 6053 | 7932, 8875 | ✔ |
| 59 | `mmlTextRect` | `RECT` | 5981 | 7956–7962 | ✔ |
| 60 | `mmlCellWidth` / `mmlLineHeight` | `int` | 5982/5983 | 7958/7961 | cell math |
| 61 | `mmlVisibleRows` | `int` | 5942 | 7965, 9032, 9359 | guard |
| 62 | `mmlScrollMax` | `int` | 5943 | 5945, 9039, 9368 | bound |
| 63 | `mmlScrollLine` | `int` | 5945/5946 | 5997, 6029, 7966, 9041, 9066 | ✔ |
| 64 | `mmlHighlightRect` | `RECT` | 5921, 6015–6021 | 7789 | damage only |
| 65 | `mmlCaret` | `int` | 7913, 7975, 9197 (input) | 6163 (draw) | ✘ reverse direction |
| 66 | `mmlFlashOn` | `bool` | 5839 | 5840 | paint-internal |
| 67 | `modModal.{panel, shapeArea, minus[4], plus[4], close}` | `ModModal` | 7329, 7361, 7419, 7420, 7433 | 8319, 8332 | ✔ |
| 68 | `arrangementPane`, `notationPane` | `RECT` | `paneRects` 2366/2367 | many | ✔ |
| 69 | `dividerY` | `int` | `paneRects` 2359, 8849 (drag) | 2354 | split |
| 70 | `panelSample` | `int` | 5688 (paint resolves) | 4303, 8209, 8242, 8276, 8720 | model selection |
| 71 | `waveFirst` | `int` | 4610/4612 | 4598–4613, 9098, 9107 | zoom anchor |

### C.2 Non-RECT UI state (drawn-from and clicked-from)

| Field | Type | Set | Read |
|---|---|---|---|
| `sidebarTab` | `int` | 8116 | the whole paint (5280, 5668, 5820, 6180) |
| `instrumentSelected`, `sampleSelected`, `instrumentProgram` | `int` | input | panes |
| `instrumentField`, `sampleField`, `songField`, `adsrField`, `editingOrigin` | `int` / `bool` | input | field highlighting |
| `instrumentEntry`, `sampleEntry`, `songEntry`, `adsrEntry`, `originEntry`, `tempoEntry` | `string` | input | field text + `"|"` |
| `adsrDragging`, `adsrTyping`, `adsrDragValue`, `adsrDragStartY`, `adsrDragStartValue` | `bool`/`int` | input | knob `active`/`typing`, graph |
| `laneDragLane`, `laneDragPoint`, `laneDragStartValue`, `laneDragStartY` | `int` | input | lane drag |
| `draggingPlayhead`, `playheadDragIsNotation`, `draggingDivider`, `scrollDragTarget`, `scrollDragStart*` | `bool`/`int` | input | drag routing |
| `draggingNote`, `dragTrack`, `dragEvent`, `dragStartKey`, `dragStartY`, `dragSemitones`, `resizingNote`, `resizeTrack`, `resizeEvent`, `resizeStartTick`, `resizeTicks` | `bool`/`int` | input | note previews |
| `pianoPressedKey`, `pianoLastVelocity` | `int` | audio path / press | lit key, velocity line |
| `playing`, `playTick`, `ringingOut`, `ringOutRewinds`, `pauseTick`, `ringOutDoneAt` | `bool`/`double` | transport | playhead, glyphs |
| `showHelp`, `editingTempo`, `dirty`, `loaded`, `loadError`, `statusMessage`, `startupNotice` | `bool`/`string` | various | overlays, strips |
| `driverMenuOpen`, `driverMenuShown` | `int`/`bool` | 7832, 7848 | the drop-down paint (5617). **`driverMenuShown` is never read or written by any draw function — UNSURE what it is for; it appears dead.** |
| `expandedLane` | `int` | 6836, 8051, 8096 | lane heights, click routing |
| `arrangementZoom`, `notationZoom`, `waveZoom`, `arrangementScrollX/Y`, `scrollX/Y` | `int` | input | all scales |
| `tabRect`, `rowSelected`, `mutedMask`, `soloMask`, `trackGain[64]`, `trackPan[64]`, `rackViewOff[8]`, `reverbBypassed`, `snapMode`, `modulationScale` | mixed | input | paint |
| `mmlEditing`, `mmlEditError`, `mmlInvalidAt` | `bool`/`string`/`uint64` | input | MML outline/status |

---

## D. Hardcoded pixel constants and layout numbers

### D.1 Named constants (`constexpr`, file scope)

| Constant | Value | Line | Used at |
|---|---|---|---|
| `kSidebarWidth` | **268** | 96 | 2020, 2059, 2062, 2082, 2362–2364, 5029, 5034, 5079, 5677, 5787, 5799, 5826, 7167, 7256, 7627–7638, … |
| `kSidebarTabHeight` | 26 | 99 | 105, 5750–5751 |
| `kSidebarTabCount` | 5 | 103 | 105, 232, 5747, 5749 |
| `kSidebarTabTop` | `8 + 5*26 + 4` = **142** | 105 | 2080 |
| `kFolderBarHeight` | 34 | 107 | 2047, 5675 |
| `kTitleHeight` | 26 | 108 | 111, 5079, 5085, 5166, 5178, 5185, 5201, 5214, 5221, 5232, 5252 |
| `kRibbonHeight` | 34 | 109 | 5085 |
| `kHeaderHeight` | 60 | 111 | 2026, 2057, 2351, 5285, 5677, 5787, 5799, 5826, 7256, 7627, 9706 |
| `kTransportHeight` | 34 | 112 | 2026, 2047, 5286, 5675, 7039, 7079–7080, 7162, 7998, 9706 |
| `kAxisWidth` | **48** | 113 | 933, 2440, 6575, 6580 |
| `kScrollBarThickness` | **11** | 2325 | 6532, 6550, 6779, 6849, 7023, 7028, 7162 |
| `kDividerHeight` | 6 | 2326 | 2357, 2363–2364 |
| `kMinPaneHeight` | 90 | 2327 | 2356–2357 |
| `kArrangementRulerHeight` | **22** | 2328 | 6191, 6550, 8436, 8457 |
| `kNotationRulerHeight` | **16** | 2332 | 6572, 6777, 8470, 8537 |
| `kRackStripHeight` | **17** | 2339 | 6815, 7159, 7163 |
| `kRackStripGap` | 3 | 2340 | 6815 |
| `kPaneHeadingHeight` | **17** | 3818 | 3827, 3841 |
| `kResizeHandle` | 5 | 3590 | 3603, 3611 |
| `kPianoFirstKey` | 21 | 3981 | 4234, 4251, 4269, 4291, 8305 |
| `kPianoKeyCount` / `AppState::kPianoKeysDrawn` | **88** | 3984 / 273 | the keyboard loops |
| `kLaneHeight` | **34** | 6816 | 6843 |
| `kLaneGap` | 2 | 6817 | 6846 |
| `kLaneSlots` | 8 | 6828 | 6830 |
| `kMmlGutterWidth` | **23** | 5977 | 5978, 6089, 6103 |
| `kMmlStatusHeight` | 20 | 5829 | 5830–5831 |
| `kMmlButtonH` / `kMmlButtonW` | 24 / **78** | 5862–5863 | 5865 |
| `kRackRows` | 8 | 398 | `rackRowRect` |
| `kAdsrShown[4]` | `{0,1,2,4}` | 2693 | 4789, 8201 |
| `kGmPatchNames[128]` | GM Level 1 names | 3857–3879 | `gmPatchText` 3890 |

### D.2 Unnamed literals inside drawing code (the ones a port silently normalises if unwritten)

| Value | Where | Meaning |
|---|---|---|
| **268** | 5029, 5034, 5079, 5787, 5799, 7167 | repeated sidebar width (the constant exists; the literal recurs) |
| **11** | 7023, 7028, 8454, 8468, 8481 | scrollbar thickness repeated as a literal |
| **12**, **14** | 933, 2440, 5062, 5283–5284, 6574, 6761, 6896, 6988 | pane-left inset, header inset |
| 34 | 5120 (comment), 9022? no — 530–34 transport; `kTransportHeight` | — |
| 22 | 5084, 5121?, 6251? — button height in the ribbon; rack item height; scrollbar thumb floor | 2288, 2312, 5619, 7159 |
| **24** | 2288, 2312 | minimum scrollbar thumb length |
| **300** | 2061 | maximum song-list height on the Songs tab |
| **240** | 2379 | arrangement `labelWidth` |
| **1400** | 2375 | arrangement `blockWidth` |
| **86**, **53**, **62**, **18**, **92** | 4220–4224 | keyboard: white key height, black key height (`86*62/100`), assignment strip top offset, strip height |
| **58**, **72**, **6**, **14** | 4783–4786, 4794 | knob width, knob height, knob gap, label height |
| **320**, **220**, **12**, **120**, **200** | 4812–4823 | envelope graph max width, reserved open space, info column gap, minimum info width |
| **42**, **100**, **10**, **200**, **220**, **114**, **16**, **18**, **14**, **22** | 4481–4512, 4487 | sample view: list share 42%, gap 10, list min 200, list reserve 220, fieldsH 114, row height 16, row top 18 |
| **190**, **132**, **172**, **6**, **150** | 5701–5707 | instrument / envelope / keyboard pane heights, pane gap, view minimum |
| **24**, **34**, **14**, **20**, **22**, **4**, **2** | 5370, 5396, 5401, 5453, 5467, 5477, 5500, 5535, 5552, 5567, 5573, 5577, 5602 | Song-tab vertical rhythm (`y += …`), each a literal |
| **162**, **156**, **46**, **39**, **24**, **15**, **6** | 6420, 6479–6480, 6505 | arrangement row internals: mixer offset 168, mute/solo boxes at +6/+24 width 15, label at +46 width 156 |
| **26**, **20**, **4** | 6533–6534, 6780–6781 | zoom button sizes (arrangement 20×18, notation 18×14) and gaps |
| **30**, **16**, **4**, **2** | 4715–4717 | sample-view zoom buttons |
| **92**, **116**, **62**, **6**, **14** | 7095–7112 | transport button widths and gap |
| **58**, **62**, **34**, **18**, **7** | 7167–7188, 7226 | rack strip: heading width 58, first item x offset 62, row width formula, badge width formula |
| **440**, **300**, **110**, **78**, **26**, **14**, **40**, **4** | 7325–7433 | modulation modal: 440×300, shape area 110 tall, rows 26 apart, buttons 26×20, Close 70×22 |
| **440**, **220**, **20**, **14**, **36**, **380**, **120**, **74**, **142**, **72**, **70**, **24**, **100**, **34**, **215**, **140**, **85**, **26**, **315** | 3288–3351 | New-song dialog geometry (see §1.16) |
| **668**, **354** | 9706 | minimum window size, computed from `268+400` × `60+34+260` |
| **8**, **6**, **4**, **2** | throughout | beating/padding literals: `+8`, `-8`, `+6`, `-6`, `+4`, `-4`, `+2`, `-2` insets appear ≈180 times and are **not** individually listed |

---

## E. User-visible string literals — localization candidate list

### E.1 Already-localized keys drawn by the visual functions (the existing catalog)

Grouped by prefix; all are keys in `locales/en.txt` (verified present) and `locales/ja.txt`.

* **app / tabs:** `app.title` (window caption), `app.songs`, `app.tab.instruments`, `app.tab.sequencer`,
  `app.tab.mml`, `app.tab.samples`
* **panes:** `pane.keyboard`, `pane.sample`, `pane.envelope`, `pane.instrument`, `pane.samples`,
  `pane.details` (**retired** — pane removed; key deliberately left in the catalog, see 4861–4873),
  `pane.measures`
* **transport:** `transport.position`, `transport.tick`, `transport.bpm`, `transport.meter.none`,
  `transport.loop.on`, `transport.loop.off`, `transport.loop.none`, `transport.snap.off`,
  `transport.snap.beat`, `transport.snap.measure`
* **actions:** `action.folder`, `action.newSong`, `action.export`, `action.exportWav`,
  `action.exportMidSf2`, `action.importMid`, `action.undo`, `action.redo`, `action.reverb`
* **song tab:** `song.nothing`, `song.section.identity`, `song.section.driver`, `song.section.memory`,
  `song.title`, `song.filename`, `song.bank`, `song.channels.of`, `song.aram.used`, `song.aram.total`,
  `song.aram.over`, `song.aram.fit`, `song.opcodes`, `song.new.name`
* **driver:** `driver.label`, `driver.change`, `driver.change.hint`, `driver.version`,
  `driver.priority.todo`, `driver.score.tracks`, `driver.score.channels`, `driver.score.aram`,
  `driver.limit.channels`, `driver.limit.aram`, `driver.dialog.note`, `driver.dialog.title`
* **instrument:** `instrument.nomodel`, `instrument.sample`, `instrument.unnamed`,
  `instrument.marker.start`, `instrument.marker.loopstart`, `instrument.marker.loopend`,
  `instrument.view`, `instrument.samples.of`, `instrument.zoom`, `instrument.zoom.in`,
  `instrument.zoom.out`, `instrument.zoom.fit`, `instrument.zoom.fitted`, `instrument.nosample`,
  `instrument.start`, `instrument.loop`, `instrument.loop.none`, `instrument.loop.endless`,
  `instrument.loop.oneshot`, `instrument.samples.count`, `instrument.unity`, `instrument.finetune`,
  `instrument.adsrraw`, `instrument.env.none`, `instrument.env.caption`, `instrument.knob.hint`,
  `instrument.program`, `instrument.hint`, `instrument.name`, `instrument.source`,
  `instrument.gmpatch`, `instrument.samplename`, `instrument.kind`, `instrument.kind.drum`,
  `instrument.kind.melodic`, `instrument.kind.set.drum`, `instrument.kind.set.melodic`,
  `instrument.observed.drum`, `instrument.observed.none`, `instrument.disagree`,
  `instrument.gm.unset`, `instrument.field.hint`, `instrument.samplefield.hint`
* **sample list:** `sample.list.more`, `sample.list.hint`
* **keyboard:** `keyboard.nobank`, `keyboard.nosample`, `keyboard.noassign`, `keyboard.drum`,
  `keyboard.hint`, `keyboard.velocity`, `keyboard.one.to.one`, `keyboard.play`,
  `keyboard.play.unnamed`, `keyboard.nodevice`
* **mml:** `mml.edit`, `mml.apply`, `mml.cancel`, `mml.invalid`, `mml.editing`, `mml.state.legend`,
  `mml.edit.hint`, `mml.nosong`, `mml.seek`, `mml.noseek`, `mml.track.muted`, `mml.track.unmuted`,
  `mml.track.solo`, `mml.track.solo.off`, `mml.track.unmute.all`
* **help:** `help.title`, `help.close`, `help.mouse`, `help.mouse.1`–`help.mouse.4`, `help.keys`,
  `help.keys.1`–`help.keys.5`
* **status:** `status.playing`, `status.paused`, `status.edited`, `status.clean`, `status.stopped`,
  `status.bank`, `status.audio`, `status.tickof`, `status.hints`, `status.empty`,
  `status.load.failed`, `status.settings.repaired`, `status.zoom.arrangement`,
  `status.zoom.notation`, `status.zoom.fit`, `status.snap`, `status.snapmode.off`,
  `status.snapmode.beat`, `status.snapmode.measure`, `status.track.none`, `status.track.muted`,
  `status.track.unmuted`, `status.track.solo`, `status.track.solo.off`, `status.mix.gain`,
  `status.mix.pan`, `status.reverb.on`, `status.reverb.off`, `status.looping.none`,
  `status.mod.off`, `status.mod.scale`, `status.tagcodepage`, `status.locale`,
  `status.tempo.prompt`, `status.tempo.unchanged`, `status.tempo.notnumber`,
  `status.tempo.refused`, `status.meter.refused`, `status.length.unchanged`,
  `status.resize.refused`, `status.move.refused`, `status.export.nothing`,
  `status.export.failed`, `status.wav.nothing`, `status.wav.failed`, `status.wav.wrote`,
  `status.note.clickfirst`, `status.insert.nothing`, `status.insert.refused`,
  `status.delete.refused`, `status.selected.none`, `status.transpose.nothing`,
  `status.transpose.clickfirst`, `status.folder.unchanged`, `status.undo.none`, `status.redo.none`

### E.2 Hardcoded user-visible English literals **not** in the catalog (the gap list)

Every one of these is a localization candidate. Quoted exactly.

**Drawn by a visual function:**

| Line | Literal | Drawn where |
|---|---|---|
| 5060 | `"Cetra"` | title strip fallback (should be `app.title`) |
| 5435 | `L"\x25BC"` | driver chevron (glyph — arguably locale-neutral; **flagging anyway**) |
| 5498 | `" KiB"` | ARAM readout unit |
| 6117 | `"MS"` | MML gutter marker |
| 6120 | `"M"` | MML gutter marker |
| 6123 | `"S"` | MML gutter marker |
| 6126 | `"-"` | MML gutter marker (active) |
| 6490 | `L"M"` | arrangement mute button |
| 6494 | `L"S"` | arrangement solo button |
| 6543, 6790 | `L"\x2212"` | minus glyph |
| 6544, 6791 | `L"+"` | plus glyph |
| 7121 | `"history %zu back / %zu fwd"` | transport, drawn with **`DrawTextA`** |
| 7173 | `L"EFFECTS"` | effect-rack strip heading |
| 7183–7186 | `"+"`, `"show"`, `"stop"`, `"hide"`, `"add"` | effect-rack action verbs |
| 7222–7225 | `"REVERB %s  depth 0x%04X  preset %u  wet %d%%%s"`, `"on"`, `"off"`, `"  BYPASSED"` | REVERB badge |
| 7353–7354 | `L"%s  -  track %u  -  tick %d"`, `L"Tremolo"`, `L"Vibrato"` | modulation modal heading |
| 7396–7398 | `L"shape not carried by this build"` | modulation modal fallback |
| 7402 | `L"delay"`, `L"rate"`, `L"shape"`, `L"depth"` | modulation modal rows |
| 7439 | `L"Close"` | modulation modal |
| 7443 | `L"Escape closes.  Changes apply immediately."` | modulation modal hint |
| 3288 | `L"Output music system driver:"` | new-song dialog label |
| 3312 | `L"Track count:"` | new-song dialog label |
| 3317 | `L"16"` | new-song dialog default value |
| 3339–3340 | `L"Tracks are the song's own parts. The driver's voice count is a hardware limit and is shown on the Song tab."` | new-song dialog note |
| 3345, 3350 | `L"OK"`, `L"Cancel"` | new-song dialog buttons |
| 3371 | `L"Music System Driver"` | refusal message caption |
| 3528 | `L"New Song - Music System Driver"` | dialog window caption |
| 3365–3370 | refusal sentence built by **concatenation** of `tr(title) + " is " + tr(status) + ".\nOnly " + tr(defaultDriver) + " is currently available."` | new-song refusal — violates the "no sentence concatenation" rule |

**Status-line strings set by non-drawing functions but shown in the drawn transport strip** (all
hardcoded; the transport strip at 7128 is where the user reads them):

| Line | Literal |
|---|---|
| 157 | `"not started (press space)"` (initial `audioStatus`) |
| 158 | `"preview"` (initial `bankName`) |
| 1172–1173 | `"manifest written to "`, `"the instrument manifest could not be written"` |
| 1181 | `"instrument field abandoned"` |
| 1217–1218 | `"manifest written to "`, `"the instrument manifest could not be written"` |
| 1226 | `"sample field abandoned"` |
| 1249 | `"the name cannot be empty, so it is unchanged"` |
| 1255 | `"song title: "` |
| 1258 | `"export file name: "` |
| 1266 | `"song field abandoned"` |
| 1349, 1351 | `"instrument manifest ignored: "`, `"instrument manifest read from "` |
| 1851, 1873 | `"silent (no device backend)"` |
| 1861 | `"silent: "` |
| 1868 | `"WASAPI %u Hz stereo"` |
| 2606 | `"select a channel first"` |
| 2617–2618 | `"this effect cannot be added here: the format has no single event that adds it"`, `"this effect has no off event - an absolute level is not a switch"` |
| 2631 | `"the effect was not written: "` |
| 2706 | `"no instrument bank is loaded"` |
| 2733 | `"%d: %s = %d (of %d) - the envelope is live now"` |
| 2753 | `" shown again"` |
| 2767 | `"velocity is Cetra's own, not AKAO's: drag a note in the velocity lane to set one"` |
| 2772, 2780 | `"added "` + name + `" at the playhead"`, `"stopped "` + name + `" at the playhead"` |
| 3024 | `"%zu song(s) in %s"` |
| 3166 | `"Nothing to export: load or create a song first"` |
| 3173 | `"Export cancelled"` |
| 3183 | `"Export MID failed: "` |
| 3188 | `"Exported MID, but SF2 failed: "` |
| 3191, 3193 | `"Exported "`, `" and "`, `" (no bank loaded for SF2)"` |
| 3200 | `"Import cancelled"` |
| 3221 | `"MIDI import failed: "` |
| 3251 | `"Imported MIDI: "` |
| 3498 | `"Created new song (Final Fantasy VII driver)"` |
| 3566, 3583 | `"undid %s  (%zu step(s) left)"`, `"redid %s  (%zu step(s) forward)"`, `"the edit"` |
| 3695 | `"selected track %d, note %d (key %d, tick %u)%s"` |
| 3713–3714 | `"song %+d: %zu note(s) moved, %zu skipped (would leave their octave)"` |
| 3750 | `"note %d: key %d -> %d%s"` |
| 3773 | `"wrote %s (%zu bytes, %d%% from the model)"` |
| 683 | `"Shift-JIS (CP932)"` |
| 685 | `"UTF-8"` |
| 687 | `"system default"` |
| 5593 | `"%d..%d (%llu)"` |
| 7560–7563 | `"tempo %.2f -> %.2f BPM (period %u; asked for %.2f, quantised to what the format can express)"` |
| 7590 | `"meter %d/%d -> %d/%d   (ticksPerBeat %d -> %d)"` |
| 7871 | `"type a value, Enter applies it, Escape abandons it"` |
| 8020–8024 | `"reverb: %s  depth 0x%04X  the song's preset %u  wet %d%%  %s  (track %d)"`, `"on"`, `"off"`, `"BYPASSED by the header button"`, `"not bypassed"` |
| 8359, 8361 | `"modulation changed"`, `"this modulation cannot be changed here"` |
| 8596–8602 | `"%s on track %u at tick %d: %s  delay %d  rate %d  shape %d  depth %d%s"`, `"Tremolo"`, `"Vibrato"`, `"switched off here"`, `"starts here"`, `"  (no depth: modulates nothing)"` |
| 8632 | `"loop track %u ticks %d..%d: repeat x%d (was x%d)"` |
| 8682 | `"channel %zu%s  -  %zu channel(s) shown"`, `" toggled"`, `" selected"` |
| 8729 | `"%s = %d (of %d) - release to apply"` |
| 8760 | `"%s = %d"` |
| 8793 | `"length -> %d ticks"` |
| 8808 | `"key %d -> %d"` |
| 8956–8959 | `"length %d -> %d ticks (the eleven delta values become 190, 94, 46, 22, 10, 4, 1, 30, 14, 6, 2 as lengths for this note)"` |
| 8993 | `"moved the note: key %d -> %d%s"`, `" (octave change inserted and restored)"` |
| 9290, 9449 | `"envelope edit abandoned"` |
| 9550 | `"looping on"`, `"looping off"` |
| 9617, 9623 | `"arrangement zoom: %d%%"`, `"notation zoom: %d%%"` |
| 9189 | `"a line break would move every byte after it"` (also shown in the MML status line) |

**Not localized by design** (documented in-source; a port must **not** translate these):
`kGmPatchNames[128]` (3857–3879, GM Level 1 is a fixed published standard, comment 3851–3856);
`pianoNoteName` → `"C"`, `"C#"`, … (4000–4001, fixed musical shorthand, comment 3997–3998);
`kAdsrFields[].label` → `"A"`, `"D"`, `"S"`, `"s"`, `"R"`, `"a"`, `"u"`, `"r"` (2683–2690);
the event mnemonics `"Tempo"`, `"ReverbOn"`, `"ReverbDepth"`, `"ProgramChange"`, `"Note"`, `"End"`
(3410, 3421, 3428, 3438, 4088, 4097, 4106).

---

## F. Known defects found while reading

Each is quoted from the source. Nothing was "fixed" — this is a read-only inventory.

**F1. `g_app.originRect` is never written, so the origin field is unreachable.**
`RECT originRect{};` at **440** is declared and read at **8223**:
`if ((g_app.sidebarTab == 1 || g_app.sidebarTab == 4) && g_app.originRect.right > 0 && inside(g_app.originRect))`.
No draw function ever assigns it (grep of the whole file confirms one occurrence outside the struct).
`right` stays `0`, so the guard is always false and the branch is **dead code**: the origin/provenance
field can never be clicked, `editingOrigin` is never set by a click, and everything feeding it
(`commitOriginEntry` 1127, `saveOrigins` 959) is dead. This is the single most serious finding: a
whole feature is silently missing, and a port would have to decide whether to restore the field or
delete the code.

**F2. MML `Cancel` button is written in the wrong branch.**
Line **5886**, inside the `else` (the *not editing* branch) of `if (g_app.mmlEditing)` at 5875:
`g_app.mmlCancelButton = RECT{0, 0, 0, 0};` — that is correct. The defect is at **5877–5878**, inside
the *editing* branch: `edge = button(g_app.mmlCancelButton, edge, "mml.cancel", false);` is fine, but
the corresponding `g_app.mmlEditButton = RECT{0,0,0,0}` at 5879 and the mirrored `else` at 5880–5887
leave `mmlApplyButton`/`mmlCancelButton` cleared only in the else. Net effect is correct, but the
button state is maintained in two asymmetric places rather than one — a port that collapses this into
one "set all four buttons" step would be *safer* than the original and should be a deliberate decision.
**UNSURE** whether this produces any observable bug today; the invariant holds on inspection.

**F3. The effect-lane block is nested inside the "scrollbars" block, and the comments are misordered.**
Line **6797** opens `{` with `const int zoom = …`, and **6800–6855** then carry the effect-lane
banner and comments at a *less-indented* level than the code that follows, before the scrollbar
rectangles are finally assigned at **7023–7032** and the block closes at **7033**. The banner
`// ---- THE EFFECT LANES ---` at 6799 therefore sits under a comment that says
`// The lower pane's scrollbars: …` (6795). The code is *legal* (the lane code only needs
`nota`/`rollTop`, both in scope) but the section structure contradicts the comments, and the
`effectLaneRect` writes at 6852 occur inside the same scope as the scrollbar writes. A porter
following the `// --- section` banners will mis-group these.

**F4. Untranslated user-visible text.** `"Cetra"` (5060), `"history %zu back / %zu fwd"` (7121,
also the file's only `DrawTextA`), `L"EFFECTS"` (7173), the rack verbs `"show"/"stop"/"hide"/"add"`
(7183–7186), the whole modulation modal (7353–7443), and the whole new-song dialog (§1.16) are
hardcoded English. §E.2 lists them all.

**F5. Sentence concatenation in the new-song refusal.** 3365–3370 builds
`title + " is " + status + ".\nOnly " + defaultTitle + " is currently available."` in C++. The source
itself records the rule this breaks at 5155–5157 and 7050–7052 ("no sentence concatenation",
docs/07 §7.3).

**F6. `drawScrollBar`'s returned thumb is discarded.** The function's own header comment (2272–2275)
says "Returns the thumb rectangle so the caller can store it for hit-testing — the same discipline as
the buttons: what is drawn is what is clicked." All three call sites discard it:
`(void)drawScrollBar(target, track, …)` at **6554**, **7026**, **7032**. The drag path then re-derives
the geometry in `scrollFromPointer` (2309). Two implementations of one mapping — exactly the failure
mode the file calls out elsewhere (2452–2458). **A port must not inherit this**: the thumb rectangle
should be the drag target.

**F7. The sample list's name lookup is guarded by the wrong count.**
**4516–4518**: `const std::string name = g_app.bank && id < static_cast<int>(g_app.bank->articulationCount()) ? g_app.instruments.labelForSample(id) : std::string();`
The guard is the **bank's** articulation count, but the index space (`count`, line 4502–4504) is the
**model's** `samples.size()` when the model is non-empty. If the model has more samples than the bank
has articulations, `labelForSample` is skipped and rows render with an empty name; if the bank is
`nullptr`, every name is empty. The condition is also inverted in spirit: the branch that *should*
supply the name (model present) is the one most likely to be skipped.

**F8. `drawPane`'s returned content top is ignored by one pane and misused by another.**
`drawPane` returns `pane.top + kPaneHeadingHeight + 6` (3841). `drawKeyboardPane` (4211),
`drawSampleViewPane` (4462) and `drawInstrumentPane` (4891) all use it; `drawEnvelopePane` does too
(4780). But `drawEnvelopePane` *also* returns `y` (4858) — the same heading-shifted top — while its
three siblings return a **bottom**. Every caller ignores all four return values and advances `y` from
`pane.bottom` (5719, 5724, 5729, 5734). Four functions with inconsistent, unused return values is a
porting trap.

**F9. `pianoKeyCount` is set twice per paint with no purpose.**
5026 sets it to 0, 4232 sets it to 0 again, 4265 sets it to 88 unconditionally. The 4232 assignment is
redundant. Comment 4270–4271's rationale (a key rect left from another tab must not answer) is served
by the *global* zeroing at 5026 alone.

**F10. The waveform readout box can invert.**
**4701**: `RECT ro{wave.left + 4, wave.bottom - 15, wave.right - 190, wave.bottom - 2};`
On a pane narrower than ~200px `wave.right - 190 < wave.left + 4` and the rectangle is inverted.
`DrawTextW` with an inverted rect draws nothing, so the readout silently disappears rather than
clipping. `drawMarker` (4628–4639) has the analogous case: a marker at `x > wave.right - 74` draws its
label into the rect `{x+2, …, x+76}` (4636) that runs past the pane; the marker itself is inside the
wave box (guarded at 4629–4630), so it is the *label* that leaves the waveform, and only
`DT_END_ELLIPSIS` keeps the text from being visibly clipped by the pane edge.

**F11. `drawEnvelopePane` returns the pane top, not the content bottom** — see F8.

**F12. `instrumentSamplesRect` is a permanently dead hit-rect.**
Declared at **262** ("the assigned-samples list, so a click can jump to a sample"), emptied to
`{0,0,-1,-1}` at **5009** with the comment "the assigned-samples rectangle is explicitly emptied: the
section is gone, and a stale rectangle would be a click target for something that is not drawn." No
code reads it. The field should be deleted, not ported.

**F13. The instrument/sample panes can overflow the tab.** 5701–5707: `instrumentHeight = 190`,
`envelopeHeight = 132`, `keyboardHeight = 172`, `kPaneGap = 6`, `fixed = 190+132+172+18 = 512`;
`viewHeight = clamp(available - 512, 150, max(available,150))`. When `available < 662` (a ~700px-tall
window) the **floor of 150** wins and the SAMPLE VIEW pane is drawn past `panel.bottom`, over the
transport strip and off the client area. `kMinPaneHeight` (90) protects the two-pane view, but nothing
protects this tab.

**F14. The REVERB badge is dropped rather than shrunk.** 7227–7240: `left = max(x+10, limit-w)`; the
badge is drawn only `if (left > x + 4)`, otherwise `reverbBadgeRect = RECT{}` (7239 "not drawn, so it
cannot be clicked"). On a crowded rack strip the badge vanishes without any indication. Reproducing
this exactly matters: the rack-row loop **breaks** at 7189 when a row does not fit, so the number of
visible rows and the badge's presence are both width-dependent.

**F15. The transport ribbon does not wrap and the reverb button is positioned independently.**
The ribbon lays controls out left-to-right from `cursorX = 280` (5086) with fixed widths
(`+354`, `+100`, `+74`, `+114`, `+110`, `+114…+330`), while `reverbRect` is computed from the *right*
edge at **5213** (`whole.right - 110`). The two do not know about each other, so between roughly 700
and 900px of client width the selected-instrument readout (`{cursorX+114, …, cursorX+330}`) and the
reverb button **overlap**. Nothing clips either. The same is true of the loop and snap readouts versus
the instrument readout.

**F16. `paintWindow` ignores the update region.** 7450–7473 repaints the entire client and
`BitBlt`s it, regardless of `ps.rcPaint`. The fix for the reported freeze was to invalidate less
(7779–7795), not to paint less. A Qt port must keep `drawApp` cheap or reproduce the same stall.

**F17. Status-line track numbers are inconsistent.**
**9659** (the `M` key) passes `std::to_string(track)` — **0-based** — to `status.track.muted`, while
**8659** (the mute button) passes `trackIndex + 1` — **1-based** — to the same key. Both are drawn in
the same status line. One of them is wrong.

**F18. Duplicated Escape handling in `WM_KEYDOWN`.** 9328–9332 and 9336–9340 are byte-identical
blocks (`if (g_app.modModal.open && wParam == VK_ESCAPE) { … }`). The second is unreachable — a
copy-paste that a port should collapse.

**F19. Comment admits a problem, quoted as required.**

> `// that way rather than inventing a second axis means a badge lines up with the blips it belongs`
> `// to, and moves with them when the pane is zoomed or scrolled.` — **6372–6373**

Two half-sentences with the middle of the explanation missing: the comment for the modulation badges
was split and its first half now sits inside the loop-region block (6289–6294). A reader following the
code cannot tell which paragraph belongs to which block.

> `// (the rectangle is stored below, once left and right are known)` — **6847**

Confirms the lane rectangle is stored out of order relative to the code that uses `top`/`bottom`.

> `// The lower pane's scrollbars: vertical for the pitch range, horizontal for the song once the`
> `// notation is zoomed wider than the pane.` — **6795–6796**, immediately followed at 6799 by the
> effect-lane banner. See F3.

> `// The sidebar's tabs and the origin field come first, and are guarded on the modal` — **8103**

The comment names "the origin field" as a control that comes first; per F1 it can never be reached.

**F20. `driverMenuShown` appears dead.** `bool driverMenuShown = false;` at **624** with the comment
that the list "is drawn in the parking area below the panes". No code reads or writes it (grep
confirms the single occurrence). The drop-down is driven by `driverMenuOpen` alone (7832, 7848).

**F21. `WM_MOUSEWHEEL` can leave a negative scroll offset.** 9133–9137:
`g_app.scrollX -= steps * 90;` / `g_app.scrollY -= steps * 48;` with `clampScroll(hwnd)` called only
afterwards (9138) — that *does* clamp, so this is safe. Flagged because the same pattern at 9127–9131
clamps only the negative side explicitly (`if (… < 0) … = 0;`) with no upper bound; the upper bound
comes only from `clampScroll`'s `arrangementScrollX` — which `clampScroll` **does not touch**
(2029–2034 clamps `scrollX`/`scrollY` only). **The arrangement's horizontal scroll has no upper
bound**; `arrangementScrollX` can be wheeled arbitrarily far right and the block column scrolls off
into nothing.

---

## Appendix 1 — Font inventory

| # | Created at | Height | Weight | Pitch / face | Selected for |
|---|---|---|---|---|---|
| 1 | 5048–5050 | −17 | `FW_SEMIBOLD` | `DEFAULT_PITCH`, `uiFace()` | the title strip (5062) |
| 2 | 5068–5070 | −13 | `FW_NORMAL` | `DEFAULT_PITCH`, `uiFace()` | **the ambient font for 5073–5776**: the whole transport ribbon, the Song tab, the instrument panes and the sidebar tabs (deselected 5775) |
| 3 | 5930–5932 | −13 | `FW_NORMAL` | `FIXED_PITCH`, `L"Consolas"` | the MML text grid (deselected 6174) |
| 4 | 6598–6600 | −11 | `FW_NORMAL` | `DEFAULT_PITCH`, `uiFace()` | the notation seek ruler (restored 6620) |
| 5 | 6633–6635 | −12 | `FW_NORMAL` | `DEFAULT_PITCH`, `uiFace()` | notation octave labels and note text (restored 6755) |
| 6 | 3831–3833 | −12 | `FW_SEMIBOLD` | `DEFAULT_PITCH`, `uiFace()` | every `drawPane` heading (per call, `DeleteObject` at 3840) |
| 7 | 7346–7348 | −14 | `FW_NORMAL` | `DEFAULT_PITCH`, `uiFace()` | the modulation modal (restored 7446) |
| 8 | 7644–7646 | −15 | `FW_NORMAL` | `DEFAULT_PITCH`, `uiFace()` | the sidebar `LISTBOX` via `WM_SETFONT` (7647) — **never deleted** |
| 9 | — | stock | — | `DEFAULT_GUI_FONT` | sample-view zoom buttons (4714), arrangement zoom (6528), notation zoom (6775), transport status line (7127), effect rack (7166), help overlay (7272), nothing-loaded message (5797) |

**`uiFace()` (2103–2105):** `L"Meiryo UI"` when the locale is Japanese, else `L"Segoe UI"`.
**The new-song dialog uses `DEFAULT_GUI_FONT` for all seven controls (3286).**

**Porting note.** Font #2 (−13 `uiFace`) remains selected across ~700 lines and three separate visual
subsystems. Any Qt port must not assume a font is chosen per-widget — the original's text metrics
depend on this scoping, and the MML grid (font #3) is the only place a second font is nested inside
it.

## Appendix 2 — GDI primitive census

| Primitive | Used by |
|---|---|
| `FillRect` | every drawing function (the dominant primitive; the only one used for the waveform, the envelope curve, the modulation band, the lane lines and the note selection outline) |
| `FrameRect` | `drawPane`, `drawKnob`, `drawEnvelopeGraph`, `drawInstrumentPane`, `drawSampleViewPane`, `drawKeyboardPane`, `drawApp` (loop-region frame, note selection is `FillRect`), `drawSampleViewPane` field boxes |
| `Rectangle` | `drawApp` only — the pitch-drag ghost (6731) |
| `Polygon` | `drawApp` only — the play triangle (5113) |
| `Ellipse` | `drawKnob` only (3937) |
| `MoveToEx`/`LineTo` | `drawKnob` (ticks, needle), `drawModulationModal` (axis, curve) — **no `Polyline` anywhere** |
| `DrawTextW` | everywhere |
| `DrawTextA` | **once**, line 7123 (the history counter) |
| `ExtTextOutW` | `drawApp` MML text rows (6059) and the dimmed re-draw (6153), both with `ETO_CLIPPED` |
| `CreateSolidBrush` | everywhere |
| `CreatePen` | `drawKnob` (`PS_SOLID` 2 and 3), `drawModulationModal` (`PS_SOLID` 1) |
| `CreateFontW` | 8 sites (Appendix 1) |
| `SelectObject` | everywhere; `GetStockObject(NULL_PEN)` in `drawKnob` (3936) and `drawApp` (5111, 6729); `GetStockObject(DEFAULT_GUI_FONT)` in 7 places |
| `CreateRectRgn`/`SelectClipRgn` | `drawApp` only: the arrangement pane clip (6210–6211 → 6523–6524) and the notation viewport clip (6630–6631 → 6770–6771) |
| `SetBkMode(TRANSPARENT)` | 5045, 5846, 7273, 7350 |
| `BitBlt` | `paintWindow` only (7467) |
| `CreateCompatibleDC`/`CreateCompatibleBitmap` | `paintWindow` only (7458–7459) |
| `GetTextMetricsW` | `drawApp` MML (5935) — cell width and line height come from the font, not from constants |
| `SetScrollInfo`/`SetWindowPos`/`ShowWindow` | `drawApp` MML (5959–5964) — the paint positions a real child control |
| `InflateRect` | `windowProc` (7791) |

**Not used anywhere:** `RoundRect`, `Chord`, `Pie`, `Arc`, `PolyBezier`, `GradientFill`,
`AlphaBlend`, `StretchBlt`, `TextOutW` (plain), `SetTextAlign`, `CreatePatternBrush`, `CreateHatchBrush`.

## Appendix 3 — Counts

| Metric | Count |
|---|---|
| Visual functions inventoried | **17** |
| — of which draw pixels | 12 (`drawScrollBar`, `drawSubHeading`, `drawKnob`, `drawKeyboardPane`, `drawEnvelopeGraph`, `drawSampleViewPane`, `drawEnvelopePane`, `drawInstrumentPane`, `drawApp`, `drawModulationModal`, `paintWindow`, `drawPane`) |
| — of which are geometry/model only | 3 (`layoutSidebar`, `paneRects`, `rebuildArrangement`) |
| — of which are non-GDI UI | 2 (`windowProc`, `NewSongDlgProc`) |
| **Distinct visual elements described** | **≈ 430.** `drawApp`: §sidebar 2, §title strip 1 (plus the "Cetra" fallback), §transport ribbon 12, §Song tab 27, §instrument/sample pane bodies 5, §sidebar tabs 3, §nothing-loaded 2, §MML 15, §arrangement 23, §divider 2, §notation 24, §transport 4, §reverb bypass 1, §effect rack 5, §help overlay 4 = **130**. Panes/controls: `drawKeyboardPane` 13, `drawSampleViewPane` 23, `drawEnvelopePane` 8, `drawInstrumentPane` 11, `drawEnvelopeGraph` 7, `drawKnob` 6, `drawSubHeading` 1, `drawScrollBar` 2, `drawPane` 4, `drawModulationModal` 13, `NewSongDlgProc` 8, `paintWindow` 1 = **97**. Per-track/per-note elements (arrangement rows, blocks, blips, notes, lanes, gutter cells) are counted once each as an element *family*; with instances they run into the thousands. |
| **RECT/state variables written by a draw function for hit-testing** | **71** (table §C.1), of which **3 are dead** (`originRect`, `instrumentSamplesRect`, `driverMenuShown`) |
| Rectangle arrays | `pianoKeyRect[88]`, `tabRect[5]`, `trackGainRect/trackPanRect/trackMuteRect/trackSoloRect[64]`, `rackRowRect[8]` + `rackRowKind[8]`, `effectLaneRect[8]`, `laneHandleRect[8][64]`, `instrumentFieldRect[3]`, `sampleFieldRect[3]`, `adsrFieldRect[8]` (only 4 used), `songFieldRect[2]`, `driverItemRect[8]`, `modModal.minus/plus[4]` |
| Distinct `RGB` literals | **190** over **324** call sites |
| `CreateFontW` sites | 8 (+7 stock/child-control font uses) |
| Localization keys referenced by the visual code | ≈ 175 distinct keys |
| Hardcoded user-visible English literals | **≈ 95** (of which 25 are drawn by a visual function, ~70 are status-line text set elsewhere and shown in the drawn transport strip) |
| Named layout constants | 32 (table §D.1) |
| Known defects recorded | **21** (§F) |

**Two gaps a follow-up pass must close, stated rather than guessed:**
1. `akseq::view::trackColour()` — the piano-roll note palette. **UNSURE** how many distinct colours it
   returns; the definition is in `akseq/view/piano_roll.*`, outside this file. The note rectangles
   cannot be colour-verified 1:1 until that file is inventoried.
2. `akseq::config::drivers()`, `driverStatusKey()`, `channelAllocationKey()`, `akseq::loc` catalogs and
   `akseq::edit::effectKindName()` supply strings and colours the paint draws. Their **values** were
   not read for this document (only that the keys exist); a localization-completeness pass needs them.
