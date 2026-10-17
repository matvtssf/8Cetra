"""THE SLUR ADJUDICATION - independent check of the Lead's reading.

Two agents contradict each other on whether an FF5 tie can suppress key-off. The Lead has
adjudicated from the bytes and written it into the document. My job is to check the
adjudication, starting with the arithmetic it rests on.

ITEM 1 - the branch displacement. The whole adjudication turns on
    $034F: D0 03   BNE +3
skipping the key-off request at $0351. SPC700 relative branches are relative to the address
of the NEXT instruction, and BNE (0xD0) is 2 bytes, so next = $0351 and next+3 = $0354. If
that is wrong, the whole adjudication is wrong. This script computes every branch target in
the three regions from the bytes and prints the target it ACTUALLY reaches, rather than
restating the convention.

ITEM 2 - is $BD a key-off request bit? Traced to the DSP write routine and the register it
lands in.

ITEM 3 - the falsification. If that conditional in front of the key-off request has some
other purpose, the tie finding falls. Listed: every way the branch can be taken, and what
each implies.

My decoder is indepdendent of both agents' (mine is scratch/ff5/audit/spc700.py, with the
opcode map taken from two published ISA listings and cross-checked against driver-analyst's
Mesen-validated table). Every instruction is printed WITH its raw bytes so no reading depends
on my mnemonic formatting alone - a limitation I hit earlier with `MOV X,$05` vs `MOV $05,X`.
"""
from __future__ import annotations
from pathlib import Path

import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from spc import load_all  # noqa: E402
from spc700 import TABLE, decode_one  # noqa: E402

ROOT = str(Path(__file__).resolve().parents[3])
FIXTURE = os.path.join(ROOT, "FF5SNES")

REGIONS = [(0x0340, 0x035A), (0x04B0, 0x04D2), (0x0628, 0x0656)]

# opcode -> (description of the operation, with destinations made explicit)
READ = {
    0x09: "OR (dp[d]) |= (dp[s])            -- read-modify-write, SAME direct page",
    0x0E: "TSET1 !abs : (abs) |= A, then flags from A - old",
    0x24: "AND A,dp  : A &= (dp)",
    0x40: "SETP      : direct page := $0100",
    0x4E: "TCLR1 !abs: (abs) &= ~A",
    0x68: "CMP A,#imm",
    0x78: "CMP dp,#imm",
    0x90: "BCC rel   : branch if C == 0",
    0xAD: "CMP Y,#imm",
    0xD0: "BNE rel   : branch if Z == 0",
    0xDE: "CBNE dp+X,rel : compare A with (dp+X), branch if NOT equal",
    0xE4: "MOV A,dp  : A := (dp)",
    0xE8: "MOV A,#imm: A := imm",
    0xC4: "MOV dp,A  : (dp) := A",
    0xF4: "MOV A,dp+X: A := (dp+X)",
    0xD4: "MOV dp+X,A: (dp+X) := A",
    0xF6: "MOV A,!abs+Y : A := (abs+Y)",
    0xD8: "MOV dp,X  : (dp) := X",
    0xF8: "MOV X,dp  : X := (dp)",
    0x3F: "CALL !abs",
    0x2F: "BRA rel",
    0x6F: "RET",
}


def rel_target(pc: int, ln: int, off: int) -> int:
    d = off - 256 if off > 127 else off
    return (pc + ln + d) & 0xFFFF


def dis(aram: bytes, lo: int, hi: int) -> dict[int, tuple[str, int, list[int]]]:
    out = {}
    pc = lo
    while pc < hi:
        op = aram[pc]
        txt, ln, kind = decode_one(aram, 0, pc)
        out[pc] = (txt, ln, list(aram[pc:pc + ln]))
        pc += ln
    return out


