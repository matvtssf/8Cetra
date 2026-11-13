import os
import sys

ROOT = r"C:\AI_Work\Akao_Sequencer"
sys.path.insert(0, os.path.join(ROOT, "scratch/ff5/driver"))
import spc700dis

def find_indirect_jmps_and_dsp(aram, start, end, name):
    print(f"=== {name} (${start:04X}-${end:04X}) ===")
    # Look for JMP [$nnnn+X] (opcode 0x1F)
    jmps = []
    for i in range(start, end - 2):
        if aram[i] == 0x1F:
            tgt = aram[i+1] | (aram[i+2] << 8)
            jmps.append((i, tgt))
    print("0x1F JMP [$nnnn+X] occurrences:", [(f"${a:04X}", f"${t:04X}") for a, t in jmps])

    # Look for MOV $F2, ... (0x8F xx F2 or 0xC4 F2 or 0xD8 F2 or 0xCB F2)
    dsp_writes = []
    for i in range(start, end - 2):
        if aram[i] == 0x8F and aram[i+2] == 0xF2:
            dsp_writes.append((i, f"MOV $F2,#${aram[i+1]:02X}"))
    print("MOV $F2,#imm:", [(f"${a:04X}", s) for a, s in dsp_writes[:20]], f"(total {len(dsp_writes)})")

if __name__ == "__main__":
    with open(os.path.join(ROOT, "Lufia1SNES/01 Departure.spc"), "rb") as f:
        l1 = f.read()[0x100:0x10100]
    with open(os.path.join(ROOT, "Lufia2SNES/101 Time of Judgement.spc"), "rb") as f:
        l2 = f.read()[0x100:0x10100]

    find_indirect_jmps_and_dsp(l1, 0x0500, 0x2800, "Lufia 1")
    find_indirect_jmps_and_dsp(l2, 0x09D0, 0x4400, "Lufia 2")

