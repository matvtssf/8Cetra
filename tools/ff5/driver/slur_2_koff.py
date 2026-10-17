"""ITEM 2 - is $BD a KOFF request? Traced from the request bit to the DSP register.

Method: a full LINEAR sweep of the driver region $0200-$19FF with my own decoder, collecting
every instruction that names one of the candidate direct-page bytes ($BB $BC $BD $BF $CF
$D0) or the absolute addresses $00CF/$00D0, plus every site that touches the DSP ports
$F2/$F3. Linear rather than walk-based, because the FLUSH routine may be reached by a path my
recursive walk does not follow, and a missed reference here would be a silent false negative.

Then the DSP write sites are disassembled so the register number each one selects is visible:
a KOFF request must end up writing DSP register $5C (or the driver's own voice-off path).
"""
from __future__ import annotations
from pathlib import Path

import os
import sys
from collections import defaultdict

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from spc import load_all  # noqa: E402
from spc700 import decode_one  # noqa: E402

ROOT = str(Path(__file__).resolve().parents[3])
FIXTURE = os.path.join(ROOT, "FF5SNES")
LO, HI = 0x0200, 0x1A00
WATCH_DP = {0xBB, 0xBC, 0xBD, 0xBF, 0xCF, 0xD0, 0x3C, 0x3D}
WATCH_ABS = {0x00CF, 0x00D0, 0x00BC, 0x00BD, 0x00BF}


def main() -> None:
    aram = load_all(FIXTURE)[0].aram
    dpref: dict[int, list[tuple[int, str, str]]] = defaultdict(list)
    absref: dict[int, list[tuple[int, str]]] = defaultdict(list)
    ports: list[tuple[int, str]] = []

    pc = LO
    while pc < HI:
        op = aram[pc]
        txt, ln, kind = decode_one(aram, 0, pc)
        raw = list(aram[pc:pc + ln])
        # dp operand positions depend on the addressing mode; take every operand byte and,
        # conservatively, record it as a dp reference when the mnemonic is dp-addressed
        if kind in ("dp", "dpx", "dpy"):
            v = raw[1]
            if v in WATCH_DP:
                dpref[v].append((pc, txt, " ".join(f"{b:02X}" for b in raw)))
        elif kind == "dpdp":
            for v in (raw[1], raw[2]):
                if v in WATCH_DP:
                    dpref[v].append((pc, txt, " ".join(f"{b:02X}" for b in raw)))
        elif kind in ("abs", "absx", "absy"):
            v = raw[1] | (raw[2] << 8)
            if v in WATCH_ABS:
                absref[v].append((pc, txt))
        if op in (0xCB, 0xC4) and ln >= 2 and raw[1] in (0xF2, 0xF3):
            ports.append((pc, " ".join(f"{b:02X}" for b in raw) + "   " + txt))
        pc += ln

    print(f"linear sweep of ${LO:04X}-${HI - 1:04X}: complete, every instruction decoded")
    print()
    print("DIRECT-PAGE references to the candidate request/shadow bytes")
    for v in sorted(dpref):
        print(f"  dp ${v:02X}: {len(dpref[v])} site(s)")
        for pc, txt, raw in dpref[v][:16]:
            print(f"    ${pc:04X}  {raw:12s} {txt}")
    print()
    print("ABSOLUTE references $00CF/$00D0 (the TSET1/TCLR1 targets)")
    for v in sorted(absref):
        print(f"  !${v:04X}: {len(absref[v])} site(s)")
        for pc, txt in absref[v][:16]:
            print(f"    ${pc:04X}  {txt}")
    print()
    print("DSP PORT writes ($F2 = register select, $F3 = data)")
    for pc, t in ports:
        print(f"  ${pc:04X}  {t}")
    print()

    print("=" * 84)
    print("THE DSP WRITE ROUTINES, disassembled in context")
    print("=" * 84)
    for lo, hi, label in ((0x0230, 0x02A8, "the boot/init writer"),
                          (0x0645, 0x0670, "the writer effects-auditor calls the only one"),
                          (0x0E00, 0x0E40, "the region the Lead calls the flush")):
        print(f"--- {label}: ${lo:04X}-${hi - 1:04X} ---")
        pc = lo
        while pc < hi:
            txt, ln, kind = decode_one(aram, 0, pc)
            raw = " ".join(f"{b:02X}" for b in aram[pc:pc + ln])
            mark = ""
            if aram[pc] in (0xCB, 0xC4) and ln >= 2 and aram[pc + 1] in (0xF2, 0xF3):
                mark = "   <== DSP PORT"
            if aram[pc] in (0x8D, 0xCD, 0xE8) and ln >= 2:
                mark = f"   (immediate ${aram[pc + 1]:02X})"
            print(f"  ${pc:04X}  {raw:10s} {txt:24s}{mark}")
            pc += ln
        print()

    print("WHERE DOES Y BECOME $5C (KOFF)?  every instruction setting Y to an immediate near")
    print("the KOFF/KON register numbers, in the same basic block as a DSP port write:")
    pc = LO
    while pc < HI:
        op = aram[pc]
        txt, ln, kind = decode_one(aram, 0, pc)
        if op == 0x8D and aram[pc + 1] in (0x4C, 0x5C, 0x4D, 0x5D):
            print(f"  ${pc:04X}  MOV Y,#${aram[pc + 1]:02X}"
                  f"   ({'KON' if aram[pc+1] == 0x4C else 'KOFF' if aram[pc+1] == 0x5C else 'other'})")
        pc += ln


if __name__ == "__main__":
    main()
