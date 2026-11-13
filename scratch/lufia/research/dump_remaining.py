import os
import struct
import sys

ROOT = r"C:\AI_Work\Akao_Sequencer"
sys.path.insert(0, os.path.join(ROOT, "scratch/ff5/driver"))
import spc700dis

def fix_mnemonic(ins):
    t = ins.text
    op = ins.bytes[0]
    if op == 0x3D: t = "INC X"
    elif op == 0xFC: t = "INC Y"
    elif op == 0x1D: t = "DEC X"
    elif op == 0xDC: t = "DEC Y"
    return t

def dump_range(aram, start, end, title):
    print(f"\n=== {title} (${start:04X}-${end:04X}) ===")
    pc = start
    while pc < end:
        ins = spc700dis.decode(aram, pc)
        hexb = " ".join(f"{b:02X}" for b in ins.bytes)
        print(f"{pc:04X}  {hexb:<11} {fix_mnemonic(ins)}")
        pc += ins.length

if __name__ == "__main__":
    with open(os.path.join(ROOT, "Lufia1SNES/01 Departure.spc"), "rb") as f:
        l1 = f.read()[0x100:0x10100]
    with open(os.path.join(ROOT, "Lufia2SNES/101 Time of Judgement.spc"), "rb") as f:
        l2 = f.read()[0x100:0x10100]

    dump_range(l1, 0x1FA1, 0x2000, "L1 $1FA1-$2000 (Timer 1 update)")
    dump_range(l1, 0x22B4, 0x2310, "L1 $22B4-$2310 (SFX vol/pan)")
    dump_range(l2, 0x41CA, 0x42F0, "L2 $41CA-$42F0 (Pitch calc, prog change, init)")
    dump_range(l2, 0x0388, 0x0470, "L2 $0388-$0470 (Main loop / port dispatch)")

    print("\n--- L2 $3BC8 full table (up to 40 entries) ---")
    for i in range(40):
        p = struct.unpack_from("<H", l2, 0x3BC8 + i * 2)[0]
        print(f"  [{i:2d} / ${i:02X}] ${0x3BC8+i*2:04X}: ${p:04X}")

