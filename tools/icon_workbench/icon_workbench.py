#!/usr/bin/env python3
"""8Cetra icon replacement workbench.

Every icon 8Cetra shows is drawn in code — ui/icons.cpp (sidebar, transport, file, chip glyphs),
ui/piano_roll_view.cpp (tool buttons and the three custom cursors) and ui/shell.cpp (the text
window-control glyphs). This workbench is the catalog for replacing them with SVGs:

  * the left tree lists every glyph, grouped by family, with where it is drawn and which colours
    the shell passes it;
  * the reference panes show the current glyph rendered by the REAL product code — icon_dump.exe
    links ui/icons.cpp itself, so the reference cannot drift from the app;
  * the "Your SVG" pane renders pasted SVG through svg_render.exe, which uses QSvgRenderer — the
    same rendering a Qt app performs for SVG icons — at the glyph's exact size, at 8x for
    inspection, and across a strip of sizes so you can check it survives being small.

Setup (once):

    cmake -S tools/icon_workbench -B tools/icon_workbench/build -G Ninja ^
          -DCMAKE_PREFIX_PATH=C:/Qt/6.12.0/win64_msvc2022_64
    cmake --build tools/icon_workbench/build
    python tools/icon_workbench/icon_workbench.py            # (from the repo root)

    python tools/icon_workbench/icon_workbench.py --selftest # headless check
    python tools/icon_workbench/icon_workbench.py --screenshot out.png

Replacement notes: the icons take a theme colour at runtime, so author with `currentColor` and
use the colour box to preview other theme values. Every valid paste is stored to
tools/icon_workbench/svg/<icon-id>.svg (the tree marks those with a check); stored files keep
`currentColor` because colour is applied at runtime. Qt6's Svg module is installed in the kit but
not yet linked — see ui/CMakeLists.txt:6; linking Qt6::Svg is the whole build-system change.
"""

from __future__ import annotations

import argparse
import hashlib
import subprocess
import sys
from pathlib import Path

from PIL import Image, ImageDraw, ImageGrab, ImageTk
import tkinter as tk
from tkinter import filedialog, messagebox, ttk

HERE = Path(__file__).resolve().parent
REF_DIR = HERE / "reference"
SVG_DIR = HERE / "svg"  # pasted replacements are stored here, one <icon-id>.svg per glyph
BUILD_DIR = HERE / "build"
SVG_EXE = BUILD_DIR / "svg_render.exe"

DARK_BG = "#23262e"
DARK_PANEL = "#2a2e38"
DARK_TEXT = "#e2e8f2"
DARK_DIM = "#96a1b4"
DARK_ACCENT = "#74aefa"

THEME_COLOURS = {
    "textPrimary #e2e8f2": "#e2e8f2",
    "textDim #96a1b4": "#96a1b4",
    "textFaint #606a7e": "#606a7e",
    "accent #5894e8": "#5894e8",
    "accentHover #74aefa": "#74aefa",
    "soloed #e2b060": "#e2b060",
    "transportPlay #2eb85c": "#2eb85c",
    "transportStop #5894e8": "#5894e8",
    "transportReverb #e68a2e": "#e68a2e",
    "warning #e07660": "#e07660",
    "white": "#ffffff",
    "black": "#000000",
}

STARTER_SVG = """<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 24 24" width="24" height="24">
  <path fill="currentColor" d="M12 3 L21 12 L12 21 L3 12 Z"/>
</svg>"""


# ---------------------------------------------------------------------------------------------
# The catalog. ids match the PNGs in reference/ written by icon_dump.
# ---------------------------------------------------------------------------------------------


def _item(id: str, label: str, size: int, refs, where, notes: str = "") -> dict:
    return {"id": id, "label": label, "size": size, "refs": refs, "where": where, "notes": notes}


