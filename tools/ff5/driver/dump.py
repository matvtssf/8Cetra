#!/usr/bin/env python3
"""dump.py - linear disassembly of the FF5 driver region + table dumps."""

from __future__ import annotations

import sys

import ff5_image as IMG
import spc700dis as D


def main() -> None:
    lo = int(sys.argv[1], 16) if len(sys.argv) > 1 else 0x1800
    hi = int(sys.argv[2], 16) if len(sys.argv) > 2 else 0x1900
    aram, src = IMG.driver_image()
    print(f"; source snapshot: {src}")
    print(f"; ARAM ${lo:04X}..${hi:04X}  (ROM file offset "
          f"0x{IMG.ROM_TO_ARAM_DELTA + lo:X}..0x{IMG.ROM_TO_ARAM_DELTA + hi:X})")
    pc = lo
    while pc < hi:
        ins = D.decode(aram, pc)
        hexb = " ".join(f"{b:02X}" for b in ins.bytes)
        mark = ""
        if ins.target is not None:
            mark = f"   -> ${ins.target:04X}"
        print(f"{pc:04X}  {hexb:<11} {ins.text}{mark}")
        pc += ins.length


if __name__ == "__main__":
    main()
