# The base-set badge chart: every common AKAO modulator shape, with a badge per driver that uses it.
#
# This is our own version of the external reference (docs/images/ps1-common-vibrato-lfo-types-0-15.jpg,
# BRR890) drawn from the data this repository owns - core/include/akseq/play/lfo_forms.h - so it cannot
# drift from the code. Each panel carries the shape index, the amplitude profile as a step plot, and one
# badge per driver that uses that shape, showing THAT DRIVER'S OWN index for it.
#
# Two rules the badges follow, because a reference chart that overstates is worse than none:
#   * a badge is marked MEASURED only when we measured or counted it ourselves (FF7's census, FF4's and
#     FF5's hardware traces); a badge that came from the user's knowledge or an external chart is marked
#     REPORTED (none remains - 2026-10-18's audit measured the last one);
#   * a badge may also be marked DRIVER-READ when the mapping comes from reading the source system's own
#     driver/data (the FF2/FF3 NES engines, docs/37/38/43) - stronger than a report, weaker than a
#     measurement, so it gets its own colour rather than borrowing one;
#   * the 13-vs-16 placeholder question is CLOSED (docs/82 section 1.2): the driver's own pointer table
#     aliases 0x0D/0x0F -> 0x09 and 0x0E -> 0x08, so those three panels are drawn from their targets.
#
# Run: python tools\make_modulator_badges.py
import math
import os
import re

from PIL import Image, ImageDraw, ImageFont

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUT = os.path.join(ROOT, "docs", "images", "akao-modulator-shapes-by-driver.png")
BG = (13, 13, 15)
PANEL = (22, 22, 26)
GRID = (48, 48, 54)
TRACE = (46, 230, 200)
INK = (238, 238, 242)
DIM = (150, 150, 158)
MEASURED_BG = (24, 92, 78)
REPORTED_BG = (78, 62, 24)
READ_BG = (44, 62, 108)
PLACEHOLDER = (120, 80, 80)


def font(size):
    for name in ("segoeui.ttf", "arial.ttf", "DejaVuSans.ttf"):
        try:
            return ImageFont.truetype(name, size)
        except OSError:
            continue
    return ImageFont.load_default()


F_TITLE = font(21)
F_SUB = font(13)
F_TYPE = font(13)
F_BADGE = font(12)
F_TINY = font(11)

