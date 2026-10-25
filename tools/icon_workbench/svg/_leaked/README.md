# Quarantined workbench SVGs — NOT the user's assignments

These files are byte-identical duplicates of a DIFFERENT icon's stored SVG, caused by a real bug in
`tools/icon_workbench/icon_workbench.py`:

* `_user_edited` was never reset after a successful store, and
* `_on_select` left the previous icon's text in the editor when the newly selected icon had no stored file.

So after one paste, simply clicking through other icons made the automatic store in `render_candidate()`
stamp the SAME SVG into every icon clicked. The user's 2026-10-21 assignment session (mtimes 22:14–22:32)
was hit by it. The files were MOVED here, not deleted: the CMake glob over `tools/icon_workbench/svg/*.svg`
is non-recursive, so nothing in this directory is embedded into `akseq-qt.exe`. Moving one back would
re-install a wrong glyph.

The bug is fixed in `icon_workbench.py` (`editor_text_on_select` / `may_auto_store` and the `_on_select` /
`render_candidate` reset), and `--selftest` pins it.

| File here | md5 prefix | duplicate of |
|---|---|---|
| sidebar.sequencer.svg | 610CA398 | sidebar.instruments.svg |
| sidebar.mml.svg | 610CA398 | sidebar.instruments.svg |
| sidebar.gear.svg | B7287F86 | sidebar.samples.svg |
| transport.rewind.svg | B7287F86 | sidebar.samples.svg |
| transport.play.svg | B7287F86 | sidebar.samples.svg |
| transport.stop.svg | B7287F86 | sidebar.samples.svg |
| transport.loop.svg | B7287F86 | sidebar.samples.svg |
| transport.snap.svg | B7287F86 | sidebar.samples.svg |
| tool.pencil.svg | ADD4FF9F | chip.svg |
| tool.select.svg | ADD4FF9F | chip.svg |
| tool.move.svg | ADD4FF9F | chip.svg |
| tool.delete.svg | ADD4FF9F | chip.svg |
| glyph.placeholder.svg | A8764D9B | glyph.zoom.plus.svg |
| glyph.window.svg | C59F0875 | cursor.stopsign.svg |
