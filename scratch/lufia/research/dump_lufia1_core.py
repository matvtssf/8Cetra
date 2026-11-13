import os
import sys

ROOT = r"C:\AI_Work\Akao_Sequencer"
sys.path.insert(0, os.path.join(ROOT, "scratch/ff5/driver"))
import spc700dis

def fix_mnemonic(ins):
    # spc700dis prints INC A / DEC A for 3D(INC X), FC(INC Y), 1D(DEC X), DC(DEC Y)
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

    dump_range(l1, 0x18E0, 0x19BC, "L1 track step / note / cmd fetch")
    dump_range(l1, 0x19FD, 0x1B95, "L1 $F0..$FE handlers")
    dump_range(l1, 0x1BE6, 0x1D10, "L1 $FF 00..17 handlers")
