import socket
import json
import time
import sys

def rpc(s, method, **params):
    req = {"id": 1, "method": method}
    req.update(params)
    s.sendall((json.dumps(req) + "\n").encode())
    buf = b""
    while b"\n" not in buf:
        chunk = s.recv(4096)
        if not chunk:
            break
        buf += chunk
    return json.loads(buf.decode().strip())

def read_envx(s):
    res = rpc(s, "read_memory", address=8, size=1, memory_type=23)
    return res.get("result", {}).get("value", 0)

def read_frame_count(s):
    res = rpc(s, "get_state")
    return res.get("result", {}).get("frame_count", 0)

def measure_attack(s, ar):
    # Release voice first
    rpc(s, "write_memory", address=0x5C, value=1, memory_type=23) # KOFF V0
    time.sleep(0.05)
    rpc(s, "write_memory", address=0x5C, value=0, memory_type=23)
    
    # Wait until ENVX drops to 0
    for _ in range(20):
        if read_envx(s) == 0:
            break
        time.sleep(0.01)
        
    # Configure ADSR: AR = ar, DR = 0 (0x80 | ar)
    # ADSR2 = 0xE0 (SL 7 = 100%, SR 0 = hold)
    adsr1 = 0x80 | (ar & 0x0F)
    adsr2 = 0xE0
    rpc(s, "write_memory", address=5, value=adsr1, memory_type=23)
    rpc(s, "write_memory", address=6, value=adsr2, memory_type=23)
    
    # Key on Voice 0
    f_start = read_frame_count(s)
    t_start = time.perf_counter()
    rpc(s, "write_memory", address=0x4C, value=1, memory_type=23) # KON V0
    
    # Poll ENVX until it reaches peak (>= 126) or max wait
    max_wait = 6.0  # seconds
    peak_val = 0
    t_peak = None
    f_peak = None
    
    samples = []
    while (time.perf_counter() - t_start) < max_wait:
        t_now = time.perf_counter()
        val = read_envx(s)
        f_now = read_frame_count(s)
        samples.append((t_now - t_start, f_now - f_start, val))
        if val >= 126 and t_peak is None:
            t_peak = t_now
            f_peak = f_now
            break
        time.sleep(0.005)
        
    # Clear KON
    rpc(s, "write_memory", address=0x4C, value=0, memory_type=23)
    
    t_dur = (t_peak - t_start) * 1000.0 if t_peak else (time.perf_counter() - t_start) * 1000.0
    f_dur = (f_peak - f_start) if f_peak else (read_frame_count(s) - f_start)
    # ms calculated from frames (at 60.0988 fps, 1 frame = 16.639 ms)
    ms_from_frames = f_dur * 1000.0 / 60.0988
    
    return {
        "ar": ar,
        "peak_envx": val,
        "wall_ms": round(t_dur, 2),
        "frames": f_dur,
        "frame_ms": round(ms_from_frames, 2),
        "samples": len(samples)
    }

def main():
    s = socket.socket()
    s.connect(("127.0.0.1", 12345))
    print(f"{'AR':>3} | {'Frames':>6} | {'Frame ms':>9} | {'Wall ms':>9} | {'Peak':>4}")
    print("-" * 45)
    for ar in range(16):
        res = measure_attack(s, ar)
        print(f"{res['ar']:3d} | {res['frames']:6d} | {res['frame_ms']:9.2f} | {res['wall_ms']:9.2f} | {res['peak_envx']:4d}")
    s.close()

if __name__ == "__main__":
    main()
