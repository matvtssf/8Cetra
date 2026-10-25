# The modulator support matrix: every modulator, one column per game, a badge per cell.
#
# The companion to akao-modulator-shapes-by-driver.png (which shows who uses which WAVEFORM): this
# one shows which game HAS which MODULATOR at all, and the driver's own opcode bytes for it. One row
# per modulator kind, one column per driver, in family order: pitch LFOs, their slides, volume LFOs,
# pan, one-shot pitch movement, and the chip-level modulation family.
#
# Every cell cites the measured audit (docs/82) or the cross-driver matrix (docs/77), and the cell
# colour is the evidence class:
#   green  MEASURED    - counted in the retail corpus or traced on hardware (docs/10/49/50/58/63/71)
#   blue   DRIVER-READ - the opcode/semantics come from the driver's own data or disassembly
#   amber UNVERIFIED   - the opcode exists but its semantics are not settled (FF9's E4/E5)
#   grey   ABSENT      - the driver genuinely has no such modulator (a fact, not a gap)
#
# Run: python tools\make_modulator_support_matrix.py
import os

from PIL import Image, ImageDraw, ImageFont

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUT = os.path.join(ROOT, "docs", "images", "akao-modulator-support-by-driver.png")
BG = (13, 13, 15)
PANEL = (22, 22, 26)
GRID = (48, 48, 54)
INK = (238, 238, 242)
DIM = (150, 150, 158)
MEASURED_BG = (24, 92, 78)
READ_BG = (44, 62, 108)
UNVERIFIED_BG = (78, 62, 24)
ABSENT_BG = (30, 30, 34)
ABSENT_INK = (96, 96, 104)


def font(size):
    for name in ("segoeui.ttf", "arial.ttf", "DejaVuSans.ttf"):
        try:
            return ImageFont.truetype(name, size)
        except OSError:
            continue
    return ImageFont.load_default()


F_TITLE = font(21)
F_SUB = font(13)
F_HEAD = font(15)
F_ROW = font(13)
F_CELL = font(13)
F_TINY = font(11)

# The drivers, in order. FF8/FF9 share FF7's vocabulary (docs/77 section 2), so their cells name
# what THEY add or how much they use it.
GAMES = ["FF1", "FF2", "FF3", "FF4", "FF5", "FF6", "FF7", "FF8", "FF9"]

