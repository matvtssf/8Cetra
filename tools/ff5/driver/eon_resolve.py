"""Does the DSP-write routine at $0655 modify A? That single fact decides whether the four
consecutive writes at $0222/$0227/$022C/$0231 all store the SAME byte.

The puzzle task-6 could not settle: both sites that select DSP $4D (EON) appear to store 0,
yet every snapshot's DSP $4D is non-zero and equals dp $C5. If A survives the call, then
$0220-$0231 writes ONE value to $3C, $2D, $3D and $4D - which the snapshots contradict
(PMON=$2D is 0 in all 68 files while EON=$4D varies). So either A changes across the call, or
the four writes do not all happen, or something else writes EON.

This disassembles $0645-$0670 completely and reports every instruction that writes A.
"""
from __future__ import annotations
from pathlib import Path

import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from spc import load_all  # noqa: E402
from spc700 import decode_one  # noqa: E402

ROOT = str(Path(__file__).resolve().parents[3])
FIXTURE = os.path.join(ROOT, "FF5SNES")
WRITES_A = {0xE8: "MOV A,#imm", 0xE4: "MOV A,dp", 0xF4: "MOV A,dp+X", 0xE5: "MOV A,!abs",
            0xF5: "MOV A,!abs+X", 0xF6: "MOV A,!abs+Y", 0xE6: "MOV A,(X)", 0xBF: "MOV A,(X)+",
            0xE7: "MOV A,[dp+X]", 0xF7: "MOV A,[dp]+Y", 0x7D: "MOV A,X", 0xDD: "MOV A,Y",
            0x9E: "DIV (A=quotient)", 0xCF: "MUL (A=low)", 0xBC: "INC A", 0x9C: "DEC A",
            0x1C: "ASL A", 0x5C: "LSR A", 0x3C: "ROL A", 0x7C: "ROR A", 0x9F: "XCN A",
            0xDF: "DAA", 0xBE: "DAS", 0xAE: "POP A", 0xC8: "CMP X,#imm (no A)",
            0x88: "ADC A,#imm", 0xA8: "SBC A,#imm", 0x08: "OR A,#imm", 0x28: "AND A,#imm",
            0x48: "EOR A,#imm", 0x68: "CMP A,#imm", 0x84: "ADC A,dp", 0xA4: "SBC A,dp",
            0x04: "OR A,dp", 0x24: "AND A,dp", 0x44: "EOR A,dp", 0x64: "CMP A,dp"}


def main() -> None:
    aram = load_all(FIXTURE)[0].aram
    print("FULL DISASSEMBLY OF $0645-$0670")
    print(f"  {'addr':>7} {'bytes':10s} {'decode':26s} touches A?")
    pc = 0x0645
    while pc < 0x0670:
        op = aram[pc]
        txt, ln, kind = decode_one(aram, 0, pc)
        raw = " ".join(f"{b:02X}" for b in aram[pc:pc + ln])
        flag = WRITES_A.get(op, "")
        port = ""
        if op in (0xCB, 0xC4) and ln >= 2 and aram[pc + 1] in (0xF2, 0xF3):
            port = "   <== DSP PORT"
        print(f"  ${pc:04X}  {raw:10s} {txt:26s} {flag}{port}")
        pc += ln
    print()
    print("READING, with A tracked:")
    print("  $0655  CB F2   MOV $F2,Y   -> select the DSP register named by Y")
    print("  $0657  C4 F3   MOV $F3,A   -> write A into it")
    print("  ... and the instructions above show whether anything between $0645 and $0657")
    print("  writes A. If the routine is exactly those two bytes plus RET, A SURVIVES the")
    print("  call unchanged - which means the four consecutive calls at $0222/$0227/$022C/")
    print("  $0231 all store THE SAME byte into DSP $3C, $2D, $3D and $4D.")
    print()
    print("THE CONTRADICTION THAT CREATES, stated plainly:")
    print("  PMON ($2D) is $00 in ALL 68 snapshots; EON ($4D) takes 37 distinct values and")
    print("  is non-zero in most. Four writes of one byte cannot produce that. So at least one")
    print("  of these must hold:")
    print("    (i)   A does NOT survive the call, and something in $0655 changes it;")
    print("    (ii)  the four calls are not reached in sequence (a branch skips some);")
    print("    (iii) DSP $4D is written somewhere my linear sweep did not find, i.e. not via")
    print("          `MOV Y,#$4D` followed by CALL $0655 - for example a computed Y;")
    print("    (iv)  the snapshot's DSP $4D was not written by this driver at all.")
    print()
    print("  (iii) is testable and is the interesting one: `MOV Y,#$4D` is one way to set Y,")
    print("  but Y can also arrive from a table or from dp. A search for the LITERAL $4D")
    print("  cannot see those. This is exactly why task-6's 'no third writer' needs to be")
    print("  stated as 'no third literal writer'.")
    print()
    # search for indirect routes to Y
    print("SITES THAT CAN SET Y FROM A NON-LITERAL SOURCE, inside $0655's callers' range:")
    pc = 0x0200
    n = 0
    while pc < 0x1A00:
        op = aram[pc]
        txt, ln, kind = decode_one(aram, 0, pc)
        if op in (0xEB, 0xFB, 0xEC, 0xFD, 0xDD, 0x8D, 0xAE, 0xEE, 0x7D):
            if op != 0x8D:
                raw = " ".join(f"{b:02X}" for b in aram[pc:pc + ln])
                if n < 25:
                    print(f"  ${pc:04X}  {raw:10s} {txt}")
                n += 1
        pc += ln
    print(f"  total non-literal Y-setting sites in the driver region: {n}")
    print()
    print("  Any of these could put $4D into Y without the literal appearing. So the honest")
    print("  form of task-6's negative is: 'no third site writes the literal $4D to Y'.")


if __name__ == "__main__":
    main()
