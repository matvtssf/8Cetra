import json
import os
import subprocess
import sys

ROOT = r"C:\AI_Work\Akao_Sequencer"
PROBE_DIR = os.path.join(ROOT, "scratch/lufia/research/probes")
SPC_OUT = os.path.join(ROOT, "scratch/lufia/research/oracle/spcplay")

def run_spc_oracle(args):
    cmd = [sys.executable, os.path.join(ROOT, "scratch/spc_oracle.py")] + args
    p = subprocess.run(cmd, capture_output=True, text=True, check=True)
    return p.stdout

def main():
    probes = [
        ("l1_timing.spc", "--solo", "1"),
        ("l1_pitch_detune.spc", "--solo", "1"),
        ("l1_vol_pan.spc", "--solo", "1"),
        ("l1_adsr.spc", "--solo", "1"),
        ("l1_echo_noise.spc", "--mute", "2345678"),
        ("l2_lfo.spc", "--solo", "1"),
        ("l2_tempo_rest_phase.spc", "--solo", "1"),
    ]
    results = {}
    for fn, flag, ch in probes:
        spc = os.path.join(PROBE_DIR, fn)
        wav = os.path.join(SPC_OUT, fn.replace(".spc", ".wav"))
        out = run_spc_oracle(["render", spc, wav, flag, ch])
        info = json.loads(out)
        # Also get f0 for pitch/lfo/timing probes
        f0_lines = []
        if "pitch" in fn or "lfo" in fn or "timing" in fn:
            f0_out = run_spc_oracle(["f0", wav, "--from-ms", "0", "--to-ms", "2500", "--lines"])
            f0_lines = f0_out.strip().splitlines()[:40]
        results[fn] = {"info": info, "f0_sample": f0_lines}
        print(f"{fn}: {info['seconds']}s peak={info['peak']} rms={info['rms']} f0_lines={len(f0_lines)}")

    with open(os.path.join(SPC_OUT, "phase4_spcplay_summary.json"), "w") as f:
        json.dump(results, f, indent=2)

if __name__ == "__main__":
    main()