# (row label, family, {game: (evidence, line1, line2)})
# evidence: "m" measured | "d" driver-read | "u" unverified | None absent
#   Family PITCH LFO
ROWS = [
    ("Vibrato (pitch LFO)", "pitch", {
        "FF1": (None, "none", "no vibrato at all (docs/36)"),
        "FF2": ("d", "pitch envelope", "$F6 addr - square, 7.5 Hz"),
        "FF3": ("d", "pitch envelope", "$F5-$F7 idx - 5.0 Hz"),
        "FF4": ("m", "$D8 d r x", "unipolar up, 214/r Hz"),
        "FF5": ("m", "$D7 d r x", "square, 111.1/(r+1) Hz"),
        "FF6": ("m", "$C9 d x r", "triangle; depth is the divisor"),
        "FF7": ("m", "$B4/$B5/$B6", "243.858 Hz clock"),
        "FF8": ("m", "$B4/$B5/$B6", "240 Hz clock"),
        "FF9": ("m", "$B4/$B5/$B6", "240 Hz clock"),
    }),
    ("Vibrato depth slide", "pitch", {
        "FF4": (None, "-", ""), "FF5": (None, "-", ""), "FF6": (None, "-", ""),
        "FF1": (None, "-", ""), "FF2": (None, "-", ""), "FF3": (None, "-", ""),
        "FF7": ("m", "$DD len tgt", "used: decays to 0"),
        "FF8": ("d", "$DD len tgt", "0 uses"),
        "FF9": ("d", "$DD len tgt", "0 uses"),
    }),
    ("Vibrato rate slide", "pitch", {
        "FF7": (None, "-", ""), "FF8": (None, "-", ""),
        "FF1": (None, "-", ""), "FF2": (None, "-", ""), "FF3": (None, "-", ""),
        "FF4": (None, "-", ""), "FF5": (None, "-", ""), "FF6": (None, "-", ""),
        "FF9": ("u", "$E4 (3)", "width proven, semantics not"),
    }),
    ("Tremolo (volume LFO)", "volume", {
        "FF1": ("d", "env $EC-$EF", "triangle, +-4/15"),
        "FF2": ("d", "longhand envs", "square, one-sided down"),
        "FF3": ("d", "sust/release", "loops to full volume"),
        "FF4": ("d", "$D7/$E7", "rate law [U]"),
        "FF5": ("m", "$D9/$DA", "depth [U]"),
        "FF6": ("d", "$CB/$CC", "same law as vibrato"),
        "FF7": ("d", "$B8/$B9/$BA", "vol x (1+-depth/128)"),
        "FF8": ("m", "$B8/$B9/$BA", "5 events, 1 song"),
        "FF9": ("d", "$B8/$B9/$BA", "unused"),
    }),
    ("Tremolo depth slide", "volume", {
        "FF1": (None, "-", ""), "FF2": (None, "-", ""), "FF3": (None, "-", ""),
        "FF4": (None, "-", ""), "FF5": (None, "-", ""), "FF6": (None, "-", ""),
        "FF7": ("d", "$DE len tgt", "0 corpus uses"),
        "FF8": ("d", "$DE len tgt", "0 uses"),
        "FF9": ("d", "$DE len tgt", "0 uses"),
    }),
    ("Pan LFO", "pan", {
        "FF1": (None, "-", "mono"), "FF2": (None, "-", "mono"), "FF3": (None, "-", "mono"),
        "FF4": ("d", "$D9/$E9", "has a DELAY operand"),
        "FF5": ("m", "$DB/$DC", "no delay; 0.75 u/u depth"),
        "FF6": (None, "-", "NO pan LFO - $CD is a slide"),
        "FF7": ("d", "$BC/$BD/$BE", "no delay; rate+shape"),
        "FF8": ("m", "$BC/$BD/$BE", "3 events, 1 song"),
        "FF9": ("d", "$BC/$BD/$BE", "unused"),
    }),
    ("Pan LFO depth slide", "pan", {
        "FF1": (None, "-", ""), "FF2": (None, "-", ""), "FF3": (None, "-", ""),
        "FF4": (None, "-", ""), "FF5": (None, "-", ""), "FF6": (None, "-", ""),
        "FF7": ("d", "$DF len tgt", "0 corpus uses"),
        "FF8": ("d", "$DF", "dropped by the importer"),
        "FF9": ("d", "$DF", "0 uses"),
    }),
    ("Pan slide / fade", "pan", {
        "FF1": (None, "-", "mono"), "FF2": (None, "-", "mono"), "FF3": (None, "-", "mono"),
        "FF4": ("d", "$F3", "len 0 = set"),
        "FF5": ("d", "$D5", ""),
        "FF6": ("d", "$CD/$CE $C7", "$CD = slide, NOT an LFO"),
        "FF7": ("m", "$AB", ""),
        "FF8": ("m", "$AB", "92 events"),
        "FF9": ("m", "$AB", ""),
    }),
    ("Pitch slide / portamento", "oneshot", {
        "FF1": (None, "-", ""),
        "FF2": ("d", "pitch env", "one-shot ramps"),
        "FF3": ("d", "$F8 sweep", "hardware $4001/$4005"),
        "FF4": ("d", "$D6/$E6", "state, reloaded per note"),
        "FF5": ("m", "$D6", "len op+1; register-linear"),
        "FF6": ("d", "$C8", "accumulates across notes"),
        "FF7": ("m", "$A4 $DA/$DB", ""),
        "FF8": ("m", "$A4 $DA/$DB", "12 events"),
        "FF9": ("d", "$A4 $DA/$DB", "portamento unused"),
    }),
    ("Pitch mod (chip FM)", "chip", {
        "FF1": (None, "-", ""), "FF2": (None, "-", ""), "FF3": (None, "-", ""),
        "FF4": ("d", "$EE/$EF", "PMON bitmap"),
        "FF5": ("d", "$E0/$E1", "DSP $2D"),
        "FF6": ("d", "$D2/$D3", "per-group; NON-disjoint"),
        "FF7": ("d", "$C6/$C7 $D2/$D3", "decoded, not synthesised"),
        "FF8": ("d", "$C6/$C7 $D2/$D3", "0 uses"),
        "FF9": ("d", "$C6/$C7", "0 uses"),
    }),
    ("Pitch/volume side chain", "chip", {
        "FF1": (None, "-", ""), "FF2": (None, "-", ""), "FF3": (None, "-", ""),
        "FF4": (None, "-", ""), "FF5": (None, "-", ""), "FF6": (None, "-", ""),
        "FF7": ("u", "$D4-$D7", "names inferred, routing [U]"),
        "FF8": ("u", "$D4-$D7", "0 uses"),
        "FF9": ("d", "$D4-$D7", "unused"),
    }),
]