# WHICH DRIVER USES WHICH SHAPE, and the driver's own index for it. Updated 2026-10-18 from the
# measured audit (docs/82): the 13-vs-16 question is CLOSED (the driver's own pointer table aliases
# 0x0D/0x0F -> 0x09 and 0x0E -> 0x08, so 13/14/15 are DRAWN as their alias targets), FF5's badge is
# now MEASURED (docs/58's register trace: a bipolar two-level square, which is this base set's
# shape 01 - the old amber "reported shape 00" predates that measurement), FF6 arrives (docs/50:
# its LFO is a phase-accumulator TRIANGLE, mapping to shape 09 - the only driver in the set with no
# pan LFO and a vibrato whose rate law divides by its own depth operand), and FF7's census gains
# shape 3 and the noise form 0x0C (the full uncapped census: 6 x1065, 1 x13, 3 x14, 5 x14, 0 x1,
# 0x0A x2, 0x0C x5 - docs/10 section 10.4).
# FF7: counted from the converter's own census (docs/10 section 10.4), measured.
# FF8: shapes 1-12 share FF7's tables byte for byte (docs/64 section 8.4); its exclusive 0/13/14/15
#      are noted in the footer only.
# FF4: measured on the hardware - its vibrato is unipolar upward, which is this base set's shape 2, and the
#      converter now emits 2 for it with a loop-aware rate code (docs/24 section 13, docs/82).
# FF5: MEASURED (docs/58, cartridge): the vibrato is a bipolar two-level square -> shape 01; the
#      converter emits 1 in replace mode.
# FF2/FF3 (NES): the drivers have NO shape indices - every modulator is software - so these badges are the
#      MAPPING to the closest base shape, written with an arrow. The audible vibrato is an UP-ONLY
#      square: the envelope deltas (-1 then +1) land on the period low byte's running value, so the
#      period alternates base-1/base (measured in docs/43's APU trace of FF3 Battle 2: $7D/$7E
#      alternation) -> shape 03. FF2's own audio is untraced, so its badge stays DRIVER-READ; FF3's
#      is measured. Tremolo is a unipolar-down square in level space -> shape 05. FF1 has NO vibrato
#      and its tremolo is a level-space triangle riding a decay (docs/36 section 5) -> shape 09.
BADGES = {
    0: [("FF7", "00", True)],
    1: [("FF7", "01", True), ("FF5", "\u219201", True), ("FF2", "\u219201", "read")],
    2: [("FF4", "02", True)],
    3: [("FF7", "03", True), ("FF3", "\u219203", True), ("FF2", "\u219203", "read")],
    5: [("FF7", "05", True), ("FF2", "\u219205", "read"), ("FF3", "\u219205", "read")],
    6: [("FF7", "06", True)],
    9: [("FF1", "\u219209", "read"), ("FF6", "\u219209", "read")],
    10: [("FF7", "0A", True)],
    12: [("FF7", "0C", True)],
}
# The driver's own index table ALIASES three entries (pointer table at driver image 0x3ADCC, docs/82
# section 1.2): 13 and 15 render form 09's triangle, 14 renders form 08's ramped triangle. They are
# drawn from the alias target with an alias label, not as placeholders.
ALIAS_DRAW = {13: (0x09, "ALIAS of 09 (driver pointer table)"),
              14: (0x08, "ALIAS of 08 (driver pointer table)"),
              15: (0x09, "ALIAS of 09 (driver pointer table)")}


def parse_forms(path):
    text = open(path, encoding="utf-8", errors="replace").read()
    arrays = {name: [int(v) for v in re.findall(r"-?\d+", body)]
              for name, body in re.findall(r"LFO_FORM_([0-9A-F]{2})\[\]\s*=\s*\{(.*?)\};", text, re.S)}
    forms = {}
    for index, source, count, loop in re.findall(
            r"kForm([0-9A-F]{2})\s*\{\s*LFO_FORM_([0-9A-F]{2})\s*,\s*(\d+)\s*,\s*(\d+)", text):
        if source in arrays:
            forms[int(index, 16)] = (source, int(count), int(loop), arrays[source])
    return forms


def badge(draw, x, y, label, index, measured):
    text = "%s %s" % (label, index)
    width = draw.textlength(text, font=F_BADGE) + 16
    fill = MEASURED_BG
    if measured == "read":
        fill = READ_BG
    elif not measured:
        fill = REPORTED_BG
    draw.rounded_rectangle((x, y, x + width, y + 20), radius=5, fill=fill)
    draw.text((x + 8, y + 3), text, font=F_BADGE, fill=INK)
    return width


