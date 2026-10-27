# 151 — The sidebar view icons (Score, Sequencer, Tracker, MML) and a white selected tab

Round: `deepseek-flash:lead`, 2026-10-26. One user request with three messages:

1. "Let's update some of the sidebar icons. We have a score view, please set this as the icon but set the colours
   to match the icons we have." — plus one supplied SVG each for the Sequencer, Tracker and MML views, and
   "Remember that they all need to be saved as SVGs in our svg folder."
2. "and while you're working on it maybe change the active SVG to pure white when that tab is in view, the blue
   washes out the grey"
3. "remember to make the clef symbol the same colour as the bars"

## 1. The four SVGs

New files, saved where every other assignment lives — `tools/icon_workbench/svg/` (the "our svg folder" the
user means; the root `CMakeLists.txt` globs it with `CONFIGURE_DEPENDS` and `qt6_add_resources` embeds each file
at `:/icons/<id>.svg`):

| File | Rail id | Supplied artwork | Before this round |
|---|---|---|---|
| `sidebar.score.svg` | `sidebar.score` | a ruled page with a treble clef | mapped in `ui/icons.cpp`, **no file** — painted glyph |
| `sidebar.sequencer.svg` | `sidebar.sequencer` | rounded frame with three rows | mapped, **no file** — painted glyph |
| `sidebar.tracker.svg` | `sidebar.tracker` | three vertical columns | **not mapped at all** — `nullptr`, painted only |
| `sidebar.mml.svg` | `sidebar.mml` | four left-aligned text rules | mapped, **no file** — painted glyph |

So Score, Sequencer and MML installed by dropping the files in (their ids already existed in
`sidebarSvgId`); the Tracker needed the one code change: `ui/icons.cpp` now returns `"sidebar.tracker"`
instead of `nullptr`. `Sustain` is the only rail glyph still painted.

## 2. The colour conversion ("match the icons we have", "clef same colour as the bars")

The installed format is a single `currentColor` token; `ui/svg_icons.cpp` substitutes the runtime theme colour
(dim grey while idle, the selection colour while the tab is active) and caches per id/colour/size/dpr. The
supplied files carried their own colours — `#8899A6` (page) and `#31373D` (clef) for the Score twemoji,
`#000000` strokes for the other three — which would have been left untouched by the recolour and rendered as
grey/black on a `#11141a` rail.

Every fill and stroke therefore became `currentColor`, and the root keeps `fill="none"` (the loader only injects
a root fill when the document has none, so the stroke-only glyphs stay stroke-only). The Score artwork is
inherently two-tone (a grey ruled page behind a darker clef); the user's third message settles how to flatten
it: **the clef and the bars are the same colour**, so both paths are full-opacity `currentColor` — no dimmed
second tone, no per-element opacity. Tracker's supplied `stroke-width="1.5"` was kept as supplied (the other
three are 2); only colour was normalised, which is what was asked.

## 3. The selected tab is pure white, not accent blue

`ui/theme.h`/`ui/theme.cpp` gain `Theme::railIconActive = QColor(255, 255, 255)` — a Theme field rather than a
literal in the paint code, because the project rule is one Theme and no colour literals outside `theme.cpp`.
`MainWindow::applyRailIcons` (ui/shell.cpp) now asks for `railIconActive` when `i == railIndex_` and keeps
`textDim` otherwise.

Why: the rail background is `kSidebar` = `#11141a`, and `accentHover` = `#74aefa` is a blue whose hue sits close
to the rail's own blue-grey. At 21px a 1.5–2px stroke in that blue reads as "slightly brighter grey-blue", not as
selected; the user's words are "the blue washes out the grey". White is the brightest value the rail can carry
and cannot be confused with the idle state. The accent blue is unchanged everywhere else (text, selection fills,
the active button styling). `onRailChanged` already calls `applyRailIcons`, so switching tabs recolours the
outgoing and incoming glyph immediately.

## 4. The `--selftest-ui` SVG assertion now covers the new ids

The check at `ui/shell.cpp` (the `svg assets:` line) holds a list of expected assignments; every entry must be
embedded AND render at least one non-transparent pixel through the same `QSvgRenderer` the app uses. It grew
from 18 to 22 ids with `sidebar.score/sequencer/tracker/mml`, so a missing or unparsable one of the four now
fails the selftest instead of being silently replaced by the painted fallback.

## 5. What was looked at

