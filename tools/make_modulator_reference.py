# Reference images for the modulators, generated FROM THE DATA rather than drawn by hand.
#
#   docs/images/ff7-lfo-forms.png   the player's own LFO shapes, parsed out of core/include/akseq/play/
#                                   lfo_forms.h, one step plot each - a step plot because the DSP holds a
#                                   value for a whole step, which is what the hardware does.
#   docs/images/ff4-modulators.png  FF4's measured modulators: the vibrato plotted from a REAL Mesen 2 MCP
#                                   capture (scratch/mesen_rydia.tsv), and tremolo/pan drawn as labelled
#                                   schematics from the measured register behaviour, because those captures
#                                   are text outputs rather than time series.
#
# Run: python tools\make_modulator_reference.py
import math
import os
import re
import sys

from PIL import Image, ImageDraw, ImageFont

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUT = os.path.join(ROOT, "docs", "images")
BG = (255, 255, 255)
INK = (28, 28, 32)
DIM = (110, 110, 118)
GRID = (228, 228, 234)
ACCENT = (36, 96, 200)
ACCENT2 = (200, 96, 36)


def font(size):
    for name in ("segoeui.ttf", "arial.ttf", "DejaVuSans.ttf"):
        try:
            return ImageFont.truetype(name, size)
        except OSError:
            continue
    return ImageFont.load_default()


F_TITLE = font(20)
F_SUB = font(13)
F_LABEL = font(12)
F_TINY = font(11)


# ---------------------------------------------------------------------------------------------------
# 1. Parse the FF7 LFO forms out of the header they are defined in.
# ---------------------------------------------------------------------------------------------------
def parse_lfo_forms(path):
    text = open(path, encoding="utf-8", errors="replace").read()
    arrays = {}
    for match in re.finditer(r"LFO_FORM_([0-9A-F]{2})\[\]\s*=\s*\{(.*?)\};", text, re.S):
        name = match.group(1)
        values = [int(v) for v in re.findall(r"-?\d+", match.group(2))]
        arrays[name] = values
    forms = []
    for match in re.finditer(r"kForm([0-9A-F]{2})\s*\{\s*LFO_FORM_([0-9A-F]{2})\s*,\s*(\d+)\s*,\s*(\d+)", text):
        index, source, length, period = match.groups()
        if source in arrays:
            forms.append((int(index, 16), source, int(length), int(period), arrays[source]))
    forms.sort()
    return forms


