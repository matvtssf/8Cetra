import json
import os

OUT_DIR = os.path.dirname(os.path.abspath(__file__))

def build_lufia1():
    opcodes = {}
    for b in range(0x00, 0x80):
        opcodes[f"0x{b:02X}"] = {
            "byte": b,
            "name": "note",
            "len": 4,
            "operands": ["note(0..7F)", "dur(u8)", "gate(u8)", "vel(u8)"],
            "handler": "$1A3B",
            "status": "[M]",
            "notes": "gate==0 is rest (KOFF+delay); gate>dur ties if next note has same pitch"
        }
    for b in range(0x80, 0xF0):
        opcodes[f"0x{b:02X}"] = {
            "byte": b,
            "name": "short_note",
            "len": 1,
            "operands": [],
            "handler": "$1A32",
            "status": "[M]",
            "notes": "note = b & 0x7F; reuses previous dur, gate, vel"
        }
    f_ops = {
        0xF0: ("delay", 3, ["dur(u8)", "unused(u8)"], "$1B56", "[M]", "Wait dur ticks without changing note/gate"),
        0xF1: ("vol", 3, ["dur(u8)", "vol(u8)"], "$1B60", "[M]", "Channel volume (0..0x7E; 0x7F overflows DIV $7F in $1E97)"),
        0xF2: ("pan", 3, ["dur(u8)", "pan(u8)"], "$1B6B", "[M]", "Channel pan (0x00=L, 0x40=center, 0x7F=R); forced 0x40 if $6D.0 mono"),
        0xF3: ("nop_f3", 1, [], "$1B6B_or_nop", "[S]", "1-byte NOP in L1"),
        0xF4: ("nop_f4", 1, [], "$1B6B_or_nop", "[S]", "1-byte NOP in L1 (tempo in L2)"),
        0xF5: ("nop_f5", 1, [], "$1BAB", "[S]", "1-byte NOP"),
        0xF6: ("detune", 4, ["dur(u8)", "detune(u8)", "unused(u8)"], "$1B6B", "[M]", "Pitch multiplier: 0x80=1.0x, 0x00=2.0x; >0x7F halves pitch"),
        0xF7: ("prog", 3, ["dur(u8)", "prog(u8)"], "$1B6B", "[M]", "Select instrument from $6100 + prog*4 (ADSR1, ADSR2, tune_frac, tune_int)"),
        0xF8: ("nop_f8", 1, [], "$1BAB", "[S]", "1-byte NOP"),
        0xF9: ("nop_f9", 1, [], "$1BAB", "[S]", "1-byte NOP"),
        0xFA: ("nop_fa", 1, [], "$1BAB", "[S]", "1-byte NOP"),
        0xFB: ("loop_start", 1, [], "$1B00", "[M]", "Push loop return address (2-level stack)"),
        0xFC: ("loop_end", 2, ["count(u8)"], "$1B18", "[M]", "Loop count times (0 = infinite)"),
        0xFD: ("end_section", 1, [], "$1B3A", "[M]", "End section, advance playlist"),
        0xFE: ("end_track", 1, [], "$1B48", "[M]", "Halt track, KOFF voice"),
        0xFF: ("ext_subop", 3, ["subop(u8)", "arg(u8)"], "$1BB6", "[M]", "Extended sub-opcode 0x00..0x17"),
    }
    for b, (name, ln, ops, h, st, notes) in f_ops.items():
        opcodes[f"0x{b:02X}"] = {
            "byte": b, "name": name, "len": ln, "operands": ops,
            "handler": h, "status": st, "notes": notes
        }

    subops = {
        0x00: ("edl", "$1BE6", "[M]", "Echo delay (0..15)"),
        0x01: ("efb", "$1BEE", "[M]", "Echo feedback (-128..127)"),
        0x02: ("fir_preset", "$1BF8", "[M]", "Select 8-tap FIR preset 0..3 from $1F25"),
        0x03: ("eon_on", "$1C02", "[M]", "Enable echo on current channel"),
        0x04: ("eon_off", "$1C12", "[M]", "Disable echo on current channel"),
        0x05: ("nop_05", "$1C24", "[S]", "NOP"),
        0x06: ("nop_06", "$1C27", "[S]", "NOP"),
        0x07: ("nop_07", "$1C2A", "[S]", "NOP"),
        0x08: ("nop_08", "$1C2D", "[S]", "NOP"),
        0x09: ("nop_09", "$1C30", "[S]", "NOP"),
        0x0A: ("nop_0a", "$1C33", "[S]", "NOP"),
        0x0B: ("adsr_ar", "$1C36", "[M]", "Attack rate (0..15) -> DSP ADSR1"),
        0x0C: ("adsr_dr", "$1C48", "[M]", "Decay rate (0..7) -> DSP ADSR1"),
        0x0D: ("adsr_sl_buggy", "$1C62", "[M]", "Buggy: reads ADSR1, clobbers $18, ORs arg into ADSR1"),
        0x0E: ("adsr_sr_buggy", "$1C7A", "[M]", "Buggy: writes to ADSR1 instead of ADSR2"),
        0x0F: ("evol_l", "$1C8C", "[S]", "Echo volume L"),
        0x10: ("evol_r", "$1C96", "[S]", "Echo volume R"),
        0x11: ("non_on", "$1CA0", "[M]", "Enable noise on current channel"),
        0x12: ("nop_12", "$1CB3", "[S]", "NOP"),
        0x13: ("pmon_on", "$1CB6", "[S]", "Enable pitch modulation on current channel (bit 0 masked out)"),
        0x14: ("noise_clk", "$1CCB", "[M]", "Set noise clock (0..31) in FLG"),
        0x15: ("non_off", "$1CD5", "[M]", "Disable noise on current channel"),
        0x16: ("evol_lr", "$1CEA", "[M]", "Set both EVOL_L and EVOL_R"),
        0x17: ("pmon_off", "$1CF7", "[S]", "Disable pitch modulation on current channel"),
    }
    ff_subops = {
        f"0x{k:02X}": {"subop": k, "name": v[0], "len": 3, "handler": v[1], "status": v[2], "notes": v[3]}
        for k, v in subops.items()
    }
    return {"game": "Lufia & the Fortress of Doom (USA)", "header_sig": "SFC", "header_addr": "$2800", "opcodes": opcodes, "ff_subops": ff_subops}

