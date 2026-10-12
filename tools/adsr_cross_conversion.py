#!/usr/bin/env python3
"""adsr_cross_conversion.py -- Fast, accurate cross-platform ADSR measurement and conversion
between SNES S-DSP (32 kHz) and Sony PlayStation SPU (44.1 kHz).
"""

import math
import json
import os

SNES_RATES = [
    65535, 2048, 1536, 1280, 1024, 768, 640, 512, 384, 320, 256, 192,
    160, 128, 96, 80, 64, 48, 40, 32, 24, 20, 16, 12, 10, 8, 6, 5, 4, 3, 2, 1
]

def snes_attack_ms(ar):
    if ar == 15:
        return 2 * 1000.0 / 32000.0
    rate = (ar << 1) | 1
    period = SNES_RATES[rate]
    samples = 64 * period
    return samples * 1000.0 / 32000.0

def snes_decay_ms(dr, sl):
    if sl == 7:
        return 0.0
    rate = (dr << 1) | 0x10
    period = SNES_RATES[rate]
    env = 2047
    target = sl
    steps = 0
    while (env >> 8) > target:
        env -= ((env - 1) >> 8) + 1
        steps += 1
    samples = steps * period
    return samples * 1000.0 / 32000.0

def snes_sustain_curve(sr):
    period = SNES_RATES[sr]
    if period >= 65535:
        return {"period": period, "t_half": float("inf"), "t_20db": float("inf"), "t_40db": float("inf"), "t_silence": float("inf")}
    
    env = 2047
    th_half = 2047 * 0.5
    th_20 = 2047 * 0.1
    th_40 = 2047 * 0.01
    
    steps = 0
    t_half = None
    t_20 = None
    t_40 = None
    
    while env > 0:
        env -= ((env - 1) >> 8) + 1
        steps += 1
        if env <= th_half and t_half is None:
            t_half = steps * period * 1000.0 / 32000.0
        if env <= th_20 and t_20 is None:
            t_20 = steps * period * 1000.0 / 32000.0
        if env <= th_40 and t_40 is None:
            t_40 = steps * period * 1000.0 / 32000.0
    t_silence = steps * period * 1000.0 / 32000.0
    return {
        "period": period,
        "t_half": t_half,
        "t_20db": t_20,
        "t_40db": t_40,
        "t_silence": t_silence
    }