def draw_forms(forms, path):
    cols, rows = 4, math.ceil(len(forms) / 4)
    cell_w, cell_h = 330, 200
    width, height = cols * cell_w + 40, rows * cell_h + 130
    img = Image.new("RGB", (width, height), BG)
    d = ImageDraw.Draw(img)
    d.text((20, 18), "FF7 AKAO modulator shapes (0xB4 / 0xB8 / 0xBC third operand)",
           font=F_TITLE, fill=INK)
    d.text((20, 46), "Parsed from core/include/akseq/play/lfo_forms.h - the table the player reads, so this "
                     "picture cannot disagree with the code.", font=F_SUB, fill=DIM)
    d.text((20, 66), "Step plot: the DSP holds each value for one step. These are the table's AMPLITUDES "
                     "(the header's scale is 0x2000 = 1.0), not a signed output: the sign a modulator gets "
                     "is how the driver applies the form.", font=F_SUB, fill=DIM)
    for i, (index, source, length, loop_start, values) in enumerate(forms):
        cx = 20 + (i % cols) * cell_w
        cy = 92 + (i // cols) * cell_h
        plot = (cx + 8, cy + 34, cx + cell_w - 24, cy + cell_h - 40)
        d.rectangle(plot, outline=GRID)
        mid = (plot[1] + plot[3]) // 2
        d.line((plot[0], mid, plot[2], mid), fill=GRID)
        lo, hi = min(values), max(values)
        span = max(1, hi - lo)
        usable = max(1, len(values) - 1)
        points = []
        for step, value in enumerate(values):
            x = plot[0] + (plot[2] - plot[0]) * step / usable
            y = plot[3] - (plot[3] - plot[1]) * (value - lo) / span
            points.append((x, y))
        for step in range(len(points) - 1):          # step plot: hold, then jump
            d.line((points[step][0], points[step][1], points[step + 1][0], points[step][1]), fill=ACCENT, width=2)
            d.line((points[step + 1][0], points[step][1], points[step + 1][0], points[step + 1][1]),
                   fill=ACCENT, width=2)
        mean = sum(values) / len(values)
        d.text((cx + 8, cy + 2), "shape %d  (%s)" % (index, source), font=F_LABEL, fill=INK)
        d.text((cx + 8, cy + 18), "amplitude 0..%d, loop from step %d, %d-step loop, mean %.1f"
               % (hi, loop_start, max(1, length - 3 - loop_start), mean), font=F_TINY, fill=DIM)
    d.text((20, height - 64), "Each form is an AMPLITUDE profile: the last three entries are control, and "
                              "the loop runs from the marked step. The SIGN comes from how a driver applies "
                              "the form, which is why", font=F_SUB, fill=DIM)
    d.text((20, height - 46), "FF4's unipolar vibrato is converted to shape 2 for FF7 rather than to shape 0 "
                              "(docs/24 section 13, docs/32), on a LOOP-AWARE rate code (docs/82: shape 2's "
                              "2-entry loop is part of the rate law).", font=F_SUB, fill=DIM)
    d.text((20, height - 28), "FF7 songs' own observed shapes are 6, 1, 3, 5, 0, 0x0A and 0x0C for vibrato, "
                              "and 6, 0, 5, 0x0A for tremolo (docs/10 section 10.4).", font=F_SUB, fill=DIM)
    img.save(path)
    return path, len(forms)


# ---------------------------------------------------------------------------------------------------
# 2. FF4: the vibrato from a real capture, tremolo and pan from the measured register behaviour.
# ---------------------------------------------------------------------------------------------------
def read_tsv(path):
    lines = open(path, encoding="utf-8", errors="replace").read().splitlines()
    header = None
    rows = []
    for line in lines[1:]:
        if line.startswith("i\tframe"):
            header = line.split("\t")
            continue
        if header and line.strip():
            rows.append(line.split("\t"))
    return {name: i for i, name in enumerate(header)}, rows


def draw_ff4(path):
    width, height = 1360, 1080
    img = Image.new("RGB", (width, height), BG)
    d = ImageDraw.Draw(img)
    d.text((20, 18), "FF4 modulators - measured on the hardware (Mesen 2 MCP)", font=F_TITLE, fill=INK)
    d.text((20, 46), "Vibrato curve plotted from a real capture (15 Rydia.spc, scratch/mesen_rydia.tsv). "
                     "Tremolo and pan are labelled schematics of measured register behaviour.",
           font=F_SUB, fill=DIM)

    # ---- the vibrato, from the capture -----------------------------------------------------------------
    box = (20, 90, width - 20, 486)
    d.rectangle(box, outline=GRID)
    d.text((box[0] + 10, box[1] + 6), "VIBRATO - unipolar upward: the note sits at the bottom, the LFO adds "
                                      "a positive offset (0..+D)", font=F_LABEL, fill=INK)
    col, rows = read_tsv(os.path.join(ROOT, "scratch", "mesen_rydia.tsv"))
    frames = [int(r[col["frame"]]) for r in rows]
    pitch = [int(r[col["v0_pitch"]]) for r in rows]
    # The clearest steady segment measured in the round: frame 3273, 391 frames.
    start = min(range(len(frames)), key=lambda i: abs(frames[i] - 3273))
    segment = pitch[start:start + 391]
    seg_frames = frames[start:start + 391]
    plot = (box[0] + 70, box[1] + 44, box[2] - 20, box[3] - 54)
    lo, hi = min(segment), max(segment)
    span = max(1, hi - lo)
    # The frame-range caption sits BETWEEN the title and the plot, and the laws sit below the axis, so
    # the three text lines cannot collide with each other or with the axis labels.
    d.text((plot[0], box[1] + 24), "frames %d..%d of the capture (60.10 fps) - pitch register %d..%d, "
                                   "swing %.2f cents p-p, mean sits +D/2 above the note"
           % (seg_frames[0], seg_frames[-1], lo, hi, 1200.0 * math.log2(hi / lo)),
           font=F_TINY, fill=DIM)
    for fraction in (0.0, 0.25, 0.5, 0.75, 1.0):
        y = plot[3] - (plot[3] - plot[1]) * fraction
        d.line((plot[0], y, plot[2], y), fill=GRID)
        d.text((box[0] + 8, y - 7), "%4d" % (lo + span * fraction), font=F_TINY, fill=DIM)
    points = [(plot[0] + (plot[2] - plot[0]) * i / max(1, len(segment) - 1),
               plot[3] - (plot[3] - plot[1]) * (p - lo) / span) for i, p in enumerate(segment)]
    d.line(points, fill=ACCENT, width=2)
    base = min(segment)
    y_base = plot[3] - (plot[3] - plot[1]) * (base - lo) / span
    d.line((plot[0], y_base, plot[2], y_base), fill=ACCENT2, width=1)
    d.text((plot[0] + 4, y_base - 16), "note's own pitch: the measured floor, nothing goes below it",
           font=F_TINY, fill=ACCENT2)
    d.text((box[0] + 10, box[3] - 38), "rate law  f = 107 / (operand2 >> 1) Hz   (r = 50 -> 4.29 Hz, "
                                       "period 14 frames)", font=F_TINY, fill=INK)
    d.text((box[0] + 10, box[3] - 20), "delay = operand1 + 1 SEQUENCE TICKS (not frames - docs/32's "
                                       "2026-10-16 correction)   cadence: one LFO step every 2 driver ticks",
           font=F_TINY, fill=INK)

    # ---- tremolo and pan, schematic ----------------------------------------------------------------
    ty = 516
    trem = (20, ty, width // 2 - 10, ty + 300)
    pan = (width // 2 + 10, ty, width - 20, ty + 300)
    for box, title in ((trem, "TREMOLO - dips only (one-sided down)"),
                       (pan, "PAN LFO - two-sided balance swing")):
        d.rectangle(box, outline=GRID)
        d.text((box[0] + 10, box[1] + 6), title, font=F_LABEL, fill=INK)
    # tremolo: the output register is MULTIPLIED into the volume, so it can only attenuate.
    plot = (trem[0] + 60, trem[1] + 40, trem[2] - 20, trem[3] - 40)
    d.line((plot[0], plot[1], plot[2], plot[1]), fill=ACCENT2, width=1)
    d.text((plot[0] + 4, plot[1] - 16), "unity (no attenuation)", font=F_TINY, fill=ACCENT2)
    steps = 48
    pts = []
    for i in range(steps):
        phase = (i / steps) * 2.0 * math.pi
        value = 1.0 - 0.25 * (0.5 - 0.5 * math.cos(phase))   # 1.0 .. 0.75, never above unity
        pts.append((plot[0] + (plot[2] - plot[0]) * i / (steps - 1),
                    plot[3] - (plot[3] - plot[1]) * value))
    d.line(pts, fill=ACCENT, width=2)
    d.text((plot[0], plot[3] + 8), "measured: $0541 walks 246..255 and never exceeds 255 - a multiplier of "
                                   "at most unity", font=F_TINY, fill=DIM)
    d.text((plot[0], plot[3] + 24), "so FF4's tremolo cannot boost; it only ever pulls the note down",
           font=F_TINY, fill=DIM)
    # pan: the output register is ADDED, and takes both signs.
    plot = (pan[0] + 60, pan[1] + 40, pan[2] - 20, pan[3] - 40)
    mid = (plot[1] + plot[3]) // 2
    d.line((plot[0], mid, plot[2], mid), fill=GRID)
    d.text((plot[0] + 4, mid - 16), "centre", font=F_TINY, fill=DIM)
    pts = []
    for i in range(steps):
        phase = (i / steps) * 2.0 * math.pi
        pts.append((plot[0] + (plot[2] - plot[0]) * i / (steps - 1),
                    mid - (plot[3] - plot[1]) * 0.36 * math.sin(phase)))
    d.line(pts, fill=ACCENT, width=2)
    d.text((plot[0], plot[3] + 8), "measured: the pan output takes BOTH signs (-15360..+15872) with volL and "
                                   "volR moving oppositely", font=F_TINY, fill=DIM)
    d.text((plot[0], plot[3] + 24), "so the pan LFO is a balance swing, not an offset",
           font=F_TINY, fill=DIM)

    d.text((20, height - 26), "Source of the laws: docs/24 section 13 (the FF4 modulator chart), "
                              "scratch/mesen_verify_report.md and scratch/mod_*.out.txt.", font=F_SUB, fill=DIM)
    img.save(path)
    return path


def main():
    os.makedirs(OUT, exist_ok=True)
    forms = parse_lfo_forms(os.path.join(ROOT, "core", "include", "akseq", "play", "lfo_forms.h"))
    written = []
    if forms:
        written.append(draw_forms(forms, os.path.join(OUT, "ff7-lfo-forms.png")))
    else:
        print("no LFO forms parsed - check the header's layout")
    # The FF4 panel needs the Mesen capture, which lives in gitignored scratch/ and moves with the
    # rig. Missing capture: SKIP with that named reason rather than crashing - the existing PNG
    # stays (note: its delay text predates docs/32's ticks correction until a re-capture regenerates
    # it; docs/82 carries the correct law meanwhile).
    capture = os.path.join(ROOT, "scratch", "mesen_rydia.tsv")
    if os.path.exists(capture):
        written.append((draw_ff4(os.path.join(OUT, "ff4-modulators.png")), None))
    else:
        print("SKIP ff4-modulators.png: scratch/mesen_rydia.tsv is absent (the Mesen capture is "
              "gitignored scratch material); the existing PNG is kept as-is")
    for item in written:
        print("wrote %s (%s)" % (item[0], item[1] if item[1] is not None else "ff4"))


if __name__ == "__main__":
    main()
