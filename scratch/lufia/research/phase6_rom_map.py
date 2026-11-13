import glob
import json
import os
import struct

ROOT = r"C:\AI_Work\Akao_Sequencer"

def file_to_lorom(ofs):
    bank = 0x80 + (ofs // 0x8000)
    addr = 0x8000 + (ofs % 0x8000)
    return f"${bank:02X}:{addr:04X}"

def find_all(buf, pat):
    res = []
    start = 0
    while True:
        idx = buf.find(pat, start)
        if idx < 0:
            break
        res.append(idx)
        start = idx + 1
    return res

def main():
    l1_rom = open(os.path.join(ROOT, "Lufia1SNES/Lufia & the Fortress of Doom (USA).sfc"), "rb").read()
    l2_rom = open(os.path.join(ROOT, "Lufia2SNES/Lufia II - Rise of the Sinistrals (USA).sfc"), "rb").read()

    l1_spc = open(os.path.join(ROOT, "Lufia1SNES/01 Departure.spc"), "rb").read()[0x100:0x10100]
    l1_27 = open(os.path.join(ROOT, "Lufia1SNES/27 Underground Market.spc"), "rb").read()[0x100:0x10100]
    l2_spc = open(os.path.join(ROOT, "Lufia2SNES/101 Time of Judgement.spc"), "rb").read()[0x100:0x10100]

    print("=== LUFIA 1 ROM ===")
    # Driver signature
    d1_a = find_all(l1_rom, l1_spc[0x16C3:0x16EB])
    d1_b = find_all(l1_rom, l1_27[0x16B1:0x16D9])
    print("Driver ($16C3) in ROM:", [(hex(x), file_to_lorom(x)) for x in d1_a])
    print("Driver ($16B1) in ROM:", [(hex(x), file_to_lorom(x)) for x in d1_b])

    # Resident sample bank ($616C..$61AC)
    s1 = find_all(l1_rom, l1_spc[0x616C:0x61AC])
    print("Sample bank ($616C[:64]) in ROM:", [(hex(x), file_to_lorom(x)) for x in s1])

    # Instrument table ($6100..$6140)
    i1 = find_all(l1_rom, l1_spc[0x6100:0x6130])
    print("Inst table ($6100[:48]) in ROM:", [(hex(x), file_to_lorom(x)) for x in i1])

    # SFC headers
    sfc_hits = find_all(l1_rom, b"SFC")
    valid_sfc = []
    for x in sfc_hits:
        # Check if followed by plausible timer0 (0x10..0xFF) and ASCII name
        name = l1_rom[x+4:x+16]
        if all(0x20 <= b <= 0x7E or b == 0 for b in name) and any(0x41 <= b <= 0x5A for b in name):
            valid_sfc.append((hex(x), file_to_lorom(x), name.decode("ascii", errors="replace").strip()))
    print(f"Valid SFC headers in ROM ({len(valid_sfc)}):", valid_sfc[:10], "...")

    print("\n=== LUFIA 2 ROM ===")
    d2 = find_all(l2_rom, l2_spc[0x356E:0x3596])
    print("Driver ($356E) in ROM:", [(hex(x), file_to_lorom(x)) for x in d2])

    # Constant block $09D2..$0A12 (SFX table?)
    sfx2 = find_all(l2_rom, l2_spc[0x09D2:0x0A12])
    print("SFX/const ($09D2[:64]) in ROM:", [(hex(x), file_to_lorom(x)) for x in sfx2])

    # S2C headers
    s2c_hits = find_all(l2_rom, b"S2C")
    valid_s2c = []
    for x in s2c_hits:
        name = l2_rom[x+4:x+16]
        if all(0x20 <= b <= 0x7E or b == 0 for b in name) and any(0x41 <= b <= 0x5A for b in name):
            valid_s2c.append((hex(x), file_to_lorom(x), name.decode("ascii", errors="replace").strip()))
    print(f"Valid S2C headers in ROM ({len(valid_s2c)}):", valid_s2c[:10], "...")

    # Check if Lufia 1/2 song data or driver is compressed in ROM
    seq1 = find_all(l1_rom, l1_spc[0x2800:0x2830])
    seq2 = find_all(l2_rom, l2_spc[0x4400:0x4430])
    print("L1 01 Departure header exact match in ROM:", [hex(x) for x in seq1])
    print("L2 101 Time of Judgement header exact match in ROM:", [hex(x) for x in seq2])

    with open(os.path.join(ROOT, "scratch/lufia/research/phase6_rom_map.json"), "w") as f:
        json.dump({
            "l1_driver_16c3": [hex(x) for x in d1_a],
            "l1_driver_16b1": [hex(x) for x in d1_b],
            "l1_samples": [hex(x) for x in s1],
            "l1_sfc_headers": valid_sfc,
            "l2_driver_356e": [hex(x) for x in d2],
            "l2_sfx_09d2": [hex(x) for x in sfx2],
            "l2_s2c_headers": valid_s2c,
        }, f, indent=2)

if __name__ == "__main__":
    main()

