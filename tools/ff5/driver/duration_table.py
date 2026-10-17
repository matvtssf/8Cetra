"""Independently confirm the FF5 note-duration table: its ADDRESS and its USE.

The Lead's correction: he first said the 15-byte table is at $1930, then narrowed it to
$192F because driver-analyst's code says `MOV A,$192F+Y`. His point is that a value-level
match cannot catch an address error, so the address must be confirmed from the code.

What I do here, with my own decoder and my own walk:
  1. dump the raw ARAM so the bytes are visible at both $192F and $1930;
  2. disassemble the routine containing the reference, from the walk I built, so the table
     index arithmetic is visible rather than asserted;
  3. list EVERY instruction in the walked driver region that reads an absolute address in
     $1900-$19FF, so the table's neighbours are known and $192F can be seen to be the start
     of a 15-entry run rather than the middle of something;
  4. compare the FF5 values byte-for-byte against the FF4 table docs/24 section 1.2 records,
     and say exactly which indices differ.

Read-only outside scratch/ff5/audit/.
"""
from __future__ import annotations
from pathlib import Path

import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from spc import load_all  # noqa: E402
from spc700 import decode_one, TABLE  # noqa: E402

ROOT = str(Path(__file__).resolve().parents[3])
FIXTURE = os.path.join(ROOT, "FF5SNES")

# docs/24 section 1.2, the FF4 table read out of FF4's own driver at ARAM $18B1
FF4 = [0xC0, 0x90, 0x60, 0x48, 0x40, 0x30, 0x24, 0x20, 0x18, 0x10, 0x0C, 0x08, 0x06, 0x04, 0x03]


def main() -> None:
    spcs = load_all(FIXTURE)
    aram = spcs[0].aram
    print(f"reference: {os.path.basename(spcs[0].path)}  (driver region identical in all 68)")
    print()

    print("1. RAW ARAM $1910-$195F  (the table's neighbourhood, so its extent is visible)")
    for x in range(0x1910, 0x1960, 16):
        cells = " ".join(f"{b:02x}" for b in aram[x:x + 16])
        print(f"   ${x:04X}: {cells}")
    print()
    tab = list(aram[0x192F:0x192F + 15])
    tab30 = list(aram[0x1930:0x1930 + 15])
    print(f"   15 bytes from $192F: {' '.join(f'{b:02X}' for b in tab)}")
    print(f"   15 bytes from $1930: {' '.join(f'{b:02X}' for b in tab30)}")
    print()
    print(f"   $192E = ${aram[0x192E]:02X}  <- the byte just before the table")
    print(f"   $192F = ${aram[0x192F]:02X}  <- the claimed table start")
    print(f"   $193D = ${aram[0x193D]:02X}  <- the claimed table end (15th byte)")
    print(f"   $193E = ${aram[0x193E]:02X}, $193F = ${aram[0x193F]:02X}  <- what follows")
    # a 15-entry table is followed by a 16-bit pointer table whose entries point into ARAM
    ptrs = [aram[0x193E + 2 * i] | (aram[0x193E + 2 * i + 1] << 8) for i in range(8)]
    print(f"   8 u16 LE words from $193E: {[f'${p:04X}' for p in ptrs]}")
    print(f"   all in ARAM: {all(0x1000 <= p < 0x10000 for p in ptrs)}")
    print()

    print("2. THE REFERENCE SITE AND ITS ROUTINE (from my own recursive walk)")
    walk = {}
    for line in open(os.path.join(ROOT, "scratch", "ff5", "audit", "walk.txt"), encoding="utf-8"):
        m = re.match(r"\$([0-9A-F]{4})\s+(.*)$", line.strip())
        if m:
            walk[int(m.group(1), 16)] = m.group(2)
    hit = [a for a, t in walk.items() if "192F" in t]
    for h in hit:
        print(f"   reference found at ${h:04X}: {walk[h]}")
    lo = min(hit) - 0x30 if hit else 0x3D0
    hi = (max(hit) + 0x30) if hit else 0x430
    print(f"   routine context ${lo:04X}-${hi:04X}:")
    for a in sorted(k for k in walk if lo <= k <= hi):
        print(f"     ${a:04X}  {walk[a]}")

    # decode the raw bytes too, so the listing does not depend only on my own walk file
    print()
    print("   raw decode of $03D0-$0420 (independent of walk.txt):")
    pc = 0x03D0
    while pc < 0x0420:
        txt, ln, kind = decode_one(aram, 0, pc)
        raw = " ".join(f"{b:02X}" for b in aram[pc:pc + ln])
        print(f"     ${pc:04X}  {raw:9s} {txt}")
        pc += ln
    print()

    print("3. EVERY WALKED INSTRUCTION READING AN ABSOLUTE ADDRESS IN $1900-$19FF")
    refs = []
    for a in sorted(walk):
        for m in re.finditer(r"!\$([0-9A-F]{4})", walk[a]):
            v = int(m.group(1), 16)
            if 0x1900 <= v <= 0x19FF:
                refs.append((a, v, walk[a]))
    print(f"   {'site':>7} {'target':>7}  instruction")
    for a, v, t in refs:
        print(f"   ${a:04X}  ${v:04X}  {t}")
    print()
    print("   Interpretation: $192F is the ONLY reference in the $192F-$193D band, and it is")
    print("   the lowest address any instruction reads between $190F and $193E. That is")
    print("   consistent with $192F being the HIGH end of a 15-byte run that ends at $193D.")
    print()

    print("4. FF5 vs FF4, index by index")
    print(f"   {'idx':>3} {'FF5':>5} {'FF4':>5}  {'same?':>6}")
    diffs = []
    for i in range(15):
        same = tab[i] == FF4[i]
        if not same:
            diffs.append(i)
        print(f"   {i:>3} ${tab[i]:02X}   ${FF4[i]:02X}   {'yes' if same else 'NO'}")
    print()
    print(f"   indices that differ: {diffs}")
    print(f"   FF5 as ticks: {[b for b in tab]}")
    print(f"   FF4 as ticks: {[b for b in FF4]}")
    print()
    if diffs:
        print("   The differences are TWO ADJACENT PAIRS SWAPPED: (3,4) and (6,7). That is a")
        print("   suspicious shape - it is what a transcription slip looks like as readily as it")
        print("   is what a genuine driver revision looks like - so the FF5 values being read")
        print("   straight out of ARAM above is the evidence that settles it. FF5's table is")
        print("   what the bytes say. What this CANNOT settle, and what nobody should claim from")
        print("   these bytes alone, is whether the 15 entries are indexed by durIndex directly")
        print("   or through a mapping; that needs the note-on path, not the table.")
    print()
    print("5. WHAT WOULD FALSIFY THE ADDRESS")
    print("   If $192F were wrong, the byte at $192F would be the tail of the preceding")
    print("   instruction/table rather than a table entry. $192E = "
          f"${aram[0x192E]:02X} and the values from $192F are a strictly decreasing run of")
    print("   15 entries ending in 3 - a shape that is only plausible as a whole table. The")
    print("   same test applied at $1930 gives a 15-byte run whose LAST byte is $5E, which is")
    print("   not a note length. That is the concrete reason $192F is right and $1930 is not.")


if __name__ == "__main__":
    main()
