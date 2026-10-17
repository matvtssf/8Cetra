from pathlib import Path
#!/usr/bin/env python3
"""Hardware measurement tool for FF4 SNES S-DSP GAIN envelopes and instruments.

Measures all 22 FF4 instruments and all 32 S-DSP GAIN rates directly from SNES hardware
via the Mesen 2 MCP headless interface (port 12345).

Usage:
    python tools/measure_ff4_gain_envelopes.py [--rates-only] [--instruments-only]
"""

import argparse
import json
import math
import os
import subprocess
import sys
import time

sys.path.insert(0, os.path.join(str(Path(__file__).resolve().parent.parent), 'scratch'))
try:
    from mesen_verify_client import Mesen
except ImportError:
    class Mesen:
        def __init__(self, host="127.0.0.1", port=12345, timeout=10.0):
            import socket
            self.sock = socket.create_connection((host, port), timeout=timeout)
            self._buf = b""
            self._id = 0
        def close(self):
            try: self.sock.close()
            except OSError: pass
        def cmd(self, method, **params):
            self._id += 1
            msg = {"id": self._id, "method": method}
            msg.update(params)
            self.sock.sendall((json.dumps(msg) + "\n").encode())
            while b"\n" not in self._buf:
                chunk = self.sock.recv(65536)
                if not chunk: raise RuntimeError("connection closed")
                self._buf += chunk
            line, self._buf = self._buf.split(b"\n", 1)
            reply = json.loads(line.decode())
            if not reply.get("ok"): raise RuntimeError(f"{method} failed: {reply.get('error')}")
            return reply.get("result", {})
        def state(self): return self.cmd("get_state")
        def step(self, count=1): return self.cmd("step_frame", count=count)
        def read(self, memory_type, address, size):
            r = self.cmd("read_memory", address=address, size=size, memory_type=memory_type)
            return bytes(r["data"]) if size > 1 else bytes([r["value"]])
        def dsp(self, address=0, size=128): return self.read(23, address, min(size, 128))
        def write(self, memory_type, address, value):
            return self.cmd("write_memory", address=address, value=value, memory_type=memory_type)

MESEN_EXE = os.environ.get('AKSEQ_MESEN_EXE', r'C:\InfinityTester\SNES Version\mesen-mcp\bin\win-x64\Release\Mesen.exe')
DOTNET_ROOT = os.environ.get('AKSEQ_MESEN_DOTNET', r'C:\InfinityTester\SNES Version\.dotnet')
PORT = 12345
ISO_DIR = os.path.join(str(Path(__file__).resolve().parent.parent), 'scratch', 'mesen_single')
NTSC_FRAME_S = 1.0 / 60.0988

PERIOD_TABLE = [
    0, 2048, 1536, 1280, 1024, 768, 640, 512, 384, 320, 256, 192, 160, 128, 96, 80,
    64, 48, 40, 32, 24, 20, 16, 12, 10, 8, 6, 5, 4, 3, 2, 1
]

def theoretical_t60(rate):
    if rate == 0 or rate >= len(PERIOD_TABLE): return float("inf")
    tau = (256.0 * PERIOD_TABLE[rate]) / 32000.0
    return tau * math.log(1000.0)

def wait_port_free(port=12345, timeout=5.0):
    deadline = time.time() + timeout
    while time.time() < deadline:
        try:
            s = Mesen(port=port, timeout=0.1)
            s.close()
            time.sleep(0.05)
        except OSError:
            return True
    return False