FAMILIES = [
    {
        "name": "READ ME",
        "source": "",
        "items": [
            _item(
                "readme",
                "Start here",
                0,
                [],
                [],
                "Every glyph in 8Cetra is drawn in code — there are no icon files in the tree. "
                "ui/icons.h:1-9 records why: the glyphs take the theme's colour at runtime, there is "
                "no asset pipeline, and there are no binary blobs. This workbench shows each glyph "
                "exactly as the app renders it (left tree), so a replacement SVG can be pasted at "
                "the right and compared at the same sizes.\n\n"
                "To replace one: author SVG with fill='currentColor', paste it in (right-click "
                "paste works), check the size strip. Every valid paste is stored automatically to "
                "tools/icon_workbench/svg/<icon>.svg — 'Store now' (Ctrl+S) does it immediately, and "
                "the tree marks stored icons with a check. Stored files keep currentColor: colour "
                "is applied at runtime by the app. The app-side change is linking Qt6::Svg (present "
                "in the kit at C:/Qt/6.12.0, not yet requested in ui/CMakeLists.txt:6) and swapping "
                "the QPainter body for an SVG load; windeployqt then ships Qt6Svg.dll + qsvgicon.dll "
                "+ qsvg.dll automatically.",
            )
        ],
    },
    {
        "name": "Sidebar rail",
        "source": "ui/icons.cpp sidebarIcon() — 18px in a 20px rail button",
        "items": [
            _item(
                "sidebar.song_list",
                "Song list",
                18,
                [("idle — textDim", "sidebar.song_list.dim"), ("active — accentHover", "sidebar.song_list.active")],
                ["ui/shell.cpp:691 — rail tab, dim idle / accentHover active"],
                ["Three bullets + bars. First tab in kRail (ui/shell.cpp:625)."],
            ),
            _item(
                "sidebar.info",
                "Info",
                18,
                [("idle — textDim", "sidebar.info.dim"), ("active — accentHover", "sidebar.info.active")],
                ["ui/shell.cpp:691 — rail tab"],
                ["Circle with an 'i'."],
            ),
            _item(
                "sidebar.instruments",
                "Instruments",
                18,
                [("idle — textDim", "sidebar.instruments.dim"), ("active — accentHover", "sidebar.instruments.active")],
                ["ui/shell.cpp:691 — rail tab"],
                ["Piano key; white-key gaps are CompositionMode_Clear cutouts."],
            ),
            _item(
                "sidebar.sequencer",
                "Sequencer",
                18,
                [("idle — textDim", "sidebar.sequencer.dim"), ("active — accentHover", "sidebar.sequencer.active")],
                ["ui/shell.cpp:691 — rail tab"],
                ["Note blocks on a grid + a playhead rule."],
            ),
            _item(
                "sidebar.mml",
                "MML editor",
                18,
                [("idle — textDim", "sidebar.mml.dim"), ("active — accentHover", "sidebar.mml.active")],
                ["ui/shell.cpp:691 — rail tab"],
                ["Three faint rules + a bright caret."],
            ),
            _item(
                "sidebar.samples",
                "Samples",
                18,
                [("idle — textDim", "sidebar.samples.dim"),
                 ("active — accentHover", "sidebar.samples.active"),
                 ("ARAM pane — accent, 12px", "sidebar.samples.accent12")],
                ["ui/shell.cpp:691 — rail tab",
                 "ui/aram_pane.cpp:126 — ARAM readout, accent at 12px"],
                ["Waveform bars with a sine envelope."],
            ),
            _item(
                "sidebar.gear",
                "Gear (preferences)",
                18,
                [("idle — textDim", "sidebar.gear.dim"), ("active — accentHover", "sidebar.gear.active")],
                ["ui/shell.cpp:676 — pinned to the rail bottom, always visible"],
                ["8 teeth + cleared bore. NOT part of kRail — railIndex -1."],
            ),
        ],
    },
    {
        "name": "Transport",
        "source": "ui/icons.cpp transportIcon() via TransportButton (ui/transport_button.h:130), drawn at up to 18px",
        "items": [
            _item(
                "transport.rewind",
                "Rewind to start",
                18,
                [("base — textPrimary", "transport.rewind")],
                ["ui/shell.cpp:1601 — transport bar, textPrimary"],
                ["Bar + one chevron. Original glyphs: the family's rules are documented at ui/icons.h:40-51."],
            ),
            _item(
                "transport.play",
                "Play",
                18,
                [("base — transportPlay", "transport.play")],
                ["ui/shell.cpp:1607 — transportPlay green base",
                 "ui/shell.cpp:1843 — becomes Pause while playing"],
                ["Rounded triangle."],
            ),
            _item(
                "transport.pause",
                "Pause",
                18,
                [("base — transportPlay", "transport.pause"),
                 ("engaged glyph — controlBg", "transport.play.engaged")],
                ["ui/shell.cpp:1843 — shown while playing, with the glyph drawn in controlBg "
                 "(the engaged button's background colour)"],
                ["ONE wide bar with notches, not two bars."],
            ),
            _item(
                "transport.stop",
                "Stop",
                18,
                [("base — transportStop", "transport.stop")],
                ["ui/shell.cpp:1614 — transportStop blue base",
                 "ui/song_list_pane.cpp:170 — preview stop uses the same colour"],
                ["Rounded SQUARE — a circle would read as record (ui/icons.cpp drawStop)."],
            ),
            _item(
                "transport.loop",
                "Loop",
                18,
                [("on (solid head)", "transport.loop.on"), ("off (no head)", "transport.loop.off")],
                ["ui/shell.cpp:1622 — transportLoop green base, Active when on"],
                ["Arc + arrowhead; `on` draws the head solid."],
            ),
            _item(
                "transport.snap",
                "Snap",
                18,
                [("on (thick bar)", "transport.snap.on"), ("off (thin bar)", "transport.snap.off")],
                ["ui/shell.cpp:1641 — textPrimary base"],
                ["Ruler ticks + a bar whose thickness is the engaged state."],
            ),
            _item(
                "transport.reverb",
                "Reverb",
                18,
                [("on — transportReverb", "transport.reverb.on"), ("off — transportReverb", "transport.reverb.off")],
                ["ui/shell.cpp:1631 — transportReverb orange; Alt colour transportReverbSolo #b05814",
                 "ui/aram_pane.cpp:133 — ARAM echo readout, soloed #e2b060 at 12px"],
                ["Source dot + three reflection arcs."],
            ),
        ],
    },
    {
        "name": "File pane",
        "source": "ui/icons.cpp fileIcon() — shell.cpp:1005 draws at 18px (enum default 16)",
        "items": [
            _item(
                "file.new",
                "New",
                18,
                [("base — textPrimary", "file.new")],
                ["ui/shell.cpp:1005 — File pane button"],
                ["Blank page, folded corner. The fold is the family's constant."],
            ),
            _item(
                "file.open",
                "Open",
                18,
                [("base — textPrimary", "file.open")],
                ["ui/shell.cpp:1005 — File pane button"],
                ["Page + arrow ENTERING from the left."],
            ),
            _item(
                "file.save",
                "Save",
                18,
                [("base — textPrimary", "file.save")],
                ["ui/shell.cpp:1005 — File pane button"],
                ["Page + filled bar across the foot."],
            ),
            _item(
                "file.export",
                "Export",
                18,
                [("base — textPrimary", "file.export")],
                ["ui/shell.cpp:1005 — File pane button"],
                ["Page + arrow LEAVING to the right — Open mirrored."],
            ),
        ],
    },
    {
        "name": "Opcode chip",
        "source": "ui/icons.cpp chipIcon() — 12px in the ARAM pane",
        "items": [
            _item(
                "chip",
                "Chip (opcodes)",
                12,
                [("accentHover", "chip.accentHover"), ("textFaint", "chip.faint")],
                ["ui/aram_pane.cpp:127 — opcode readout, accentHover",
                 "ui/aram_pane.cpp:132 — driver readout, textFaint"],
                ["IC package with pins on all four edges."],
            ),
        ],
    },
    {
        "name": "Piano-roll tools",
        "source": "ui/piano_roll_view.cpp:150-200 ToolPopupWidget — 32px pixmaps shown at 28px",
        "items": [
            _item(
                "tool.pencil",
                "Pencil (draw)",
                32,
                [("popup glyph", "tool.pencil")],
                ["ui/piano_roll_view.cpp:152 — Draw tool button in the tool popup"],
                ["Yellow body, black tip — the cursor is a separate, richer drawing."],
            ),
            _item(
                "tool.select",
                "Select",
                32,
                [("popup glyph", "tool.select")],
                ["ui/piano_roll_view.cpp:160 — Select tool button"],
                ["Arrow outline in white over accent fill."],
            ),
            _item(
                "tool.move",
                "Move",
                32,
                [("popup glyph", "tool.move")],
                ["ui/piano_roll_view.cpp:166 — Move tool button"],
                ["Cross: accentHover 2.5px with a white 1.2px core."],
            ),
            _item(
                "tool.delete",
                "Delete",
                32,
                [("popup glyph", "tool.delete")],
                ["ui/piano_roll_view.cpp:173 — Delete tool button"],
                ["Red translucent square + a slash and stem — reads as 'strike the note'."],
            ),
        ],
    },
    {
        "name": "Custom cursors",
        "source": "ui/piano_roll_view.cpp:42-132 — 24x24 painted pixmaps wrapped in QCursor",
        "items": [
            _item(
                "cursor.pencil",
                "Pencil cursor",
                24,
                [("hotspot (0,0)", "cursor.pencil")],
                ["ui/piano_roll_view.cpp:1868 — Pencil tool over empty grid",
                 "ui/piano_roll_view.cpp:1831 — Pencil tool before layout exists"],
                ["Tip coloured dark; wood, yellow body, ferrule, pink eraser."],
            ),
            _item(
                "cursor.scissors",
                "Scissors cursor",
                24,
                [("hotspot (2,2)", "cursor.scissors")],
                ["ui/piano_roll_view.cpp:1825 — Alt+hover over a note (split)"],
                ["Crossing blades, white cores, two finger loops, brass pivot."],
            ),
            _item(
                "cursor.stopsign",
                "Stop-sign cursor",
                24,
                [("hotspot (12,12)", "cursor.stopsign")],
                ["ui/piano_roll_view.cpp:1820 — the dead area before the song starts"],
                ["Red circle + slash, 40-alpha fill."],
            ),
        ],
    },
    {
        "name": "Window glyphs (text)",
        "source": "ui/shell.cpp:320,343 — characters from the UI font, NOT drawings",
        "items": [
            _item(
                "glyph.window.minimize",
                "Minimise (U+2212)",
                32,
                [("minimise U+2212", "glyph.window.minimize")],
                ["ui/shell.cpp:320 — the frameless window's minimise control"],
                ["One of the four window controls; a replacement family should stay uniform."],
            ),
            _item(
                "glyph.window.maximize",
                "Maximise (U+25A1)",
                32,
                [("maximise U+25A1", "glyph.window.maximize")],
                ["ui/shell.cpp:320 — the frameless window's maximise control"],
                [],
            ),
            _item(
                "glyph.window.restore",
                "Restore (U+2750)",
                32,
                [("restore U+2750", "glyph.window.restore")],
                ["ui/shell.cpp:343 — swaps in while the window is maximised"],
                [],
            ),
            _item(
                "glyph.window.close",
                "Close (U+2715)",
                32,
                [("close U+2715", "glyph.window.close")],
                ["ui/shell.cpp:320 — hovers its text on the warning colour"],
                [],
            ),
        ],
    },
    {
        "name": "Misc glyphs",
        "source": "scattered — see each item",
        "items": [
            _item(
                "glyph.zoom.plus",
                "Zoom +",
                16,
                [("plus", "glyph.zoom.plus")],
                ["ui/cakewalk_zoom_widget.cpp:68,93 — drawn with drawText, widget font"],
                [],
            ),
            _item(
                "glyph.zoom.minus",
                "Zoom −",
                16,
                [("minus U+2212", "glyph.zoom.minus")],
                ["ui/cakewalk_zoom_widget.cpp:67,92 — drawn with drawText, widget font"],
                [],
            ),
            _item(
                "glyph.placeholder",
                "Position display placeholder",
                32,
                [("em dash", "glyph.placeholder.emdash")],
                ["ui/shell.cpp:1530 — drawn when the position readout has no valid position"],
                [],
            ),
        ],
    },
    {
        "name": "System cursors (Qt shapes)",
        "source": "no pixmaps — Qt::CursorShape enum values, counted in ui/",
        "items": [
            _item("sys.pointinghand", "PointingHand", 0, [],
                  ["17 uses: io_dialogs, song lists, instrument panel, LFO picker, piano-roll keys, "
                   "dialog chrome, shell"],
                  ["The link/hand shape. Replace with a custom QCursor only with a reason."]),
            _item("sys.sizehor", "SizeHor", 0, [],
                  ["5x piano roll note edges; 2x effect-rack draggers"],
                  []),
            _item("sys.sizever", "SizeVer", 0, [],
                  ["4x piano roll shift-drag; knob.cpp:69; envelope_pane.cpp:156 overrides to Arrow"],
                  []),
            _item("sys.sizeall", "SizeAll", 0, [], ["4x piano roll note body (move)"], []),
            _item("sys.splith", "SplitH", 0, [], ["3x arrangement_view region edges"], []),
            _item("sys.cross", "Cross", 0, [], ["2x piano roll Delete tool over notes/grid"], []),
            _item("sys.arrow", "Arrow", 0, [], ["the default everywhere else"], []),
        ],
    },
]


