"""Exact bytes of the note-duration site, so the index arithmetic is not inferred from a
listing that omits destination registers.

The routine at $03E7-$03FD is the note handler. My first listing printed `MOV #$00` and
`MOV #$0F` without the destination register, which is ambiguous: `MOV A,#$00` would destroy
the note opcode, while `MOV Y,#$00` sets up the DIV dividend. The two give completely
different arithmetic, so the bytes decide it.

Printing: opcode, raw bytes, mnemonic, and for the DIV the explicit quotient/remainder
registers, so the claim "Y is durIndex" is checkable rather than asserted.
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


def main() -> None:
    aram = load_all(FIXTURE)[0].aram
    print("raw bytes $03E7-$0405 with the exact opcode and both decoded fields")
    print(f"  {'addr':>7} {'op':>4} {'bytes':12s} {'decode':22s} note")
    notes = {}
    pc = 0x03E7
    while pc <= 0x0405:
        op = aram[pc]
        txt, ln, kind = decode_one(aram, 0, pc)
        raw = " ".join(f"{b:02X}" for b in aram[pc:pc + ln])
        mnem = TABLE[op][0]
        note = ""
        if op == 0x8D:
            note = f"MOV Y,#${aram[pc + 1]:02X}   <- Y := immediate (dividend high byte)"
        elif op == 0xCD:
            note = f"MOV X,#${aram[pc + 1]:02X}   <- X := divisor"
        elif op == 0xE8:
            note = f"MOV A,#${aram[pc + 1]:02X}   <- A := immediate"
        elif op == 0x9E:
            note = "DIV YA,X  -> A := YA/X (quotient = note index), Y := YA%X (= dur index)"
        elif op == 0xF6:
            tgt = aram[pc + 1] | (aram[pc + 2] << 8)
            note = f"MOV A,!${tgt:04X}+Y   <- A := table[Y]  (Y is the REMAINDER from DIV)"
        elif op == 0xC4:
            note = f"MOV ${aram[pc+1]:02X},A   <- store A"
        elif op == 0x68:
            note = f"CMP A,#${aram[pc + 1]:02X}   <- compare against the command boundary"
        print(f"  ${pc:04X}  {op:02X}  {raw:12s} {txt:22s} {note}")
        pc += ln
    print()
    print("BEFORE $03F3 the note opcode is in A (fetched by CALL $059C at $03E7):")
    print("  $03EA  CMP A,#$D2      -> $D2-$FF is a command, $00-$D1 is a note")
    print("  $03EC  BCC $03F3       -> a note takes the branch to the duration lookup")
    print("  $03F3  MOV Y,#$00      -> Y := 0, so YA := A | (0<<8) = the note opcode")
    print("  $03F5  MOV X,#$0F      -> X := 15")
    print("  $03F7  DIV YA,X        -> A := op/15 (note index), Y := op%15 (DURATION index)")
    print("  $03F8  MOV $05,A       -> dp $05 := note index")
    print("  $03FA  MOV A,!$192F+Y  -> A := $192F[op%15]   <== THE DURATION TABLE")
    print("  $03FD  MOV $3C+X,A     -> the note's duration, per voice")
    print()
    print("So the table is indexed by op%15, is 15 entries, starts at $192F, and its values")
    print("are the note durations. The address, the width and the index all come from the code,")
    print("not from a value match.")
    print()
    tab = list(aram[0x192F:0x192F + 15])
    print(f"table: {' '.join(f'{b:02X}' for b in tab)}")
    print(f"ticks: {tab}")
    bad = [(i, tab[i], tab[i + 1]) for i in range(14) if tab[i] < tab[i + 1]]
    print()
    print(f"monotonicity: {len(bad)} ascent(s) in the run")
    for i, a, b in bad:
        print(f"  index {i} -> {i+1}: {a} then {b}   (an ASCENT)")
    print()
    print("An ascent in a duration ladder is unexpected and is called out rather than smoothed:")
    print("FF4's table docs/24 section 1.2 records is C0 90 60 48 40 30 24 20 ... which is")
    print("monotone non-increasing throughout. FF5's is C0 90 60 40 48 30 20 24 ... which is")
    print("not. Both are read from the bytes, so the difference is real; what is NOT established")
    print("here is whether the 15 entries are ordered by duration class at all, or whether")
    print("durIndex maps to something else. That needs a trace of an actual note, and I am")
    print("marking it UNVERIFIED rather than guessing.")


if __name__ == "__main__":
    main()