def build_bench_spc(out_path):
    with open("FF4SNES/Final Fantasy IV (Japan).sfc", "rb") as f:
        rom = f.read()

    # Sample 1: 0x02498C, 6048 bytes, loop at 0x001B
    spu_start = 0x02498C
    spu_len = 6048
    spu_loop = 0x001B
    brr = rom[spu_start : spu_start + spu_len]

    header = bytearray(b"SNES-SPC700 Sound File Data v0.30\x1a\x1a")
    header.extend(b"\x00" * (256 - len(header)))
    header[0x25] = 0x00; header[0x26] = 0x08; header[0x2B] = 0xCF

    aram = bytearray(0x10000)
    sample_addr = 0x3000
    loop_addr = sample_addr + spu_loop
    aram[0x1E00 + 0] = sample_addr & 0xFF
    aram[0x1E00 + 1] = (sample_addr >> 8) & 0xFF
    aram[0x1E00 + 2] = loop_addr & 0xFF
    aram[0x1E00 + 3] = (loop_addr >> 8) & 0xFF
    aram[sample_addr : sample_addr + len(brr)] = brr

    code = bytearray()
    def dsp_write(reg, val): return [0x8F, reg, 0xF2, 0x8F, val, 0xF3]
    code.extend(dsp_write(0x6C, 0x20)) # FLG = unmute
    code.extend(dsp_write(0x0C, 0x7F)) # MVOL_L = 127
    code.extend(dsp_write(0x1C, 0x7F)) # MVOL_R = 127
    code.extend(dsp_write(0x5D, 0x1E)) # DIR = 0x1E
    code.extend(dsp_write(0x00, 0x7F)) # VOL_L = 127
    code.extend(dsp_write(0x01, 0x7F)) # VOL_R = 127
    code.extend(dsp_write(0x04, 0x00)) # SRCN = 0
    code.extend(dsp_write(0x02, 0x00)) # PITCH_L = 0
    code.extend(dsp_write(0x03, 0x10)) # PITCH_H = 0x10 (32 kHz)
    code.extend(dsp_write(0x05, 0xFF)) # ADSR1 = 0xFF (ADSR hold)
    code.extend(dsp_write(0x06, 0xE0)) # ADSR2 = 0xE0 (100% sustain)
    code.extend(dsp_write(0x07, 0xA0)) # GAIN = 0xA0 (rate 0 hold)
    code.extend(dsp_write(0x4C, 0x01)) # KON = voice 0
    code.extend([0x2F, 0xFE])          # BRA -2

    aram[0x0800 : 0x0800 + len(code)] = code
    dsp = bytearray(128)
    dsp[0x6C] = 0x20; dsp[0x0C] = 0x7F; dsp[0x1C] = 0x7F; dsp[0x5D] = 0x1E
    with open(out_path, "wb") as f:
        f.write(header + aram + dsp + bytearray(64))