# ---------------------------------------------------------------------------------------------
# Rendering helpers
# ---------------------------------------------------------------------------------------------


class SvgError(Exception):
    pass


class SvgRenderer:
    """Renders pasted SVG through svg_render.exe (QSvgRenderer), cached by content+size."""

    def __init__(self) -> None:
        # Next to the tool, not in %TEMP%: the cache stays with the checkout, and some machines'
        # security policies block freshly-built exes from writing into user-profile folders.
        self.cache_dir = HERE / "cache"
        self.cache_dir.mkdir(exist_ok=True)
        self.available = SVG_EXE.exists()

    def render(self, svg_text: str, size: int) -> Image.Image:
        if not self.available:
            raise SvgError(
                f"svg_render.exe not found at {SVG_EXE} — build the workbench helpers first "
                "(see the header of this file)."
            )
        key = hashlib.md5((svg_text + f"|{size}").encode("utf-8")).hexdigest()[:20]
        out = self.cache_dir / f"{key}.png"
        if not out.exists():
            src = self.cache_dir / f"{key}.svg"
            src.write_text(svg_text, encoding="utf-8")
            proc = subprocess.run(
                [str(SVG_EXE), str(out), str(size), str(src)],
                capture_output=True,
                text=True,
                creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0),
            )
            if proc.returncode == 3:
                raise SvgError("QSvgRenderer says the SVG is invalid — check the XML and viewBox.")
            if proc.returncode != 0 or not out.exists():
                raise SvgError(proc.stderr.strip() or f"svg_render failed (exit {proc.returncode})")
        return Image.open(out).convert("RGBA")