Contact sheet (`scratch/verify/svg-icons/preview-final.png`, untracked): the four glyphs recoloured in the two
rail colours at 21px and 42px, beside the installed Lucide glyphs and the old painted reference PNGs. Then the
built app itself: `scratch/verify/svg-icons/rail-sheet.png` (the rail from five `--rail` screenshot runs) and
`icons-zoom.png` (every rail button at 6x nearest, from the Score-active and MML-active runs). Judgement at
21px:

- **Score** — the densest of the four; the ruled page and clef both read, and the selected state is pure white
  on the active tab's accent plate (the idle state is `textDim` grey, like the other seven).
- **Sequencer** — reads as rows in a frame. Worth knowing: its silhouette is very close to the Lucide rows-3
  glyph already installed for **Song List**, so those two rail entries now look alike. It is the artwork the
  user chose for the Sequencer, so it was not substituted; flagged here so the duplication is a decision rather
  than a surprise.
- **Tracker** — three columns; crisper than the painted pattern grid it replaces.
- **MML** — four rules; reads as text, which is the point of the tab.

The active plate behind the selected glyph is the existing checked-button styling (`accent`); it was not
touched. Only the glyph colour changed, from `accentHover` (blue on blue) to white.

## 6. Verification

BINARY: `build-ui\ui\akseq-qt.exe`, written 2026-10-26 19:45:15 by `devbuild.ps1 -Target akseq-qt` after the last
source edit; every screenshot and selftest below is that binary. The tree's one build tree is `build-ui`; the
user's `dist\8Cetra\8Cetra.exe` gets the change at the next package.

- build: `pwsh -NoProfile -File tools\devbuild.ps1 -Target gate_mcp_transport` → "build finished in 33.4s,
  exit 0", then `-Target akseq-qt` → "build finished in 1.0s, exit 0" (the link waited for a running dev-build
  instance to close). Both compile `ui/` at the project's zero-warning `/W4 /WX` bar.
- `--selftest-ui` (exit 0, tail `ui self-test: PASS`), the asset line:
  `svg assets: renderer=QSvgRenderer embedded=30 assigned=22 missing=0 unrenderable=0 leaked=no PASS: the user's
  assigned SVGs are embedded and render`
  (`assigned=22` is the expected list — 18 from before plus these four; each is checked to be embedded and to
  render ink, so a missing or unparsable new file fails this line rather than silently falling back to the
  painted glyph).
- `ctest -R gate_mcp_transport`: 1/1 passed in 6.01 s (it compiles and drives the real `MainWindow`).
- full suite: `pwsh -NoProfile -File tools\devbuild.ps1 -All` → "build finished in 6.1s, exit 0", then
  `-Test "." -TestOnly` → **187/187 tests passed, 0 failed** in 407.44 s. (The tree also carries another
  agent's in-flight Score work at the time of the run; my changes are the icon assets, the Tracker id and the
  rail colour, none of which a core test reads.)
- `--ui-strings` → `ui strings: 261 of 261 resolved PASS` in both `--locale en` and `--locale ja`, exit 0.
- `pwsh -NoProfile -File tools\selftests_all.ps1` → **16 run, 0 failed, 0 skipped**, including
  `selftest-ui` PASS on the rebuilt binary.
- screenshots: `rail-{songlist,score,sequencer,tracker,mml}.png` (full window, `--rail` selecting each tab),
  `rail-sheet.png` and `icons-zoom.png` as described above. All five runs exit 0.
- The check's falsifiability: with a missing `sidebar.score.svg` the embedded id list no longer contains it and
  the selftest line reports `missing=1 … FAIL`; the painted glyph would still draw in the app, so the rail
  screenshot alone cannot catch it — the selftest is the check that can. And the white-active change is only
  visible in the screenshot: no headless line reads an icon's colour.

## 7. Deliberately not done

- **Workbench catalog rows are missing for `sidebar.score` and `sidebar.tracker`** in
  `tools/icon_workbench/icon_workbench.py` (Sequencer and MML already have catalog items, with `reference/`
  PNGs generated from the old painted glyphs). The store installs by filename, so editing the file by hand —
  or pasting it through the workbench under its id — installs it on the next build either way. Adding the two
  catalog items would let them be re-edited in the workbench GUI but needs `icon_dump` reference PNGs
  regenerated (and those PNGs are tracked, so that is its own change). Not part of this request. Note also that
  the workbench GUI itself needs its `svg_render.exe` helper built first (`tools/icon_workbench/CMakeLists.txt`;
  the 2026-10-25 audit deleted `tools/icon_workbench/build/`).
- docs/145's "17 genuine assignments" list is now 21; that document is the 2026-10-24 round record and is left
  as written, with this document as the current state.