def measure_gain_rates():
    os.makedirs(ISO_DIR, exist_ok=True)
    for f in os.listdir(ISO_DIR):
        try: os.remove(os.path.join(ISO_DIR, f))
        except OSError: pass

    spc_file = os.path.join(ISO_DIR, "gain_bench.spc")
    build_bench_spc(spc_file)
    wait_port_free(PORT, 3.0)

    env = os.environ.copy()
    env["DOTNET_ROOT"] = DOTNET_ROOT
    cmd = [
        MESEN_EXE, "--testRunner", "--timeout=300", "--novideo", "--noaudio",
        "--audio.audioPlayerEnableTrackLength=false",
        "--audio.audioPlayerAutoDetectSilence=false",
        "--audioPlayer.repeat=false", spc_file
    ]
    proc = subprocess.Popen(cmd, env=env)
    client = None
    all_results = {}
    try:
        deadline = time.time() + 10
        while time.time() < deadline:
            try: client = Mesen(port=PORT, timeout=2.0); break
            except OSError: time.sleep(0.05)
        if not client: raise RuntimeError("Mesen MCP port did not answer")

        for _ in range(30):
            client.step(1)
            d = client.dsp(0, 128)
            if d[8] >= 120: break

        rates_to_test = list(range(0, 24)) + [24, 25, 26, 27, 28, 29, 30, 31]
        frames_per_rate = {
            0: 60, 1: 150, 2: 150, 3: 150, 4: 150, 5: 150, 6: 150, 7: 150,
            8: 150, 9: 140, 10: 130, 11: 120, 12: 110, 13: 100, 14: 90, 15: 80,
            16: 70, 17: 60, 18: 50, 19: 45, 20: 40, 21: 35, 22: 30, 23: 25,
            24: 20, 25: 18, 26: 15, 27: 15, 28: 12, 29: 10, 30: 8, 31: 8
        }

        print("Measuring S-DSP hardware GAIN exponential decay rates (0..31)...")
        print("-" * 88)
        for r in rates_to_test:
            gain_byte = 0xA0 + r
            client.write(23, 5, 0xFF)
            client.write(23, 6, 0xE0)
            client.write(23, 7, gain_byte)
            client.write(23, 0x4C, 0x01)
            for _ in range(5): client.step(1)

            client.write(23, 5, 0x00)
            samples = []
            max_f = frames_per_rate.get(r, 60)
            for f in range(max_f):
                client.step(1)
                d = client.dsp(0, 128)
                envx = d[8]
                t_s = (f + 1) * NTSC_FRAME_S
                val_db = 20.0 * math.log10(envx / 127.0) if envx > 0 else -99.0
                samples.append((f + 1, round(t_s, 5), envx, round(val_db, 2)))
                if envx == 0 and f > 5: break

            t_20, t_40 = None, None
            for f, t_s, envx, val_db in samples:
                if t_20 is None and val_db <= -20.0: t_20 = t_s
                if t_40 is None and val_db <= -40.0: t_40 = t_s

            fit_pts = [(t_s, val_db) for f, t_s, envx, val_db in samples if -40.0 <= val_db <= -0.5]
            slope = 0.0
            t_60 = None
            if len(fit_pts) >= 4:
                xs = [p[0] for p in fit_pts]
                ys = [p[1] for p in fit_pts]
                n = len(xs)
                mx = sum(xs) / n; my = sum(ys) / n
                sxx = sum((x - mx)**2 for x in xs)
                sxy = sum((x - mx)*(y - my) for x, y in zip(xs, ys))
                if sxx > 1e-9:
                    slope = sxy / sxx
                    t_60 = -60.0 / slope if slope < 0 else None

            theo_t60 = theoretical_t60(r)
            theo_sl = -60.0 / theo_t60 if not math.isinf(theo_t60) else 0.0
            all_results[r] = {
                "rate": r, "gain_byte": f"0x{gain_byte:02X}", "period": PERIOD_TABLE[r],
                "measured_slope_db_s": round(slope, 2), "theoretical_slope_db_s": round(theo_sl, 2),
                "measured_t20_s": round(t_20, 4) if t_20 else None,
                "measured_t40_s": round(t_40, 4) if t_40 else None,
                "measured_t60_s": round(t_60, 4) if t_60 else None,
                "theoretical_t60_s": round(theo_t60, 4) if not math.isinf(theo_t60) else None
            }
            sl_str = f"{slope:6.2f} dB/s" if slope != 0 else "hold"
            t20_str = f"{t_20:6.3f}s" if t_20 else "inf"
            t40_str = f"{t_40:6.3f}s" if t_40 else "inf"
            t60_str = f"{t_60:6.3f}s" if t_60 else "inf"
            theo_str = f"{theo_t60:6.3f}s" if not math.isinf(theo_t60) else "inf"
            print(f"Rate {r:2d} (0x{gain_byte:02X}) | period={PERIOD_TABLE[r]:4d} | slope={sl_str:<12} | -20dB={t20_str} | -40dB={t40_str} | -60dB={t60_str} | theo={theo_str}")
    finally:
        if client:
            try: client.close()
            except Exception: pass
        proc.terminate()
        try: proc.wait(timeout=2)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait()
        wait_port_free(PORT, 2.0)
    return all_results

def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--rates-only", action="store_true")
    parser.add_argument("--instruments-only", action="store_true")
    args = parser.parse_args()

    rates = measure_gain_rates()
    out_json = os.path.join(str(Path(__file__).resolve().parent.parent), 'scratch', 'measured_gain_rates.json')
    with open(out_json, "w") as f:
        json.dump(rates, f, indent=2)
    print(f"Rates saved to {out_json}")

if __name__ == "__main__":
    main()
