import json
import os
import struct

ROOT = r"C:\AI_Work\Akao_Sequencer"

def main():
    l1 = open(os.path.join(ROOT, "Lufia1SNES/01 Departure.spc"), "rb").read()[0x100:0x10100]
    l1_27 = open(os.path.join(ROOT, "Lufia1SNES/27 Underground Market.spc"), "rb").read()[0x100:0x10100]
    l2 = open(os.path.join(ROOT, "Lufia2SNES/101 Time of Judgement.spc"), "rb").read()[0x100:0x10100]

    print("=== Lufia 1 Pitch Table ($1F4A lo, $1F56 hi) ===")
    l1_pitch = [l1[0x1F4A+i] | (l1[0x1F56+i] << 8) for i in range(12)]
    print([f"${p:04X}" for p in l1_pitch])

    print("=== Lufia 1 FIR Presets ($1F25, 8 bytes each) ===")
    for i in range(4):
        taps = [struct.unpack("b", bytes([b]))[0] for b in l1[0x1F25+i*8:0x1F2D+i*8]]
        print(f"  Preset {i}: {taps}")

    print("=== Lufia 1 Percussion Table ($1F62..$1F98, 12 entries) ===")
    for i in range(12):
        note = l1[0x1F62+i]
        pitch = l1[0x1F6D+i] | (l1[0x1F78+i] << 8)
        pan = l1[0x1F83+i]
        prog = l1[0x1F8E+i]
        # Wait: $1F62+11 = $1F6D! Notice 11 entries, not 12! Let's print 11!
        print(f"  [{i:2d}] note=${note:02X} pitch=${pitch:04X} pan=${pan:02X} prog=${prog:02X}")

    print("=== Lufia 1 Instrument Table ($6100, first 16 entries) ===")
    for i in range(16):
        adsr1, adsr2, tlo, thi = l1[0x6100+i*4:0x6104+i*4]
        tune = tlo | (thi << 8)
        print(f"  prog {i:2d}: ADSR=${adsr1:02X}/${adsr2:02X} tune=${tune:04X} ({tune/256:.4f})")

    print("\n=== Lufia 2 Pitch Table ($4362 lo, $436E hi) ===")
    l2_pitch = [l2[0x4362+i] | (l2[0x436E+i] << 8) for i in range(12)]
    print([f"${p:04X}" for p in l2_pitch])

    print("=== Lufia 2 FIR Presets ($3FDD, 8 bytes each) ===")
    for i in range(4):
        taps = [struct.unpack("b", bytes([b]))[0] for b in l2[0x3FDD+i*8:0x3FE5+i*8]]
        print(f"  Preset {i}: {taps}")

    print("=== Lufia 2 LFO Half-Sine Table ($437A, 128 bytes) ===")
    lfo = list(l2[0x437A:0x43FA])
    print("  first 16:", lfo[:16], "peak:", max(lfo), "at idx:", lfo.index(max(lfo)), "last 8:", lfo[-8:])

    print("=== Lufia 2 Percussion Table ($3C10..$3C3D) ===")
    for i in range(10):
        note = l2[0x3C10+i]
        if note == 0:
            print(f"  [{i}] END (0x00)")
            break
        plo = l2[0x3C1A+i]
        phi = l2[0x3C23+i]
        pan = l2[0x3C2C+i]
        prog = l2[0x3C35+i]
        print(f"  [{i}] note=${note:02X} pitch=${(plo|(phi<<8)):04X} pan=${pan:02X} prog=${prog:02X}")

    print("\n=== Lufia 1: 01 Departure vs 27 Underground Market ($0200-$1700) ===")
    # Check where 01's $16C3..$1700 appears in 27
    idx27 = l1_27.find(l1[0x16C3:0x16DB])
    print(f"01's $16C3 code found in 27 at ${idx27:04X} (delta = {idx27 - 0x16C3:+d})")
    # Compare $0544..$16B1
    for a in range(0x0500, 0x16B0, 16):
        if l1[a:a+16] != l1_27[a:a+16]:
            print(f"First code/data diff in $0500-$16B0 at ${a:04X}:")
            print("  01:", l1[a:a+32].hex(" "))
            print("  27:", l1_27[a:a+32].hex(" "))
            break

if __name__ == "__main__":
    main()

