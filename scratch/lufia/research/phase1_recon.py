import glob
import os
import struct
import sys

ROOT = r"C:\AI_Work\Akao_Sequencer"
sys.path.insert(0, os.path.join(ROOT, "scratch/ff5/driver"))
import spc700dis

def check_playback_state(folder):
    spcs = sorted(glob.glob(os.path.join(ROOT, folder, "*.spc")))
    silent = []
    for p in spcs:
        with open(p, "rb") as f:
            data = f.read()
        dsp = data[0x10100:0x10180]
        mvol = (dsp[0x0C], dsp[0x1C])
        envx = [dsp[v*16 + 8] for v in range(8)]
        if mvol == (0, 0) or max(envx) == 0:
            silent.append((os.path.basename(p), mvol, envx))
    return len(spcs), silent

def disasm_to_str(aram, start, end):
    return "\n".join(spc700dis.disasm_range(aram, start, end))

if __name__ == "__main__":
    n1, s1 = check_playback_state("Lufia1SNES")
    n2, s2 = check_playback_state("Lufia2SNES")
    print(f"Lufia 1: {n1} SPCs, zero-ENVX/MVOL={len(s1)} -> {s1[:5]}")
    print(f"Lufia 2: {n2} SPCs, zero-ENVX/MVOL={len(s2)} -> {s2[:5]}")

    with open(os.path.join(ROOT, "Lufia1SNES/01 Departure.spc"), "rb") as f:
        l1_a = f.read()[0x100:0x10100]
    with open(os.path.join(ROOT, "Lufia1SNES/27 Underground Market.spc"), "rb") as f:
        l1_27 = f.read()[0x100:0x10100]
    with open(os.path.join(ROOT, "Lufia2SNES/101 Time of Judgement.spc"), "rb") as f:
        l2_a = f.read()[0x100:0x10100]

    # Where do l1_a and l1_27 first diverge in $0200-$2800?
    diffs = [i for i in range(0x0200, 0x2800) if l1_a[i] != l1_27[i]]
    print(f"Lufia 1 01 vs 27 diffs in $0200-$2800: {len(diffs)}, first at ${diffs[0]:04X}" if diffs else "identical")

    print("\n--- Lufia 1 load song ($16C3..$1740) ---")
    print(disasm_to_str(l1_a, 0x16C3, 0x1740))

    print("\n--- Lufia 1 27 Underground Market ($16B1..$172E) ---")
    print(disasm_to_str(l1_27, 0x16B1, 0x172E))

    print("\n--- Lufia 1 idle PC ($1790..$17C5) ---")
    print(disasm_to_str(l1_a, 0x1790, 0x17C5))

    print("\n--- Lufia 2 load song ($356E..$35D0) ---")
    print(disasm_to_str(l2_a, 0x356E, 0x35D0))

    print("\n--- Lufia 2 idle PC ($42F0..$4325) ---")
    print(disasm_to_str(l2_a, 0x42F0, 0x4325))