def build_lufia2():
    opcodes = {}
    for b in range(0x00, 0x80):
        opcodes[f"0x{b:02X}"] = {
            "byte": b, "name": "note", "len": 4,
            "operands": ["note(0..7F)", "dur(u8)", "gate(u8)", "vel(u8)"],
            "handler": "$37B0", "status": "[M]",
            "notes": "gate==0 is rest; gate>dur ties if next note has same pitch"
        }
    for b in range(0x80, 0xF0):
        opcodes[f"0x{b:02X}"] = {
            "byte": b, "name": "short_note", "len": 1, "operands": [],
            "handler": "$37A7", "status": "[M]",
            "notes": "note = b & 0x7F; reuses previous dur, gate, vel"
        }
    f_ops = {
        0xF0: ("lfo_depth", 3, ["dur(u8)", "depth(u8)"], "$38C0", "[M]", "Master LFO depth scale (affects vibrato & tremolo)"),
        0xF1: ("vol", 3, ["dur(u8)", "vol(u8)"], "$38D0", "[M]", "Channel volume"),
        0xF2: ("pan", 3, ["dur(u8)", "pan(u8)"], "$38E0", "[M]", "Channel pan (0x00=L, 0x40=center, 0x7F=R)"),
        0xF3: ("rest", 2, ["dur(u8)"], "$3791", "[M]", "KOFF voice and wait dur ticks"),
        0xF4: ("tempo", 3, ["dur(u8)", "timer0_reload(u8)"], "$379A", "[M]", "Set Timer 0 ($FA) reload; tick = val * 0.125 ms"),
        0xF5: ("nop_f5", 1, [], "$3BC0", "[S]", "1-byte NOP"),
        0xF6: ("detune", 3, ["dur(u8)", "detune(u8)"], "$38F0", "[M]", "3-byte detune (1 byte shorter than L1's 4-byte $F6)"),
        0xF7: ("prog", 3, ["dur(u8)", "prog(u8)"], "$3900", "[M]", "Select instrument from $08D2 + prog*4"),
        0xF8: ("nop_f8", 1, [], "$3BC0", "[S]", "1-byte NOP"),
        0xF9: ("nop_f9", 1, [], "$3BC0", "[S]", "1-byte NOP"),
        0xFA: ("nop_fa", 1, [], "$3BC0", "[S]", "1-byte NOP"),
        0xFB: ("loop_start", 1, [], "$3860", "[M]", "Push loop return address (2-level stack)"),
        0xFC: ("loop_end", 2, ["count(u8)"], "$3878", "[M]", "Loop count times (0 = infinite)"),
        0xFD: ("end_section", 1, [], "$389A", "[M]", "End section, advance playlist"),
        0xFE: ("end_track", 1, [], "$38A8", "[M]", "Halt track, KOFF voice"),
        0xFF: ("ext_subop", 3, ["subop(u8)", "arg(u8)"], "$3930", "[M]", "Extended sub-opcode 0x00..0x1E"),
    }
    for b, (name, ln, ops, h, st, notes) in f_ops.items():
        opcodes[f"0x{b:02X}"] = {
            "byte": b, "name": name, "len": ln, "operands": ops,
            "handler": h, "status": st, "notes": notes
        }

    subops = {
        0x00: ("edl", "$3BC8[0]", "[S]", "Echo delay (0..15)"),
        0x01: ("efb", "$3BC8[1]", "[S]", "Echo feedback"),
        0x02: ("fir_preset", "$3BC8[2]", "[S]", "FIR preset 0..3 from $3FDD"),
        0x03: ("eon_on", "$3BC8[3]", "[S]", "Enable echo on current channel"),
        0x04: ("eon_off", "$3BC8[4]", "[S]", "Disable echo on current channel"),
        0x05: ("nop_05", "$3BC8[5]", "[S]", "NOP"),
        0x06: ("nop_06", "$3BC8[6]", "[S]", "NOP"),
        0x07: ("nop_07", "$3BC8[7]", "[S]", "NOP"),
        0x08: ("adsr_ar", "$3BC8[8]", "[S]", "Attack rate (0..15)"),
        0x09: ("adsr_dr", "$3BC8[9]", "[S]", "Decay rate (0..7)"),
        0x0A: ("adsr_sl", "$3BC8[A]", "[S]", "Sustain level (0..7)"),
        0x0B: ("adsr_sr", "$3BC8[B]", "[S]", "Sustain rate (0..31)"),
        0x0C: ("write_07d3", "$39BA", "[S]", "Write-only legacy field $07D3+X (never read)"),
        0x0D: ("evol_lr", "$3BC8[D]", "[S]", "Set both EVOL_L and EVOL_R"),
        0x0E: ("evol_l", "$3BC8[E]", "[S]", "Echo volume L"),
        0x0F: ("evol_r", "$3BC8[F]", "[S]", "Echo volume R"),
        0x10: ("noise_clk", "$3BC8[10]", "[S]", "Set noise clock (0..31)"),
        0x11: ("non_on", "$3BC8[11]", "[S]", "Enable noise on current channel"),
        0x12: ("non_off", "$3BC8[12]", "[S]", "Disable noise on current channel"),
        0x13: ("pmon_on", "$3BC8[13]", "[S]", "Enable PMON on current channel"),
        0x14: ("pmon_off", "$3BC8[14]", "[S]", "Disable PMON on current channel"),
        0x15: ("trem_depth", "$3BC8[15]", "[M]", "Tremolo depth (0x7F clamp quirk at $4064)"),
        0x16: ("vib_depth", "$3BC8[16]", "[M]", "Vibrato depth"),
        0x17: ("trem_rate", "$3BC8[17]", "[M]", "Tremolo rate (64 Hz LFO; 16 = 2.00 Hz)"),
        0x18: ("vib_rate", "$3BC8[18]", "[M]", "Vibrato rate (64 Hz LFO; 16 = 2.00 Hz)"),
        0x19: ("vphase_inv_l", "$3BC8[19]", "[M]", "Invert voice L channel phase"),
        0x1A: ("vphase_inv_r", "$3BC8[1A]", "[S]", "Invert voice R channel phase"),
        0x1B: ("vphase_normal", "$3BC8[1B]", "[S]", "Normal voice L/R phase"),
        0x1C: ("ephase_inv_l", "$3BC8[1C]", "[S]", "Invert echo L channel phase"),
        0x1D: ("ephase_inv_r", "$3BC8[1D]", "[S]", "Invert echo R channel phase"),
        0x1E: ("ephase_normal", "$3BC8[1E]", "[S]", "Normal echo L/R phase"),
    }
    ff_subops = {
        f"0x{k:02X}": {"subop": k, "name": v[0], "len": 3, "handler": v[1], "status": v[2], "notes": v[3]}
        for k, v in subops.items()
    }
    return {"game": "Lufia II: Rise of the Sinistrals (USA)", "header_sig": "S2C", "header_addr": "$4400", "opcodes": opcodes, "ff_subops": ff_subops}

if __name__ == "__main__":
    with open(os.path.join(OUT_DIR, "opcodes_lufia1.json"), "w") as f:
        json.dump(build_lufia1(), f, indent=2)
    with open(os.path.join(OUT_DIR, "opcodes_lufia2.json"), "w") as f:
        json.dump(build_lufia2(), f, indent=2)
    print("Wrote opcodes_lufia1.json and opcodes_lufia2.json")

