# 145 — Flat knobs, the user's SVGs installed as icons, the maestro default background, and the modal black-out

Round: 2026-10-24 (night). The user's requests, verbatim:

> "go through every modal and look for black filled panes. Remove the black colour (I don't like them). Also
> redesign the knobs to take their roundness out and keep the track. Remove the black backgrounds of them too
> and their indicator dots. We'll just keep the indicator colour. Also the other day I was assigning SVGs to
> icons, any chance we can install them? I would also like to have the maestro.svg set up as the default
> background."

Follow-ups during the round: *"there are black boxes in the export and black backgrounds behind text in check
boxes"*, *"PReferences is also a big one"*, *"instead of pure black, change the black of the SVG to one of the
lighter blue colours used.. I want it to kinda be low key and subtle"*, *"The maestro SVG should be enlarged
and ONLY shown on the background of when no song is loaded, not all the other tabs please"*, *"place it on the
left side not middle (the words are making it look weird)"*.

State of the round and what is evidenced where. Everything below was verified on `build-ui\ui\akseq-qt.exe`
built from this tree, by looking at the PNGs named here.

## 1. Every modal's black-filled panes are gone

THE CAUSE was one stylesheet interaction, measured: dialogs set `Theme::dialogStyleSheet()`, but a plain
`QWidget` inside a dialog (a QTabWidget page, a QDialogButtonBox child, a list's frame) matched the SHELL's
global rule `QMainWindow, QWidget { background: @window }` (ui/shell.cpp `applyTheme`). `@window` is
`windowBg` = `#0e1015`, i.e. the black panes the user saw. The two biggest were Preferences' whole tab page
(43–57 % of every pixel in the dialog was `#0e1015`) and the Export modal's strip below the format tabs. The
second layer was `dialogStyleSheet()`'s own use of `paneBg` (`#13161d`) for inputs, tables, lists and the
checkbox indicators — near-black fills.

THE FIX is in `ui/theme.cpp` (`Theme::dialogStyleSheet`) plus the dialog-local stylesheets:
- the dialog surface is `panelBg` `#191d25`, cards and tab pages `panelAltBg` `#20252f`, editable fields and
  lists `controlBg` `#2a313f` — no modal surface uses `windowBg` or `paneBg` as a fill any more;
- QTabWidget pages (pane + stacked page widgets) are explicitly the card surface, so they cannot fall through
  to the shell's window background;
- checkbox rows are transparent and the indicator is a control surface (accent when checked);
- the AddEffect list's hard-coded `paneBg` QSS is gone; `ModulationDialog` and `LfoPickerDialog` now apply the
  shared sheet at all (they applied none, so their whole body was `windowBg`);
- the numbered `.arg()` token chain was replaced with NAMED tokens (`@panel`, `@panelAlt`, …). During this
  round the numbering shifted once when a token was dropped, and every later placeholder slid one slot — the
  tab page turned accent blue. The named-token form is the structural fix: a typo leaves a visible `@token`
  rather than a plausible wrong colour. That defect is why "look at the PNG" is the rule.
- spin-box/combobox arrow sub-controls are deliberately left unstyled: styling the button boxes made the
  stylesheet engine stop drawing the arrows (measured), so QWindowsStyle draws them from the field's derived
  palette — visible arrows on a controlBg plate, no black tiles.

MEASURED before → after (near-black = every channel ≤ 14, whole PNG): Preferences Hardware `windowBg`
43.14 % → 0.04 %, `paneBg` 23.79 % → 0.00 %; Preferences Interface 57.45 % → 0.03 %, 11.97 % → 0.00 %; Export
SPC `windowBg` 3.31 % → 0.03 %, `paneBg` 7.55 % → 0.00 %; Export FF7 5.67 % → 0.03 %, 7.16 % → 0.00 %.
All four Preferences tabs and all three Export tabs were photographed and looked at. The residual 0.01–0.04 %
is the 1-pixel native bevel on the stepper arrows, not a filled pane.

## 2. The knobs are flat

`ui/knob.cpp`'s `paintKnobFace` now draws ONLY the unfilled track arc and the value arc in the caller's
indicator colour. The raised circular body (a `panelAltBg` disc, which read near-black on the track rows) and
the pointer line ("indicator dots") are gone; `Knob::setBodyVisible` was removed with its two call sites
(instrument strips, effect-rack ADSR), because there is no body left to switch off. The value text stays inside
the control. Verified by screenshot: the arrangement's per-track pan pots now read as a grey ring with a blue
value arc, and none of them paints a background.

## 3. The assigned SVGs are installed as icons

The user's `tools/icon_workbench` assignments are now the application's icons. Build: the root `CMakeLists`
globs `tools/icon_workbench/svg/*.svg` (`CONFIGURE_DEPENDS`, so a new assignment needs only a rebuild) and
`qt6_add_resources` embeds them at `:/icons/<id>.svg` in BOTH `akseq-qt` and the MCP gate that compiles the
shell's sources; `Qt6::Svg` is linked and `Qt6Svg.dll` ships beside the exe. `ui/svg_icons.cpp` renders them
through `QSvgRenderer` with `currentColor` (and hard-coded black / absent root fill) mapped to the runtime
theme colour, cached per id/colour/size/dpr. `ui/icons.cpp`, `ui/piano_roll_view.cpp` (tool glyphs and the
three custom cursors) and `ui/cakewalk_zoom_widget.cpp` ask for an SVG first and keep the code-drawn glyph as
the fallback; the four frameless-window buttons in `ui/shell.cpp` likewise.

THE DATA PROBLEM, found and repaired rather than installed blind: the workbench never reset `_user_edited`
after an automatic store, and `_on_select` left the previous icon's text in the editor. After the user's first
paste (2026-10-21), merely clicking another icon auto-stored the SAME SVG into it — 13 files are byte-identical
copies of an earlier one (MD5 + mtime order in the round's evidence). Installing those would have put one
glyph on seven buttons. The fix is in `tools/icon_workbench/icon_workbench.py`; the 13 polluted copies were
moved to `tools/icon_workbench/svg/_leaked/` (kept for recovery, no longer embedded because the glob is
non-recursive). The 17 genuine assignments are: `sidebar.song_list`, `sidebar.info`, `sidebar.instruments`,
`sidebar.samples`, `file.new`, `file.open`, `file.save`, `file.export`, `chip`, `cursor.pencil`,
`cursor.scissors`, `cursor.stopsign`, `glyph.window.minimize/.maximize/.restore/.close`, `glyph.zoom.plus`.
The rest keep their painted glyphs until the user assigns them; a re-assignment in the workbench plus a
rebuild installs itself with no code change.

Headless proof, printed by `--selftest-ui`:
`svg assets: renderer=QSvgRenderer embedded=17 assigned=17 missing=0 unrenderable=0 leaked=no PASS: the
user's assigned SVGs are embedded and render` (it also checks each embedded icon has ink, so a file that
fails to parse fails).

## 4. maestro.svg is the no-song background

`ui/maestro.svg`'s traced artwork keeps its geometry; its `#000000` fill was changed to `#74aefa`, the
palette's light accent blue, and the app paints it at 7.5 % opacity as the no-song body's watermark — the only
surface that shows it (the user's explicit correction). It is scaled to 1.18 × the body height, bled 6 % past
the left edge and vertically centred, so the centred "no song is loaded" sentences read beside it. Implemented
as `EmptyStatePage` (ui/shell.cpp) + `paintSvgBackgroundLeft` (ui/svg_icons.cpp). The notation pane briefly
carried the same watermark and the user asked for it to be removed; `grep paintSvgBackground
ui/piano_roll_view.cpp` returns nothing.

## Follow-ups after the first commit (same night)

Two further user instructions landed after the round above was committed:

- **A Snap icon for the transport.** The user supplied an SVG ("Change the snap icon to this SVG (save it in
  our svg folder)"). It is stored as `tools/icon_workbench/svg/transport.snap.svg` and therefore installs the
  same way as every other assignment — `transportIcon(TransportIcon::Snap)` already asks for
  `transport.snap`, the CMake glob picks the file up on the next configure, and the loader recolours its
  `#000000` root fill to the theme colour. Verified by cropping the transport ribbon out of a screenshot of
  the rebuilt binary.
- **The sidebar disappears when no song is loaded.** The user: *"make the sidebar disappear when no song is
  loaded."* This supersedes the older "the rail is always visible" convention (AGENTS.md §8 now records the
  new rule). `MainWindow::updateLoadedState` hides the rail together with the tabs, so the no-song body — with
  its left-anchored maestro background — fills the whole width; loading a song brings the rail back with
  every tab. The `--selftest-ui` no-song and tab-loop checks were updated to assert the new policy (rail
  hidden with no song, visible with a song) rather than the old one, and that is the check that would fail if
  the rail were shown again with no song.

## Verification bar for this round

- full build `exit 0`, `ui/` at `/W4 /WX` with zero warnings;
- `--selftest-ui` PASS including the SVG-asset line above, `--ui-strings` en/ja resolve;
- `ctest` and `tools/selftests_all.ps1` run on the final tree; results recorded in the commit body;
- the modal/knob/background screenshots named above live under `scratch/verify/` (untracked, like the rest of
  the scratch evidence).