def checker(w: int, h: int, cell: int = 6) -> Image.Image:
    img = Image.new("RGB", (w, h), "#262a33")
    d = ImageDraw.Draw(img)
    for y in range(0, h, cell):
        for x in range(0, w, cell):
            if (x // cell + y // cell) % 2 == 0:
                d.rectangle([x, y, x + cell - 1, y + cell - 1], fill="#2e333f")
    return img


def tile(glyph: Image.Image, zoom: int, pad: int = 10) -> Image.Image:
    """A checkerboard tile with the glyph composited at `zoom` (nearest-neighbour)."""
    w, h = glyph.width * zoom, glyph.height * zoom
    if zoom > 1:
        glyph = glyph.resize((w, h), Image.NEAREST)
    img = checker(w + pad * 2, h + pad * 2)
    img.paste(glyph, (pad, pad), glyph)
    return img


def ref_png(png_id: str) -> Image.Image:
    return Image.open(REF_DIR / f"{png_id}.png").convert("RGBA")


# ---------------------------------------------------------------------------------------------
# The auto-store rule — ONE place, and a selftest that pins it
# ---------------------------------------------------------------------------------------------
#
# THE BUG THIS CODE EXISTS FOR (the user's 2026-10-21 assignment session, mtimes 22:14-22:32). The
# workbench stores every valid paste automatically, because the whole workflow is "paste an SVG and it
# is in". Two lines made that dangerous:
#
#   * `_user_edited` was set True by a paste and NEVER reset after the store, and
#   * `_on_select` loaded a stored file but left the PREVIOUS icon's editor text in place when the
#     newly selected icon had no stored file.
#
# So after one paste, clicking the next icon called `render_candidate()` with `_user_edited` still
# True and the previous icon's SVG still in the box — and the automatic store wrote that same SVG
# into the newly selected icon. Click through ten icons and the first SVG is stamped into all ten.
# The evidence is 14 stored files that are byte-identical to an earlier one (quarantined in
# svg/_leaked/ with hash proof): sidebar.sequencer/mml = sidebar.instruments, transport.* and
# sidebar.gear = sidebar.samples, tool.* = chip, glyph.placeholder = glyph.zoom.plus,
# glyph.window = cursor.stopsign.
#
# THE RULE, as two pure functions so `--selftest` can prove it without a Tk window:
#   * selecting an icon shows ITS stored file, or the starter when it has none — never the old text;
#   * the automatic store fires only for content the user contributed to THIS icon.


def editor_text_on_select(stored_text: str | None) -> str:
    """What `_on_select` puts in the editor: the icon's stored replacement, or the starter SVG.

    `None` means the icon has no stored file. It must NOT mean "leave whatever was in the box": that
    is the click-through leak (the previous icon's SVG then auto-stores into this one)."""
    return STARTER_SVG if stored_text is None else stored_text


def may_auto_store(user_edited: bool, edited_id: str | None, current_id: str) -> bool:
    """Whether `render_candidate()` may store the editor's text for the CURRENT icon.

    Both halves are required: the text must be user-contributed (`user_edited`), and it must have been
    contributed to the icon that is selected now (`edited_id == current_id`). The second half is what
    the 2026-10-21 bug was missing — a click moves the selection without clearing the first."""
    return bool(user_edited) and edited_id is not None and edited_id == current_id


# ---------------------------------------------------------------------------------------------
# The app
# ---------------------------------------------------------------------------------------------


class Workbench:
    def __init__(self, root: tk.Tk) -> None:
        self.root = root
        self.renderer = SvgRenderer()
        self.photos: list[ImageTk.PhotoImage] = []
        self.current: dict | None = None
        self._render_job = None
        # False while the editor shows programmatic content (starter, a stored file); a store must
        # never fire for those — only for what the user actually pasted or typed. `_edited_id` is WHICH
        # icon that content was contributed to: a selection change resets it, so clicking on to another
        # icon cannot auto-store the previous icon's SVG there (see `may_auto_store`).
        self._user_edited = False
        self._edited_id: str | None = None

        root.title("8Cetra icon workbench")
        root.configure(bg=DARK_BG)
        root.geometry("1380x900")
        self._style()

        main = ttk.PanedWindow(root, orient=tk.HORIZONTAL)
        main.pack(fill=tk.BOTH, expand=True, padx=8, pady=8)

        # --- left: the catalog tree
        tree_frame = ttk.Frame(main)
        main.add(tree_frame, weight=1)
        self.tree = ttk.Treeview(tree_frame, show="tree", selectmode="browse")
        # A requested width, or the PanedWindow gives this pane nothing and the detail eats it all.
        self.tree.column("#0", width=250, anchor=tk.W)
        tree_scroll = ttk.Scrollbar(tree_frame, orient=tk.VERTICAL, command=self.tree.yview)
        self.tree.configure(yscrollcommand=tree_scroll.set)
        self.tree.pack(side=tk.LEFT, fill=tk.BOTH, expand=True)
        tree_scroll.pack(side=tk.RIGHT, fill=tk.Y)
        for fi, fam in enumerate(FAMILIES):
            parent = self.tree.insert("", tk.END, iid=f"fam{fi}", text=fam["name"], open=fi == 0)
            for ii, item in enumerate(fam["items"]):
                self.tree.insert(parent, tk.END, iid=f"i{fi}_{ii}", text=item["label"])
        self.tree.bind("<<TreeviewSelect>>", self._on_select)

        # --- right: detail
        detail = ttk.Frame(main)
        main.add(detail, weight=3)
        self.header = ttk.Label(detail, text="", style="Header.TLabel")
        self.header.pack(anchor=tk.W)
        self.source = ttk.Label(detail, text="", style="Dim.TLabel")
        self.source.pack(anchor=tk.W, pady=(0, 6))

        self.ref_box = ttk.LabelFrame(detail, text="Current — rendered by the product code")
        self.ref_box.pack(fill=tk.X, pady=(0, 8))

        self.cand_box = ttk.LabelFrame(detail, text="Your SVG — rendered by QSvgRenderer, as the migrated app would")
        self.cand_box.pack(fill=tk.BOTH, expand=True)

        row = ttk.Frame(self.cand_box)
        row.pack(fill=tk.X, padx=8, pady=(8, 4))
        ttk.Label(row, text="currentColor →").pack(side=tk.LEFT)
        self.colour_var = tk.StringVar(value=THEME_COLOURS["textPrimary #e2e8f2"])
        self.colour_box = ttk.Combobox(row, textvariable=self.colour_var, width=20,
                                       values=list(THEME_COLOURS))
        self.colour_box.pack(side=tk.LEFT, padx=(4, 12))
        self.colour_box.bind("<<ComboboxSelected>>", lambda _e: self.render_candidate())
        ttk.Button(row, text="Render  (Ctrl+R)", command=self.render_candidate).pack(side=tk.LEFT)
        ttk.Button(row, text="Load SVG…", command=self.load_svg).pack(side=tk.LEFT, padx=6)
        ttk.Button(row, text="Save PNGs…", command=self.save_pngs).pack(side=tk.LEFT)
        ttk.Button(row, text="Store now  (Ctrl+S)", command=self.store_svg).pack(side=tk.LEFT, padx=6)
        self.error_var = tk.StringVar(value="")
        ttk.Label(row, textvariable=self.error_var, style="Error.TLabel").pack(side=tk.LEFT, padx=12)

        body = ttk.Frame(self.cand_box)
        body.pack(fill=tk.BOTH, expand=True, padx=8, pady=(0, 8))
        self.svg_text = tk.Text(body, width=52, height=14, bg="#1d2027", fg=DARK_TEXT,
                                insertbackground=DARK_TEXT, relief=tk.FLAT, font=("Consolas", 10),
                                undo=True, wrap=tk.WORD)
        self.svg_text.pack(side=tk.LEFT, fill=tk.Y, padx=(0, 8))
        self.svg_text.insert("1.0", STARTER_SVG)
        self.svg_text.bind("<KeyRelease>", self._on_typed)
        self.svg_text.bind("<<Paste>>", self._on_paste)
        # Right-click paste: the Text widget has no context menu of its own, and pasting is the
        # whole point of this pane.
        self._menu = tk.Menu(self.root, tearoff=0)
        self._menu.add_command(label="Cut", command=lambda: self.svg_text.event_generate("<<Cut>>"))
        self._menu.add_command(label="Copy", command=lambda: self.svg_text.event_generate("<<Copy>>"))
        self._menu.add_command(label="Paste", command=lambda: self.svg_text.event_generate("<<Paste>>"))
        self._menu.add_separator()
        self._menu.add_command(label="Select all",
                               command=lambda: self.svg_text.tag_add("sel", "1.0", "end"))
        self.svg_text.bind("<Button-3>", self._show_menu)

        self.preview = ttk.Frame(body)
        self.preview.pack(side=tk.LEFT, fill=tk.BOTH, expand=True)
        self._size_label = ttk.Label(self.preview, text="", style="Dim.TLabel")
        self._size_label.pack(anchor=tk.W)
        self._preview_row = ttk.Frame(self.preview)
        self._preview_row.pack(anchor=tk.W)
        self._strip_row = ttk.Frame(self.preview)
        self._strip_row.pack(anchor=tk.W, pady=(8, 0))

        status = ttk.Label(root, text="", style="Dim.TLabel", anchor=tk.W)
        status.pack(fill=tk.X, padx=10, pady=(0, 6))
        self.status = status
        if not self.renderer.available:
            self._status("svg_render.exe missing — build the helpers (see file header); "
                         "reference viewing still works.")
        else:
            self._status(f"renderer ready: {SVG_EXE}")

        root.bind("<Control-r>", lambda _e: self.render_candidate())
        root.bind("<Control-s>", lambda _e: self.store_svg())

        # open on the first real icon so the launch state shows the tool working
        self.tree.selection_set("i1_0")
        self._refresh_marks()

    # -- ttk dark styling --------------------------------------------------
    def _style(self) -> None:
        style = ttk.Style(self.root)
        style.theme_use("clam")
        style.configure(".", background=DARK_BG, foreground=DARK_TEXT, font=("Segoe UI", 10))
        style.configure("TFrame", background=DARK_BG)
        style.configure("TButton", background=DARK_PANEL, foreground=DARK_TEXT)
        style.map("TButton", background=[("active", "#3a4050")])
        style.configure("TLabel", background=DARK_BG, foreground=DARK_TEXT)
        style.configure("Dim.TLabel", background=DARK_BG, foreground=DARK_DIM)
        style.configure("Error.TLabel", background=DARK_BG, foreground="#eb6a7a")
        style.configure("Header.TLabel", background=DARK_BG, foreground=DARK_TEXT,
                        font=("Segoe UI", 13, "bold"))
        style.configure("TLabelframe", background=DARK_BG, foreground=DARK_TEXT)
        style.configure("TLabelframe.Label", background=DARK_BG, foreground=DARK_ACCENT)
        style.configure("Treeview", background=DARK_PANEL, foreground=DARK_TEXT, fieldbackground=DARK_PANEL,
                        rowheight=24)
        style.map("Treeview", background=[("selected", "#3a4f6e")], foreground=[("selected", DARK_TEXT)])
        style.configure("TCombobox", fieldbackground=DARK_PANEL, background=DARK_PANEL,
                        foreground=DARK_TEXT)
        self.root.option_add("*TCombobox*Listbox.background", DARK_PANEL)
        self.root.option_add("*TCombobox*Listbox.foreground", DARK_TEXT)

    # -- catalog -----------------------------------------------------------
    def _on_select(self, _event=None) -> None:
        sel = self.tree.selection()
        if not sel:
            return
        fi, ii = sel[0][1:].split("_")
        item = FAMILIES[int(fi)]["items"][int(ii)]
        self.current = item
        # A pending debounce from the PREVIOUS icon must not fire against this one.
        if self._render_job is not None:
            self.root.after_cancel(self._render_job)
            self._render_job = None
        stored = self._stored_path(item)
        stored_text = stored.read_text(encoding="utf-8") if item["size"] and stored.exists() else None
        # THE CLICK-THROUGH LEAK LIVES HERE. Loading only when a stored file exists used to leave the
        # previous icon's SVG in the editor for icons that had none; the auto-store then wrote it into
        # this icon. Reset to the starter instead, and clear the edit ownership.
        self.svg_text.delete("1.0", tk.END)
        self.svg_text.insert("1.0", editor_text_on_select(stored_text))
        self._user_edited = False
        self._edited_id = None
        fam = FAMILIES[int(fi)]
        self.header.config(text=item["label"])
        src = fam.get("source", "")
        size = f'   ·   {item["size"]}px' if item["size"] else ""
        self.source.config(text=f"{src}{size}")

        for child in self.ref_box.winfo_children():
            child.destroy()
        self.photos.clear()
        if not item["refs"]:
            # No pixmaps (system cursors, the README): the where-list lives here, the notes below.
            if item["where"]:
                where_text = "\n".join(f"•  {w}" for w in item["where"])
                ttk.Label(self.ref_box, text=where_text, style="Dim.TLabel", wraplength=760,
                          justify=tk.LEFT).pack(anchor=tk.W, padx=8, pady=8)
        else:
            variants = ttk.Frame(self.ref_box)
            variants.pack(anchor=tk.W, padx=8, pady=(8, 2))
            for label, png_id in item["refs"]:
                self._tile_label(variants, ref_png(png_id), 1, label)
            first = ref_png(item["refs"][0][1])
            if first.width <= 32:
                self._tile_label(variants, first, 8, f'{item["refs"][0][0]} × 8')

        notes = item["notes"]
        self._size_label.config(text=notes)
        for child in self._preview_row.winfo_children():
            child.destroy()
        for child in self._strip_row.winfo_children():
            child.destroy()
        self.render_candidate()

    def _tile_label(self, parent, img: Image.Image, zoom: int, caption: str) -> None:
        cell = ttk.Frame(parent)
        cell.pack(side=tk.LEFT, padx=(0, 12))
        photo = ImageTk.PhotoImage(tile(img, zoom))
        self.photos.append(photo)
        ttk.Label(cell, image=photo, style="TLabel").pack()
        ttk.Label(cell, text=caption, style="Dim.TLabel").pack()

    # -- candidate rendering -------------------------------------------------
    def _show_menu(self, event) -> None:
        self._menu.tk_popup(event.x_root, event.y_root)

    def _mark_edited(self) -> None:
        """The editor now holds content the user contributed to the CURRENT icon."""
        self._user_edited = True
        self._edited_id = self.current["id"] if self.current is not None else None

    def _on_paste(self, _event=None) -> None:
        self._mark_edited()
        self.root.after(60, self.render_candidate)

    def _on_typed(self, _event=None) -> None:
        self._mark_edited()
        if self._render_job is not None:
            self.root.after_cancel(self._render_job)
        self._render_job = self.root.after(500, self.render_candidate)

    def _refresh_marks(self) -> None:
        """Mark tree entries that already have a stored replacement with a check."""
        for fi, fam in enumerate(FAMILIES):
            for ii, it in enumerate(fam["items"]):
                has = bool(it["size"]) and (SVG_DIR / f"{it['id']}.svg").exists()
                self.tree.item(f"i{fi}_{ii}", text=it["label"] + ("   ✓" if has else ""))

    def _stored_path(self, item: dict) -> Path:
        return SVG_DIR / f"{item['id']}.svg"

    def store_svg(self) -> None:
        """Manual store (button / Ctrl+S)."""
        item = self.current
        if item is None or not item["size"]:
            return
        if not may_auto_store(self._user_edited, self._edited_id, item["id"]):
            self._status("nothing new to store for this icon — paste or edit an SVG first")
            return
        self._write_stored(item)
        # Stored: the editor is no longer dirty, and it belongs to no icon until the user edits again.
        # Without this reset the next icon's automatic store repeated this one's SVG (2026-10-21 leak).
        self._user_edited = False
        self._edited_id = None
        self._refresh_marks()
        self._status(f"stored: svg/{item['id']}.svg")

    def _write_stored(self, item: dict) -> None:
        SVG_DIR.mkdir(exist_ok=True)
        # The AUTHORED text is what gets stored — currentColor stays a token, because the app
        # applies the theme colour at runtime; the preview's colour substitution is preview-only.
        text = self.svg_text.get("1.0", tk.END).rstrip() + "\n"
        self._stored_path(item).write_text(text, encoding="utf-8")

    def _svg_text(self) -> str:
        text = self.svg_text.get("1.0", tk.END)
        colour = self.colour_var.get().split()[-1]
        import re
        return re.sub(r"currentColor", colour, text, flags=re.IGNORECASE)

    def render_candidate(self) -> None:
        item = self.current
        if item is None or not item["size"]:
            return
        for child in self._preview_row.winfo_children():
            child.destroy()
        for child in self._strip_row.winfo_children():
            child.destroy()
        try:
            svg = self._svg_text()
            one = self.renderer.render(svg, item["size"])
            self._tile_label(self._preview_row, one, 1, f'yours @ {item["size"]}px')
            if item["size"] <= 32:
                self._tile_label(self._preview_row, one, 8, "× 8")
            for s in (12, 16, 18, 20, 24, 32, 48):
                if s == item["size"]:
                    continue
                self._tile_label(self._strip_row, self.renderer.render(svg, s), 1, str(s))
            # A successful render means the pasted SVG is valid and "in": store it. Only for content
            # the user actually contributed to THIS icon — never for the starter, a freshly-loaded
            # stored file, or the previous icon's text after a selection change (`may_auto_store`).
            if may_auto_store(self._user_edited, self._edited_id, item["id"]):
                try:
                    self._write_stored(item)
                    # The store consumed the edit: clear it, or the next click would repeat the SVG
                    # into the next icon — the whole 2026-10-21 leak.
                    self._user_edited = False
                    self._edited_id = None
                    self._refresh_marks()
                    self._status(f"stored: svg/{item['id']}.svg")
                except OSError as exc:
                    self.error_var.set(f"could not store: {exc}")
                    return
            self.error_var.set("")
        except SvgError as exc:
            self.error_var.set(str(exc))

    def load_svg(self) -> None:
        path = filedialog.askopenfilename(filetypes=[("SVG", "*.svg"), ("All files", "*.*")])
        if path:
            self.svg_text.delete("1.0", tk.END)
            self.svg_text.insert("1.0", Path(path).read_text(encoding="utf-8"))
            self._mark_edited()
            self.render_candidate()

    def save_pngs(self) -> None:
        item = self.current
        if item is None or not item["size"]:
            return
        base = filedialog.asksaveasfilename(
            initialfile=f"{item['id'].replace('.', '_')}.candidate.png",
            filetypes=[("PNG", "*.png")], defaultextension=".png")
        if not base:
            return
        svg = self._svg_text()
        one = self.renderer.render(svg, item["size"])
        one.save(base)
        one.resize((one.width * 8, one.height * 8), Image.NEAREST).save(
            str(Path(base).with_name(Path(base).stem + "@8x.png")))
        self._status(f"saved {base} and the 8x copy")

    def _status(self, text: str) -> None:
        self.status.config(text=text)

    # -- screenshot support ----------------------------------------------------
    def screenshot(self, path: str) -> None:
        # Tk is DPI-unaware, so its window coordinates do not map to ImageGrab's physical
        # pixels — crop by math and you get a corner of the window. Grab the whole screen
        # instead, with the workbench raised so it is actually in the picture.
        self.root.attributes("-topmost", True)
        self.root.lift()
        self.root.focus_force()

        def grab() -> None:
            ImageGrab.grab().save(path)
            self.root.destroy()

        self.root.after(1400, grab)


def run_selftest() -> int:
    """Headless: every catalog PNG exists; svg_render round-trips a test glyph with alpha."""
    failures = []
    missing = []
    for fam in FAMILIES:
        for item in fam["items"]:
            for _label, png_id in item["refs"]:
                if not (REF_DIR / f"{png_id}.png").exists():
                    missing.append(png_id)
    if missing:
        failures.append(f"{len(missing)} reference PNGs missing, first: {missing[0]} — run icon_dump")
    # THE 2026-10-21 AUTO-STORE LEAK, pinned. If these fail, one paste will again be stamped into every
    # icon clicked afterwards, which is what produced the 14 byte-identical files in svg/_leaked/.
    if editor_text_on_select(None) != STARTER_SVG:
        failures.append("auto-store leak: selecting an unstored icon must show the starter SVG")
    if editor_text_on_select("<svg/>") != "<svg/>":
        failures.append("selecting a stored icon must show ITS stored SVG")
    cases = [
        (False, None, "sidebar.info", False),              # programmatic content never stores
        (True, None, "sidebar.info", False),               # unowned content never stores
        (True, "sidebar.song_list", "sidebar.info", False),  # PREVIOUS icon's paste, click-through
        (True, "sidebar.info", "sidebar.info", True),      # the user's paste for the selected icon
    ]
    for user_edited, edited_id, current_id, expected in cases:
        if may_auto_store(user_edited, edited_id, current_id) is not expected:
            failures.append(
                f"auto-store rule wrong for user_edited={user_edited} edited_id={edited_id} "
                f"current={current_id}: expected {expected}")
    renderer = SvgRenderer()
    if not renderer.available:
        failures.append(f"svg_render.exe missing at {SVG_EXE}")
    else:
        test_svg = ('<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 24 24">'
                    '<path fill="currentColor" d="M4 4h16v16H4z"/></svg>')
        try:
            img = renderer.render(test_svg.replace("currentColor", "#ff0000"), 24)
            if img.getpixel((12, 12))[3] == 0:
                failures.append("test render is fully transparent at centre")
            if img.getpixel((12, 12))[:3] != (255, 0, 0):
                failures.append(f"test render colour wrong: {img.getpixel((12, 12))}")
        except SvgError as exc:
            failures.append(str(exc))
    if failures:
        for f in failures:
            print(f"SELFTEST FAIL: {f}")
        return 1
    print("SELFTEST PASS: catalog complete, QSvgRenderer round-trip OK")
    return 0


def main() -> int:
    ap = argparse.ArgumentParser(description="8Cetra icon replacement workbench")
    ap.add_argument("--selftest", action="store_true", help="headless check, exit 0 on pass")
    ap.add_argument("--screenshot", metavar="PATH", help="open the UI, grab a screenshot, exit")
    args = ap.parse_args()

    if args.selftest:
        return run_selftest()

    root = tk.Tk()
    app = Workbench(root)
    if args.screenshot:
        app.screenshot(args.screenshot)
    root.mainloop()
    return 0


if __name__ == "__main__":
    sys.exit(main())