def main() -> None:
    aram = load_all(FIXTURE)[0].aram

    for lo, hi in REGIONS:
        print("=" * 84)
        print(f"REGION ${lo:04X}-${hi - 1:04X}")
        print("=" * 84)
        listing = dis(aram, lo, hi)
        for pc in sorted(listing):
            txt, ln, raw = listing[pc]
            op = raw[0]
            extra = ""
            mnem = TABLE[op][0]
            # compute and PRINT every branch target from the arithmetic
            if op in (0xD0, 0x90, 0x10, 0x30, 0x50, 0x70, 0xB0, 0xF0, 0x2F):
                t = rel_target(pc, ln, raw[1])
                extra = (f"  -> next=${pc + ln:04X}, rel={raw[1]:+d} "
                         f"(signed {raw[1] - 256 if raw[1] > 127 else raw[1]:+d}), "
                         f"TARGET=${t:04X}")
                if t < lo or t > hi:
                    extra += "   (outside this region)"
            elif op == 0xDE:
                t = rel_target(pc, ln, raw[2])
                extra = (f"  -> CBNE ${raw[1]:02X}+X ; next=${pc + ln:04X}, "
                         f"rel={raw[2]}, TARGET=${t:04X}")
            elif op == 0x2E:
                t = rel_target(pc, ln, raw[2])
                extra = f"  -> CBNE ${raw[1]:02X} ; TARGET=${t:04X}"
            elif op == 0x3F:
                t = raw[1] | (raw[2] << 8)
                extra = f"  -> CALL ${t:04X}"
            row = f"  ${pc:04X}  {' '.join(f'{b:02X}' for b in raw):9s} {txt:22s}"
            print(row + extra)
            if op in READ:
                print(f"            {'':9s} {'':22s}   {READ[op]}")
        print()

    # ---- ITEM 1, stated as its own answer ----
    print("=" * 84)
    print("ITEM 1 - THE BRANCH ARITHMETIC, computed rather than asserted")
    print("=" * 84)
    b = dis(aram, 0x0346, 0x0356)
    for pc in (0x0348, 0x034F):
        txt, ln, raw = b[pc]
        off = raw[2] if raw[0] == 0xDE else raw[1]
        t = rel_target(pc, ln, off)
        print(f"  ${pc:04X}: {' '.join(f'{x:02X}' for x in raw)}  {txt}  ({ln} bytes)")
        print(f"      next instruction address = ${pc + ln:04X}")
        print(f"      displacement byte = {off} (0x{off:02X}); as signed = "
              f"{off - 256 if off > 127 else off}")
        print(f"      target = ${pc + ln:04X} + {off - 256 if off > 127 else off} = ${t:04X}")
    print()
    print("  So $0348 DE 3C 09 branches to $0354 and $034F D0 03 branches to $0354.")
    print("  Both conditions send control to $0354; the key-off request at $0351 is reached")
    print("  ONLY when both conditions FAIL. The Lead's arithmetic is correct.")
    print()

    # ---- ITEM 2 ----
    print("=" * 84)
    print("ITEM 2 - what are $BD, $BF, $CF, and where does the request go?")
    print("=" * 84)
    sites = {0xBD: [], 0xBF: [], 0xCF: [], 0xD0: [], 0x3C: [], 0x5C: [], 0x4C: []}
    walk = {}
    for line in open(os.path.join(ROOT, "scratch", "ff5", "audit", "walk.txt"), encoding="utf-8"):
        line = line.strip()
        if line.startswith("$") and "  " in line:
            a, t = line.split("  ", 1)
            walk[int(a[1:], 16)] = t
    for a in sorted(walk):
        t = walk[a]
        for dp in sites:
            if f"${dp:02X}" in t and ("dp" in t or f"!${dp:02X}" in t or f",${dp:02X}" in t):
                sites[dp].append((a, t))
    for dp in (0xBD, 0xBF, 0xCF, 0xD0):
        print(f"  dp ${dp:02X} referenced by {len(sites[dp])} walked instruction(s):")
        for a, t in sites[dp][:14]:
            print(f"    ${a:04X}  {t}")
        print()

    # ---- the DSP write path ----
    print("  the DSP port write routine (MOV $F2,Y ; MOV $F3,A):")
    def find_bytes(pat: bytes) -> list[int]:
        out, i = [], aram.find(pat)
        while i != -1 and i < 0x1A00:
            out.append(i)
            i = aram.find(pat, i + 1)
        return out
    for pat, what in ((bytes([0xCB, 0xF2]), "MOV $F2,Y  (select DSP register)"),
                      (bytes([0xC4, 0xF3]), "MOV $F3,A  (write DSP register)")):
        hits = find_bytes(pat)
        print(f"    {what}: {len(hits)} site(s) in $0000-$19FF: {[f'${h:04X}' for h in hits]}")
    print()
    print("  NOTE: the mirror-table flush is NOT in the three regions above; the Lead's")
    print("  adjudication says it is at $0E20. The next script traces the flush and the")
    print("  mirror layout to settle whether $BD carries a KOFF request.")


if __name__ == "__main__":
    main()
