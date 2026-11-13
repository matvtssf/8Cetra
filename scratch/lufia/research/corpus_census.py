import glob
import json
import os
import struct
from collections import Counter

ROOT = r"C:\AI_Work\Akao_Sequencer"

# Lufia 1: $F0..$FE lengths (total bytes including opcode)
L1_OP_LEN = {
    0xF0: 3, 0xF1: 3, 0xF2: 3,
    0xF3: 1, 0xF4: 1, 0xF5: 1,
    0xF6: 4, 0xF7: 3,
    0xF8: 1, 0xF9: 1, 0xFA: 1,
    0xFB: 1, 0xFC: 2, 0xFD: 1, 0xFE: 1, 0xFF: 3,
}

# Lufia 2: $F0..$FE lengths (total bytes including opcode)
L2_OP_LEN = {
    0xF0: 3, 0xF1: 3, 0xF2: 3, 0xF3: 2,
    0xF4: 3, 0xF5: 1, 0xF6: 3,
    0xF7: 3, 0xF8: 1, 0xF9: 1, 0xFA: 1,
    0xFB: 1, 0xFC: 2, 0xFD: 1, 0xFE: 1, 0xFF: 3,
}

def walk_song(aram, header_addr, is_l2):
    op_len = L2_OP_LEN if is_l2 else L1_OP_LEN
    op_counts = Counter()
    ff_counts = Counter()
    note4_count = 0
    note1_count = 0
    rest_count = 0
    tie_count = 0
    tracks_ok = 0
    tracks_fail = []

    for tr in range(8):
        entry = aram[header_addr + 0x10 + tr]
        if entry == 0xFF:
            continue
        pl_ptr = struct.unpack_from("<H", aram, header_addr + 0x20 + tr * 2)[0]
        if is_l2:
            pl_ptr = (header_addr + pl_ptr) & 0xFFFF

        # Walk playlist entries until 0xFF or loop
        visited_pl = set()
        sections = []
        p = pl_ptr
        pl_ok = True
        while True:
            if p in visited_pl:
                break
            visited_pl.add(p)
            b = aram[p]
            if b == 0xFF:
                break
            if b >= 0x80:
                p += 1
                continue
            hi = b
            lo = aram[p + 1]
            sec_addr = (hi << 8) | lo
            if is_l2:
                sec_addr = (header_addr + sec_addr) & 0xFFFF
            sections.append(sec_addr)
            p += 2
            if len(sections) > 256:
                pl_ok = False
                break

        # Walk each section linearly (loop stack 2 levels, stop at $FD or $FE)
        tr_ok = pl_ok
        for sec in sections:
            pc = sec
            steps = 0
            loop_stack = []
            visited_pcs = set()
            while steps < 20000:
                steps += 1
                b0 = aram[pc]
                if b0 < 0x80:
                    note4_count += 1
                    dur = aram[pc + 1]
                    gate = aram[pc + 2]
                    if gate == 0:
                        rest_count += 1
                    elif gate > dur:
                        tie_count += 1
                    pc += 4
                elif b0 < 0xF0:
                    note1_count += 1
                    pc += 1
                else:
                    op_counts[f"${b0:02X}"] += 1
                    if b0 == 0xFF:
                        sub = aram[pc + 1]
                        ff_counts[f"$FF {sub:02X}"] += 1
                        pc += 3
                    elif b0 == 0xFB:
                        loop_stack.append([pc + 1, None])
                        pc += 1
                    elif b0 == 0xFC:
                        cnt = aram[pc + 1]
                        if cnt == 0:
                            # Infinite loop! Track ends cleanly here
                            break
                        if loop_stack:
                            top = loop_stack[-1]
                            if top[1] is None:
                                top[1] = cnt - 1
                            if top[1] > 0:
                                top[1] -= 1
                                pc = top[0]
                                continue
                            else:
                                loop_stack.pop()
                        pc += 2
                    elif b0 in (0xFD, 0xFE):
                        break
                    else:
                        pc += op_len[b0]
                if pc >= 0x10000:
                    tr_ok = False
                    break
            else:
                tr_ok = False
                tracks_fail.append((tr, f"step_limit at ${pc:04X}"))
        if tr_ok:
            tracks_ok += 1
        else:
            tracks_fail.append((tr, "bad_end"))

    return {
        "tracks_ok": tracks_ok,
        "tracks_fail": tracks_fail,
        "note4": note4_count,
        "note1": note1_count,
        "rest": rest_count,
        "tie": tie_count,
        "op_counts": op_counts,
        "ff_counts": ff_counts,
    }

def run_corpus(folder, header_addr, is_l2):
    spcs = sorted(glob.glob(os.path.join(ROOT, folder, "*.spc")))
    total_op = Counter()
    total_ff = Counter()
    ok_songs = 0
    fail_songs = []
    for p in spcs:
        with open(p, "rb") as f:
            aram = f.read()[0x100:0x10100]
        r = walk_song(aram, header_addr, is_l2)
        total_op.update(r["op_counts"])
        total_ff.update(r["ff_counts"])
        if not r["tracks_fail"]:
            ok_songs += 1
        else:
            fail_songs.append((os.path.basename(p), r["tracks_fail"]))
    return {
        "total_songs": len(spcs),
        "ok_songs": ok_songs,
        "fail_songs": fail_songs,
        "op_counts": sorted(total_op.items()),
        "ff_counts": sorted(total_ff.items()),
    }

if __name__ == "__main__":
    r1 = run_corpus("Lufia1SNES", 0x2800, False)
    r2 = run_corpus("Lufia2SNES", 0x4400, True)
    out = {"lufia1": r1, "lufia2": r2}
    with open(os.path.join(ROOT, "scratch/lufia/research/corpus_census.json"), "w") as f:
        json.dump(out, f, indent=2)
    for g in ("lufia1", "lufia2"):
        r = out[g]
        print(f"=== {g}: {r['ok_songs']}/{r['total_songs']} songs OK, fails={r['fail_songs']} ===")
        print("  $F0..$FF:", r["op_counts"])
        print("  $FF xx:", r["ff_counts"])