def main():
    forms = parse_forms(os.path.join(ROOT, "core", "include", "akseq", "play", "lfo_forms.h"))
    cols, rows = 4, 4
    cell_w, cell_h = 400, 236
    width, height = cols * cell_w + 40, rows * cell_h + 150
    img = Image.new("RGB", (width, height), BG)
    d = ImageDraw.Draw(img)
    d.text((20, 16), "AKAO common modulator shapes - the candidate BASE SET, and who uses each one",
           font=F_TITLE, fill=INK)
    d.text((20, 46), "Rendered from core/include/akseq/play/lfo_forms.h (this repository's own table), so "
                     "the picture cannot disagree with the code.", font=F_SUB, fill=DIM)
    d.text((20, 66), "Each badge names a driver and THAT DRIVER'S OWN index for the shape (an arrow means "
                     "a MAPPED base shape, for drivers with no indices of their own). Teal = measured or "
                     "counted here; blue = read from the driver's own data; amber = reported, not yet "
                     "measured.", font=F_SUB, fill=DIM)

    for slot in range(16):
        cx = 20 + (slot % cols) * cell_w
        cy = 96 + (slot // cols) * cell_h
        panel = (cx + 6, cy, cx + cell_w - 14, cy + cell_h - 14)
        d.rounded_rectangle(panel, radius=6, fill=PANEL, outline=GRID)
        alias_note = None
        draw_slot = slot
        if slot not in forms and slot in ALIAS_DRAW:
            draw_slot, alias_note = ALIAS_DRAW[slot]
        if draw_slot not in forms:
            d.text((panel[0] + 12, panel[1] + 10), "type %02X" % slot, font=F_TYPE, fill=PLACEHOLDER)
            d.text((panel[0] + 12, panel[1] + 34), "PLACEHOLDER - not in this repository's extraction",
                   font=F_TINY, fill=PLACEHOLDER)
            continue

        source, count, loop, values = forms[draw_slot]
        title = "type %02X   (%s)" % (slot, source)
        if alias_note:
            title = "type %02X   = type %02X" % (slot, draw_slot)
        d.text((panel[0] + 12, panel[1] + 8), title, font=F_TYPE, fill=INK)
        if alias_note:
            d.text((panel[0] + 12, panel[1] + 30), alias_note, font=F_TINY, fill=(120, 150, 220))
        badge_x = panel[0] + 12
        for label, index, measured in BADGES.get(slot, []):
            badge_x += badge(d, badge_x, panel[1] + 26, label, index, measured) + 6
        if slot not in BADGES:
            d.text((badge_x, panel[1] + 30), "no driver uses this shape today", font=F_TINY, fill=DIM)

        plot = (panel[0] + 46, panel[1] + 62, panel[2] - 14, panel[3] - 22)
        d.rectangle(plot, outline=GRID)
        mid = (plot[1] + plot[3]) // 2
        d.line((plot[0], mid, plot[2], mid), fill=GRID)
        lo, hi = min(values), max(values)
        span = max(1, hi - lo)
        usable = max(1, len(values) - 1)
        points = [(plot[0] + (plot[2] - plot[0]) * i / usable,
                   plot[3] - (plot[3] - plot[1]) * (v - lo) / span) for i, v in enumerate(values)]
        for i in range(len(points) - 1):  # step plot: hold, then jump
            d.line((points[i][0], points[i][1], points[i + 1][0], points[i][1]), fill=TRACE, width=1)
            d.line((points[i + 1][0], points[i][1], points[i + 1][0], points[i + 1][1]), fill=TRACE, width=1)
        d.text((panel[2] - 210, panel[1] + 8), "amp 0..%d, %d steps, loop at %d" % (hi, count, loop),
               font=F_TINY, fill=DIM)

    d.text((20, height - 46), "FF8 shares shapes 1-12 with FF7 byte for byte (docs/64 section 8.4); its exclusive "
                              "0/13/14/15 are not drawn here. The FF1/FF2/FF3 NES badges are MAPPINGS read from those "
                              "engines' own data (docs/36/37/38/43); FF1 has no vibrato at all.",
           font=F_SUB, fill=DIM)
    d.text((20, height - 26), "Sources: docs/82 (the measured LFO oracle: the pointer-table aliases, FF5's measured "
                              "square, FF7's full census), docs/24 section 13 (FF4, Mesen 2 MCP), docs/10 section 10.4 "
                              "(FF7's census), docs/32 section 9 (the base-set proposal).",
           font=F_SUB, fill=DIM)
    img.save(OUT)
    drawn = sum(1 for slot in range(16) if slot in forms or slot in ALIAS_DRAW)
    print("wrote %s (%d panels drawn, %d of them alias panels)" % (OUT, drawn, len(ALIAS_DRAW)))


if __name__ == "__main__":
    main()
