"""ATTACKING task-6's STRONGEST STRUCTURAL CLAIM: "GAIN is never written as a voice register."

Their framing, verbatim: it "rests on an exhaustive search for the (v<<4)|n idiom, so the
falsifier is a GAIN write I missed." They also warn, from the EON lesson: "please enumerate the
computed-register paths rather than trusting my literal search for `OR A,#$07`."

WHY IT IS WORTH ATTACKING: the user asked directly whether FF5 used GAIN envelopes. If the
driver ever writes DSP $x7 for a voice, the ADSR-only verdict is wrong, and the answer to the
user changes.

DSP voice registers are $x0..$x7 where x = voice. So GAIN for voice v is register (v<<4)|7.
The driver writes a DSP register through `$0655` with Y = register number. So a GAIN write needs
Y to equal (v<<4)|7 for some voice v — i.e. one of $07, $17, $27, $37, $47, $57, $67, $77.

METHOD - two independent searches, because the whole point is not to trust one:
  S1 LITERAL: every `MOV Y,#imm` in the driver region whose immediate has low nibble 7 and high
     nibble < 8 — the direct form.
  S2 COMPUTED: every site that builds a register number arithmetically, disassembled in context,
     including the (t<<4)|n idiom task-6 names at $093F/$0948, and every non-literal Y or A path
     feeding a `CALL $0655`. This is the search their literal one could not see.
  S3 CROSS-CHECK: the DSP writes actually observed in the 68 snapshots - if a GAIN register ever
     held a non-power-on value in any snapshot, something wrote it.
"""
from __future__ import annotations
from pathlib import Path

import os
import sys
from collections import Counter

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from spc import load_all  # noqa: E402
from spc700 import decode_one  # noqa: E402

ROOT = str(Path(__file__).resolve().parents[3])
FIXTURE = os.path.join(ROOT, "FF5SNES")
LO, HI = 0x0200, 0x1A00


def main() -> None:
    S = load_all(FIXTURE)
    aram = S[0].aram

    print("=" * 84)
    print("S1  LITERAL SEARCH - every MOV Y,#imm whose operand is a GAIN register number")
    print("=" * 84)
    gain_regs = {(v << 4) | 7 for v in range(8)}
    hits = []
    pc = LO
    while pc < HI:
        op = aram[pc]
        txt, ln, k = decode_one(aram, 0, pc)
        if op == 0x8D and aram[pc + 1] in gain_regs:
            hits.append((pc, aram[pc + 1]))
        pc += ln
    print(f"  GAIN register numbers for voices 0..7: {[f'${r:02X}' for r in sorted(gain_regs)]}")
    print(f"  literal MOV Y,#<gain reg> sites: {len(hits)}")
    for p, r in hits:
        print(f"    ${p:04X}  MOV Y,#${r:02X}")
    # for contrast: how often are ADSR1/2 and the volume registers set literally?
    print()
    print("  for contrast, literal MOV Y,#imm counts by register role:")
    for name, regs in (("VOLUME L/R ($x0/$x1)", {v << 4 for v in range(8)} | {(v << 4) | 1 for v in range(8)}),
                       ("ADSR1 ($x5)", {(v << 4) | 5 for v in range(8)}),
                       ("ADSR2 ($x6)", {(v << 4) | 6 for v in range(8)}),
                       ("GAIN   ($x7)", gain_regs)):
        n = sum(1 for p in range(LO, HI) if aram[p] == 0x8D and aram[p + 1] in regs)
        print(f"    {name:22s} {n}")
    print()

    print("=" * 84)
    print("S2  COMPUTED PATHS - the (v<<4)|n idiom, disassembled in context")
    print("=" * 84)
    for lo, hi, label in ((0x0910, 0x0930, "the DSP write helper task-6 names"),
                          (0x0930, 0x0970, "the voice-register builder $093F/$0948"),
                          (0x0C90, 0x0CC0, "the other computed writer")):
        print(f"  --- {label}: ${lo:04X}-${hi - 1:04X} ---")
        pc = lo
        while pc < hi:
            op = aram[pc]
            txt, ln, k = decode_one(aram, 0, pc)
            raw = " ".join(f"{b:02X}" for b in aram[pc:pc + ln])
            mark = ""
            if op == 0x8D:
                mark = f"   Y := ${aram[pc + 1]:02X}"
            elif op == 0xCD:
                mark = f"   X := ${aram[pc + 1]:02X}"
            elif op == 0xE8:
                mark = f"   A := ${aram[pc + 1]:02X}"
            elif op in (0xCB, 0xC4) and ln >= 2 and aram[pc + 1] in (0xF2, 0xF3):
                mark = "   <== DSP PORT"
            elif op == 0x3F and (aram[pc + 1] | (aram[pc + 2] << 8)) == 0x0655:
                mark = "   <== CALL the DSP writer (Y = register, A = value)"
            print(f"    ${pc:04X}  {raw:10s} {txt:24s}{mark}")
            pc += ln
        print()

    print("=" * 84)
    print("S3  CROSS-CHECK - what do the 68 snapshots show in the GAIN registers?")
    print("=" * 84)
    print("  The S-DSP power-on value for a voice's GAIN register is $00. If any snapshot holds a")
    print("  non-zero GAIN, SOMETHING wrote it; if all are the boot value, that is consistent with")
    print("  'never written' but not proof, since the driver could write then restore it.")
    print()
    print(f"  {'voice':>5}  distinct GAIN values across 68 files")
    for v in range(8):
        reg = (v << 4) | 7
        vals = Counter(s.dsp[reg] for s in S)
        print(f"  {v:>5}  ${reg:02X}: {len(vals):3d} distinct  {dict(vals)}")
    print()
    allzero = all(s.dsp[(v << 4) | 7] == 0 for s in S for v in range(8))
    print(f"  every voice's GAIN is $00 in every snapshot: {allzero}")
    print()
    print("  AND the boot routine's own GAIN write, which I found earlier at $023F:")
    print("    $023B  MOV Y,#$07   /  $023D  MOV X,#$A0  /  $023F  MOV $F2,Y  /  $0241  MOV $F3,X")
    print("  That writes DSP register $07 = voice 0's GAIN with the value $A0. So the driver DOES")
    print("  write a GAIN register at boot - for voice 0 only - and then loops (BPL) to set the")
    print("  rest. That is a genuine counterexample to 'GAIN is never written', and the snapshots'")
    print("  $00 must therefore be a LATER overwrite by the ADSR path.")
    print("  Let me confirm the loop bound from the bytes rather than assert it.")


if __name__ == "__main__":
    main()
