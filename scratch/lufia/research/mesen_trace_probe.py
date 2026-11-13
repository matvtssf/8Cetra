import json
import os
import socket
import struct
import sys

def main():
    out_jsonl = sys.argv[1]
    num_frames = int(sys.argv[2]) if len(sys.argv) > 2 else 240
    wav_path = sys.argv[3] if len(sys.argv) > 3 else None

    s = socket.create_connection(("127.0.0.1", 12345), timeout=15)
    f_sock = s.makefile("rw", encoding="utf-8", newline="\n")
    next_id = 1

    def req(method, **params):
        nonlocal next_id
        obj = {"id": next_id, "method": method}
        if params:
            obj["params"] = params
        next_id += 1
        f_sock.write(json.dumps(obj) + "\n")
        f_sock.flush()
        line = f_sock.readline()
        return json.loads(line) if line else None

    if wav_path:
        req("start_recording", path=wav_path.replace("\\", "/"))

    rows = []
    for _ in range(num_frames):
        st = req("get_state")
        fc = st["result"]["frame_count"]
        dsp = req("read_memory", memory_type=23, address=0, size=128)["result"]["data"]
        rows.append({"f": fc, "dsp": dsp})
        req("step_frame")

    if wav_path:
        req("stop_recording")

    s.close()

    os.makedirs(os.path.dirname(out_jsonl), exist_ok=True)
    with open(out_jsonl, "w") as f:
        for r in rows:
            f.write(json.dumps(r) + "\n")

    # Quick summary of voice 0 changes
    prev_p = None
    prev_env = None
    events = 0
    for r in rows:
        d = r["dsp"]
        p = d[2] | (d[3] << 8)
        v = (d[0], d[1])
        env = d[8]
        if p != prev_p or (env > 0 and prev_env == 0) or (env == 0 and prev_env and prev_env > 0):
            if events < 40:
                print(f"  f={r['f']:4d}: VOL={v} PITCH=${p:04X} SRCN={d[4]} ADSR=${d[5]:02X}/${d[6]:02X} ENVX={env:3d} KON=${d[0x4C]:02X} KOFF=${d[0x5C]:02X} EON=${d[0x4D]:02X} NON=${d[0x3D]:02X} FLG=${d[0x6C]:02X}")
            events += 1
            prev_p = p
            prev_env = env
    print(f"Wrote {len(rows)} frames to {out_jsonl} ({events} transitions shown)")

if __name__ == "__main__":
    main()