class Ps1SpuEngine:
    def __init__(self):
        self.table = [0] * 160
        rate = 3
        step = 1
        repeat = 0
        for i in range(32, 160):
            if rate < 0x3fffffff:
                rate += step
                repeat += 1
                if repeat == 5:
                    repeat = 1
                    step *= 2
            if rate > 0x3fffffff:
                rate = 0x3fffffff
            self.table[i] = rate
        self.curve = [0, 4, 6, 8, 9, 10, 11, 12]

    def rate_val(self, index):
        if index < 0: return 0
        if index > 159: index = 159
        return self.table[index]

    def attack_ms(self, ar, exp=False):
        idx = (ar ^ 0x7f) - 0x10 + 32
        base_amt = self.rate_val(idx)
        if base_amt == 0:
            return float("inf")
            
        if not exp:
            samples = math.ceil(0x7fffffff / base_amt)
            return samples * 1000.0 / 44100.0
            
        s1 = math.ceil(0x60000000 / base_amt)
        amt2 = self.rate_val(idx - 8)
        if amt2 == 0:
            return float("inf")
        s2 = math.ceil(max(0, 0x7fffffff - 0x60000000) / amt2)
        samples = s1 + s2
        return samples * 1000.0 / 44100.0

    def decay_ms(self, dr, sl):
        if sl >= 15:
            return 0.0
        envelope = 0x7fffffff
        samples = 0
        target = (sl + 1) * (0x7fffffff // 16)
        base_idx = (4 * (dr ^ 0x1f)) - 0x18 + 32
        for oct_idx in range(7, -1, -1):
            oct_top = (oct_idx + 1) << 28
            oct_bot = oct_idx << 28
            if oct_top <= target:
                break
            chunk_target = max(target, oct_bot)
            dist = envelope - chunk_target
            if dist <= 0:
                continue
            amt = self.rate_val(base_idx + self.curve[oct_idx])
            if amt == 0:
                return float("inf")
            s = math.ceil(dist / amt)
            samples += s
            envelope = chunk_target
            if envelope <= target:
                break
        return samples * 1000.0 / 44100.0

    def sustain_decay_curve(self, sr, exp=True):
        envelope = 0x7fffffff
        samples = 0
        th_half = 0x7fffffff * 0.5
        th_20 = 0x7fffffff * 0.1
        th_40 = 0x7fffffff * 0.01
        
        t_half = None
        t_20 = None
        t_40 = None
        
        base_idx = (sr ^ 0x7f) - 0x1b + 32 if exp else (sr ^ 0x7f) - 0x0f + 32
        
        for oct_idx in range(7, -1, -1):
            oct_bot = oct_idx << 28
            dist = envelope - oct_bot
            if dist <= 0:
                continue
            amt = self.rate_val(base_idx + self.curve[oct_idx] if exp else base_idx)
            if amt == 0:
                return {"t_half": float("inf"), "t_20db": float("inf"), "t_40db": float("inf"), "t_silence": float("inf")}
            s = math.ceil(dist / amt)
            
            if envelope >= th_half and (oct_bot) < th_half and t_half is None:
                d = envelope - th_half
                t_half = (samples + math.ceil(d / amt)) * 1000.0 / 44100.0
            if envelope >= th_20 and (oct_bot) < th_20 and t_20 is None:
                d = envelope - th_20
                t_20 = (samples + math.ceil(d / amt)) * 1000.0 / 44100.0
            if envelope >= th_40 and (oct_bot) < th_40 and t_40 is None:
                d = envelope - th_40
                t_40 = (samples + math.ceil(d / amt)) * 1000.0 / 44100.0
                
            samples += s
            envelope = oct_bot
            
        t_silence = samples * 1000.0 / 44100.0
        return {
            "t_half": t_half or t_silence,
            "t_20db": t_20 or t_silence,
            "t_40db": t_40 or t_silence,
            "t_silence": t_silence
        }

    def release_ms(self, rr, exp=True):
        envelope = 0x7fffffff
        samples = 0
        base_idx = (4 * (rr ^ 0x1f)) - 0x18 + 32 if exp else (4 * (rr ^ 0x1f)) - 0x0c + 32
        for oct_idx in range(7, -1, -1):
            oct_bot = oct_idx << 28
            dist = envelope - oct_bot
            if dist <= 0:
                continue
            amt = self.rate_val(base_idx + self.curve[oct_idx] if exp else base_idx)
            if amt == 0:
                return float("inf")
            s = math.ceil(dist / amt)
            samples += s
            envelope = oct_bot
        return samples * 1000.0 / 44100.0

def generate_tables():
    ps1 = Ps1SpuEngine()
    print("Precomputing PS1 parameter caches...")
    
    ps1_ar_lin = [ps1.attack_ms(ar, exp=False) for ar in range(128)]
    ps1_ar_exp = [ps1.attack_ms(ar, exp=True) for ar in range(128)]
    ps1_dr = [ps1.decay_ms(dr, sl=0) for dr in range(16)]
    ps1_sr_exp = [ps1.sustain_decay_curve(sr, exp=True) for sr in range(128)]
    ps1_rr_exp = [ps1.release_ms(rr, exp=True) for rr in range(32)]
    ps1_rr_lin = [ps1.release_ms(rr, exp=False) for rr in range(32)]
    
    snes_ar_ms = [snes_attack_ms(ar) for ar in range(16)]
    snes_dr_ms = [snes_decay_ms(dr, sl=0) for dr in range(8)]
    snes_sr_curves = [snes_sustain_curve(sr) for sr in range(32)]
    
    print("1. Matching Attack Rates (SNES AR 0..15 -> PS1 AR)...")
    snes_ar_data = []
    for ar in range(16):
        ms = snes_ar_ms[ar]
        b_lin = min(range(128), key=lambda p: abs(ps1_ar_lin[p] - ms))
        b_exp = min(range(128), key=lambda p: abs(ps1_ar_exp[p] - ms))
        
        lin_ms = ps1_ar_lin[b_lin]
        exp_ms = ps1_ar_exp[b_exp]
        
        snes_ar_data.append({
            "snes_ar": ar,
            "snes_ms": round(ms, 2),
            "ps1_lin_ar": b_lin,
            "ps1_lin_ms": round(lin_ms, 2),
            "lin_err_pct": round(abs(lin_ms - ms) / ms * 100, 1) if ms > 0 else 0,
            "ps1_exp_ar": b_exp,
            "ps1_exp_ms": round(exp_ms, 2),
            "exp_err_pct": round(abs(exp_ms - ms) / ms * 100, 1) if ms > 0 else 0
        })

    print("2. Matching Decay Rates (SNES DR 0..7 -> PS1 DR)...")
    snes_dr_data = []
    for dr in range(8):
        ms = snes_dr_ms[dr]
        b_dr = min(range(16), key=lambda p: abs(ps1_dr[p] - ms))
        p_ms = ps1_dr[b_dr]
        snes_dr_data.append({
            "snes_dr": dr,
            "snes_ms": round(ms, 2),
            "ps1_dr": b_dr,
            "ps1_ms": round(p_ms, 2),
            "err_pct": round(abs(p_ms - ms) / ms * 100, 1) if ms > 0 else 0
        })

    print("3. Matching Sustain Levels (SNES SL 0..7 -> PS1 SL 0..15)...")
    sl_data = []
    for sl in range(8):
        ratio = (sl + 1) / 8.0
        db = 20.0 * math.log10(ratio)
        p_sl = (sl * 2) + 1
        p_ratio = (p_sl + 1) / 16.0
        sl_data.append({
            "snes_sl": sl,
            "snes_ratio_pct": round(ratio * 100, 1),
            "db": round(db, 2),
            "ps1_sl": p_sl,
            "ps1_ratio_pct": round(p_ratio * 100, 1)
        })

    print("4. Matching Sustain Rates (SNES SR 0..31 -> PS1 SR)...")
    snes_sr_data = []
    for sr in range(32):
        curve = snes_sr_curves[sr]
        t_half = curve["t_half"]
        if math.isinf(t_half):
            snes_sr_data.append({
                "snes_sr": sr,
                "snes_half_ms": "inf (hold)",
                "snes_20db_ms": "inf",
                "ps1_sr": 127,
                "ps1_half_ms": "inf (hold)",
                "err_pct": 0.0
            })
            continue
            
        b_sr = min(range(128), key=lambda p: abs(ps1_sr_exp[p]["t_half"] - t_half))
        p_res = ps1_sr_exp[b_sr]
        snes_sr_data.append({
            "snes_sr": sr,
            "snes_half_ms": round(t_half, 2),
            "snes_20db_ms": round(curve["t_20db"], 2),
            "ps1_sr": b_sr,
            "ps1_half_ms": round(p_res["t_half"], 2),
            "err_pct": round(abs(p_res["t_half"] - t_half) / t_half * 100, 1)
        })

    print("5. Matching Release Rates...")
    b_rr_koff_exp = min(range(32), key=lambda r: abs(ps1_rr_exp[r] - 8.0))
    b_rr_koff_lin = min(range(32), key=lambda r: abs(ps1_rr_lin[r] - 8.0))
    b_rr_gain_exp = min(range(32), key=lambda r: abs(ps1_rr_exp[r] - 384.0))
    
    rel_data = {
        "snes_koff_ms": 8.0,
        "best_ps1_rr_koff_exp": b_rr_koff_exp,
        "ps1_koff_exp_ms": round(ps1_rr_exp[b_rr_koff_exp], 2),
        "best_ps1_rr_koff_lin": b_rr_koff_lin,
        "ps1_koff_lin_ms": round(ps1_rr_lin[b_rr_koff_lin], 2),
        "snes_gain_b1_ms": 384.0,
        "best_ps1_rr_gain_exp": b_rr_gain_exp,
        "ps1_gain_exp_ms": round(ps1_rr_exp[b_rr_gain_exp], 2)
    }

    print("6. Reverse Conversion: PS1 -> SNES...")
    # PS1 AR -> closest SNES AR
    ps1_to_snes_ar = []
    for p_ar in range(128):
        p_ms = ps1_ar_lin[p_ar]
        if math.isinf(p_ms):
            b_s = 0
        else:
            b_s = min(range(16), key=lambda s: abs(snes_ar_ms[s] - p_ms))
        ps1_to_snes_ar.append({
            "ps1_ar": p_ar,
            "ps1_lin_ms": round(p_ms, 2) if not math.isinf(p_ms) else "inf",
            "ps1_exp_ms": round(ps1_ar_exp[p_ar], 2) if not math.isinf(ps1_ar_exp[p_ar]) else "inf",
            "closest_snes_ar": b_s,
            "snes_ms": round(snes_ar_ms[b_s], 2)
        })

    # PS1 DR (0..15) -> SNES DR
    ps1_to_snes_dr = []
    for p_dr in range(16):
        p_ms = ps1_dr[p_dr]
        b_s_dr = min(range(8), key=lambda s: abs(snes_dr_ms[s] - p_ms))
        ps1_to_snes_dr.append({
            "ps1_dr": p_dr,
            "ps1_ms": round(p_ms, 2),
            "snes_dr": b_s_dr,
            "snes_ms": round(snes_dr_ms[b_s_dr], 2)
        })

    # PS1 SL (0..15) -> SNES SL (0..7)
    # Mapping: snes_sl = round((ps1_sl - 1) / 2) clamped 0..7
    ps1_to_snes_sl = []
    for p_sl in range(16):
        p_ratio = (p_sl + 1) / 16.0
        # Closest SNES SL (where ratio is (sl+1)/8)
        b_sl = min(range(8), key=lambda s: abs(((s + 1) / 8.0) - p_ratio))
        ps1_to_snes_sl.append({
            "ps1_sl": p_sl,
            "ps1_ratio_pct": round(p_ratio * 100, 1),
            "snes_sl": b_sl,
            "snes_ratio_pct": round(((b_sl + 1) / 8.0) * 100, 1)
        })

    # PS1 RR (0..31) -> SNES equivalent
    ps1_to_snes_rr = []
    for p_rr in range(32):
        exp_ms = ps1_rr_exp[p_rr]
        ps1_to_snes_rr.append({
            "ps1_rr": p_rr,
            "ps1_exp_ms": round(exp_ms, 2) if not math.isinf(exp_ms) else "inf",
            "ps1_lin_ms": round(ps1_rr_lin[p_rr], 2) if not math.isinf(ps1_rr_lin[p_rr]) else "inf",
            "snes_mode": "KOFF (8ms)" if exp_ms <= 15 else "GAIN Exp Fade"
        })

    out = {
        "attack_conversion": snes_ar_data,
        "decay_conversion": snes_dr_data,
        "sustain_level_mapping": sl_data,
        "sustain_rate_conversion": snes_sr_data,
        "release_conversion": rel_data,
        "ps1_to_snes_ar": ps1_to_snes_ar,
        "ps1_to_snes_dr": ps1_to_snes_dr,
        "ps1_to_snes_sl": ps1_to_snes_sl,
        "ps1_to_snes_rr": ps1_to_snes_rr,
        "ps1_all_decay_ms": [round(x, 2) for x in ps1_dr],
        "ps1_all_release_exp_ms": [round(x, 2) for x in ps1_rr_exp],
        "ps1_all_release_lin_ms": [round(x, 2) for x in ps1_rr_lin]
    }
    
    os.makedirs("scratch", exist_ok=True)
    with open("scratch/adsr_measured_conversion.json", "w") as f:
        json.dump(out, f, indent=2)
    print("Saved scratch/adsr_measured_conversion.json successfully!")
    return out

if __name__ == "__main__":
    generate_tables()
