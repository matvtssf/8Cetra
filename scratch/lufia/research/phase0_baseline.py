import glob
import hashlib
import json
import os
import struct
from collections import Counter

ROOT = r"C:\AI_Work\Akao_Sequencer"

def sha1_file(path):
    h = hashlib.sha1()
    with open(path, "rb") as f:
        while True:
            chunk = f.read(1 << 20)
            if not chunk:
                break
            h.update(chunk)
    return h.hexdigest()

def analyze_spc_set(folder, expected_sig, header_addr, load_sig):
    spcs = sorted(glob.glob(os.path.join(ROOT, folder, "*.spc")))
    sfcs = sorted(glob.glob(os.path.join(ROOT, folder, "*.sfc")))
    rom_info = []
    for s in sfcs:
        rom_info.append({
            "name": os.path.basename(s),
            "size": os.path.getsize(s),
            "sha1": sha1_file(s),
        })
    pcs = Counter()
    sigs_ok = 0
    songs = []
    arams = []
    load_hits = []
    for p in spcs:
        with open(p, "rb") as f:
            data = f.read()
        pc = struct.unpack_from("<H", data, 0x25)[0]
        pcs[f"${pc:04X}"] += 1
        aram = data[0x100:0x10100]
        arams.append(aram)
        sig = aram[header_addr:header_addr+3]
        if sig == expected_sig:
            sigs_ok += 1
        name_bytes = aram[header_addr+4:header_addr+16]
        name = name_bytes.split(b"\x00")[0].decode("ascii", errors="replace").rstrip()
        tracks = list(aram[header_addr+0x10:header_addr+0x18])
        ptrs = list(struct.unpack_from("<8H", aram, header_addr+0x20))
        idx = aram.find(load_sig)
        load_hits.append((os.path.basename(p), f"${idx:04X}" if idx >= 0 else "NONE"))
        songs.append({
            "file": os.path.basename(p),
            "pc": f"${pc:04X}",
            "sig": sig.decode("ascii", errors="replace"),
            "name": name,
            "tracks": [f"{t:02X}" for t in tracks],
            "ptrs": [f"${pt:04X}" for pt in ptrs],
            "load_addr": f"${idx:04X}" if idx >= 0 else None,
        })
    # Constancy across all snapshots
    const_count = 0
    const_runs = []
    in_run = False
    run_start = 0
    for i in range(65536):
        b0 = arams[0][i]
        same = all(a[i] == b0 for a in arams[1:])
        if same:
            const_count += 1
            if not in_run:
                in_run = True
                run_start = i
        else:
            if in_run:
                if i - run_start >= 64:
                    const_runs.append((f"${run_start:04X}", f"${i:04X}", i - run_start))
                in_run = False
    if in_run and 65536 - run_start >= 64:
        const_runs.append((f"${run_start:04X}", "$10000", 65536 - run_start))
    return {
        "rom": rom_info,
        "spc_count": len(spcs),
        "sigs_ok": sigs_ok,
        "pc_hist": pcs.most_common(),
        "const_bytes": const_count,
        "const_runs_ge64": const_runs,
        "load_addrs": Counter(x[1] for x in load_hits).most_common(),
        "non_std_load": [x for x in load_hits if x[1] != load_hits[0][1]],
        "songs": songs,
    }

if __name__ == "__main__":
    # VGMTrans patterns from NeverlandSnesScanner.cpp
    l1_pat = bytes.fromhex("8f10088f2809cd04")
    l2_pat = bytes.fromhex("8f10188f4419cd00")
    res = {
        "lufia1": analyze_spc_set("Lufia1SNES", b"SFC", 0x2800, l1_pat),
        "lufia2": analyze_spc_set("Lufia2SNES", b"S2C", 0x4400, l2_pat),
    }
    os.makedirs(os.path.join(ROOT, "scratch/lufia/research"), exist_ok=True)
    out_path = os.path.join(ROOT, "scratch/lufia/research/phase0_baseline.json")
    with open(out_path, "w") as f:
        json.dump(res, f, indent=2)
    for g in ("lufia1", "lufia2"):
        r = res[g]
        print(f"=== {g} ===")
        print("ROM:", r["rom"])
        print("SPCs:", r["spc_count"], "sigs_ok:", r["sigs_ok"])
        print("PCs:", r["pc_hist"][:5])
        print("Const bytes:", r["const_bytes"], "Runs >= 64:", r["const_runs_ge64"])
        print("Load addrs:", r["load_addrs"], "Non-std:", r["non_std_load"][:5])
