import json
import os
import struct

MESEN_DIR = r"C:\AI_Work\Akao_Sequencer\scratch\lufia\research\oracle\mesen"

def analyze(name):
    path = os.path.join(MESEN_DIR, f"{name}.jsonl")
    rows = [json.loads(line) for line in open(path)]
    print(f"=== {name} ({len(rows)} frames) ===")
    if name == "l1_vol_pan":
        seen = set()
        for r in rows:
            d = r["dsp"]
            v = (struct.unpack("b", bytes([d[0]]))[0], struct.unpack("b", bytes([d[1]]))[0])
            if v not in seen:
                seen.add(v)
                print(f"  f={r['f']:4d}: VOL={v} PITCH=${d[2]|(d[3]<<8):04X}")
    elif name == "l1_adsr":
        envs = []
        for r in rows:
            d = r["dsp"]
            envs.append((r["f"], d[5], d[6], d[8]))
        print("  ADSR:", f"${envs[0][1]:02X}/${envs[0][2]:02X}")
        print("  first 20 ENVX:", [(f, e) for f, _, _, e in envs[:20]])
    elif name == "l1_echo_noise":
        for r in rows[:30]:
            d = r["dsp"]
            if r["f"] % 5 == 0 or d[0x3D] != 0 or d[0x4D] != 0:
                print(f"  f={r['f']:4d}: NON=${d[0x3D]:02X} EON=${d[0x4D]:02X} EDL={d[0x7D]} EFB={d[0x0D]} EVOL=({d[0x2C]},{d[0x3C]}) FLG=${d[0x6C]:02X} FIR={[struct.unpack('b', bytes([d[i*16+0x0F]]))[0] for i in range(8)]}")
                break
        # Check NON toggling
        nons = [(r["f"], r["dsp"][0x3D]) for r in rows]
        changes = [nons[i] for i in range(len(nons)) if i == 0 or nons[i][1] != nons[i-1][1]]
        print("  NON changes:", changes[:10])
    elif name == "l2_lfo":
        pitches = [r["dsp"][2] | (r["dsp"][3] << 8) for r in rows]
        vols = [(struct.unpack("b", bytes([r["dsp"][0]]))[0], struct.unpack("b", bytes([r["dsp"][1]]))[0]) for r in rows]
        print("  min/max PITCH:", hex(min(pitches)), hex(max(pitches)), "unique:", len(set(pitches)))
        print("  unique VOLs:", sorted(set(vols))[:10])
        # Print first 20 frames of pitch/vol
        for r in rows[:20]:
            d = r["dsp"]
            print(f"  f={r['f']:4d}: PITCH=${d[2]|(d[3]<<8):04X} VOL=({struct.unpack('b',bytes([d[0]]))[0]},{struct.unpack('b',bytes([d[1]]))[0]}) ADSR=${d[5]:02X}/${d[6]:02X} ENVX={d[8]}")
    elif name == "l2_tempo_rest_phase":
        vols = sorted(set((struct.unpack("b", bytes([r["dsp"][0]]))[0], struct.unpack("b", bytes([r["dsp"][1]]))[0]) for r in rows))
        print("  unique VOLs (expect negative L for phase invert):", vols)

for n in ["l1_vol_pan", "l1_adsr", "l1_echo_noise", "l2_lfo", "l2_tempo_rest_phase"]:
    analyze(n)

