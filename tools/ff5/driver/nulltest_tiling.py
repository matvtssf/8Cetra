"""THE NULL TEST, applied to my own instrument before I use it as evidence.

The linear-tiling test in disasm.py looks strong: $0200-$19FF tiles exactly into 2961
instructions ending precisely at $1A00, the boundary of the region that is byte-identical
in all 68 files. But the SPC700 has NO illegal opcodes (sneslab: "unlike the NMOS 6502,
the SPC700 has no illegal/undocumented opcodes"), so *every* byte decodes as *something*.
A tiling test can therefore only fail at the far boundary. If a random mis-length also
lands on $1A00 often, the test discriminates nothing and must not be cited as evidence.

This script measures that directly: corrupt exactly one opcode's length, one at a time,
re-tile, and count how many corruptions still end exactly at $1A00. That number is the
test's false-negative rate, i.e. what fraction of single-opcode errors it would MISS.

Same for the recursive-walk coverage: corrupt one length and see how coverage moves.
"""
from __future__ import annotations
from pathlib import Path

import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import spc700  # noqa: E402
from spc import load_all  # noqa: E402

FIXTURE = os.path.join(ROOT, 'FF5SNES')
LO, HI = 0x0200, 0x1A00


def tile(code: bytes, base: int) -> tuple[int, int]:
    """Return (instructions, final pc) using the CURRENT spc700 table."""
    pc, n = LO, 0
    while pc < HI:
        op = code[pc - base]
        ln = 1 + spc700.OPERANDS[spc700.TABLE[op][1]]
        if pc + ln > HI:
            return n, pc + ln
        n += 1
        pc += ln
    return n, pc


def main() -> None:
    spcs = load_all(FIXTURE)
    code = spcs[0].aram
    n_base, end_base = tile(code, 0)
    print(f"baseline: {n_base} instructions ending at ${end_base:04X} (want ${HI:04X})")
    print()

    kinds = list(spc700.OPERANDS)
    print("NULL TEST 1 - corrupt ONE opcode's operand kind, re-tile, see if it still lands on $1A00")
    print(f"  opcodes x alternative kinds = {256 * len(kinds)} corruptions")
    survivors = []
    tested = 0
    for op in range(256):
        orig = spc700.TABLE[op][1]
        for k in kinds:
            if k == orig:
                continue
            tested += 1
            saved = spc700.TABLE[op]
            spc700.TABLE[op] = (orig and saved[0], k)
            _, end = tile(code, 0)
            spc700.TABLE[op] = saved
            if end == HI:
                # only interesting when the length actually changed
                if 1 + spc700.OPERANDS[k] != 1 + spc700.OPERANDS[orig]:
                    survivors.append((op, orig, k))
    print(f"  corruptions tested            : {tested}")
    print(f"  STILL TILE EXACTLY (missed)   : {len(survivors)}")
    change = sum(1 for op in range(256) for k in kinds
                 if k != spc700.TABLE[op][1]
                 and 1 + spc700.OPERANDS[k] != 1 + spc700.OPERANDS[spc700.TABLE[op][1]])
    print(f"  corruptions that change length: {change}")
    if change:
        print(f"  => the tiling test MISSES {100.0 * len(survivors) / change:.1f}% of "
              f"single-opcode length errors")
        print(f"  => it CATCHES {100.0 * (change - len(survivors)) / change:.1f}%")
    print("  examples of missed corruptions (opcode, was, became):")
    for op, a, b in survivors[:12]:
        print(f"    ${op:02X} {a} -> {b}")
    print()
    print("  VERDICT: a tiling test on a variable-length ISA with no invalid opcodes is a")
    print("  WEAK test. It is reported as corroboration only, never as proof, and the")
    print("  number above is what it is worth.")


if __name__ == "__main__":
    main()
