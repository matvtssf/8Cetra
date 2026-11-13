import os
import struct
import sys

ROOT = r"C:\AI_Work\Akao_Sequencer"
sys.path.insert(0, os.path.join(ROOT, "scratch/ff5/driver"))
import spc700dis

def show(aram, start, end, title):
    print(f"\n=== {title} (${start:04X}-${end:04X}) ===")
    for line in spc700dis.disasm_range(aram, start, end):
        print(line)

def show_ptr_table(aram, addr, count, title):
    print(f"\n--- {title} at ${addr:04X} ({count} entries) ---")
    for i in range(count):
        p = struct.unpack_from("<H", aram, addr + i * 2)[0]
        print(f"  [{i:2d}] ${addr+i*2:04X}: ${p:04X}")

if __name__ == "__main__":
    with open(os.path.join(ROOT, "Lufia1SNES/01 Departure.spc"), "rb") as f:
        l1 = f.read()[0x100:0x10100]
    with open(os.path.join(ROOT, "Lufia2SNES/101 Time of Judgement.spc"), "rb") as f:
        l2 = f.read()[0x100:0x10100]

    show(l1, 0x19BC, 0x19E2, "L1 dispatch 1")
    show_ptr_table(l1, 0x19DD, 16, "L1 table $19DD")

    show(l1, 0x1B80, 0x1BB8, "L1 dispatch 2")
    show_ptr_table(l1, 0x1BB6, 24, "L1 table $1BB6")

    show(l1, 0x2170, 0x21B2, "L1 dispatch 3")
    show_ptr_table(l1, 0x21AE, 16, "L1 table $21AE")

    show(l2, 0x3710, 0x3765, "L2 dispatch 1")
    show_ptr_table(l2, 0x3BA0, 20, "L2 table $3BA0")

    show(l2, 0x3890, 0x38E5, "L2 dispatch 2")
    show_ptr_table(l2, 0x3BC8, 24, "L2 table $3BC8")

