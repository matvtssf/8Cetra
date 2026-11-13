import glob
import json
import os
import struct
import subprocess
import sys

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "../../.."))
RES = os.path.dirname(os.path.abspath(__file__))

def walk_song(aram, base_hdr, is_l2, op_lens):
    sig = aram[base_hdr:base_hdr+3]
    expected = b"S2C" if is_l2 else b"SFC"
    assert sig == expected, f"Bad sig {sig} at ${base_hdr:04X}"
    for tr in range(8):
        entry = aram[base_hdr + 0x10 + tr]
        if entry == 0xFF:
            continue
        ptr = struct.unpack_from("<H", aram, base_hdr + 0x20 + tr * 2)[0]
        pl = (base_hdr + ptr) if is_l2 else ptr
        sections = []
        while True:
            b0 = aram[pl]
            if b0 == 0xFF:
                break
            if b0 >= 0x80:
                pl += 1
                continue
            b1 = aram[pl + 1]
            sec_raw = (b0 << 8) | b1
            sec = (base_hdr + sec_raw) if is_l2 else sec_raw
            sections.append(sec)
            pl += 2
        for sec in sections:
            pc = sec
            visited = set()
            steps = 0
            clean_end = False
            while pc < 0x10000 and steps < 50000:
                if pc in visited:
                    break
                visited.add(pc)
                op = aram[pc]
                if op == 0xFF:
                    sub = aram[pc + 1]
                    max_sub = 0x1E if is_l2 else 0x17
                    assert sub <= max_sub, f"Invalid $FF subop 0x{sub:02X} at ${pc:04X}"
                ln = op_lens[op]
                pc += ln
                steps += 1
                if op in (0xFD, 0xFE):
                    clean_end = True
                    break
                if op == 0xFC and aram[pc - 1] == 0:
                    clean_end = True
                    break
            assert clean_end, f"Track {tr} at ${sec:04X} did not terminate cleanly (desync/loop)"

def run_checks(corrupt_l2_f6=False):
    j1 = json.load(open(os.path.join(RES, "opcodes_lufia1.json")))
    j2 = json.load(open(os.path.join(RES, "opcodes_lufia2.json")))
    assert len(j1["opcodes"]) == 256, "L1 must have 256 opcodes"
    assert len(j2["opcodes"]) == 256, "L2 must have 256 opcodes"
    assert len(j1["ff_subops"]) == 24, "L1 must have 24 FF subops"
    assert len(j2["ff_subops"]) == 31, "L2 must have 31 FF subops"

    l1_lens = [j1["opcodes"][f"0x{b:02X}"]["len"] for b in range(256)]
    l2_lens = [j2["opcodes"][f"0x{b:02X}"]["len"] for b in range(256)]
    if corrupt_l2_f6:
        l2_lens[0x30] = 3 # deliberately wrong (note 0x30 width=3 instead of 4)

    # Check static tables match across L1 and L2
    d1 = open(os.path.join(ROOT, "Lufia1SNES/01 Departure.spc"), "rb").read()[0x100:]
    d2 = open(os.path.join(ROOT, "Lufia2SNES/101 Time of Judgement.spc"), "rb").read()[0x100:]
    assert d1[0x1F4A:0x1F62] == d2[0x4362:0x437A], "Pitch tables $1F4A vs $4362 mismatch"
    assert d1[0x1F25:0x1F45] == d2[0x3FDD:0x3FFD], "FIR preset tables $1F25 vs $3FDD mismatch"

    # Walk all 35 L1 + 63 L2 SPCs
    l1_files = sorted(glob.glob(os.path.join(ROOT, "Lufia1SNES/*.spc")))
    l2_files = sorted(glob.glob(os.path.join(ROOT, "Lufia2SNES/*.spc")))
    assert len(l1_files) == 35, f"Expected 35 L1 SPCs, got {len(l1_files)}"
    assert len(l2_files) == 63, f"Expected 63 L2 SPCs, got {len(l2_files)}"

    for p in l1_files:
        aram = open(p, "rb").read()[0x100:]
        walk_song(aram, 0x2800, False, l1_lens)
    for p in l2_files:
        aram = open(p, "rb").read()[0x100:]
        walk_song(aram, 0x4400, True, l2_lens)

    print(f"PASS: static tables + 35/35 L1 + 63/63 L2 corpus walk")

    # Oracle check (optional; SKIP cleanly if down)
    try:
        r = subprocess.run([sys.executable, os.path.join(ROOT, "scratch/spc_oracle.py"), "ping"], capture_output=True, text=True, timeout=5)
        if r.returncode == 0 and "answering" in r.stdout:
            print("PASS: spc_oracle ping answering")
        else:
            print("SKIP: spc_oracle not answering")
    except Exception as e:
        print(f"SKIP: spc_oracle unavailable ({e})")

if __name__ == "__main__":
    if "--deliberate-fail" in sys.argv:
        try:
            run_checks(corrupt_l2_f6=True)
            print("UNEXPECTED PASS on corrupt table!")
            sys.exit(1)
        except Exception as e:
            print(f"EXPECTED FAIL on corrupt table: {e}")
            sys.exit(0)
    run_checks(corrupt_l2_f6=False)