FAMILY_TINT = {
    "pitch": (46, 230, 200),
    "volume": (120, 200, 250),
    "pan": (230, 200, 120),
    "oneshot": (200, 160, 250),
    "chip": (160, 160, 170),
}

EVIDENCE_FILL = {"m": MEASURED_BG, "d": READ_BG, "u": UNVERIFIED_BG}


def main():
    cols = len(GAMES)
    left, col_w, row_h = 250, 148, 64
    top = 120
    width = left + cols * col_w + 30
    height = top + len(ROWS) * row_h + 110
    img = Image.new("RGB", (width, height), BG)
    d = ImageDraw.Draw(img)
    d.text((20, 16), "AKAO modulators - which game has which, and in what bytes",
           font=F_TITLE, fill=INK)
    d.text((20, 46), "One row per modulator, one column per driver. Green = measured (corpus census or "
                     "hardware trace); blue = read from the driver's own data; amber = opcode proven, "
                     "semantics not; grey = genuinely absent.", font=F_SUB, fill=DIM)
    d.text((20, 66), "Every cell cites the measured audit (docs/82) or the cross-driver matrix (docs/77). "
                     "NES pan rows are absent because the 2A03 is mono - a fact, not a gap.", font=F_SUB, fill=DIM)

    for c, game in enumerate(GAMES):
        x = left + c * col_w
        d.text((x + col_w // 2 - 18, top - 30), game, font=F_HEAD, fill=INK)

    for r, (label, family, cells) in enumerate(ROWS):
        y = top + r * row_h
        tint = FAMILY_TINT[family]
        d.text((20, y + 8), label, font=F_ROW, fill=tint)
        if r % 2 == 0:
            d.rectangle((left - 8, y - 3, width - 20, y + row_h - 9), fill=(18, 18, 21))
        for c, game in enumerate(GAMES):
            x = left + c * col_w
            cell = cells.get(game)
            box = (x + 4, y, x + col_w - 12, y + row_h - 14)
            if cell is None or cell[0] is None:
                d.rounded_rectangle(box, radius=5, fill=ABSENT_BG, outline=GRID)
                line1 = cell[1] if cell else "-"
                line2 = cell[2] if cell else ""
                d.text((box[0] + 8, box[1] + 5), line1, font=F_CELL, fill=ABSENT_INK)
                if line2:
                    d.text((box[0] + 8, box[1] + 23), line2, font=F_TINY, fill=ABSENT_INK)
                continue
            ev, line1, line2 = cell
            d.rounded_rectangle(box, radius=5, fill=EVIDENCE_FILL[ev], outline=GRID)
            d.text((box[0] + 8, box[1] + 5), line1, font=F_CELL, fill=INK)
            if line2:
                d.text((box[0] + 8, box[1] + 23), line2, font=F_TINY, fill=DIM)

    fy = top + len(ROWS) * row_h + 18
    d.text((20, fy), "Reading notes: FF6's vibrato operand ROLES are swapped vs FF4/FF5 - raw order is "
                     "(delay, depth, rate) and the depth is the rate law's divisor (docs/49 section 14.3). "
                     "FF4/FF5/FF6 write PITCH at their own clocks (214.6 Hz stepper, 111.1/(r+1) Hz, "
                     "kFf6LfoStepHz) vs the PS1 243.858/240 Hz clocks (docs/82).", font=F_SUB, fill=DIM)
    d.text((20, fy + 20), "The pan-LFO row is where the family diverges hardest: FF4's has a delay operand "
                          "the PS1 opcode cannot carry, FF5's has none either, and FF6 has no pan LFO at all - "
                          "its $CD is a pan SLIDE, and converting it as an LFO produces an oscillation where "
                          "the driver produces a ramp (docs/50).", font=F_SUB, fill=DIM)
    d.text((20, fy + 40), "Sources: docs/82 (the measured LFO oracle), docs/77 (the cross-driver matrix, "
                          "with the disputed-cells register), docs/43 (NES APU traces), docs/24/44/49/50/58/63/71 "
                          "(the per-driver references). Generated by tools/make_modulator_support_matrix.py.",
           font=F_SUB, fill=DIM)
    img.save(OUT)
    print("wrote %s (%d modulator rows x %d drivers)" % (OUT, len(ROWS), cols))


if __name__ == "__main__":
    main()
