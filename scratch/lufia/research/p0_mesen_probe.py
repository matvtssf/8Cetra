import json
import socket
import sys
import struct

def main():
    spc_path = sys.argv[1]
    with open(spc_path, "rb") as f:
        spc_data = f.read()
    aram_snap = spc_data[0x100:0x10100]

    s = socket.create_connection(("127.0.0.1", 12345), timeout=10)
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
        try:
            return json.loads(line) if line else None
        except json.JSONDecodeError:
            return {"raw": line.strip()}

    st = req("get_state")
    print("get_state:", json.dumps(st))

    # Test capabilities
    for cmd_name in ["step_frame", "start_recording", "stop_recording", "pause", "list_methods"]:
        if cmd_name == "start_recording":
            r = req(cmd_name, path="C:/AI_Work/Akao_Sequencer/scratch/lufia/research/oracle/mesen/p0_test.wav")
        else:
            r = req(cmd_name)
        print(f"probe {cmd_name}:", json.dumps(r))

    # Read DSP (memory_type 23) and ARAM (memory_type 21)
    dsp_r = req("read_memory", memory_type=23, address=0, size=128)
    aram_2800 = req("read_memory", memory_type=21, address=0x2800, size=64)
    aram_16c3 = req("read_memory", memory_type=21, address=0x16C3, size=32)

    if dsp_r and "result" in dsp_r and "data" in dsp_r["result"]:
        dsp = bytes(dsp_r["result"]["data"])
        print("DSP len:", len(dsp), "MVOL:", dsp[0x0C], dsp[0x1C], "DIR:", hex(dsp[0x5D]), "ESA:", hex(dsp[0x6D]), "EDL:", dsp[0x7D])
        for v in range(8):
            b = v * 16
            pitch = struct.unpack_from("<H", dsp, b + 2)[0]
            srcn = dsp[b + 4]
            adsr1 = dsp[b + 5]
            adsr2 = dsp[b + 6]
            gain = dsp[b + 7]
            envx = dsp[b + 8]
            outx = dsp[b + 9]
            print(f"  v{v}: VOL=({dsp[b]},{dsp[b+1]}) PITCH=${pitch:04X} SRCN={srcn} ADSR=${adsr1:02X}/${adsr2:02X} GAIN=${gain:02X} +8={envx} +9={outx}")
    else:
        print("DSP read failed:", dsp_r)

    if aram_2800 and "result" in aram_2800 and "data" in aram_2800["result"]:
        d = bytes(aram_2800["result"]["data"])
        print("ARAM $2800[:16]:", d[:16].hex(" "), "matches snap:", d[:16] == aram_snap[0x2800:0x2810])
    if aram_16c3 and "result" in aram_16c3 and "data" in aram_16c3["result"]:
        d = bytes(aram_16c3["result"]["data"])
        print("ARAM $16C3[:16]:", d[:16].hex(" "), "matches snap:", d[:16] == aram_snap[0x16C3:0x16D3])

    s.close()

if __name__ == "__main__":
    main()
