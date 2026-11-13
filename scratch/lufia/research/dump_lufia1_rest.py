import os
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

    dump_range(l1, 0x0544, 0x0610, "L1 $0544 (called from main loop)")
    dump_range(l1, 0x173E, 0x18E0, "L1 load_song tail, main loop, port dispatch, tick")
    dump_range(l1, 0x1D0C, 0x1F62, "L1 helpers: $1D65, $1D6D, pitch $1D92, vol/pan/prog")
    dump_range(l1, 0x2000, 0x230E, "L1 $2000-$230E (tick/envelope/LFO/portamento/SFX?)")

