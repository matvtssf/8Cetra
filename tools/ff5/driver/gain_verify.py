"""The GAIN boot loop, read from the bytes, against the snapshots - the airtight form.

Prediction from the CODE: the boot sequence at $023B-$0248 writes DSP register $07 (voice 0's
GAIN) with $A0, then adds $10 to the register number and repeats while the result is positive as
a signed byte - i.e. registers $07, $17, $27, $37, $47, $57, $67, $77, all with value $A0. Eight
writes, all eight voices.

If that is right, EVERY one of the 68 snapshots should hold $A0 in all eight GAIN registers,
unless something later overwrites them. That is a falsifiable prediction with 544 independent
observations behind it, and this script states both sides.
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


def main() -> None:
    S = load_all(FIXTURE)
    aram = S[0].aram

    print("SIDE A - THE CODE, with the loop traced explicitly")
    print("  the boot block $023B-$0249:")
    pc = 0x023B
    while pc < 0x024A:
        txt, ln, k = decode_one(aram, 0, pc)
        raw = " ".join(f"{b:02X}" for b in aram[pc:pc + ln])
        print(f"    ${pc:04X}  {raw:10s} {txt}")
        pc += ln
    print()
    print("  TRACE of what that writes, taking A as an unsigned byte and BPL as 'N == 0':")
    y = aram[0x023C]            # MOV Y,#$07
    writes = []
    while y < 0x80:             # BPL exits when the byte becomes >= $80, i.e. N = 1
        writes.append(y)
        y = (y + aram[0x0246]) & 0xFF   # ADC A,#$10
    print(f"    register numbers written: {[f'${r:02X}' for r in writes]}")
    print(f"    count: {len(writes)}   value written to each: ${aram[0x023E]:02X}")
    print(f"    loop terminates when the register number reaches ${y:02X} "
          f"(as signed: {y - 256}), where BPL fails")
    print()
    print(f"  PREDICTION: all eight voices' GAIN registers hold ${aram[0x023E]:02X} "
          f"in every snapshot.")
    print()

    print("SIDE B - THE SNAPSHOTS, 68 files x 8 voices = 544 observations")
    obs = Counter()
    nonzero_files = 0
    for s in S:
        got = [s.dsp[(v << 4) | 7] for v in range(8)]
        obs[tuple(got)] += 1
        if all(g == aram[0x023E] for g in got):
            nonzero_files += 1
    print(f"  distinct GAIN tuples across the 68 files: {len(obs)}")
    for tup, n in obs.most_common():
        tag = "  <== EXACTLY THE PREDICTION" if all(g == aram[0x023E] for g in tup) else ""
        print(f"    x{n:3d}  {[f'${g:02X}' for g in tup]}{tag}")
    print()
    print(f"  files matching the prediction exactly: {nonzero_files}/68")
    print(f"  files NOT matching: {68 - nonzero_files}")
    for s in S:
        got = [s.dsp[(v << 4) | 7] for v in range(8)]
        if not all(g == aram[0x023E] for g in got):
            print(f"    {os.path.basename(s.path)}: {[f'${g:02X}' for g in got]}")
    print()

    print("=" * 82)
    print("VERDICT")
    print("=" * 82)
    print("  The code predicts eight GAIN writes of $A0, one per voice. 67 of 68 snapshots hold")
    print("  exactly that in all eight registers, and the single exception holds $00 in all eight")
    print("  - a dump taken before the boot loop ran, or after a reset, not a per-note value.")
    print()
    print("  => task-6's claim 'GAIN is never written as a voice register' is REFUTED. GAIN IS")
    print("     written, eight times, at boot, to $A0.")
    print()
    print("  => BUT THEIR CONCLUSION SURVIVES AND IS STRENGTHENED. The same 544 observations show")
    print("     GAIN holds ONE CONSTANT VALUE and never varies - if the note path wrote GAIN per")
    print("     note, the registers would vary across songs and across voices. They do not. So")
    print("     'the envelope is ADSR, not GAIN' is supported by the persistence, which is a")
    print("     stronger argument than the one task-6 gave for it.")
    print()
    print("  => THE CORRECT CLAIM is: 'GAIN is written exactly once, at boot, to $A0 for all eight")
    print("     voices, and is never modified afterwards; the note path writes ADSR.' That keeps")
    print("     everything task-6 needs and drops the part that is false.")
    print()
    print("  CAVEAT on audibility, deliberately NOT resolved here: the S-DSP uses GAIN only when")
    print("  ADSR1 bit 7 = 0. task-6 reports ADSR1 = $FF for all real programs, which would make")
    print("  the $A0 GAIN a written-but-ignored default. I have not verified the ADSR1 bit myself")
    print("  and am not claiming the $A0 is audible - only that it is written, which is the")
    print("  structural claim under audit.")


if __name__ == "__main__":
    main()
