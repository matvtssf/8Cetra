import os
import struct

ROOT = r"C:\AI_Work\Akao_Sequencer"
PROBE_DIR = os.path.join(ROOT, "scratch/lufia/research/probes")
os.makedirs(PROBE_DIR, exist_ok=True)

def patch_l1_song(base_spc, out_name, track0_bytes, timer0=0x48, track0_entry=0x00, extra_tracks=None):
    data = bytearray(open(base_spc, "rb").read())
    # ARAM starts at 0x100
    def set_aram(addr, bs):
        data[0x100 + addr : 0x100 + addr + len(bs)] = bs

    # Header at $2800
    set_aram(0x2803, bytes([timer0]))
    for tr in range(8):
        set_aram(0x2810 + tr, bytes([0xFF]))
        set_aram(0x2820 + tr * 2, struct.pack("<H", 0x0000))

    # Track 0 playlist at $2840 -> section at $2850
    set_aram(0x2810, bytes([track0_entry]))
    set_aram(0x2820, struct.pack("<H", 0x2840))
    set_aram(0x2840, bytes([0x28, 0x50, 0xFF])) # big-endian section ptr $2850, end 0xFF
    set_aram(0x2850, bytes(track0_bytes))

    if extra_tracks:
        cur = 0x2900
        for tr, entry, bs in extra_tracks:
            pl = cur
            sec = cur + 4
            set_aram(0x2810 + tr, bytes([entry]))
            set_aram(0x2820 + tr * 2, struct.pack("<H", pl))
            set_aram(pl, bytes([(sec >> 8) & 0xFF, sec & 0xFF, 0xFF]))
            set_aram(sec, bytes(bs))
            cur += 0x80

    # Reset SPC PC to $16C3 (load song) and NOP out $17A0 (CALL $0544 CPU handshake)
    set_aram(0x17A0, b"\x00\x00\x00")
    struct.pack_into("<H", data, 0x25, 0x16C3)
    data[0x27] = 0x00 # A
    data[0x28] = 0x00 # X
    data[0x29] = 0x00 # Y
    data[0x2A] = 0x00 # PSW
    data[0x2B] = 0xEF # SP
    # Clear ports $F4..$F7 and stereo flag $6D in ARAM
    set_aram(0x00F4, b"\x00\x00\x00\x00")
    set_aram(0x006D, b"\x00")
    out_path = os.path.join(PROBE_DIR, out_name)
    with open(out_path, "wb") as f:
        f.write(data)
    return out_path

def patch_l2_song(base_spc, out_name, track0_bytes, timer0=0x48, track0_entry=0x00, edl=0x00):
    data = bytearray(open(base_spc, "rb").read())
    def set_aram(addr, bs):
        data[0x100 + addr : 0x100 + addr + len(bs)] = bs

    # Header at $4400 (S2C)
    set_aram(0x4403, bytes([timer0]))
    set_aram(0x4419, bytes([edl]))
    for tr in range(8):
        set_aram(0x4410 + tr, bytes([0xFF]))
        set_aram(0x4420 + tr * 2, struct.pack("<H", 0x0000))

    # Track 0 playlist at +$0050 ($4450) -> section at +$0060 ($4460)
    set_aram(0x4410, bytes([track0_entry]))
    set_aram(0x4420, struct.pack("<H", 0x0050))
    set_aram(0x4450, bytes([0x00, 0x60, 0xFF])) # big-endian relative ptr +$0060
    set_aram(0x4460, bytes(track0_bytes))

    # Set PC to $356E (load song)
    struct.pack_into("<H", data, 0x25, 0x356E)
    data[0x27] = 0x00
    data[0x28] = 0x00
    data[0x29] = 0x00
    data[0x2A] = 0x00
    data[0x2B] = 0xEF
    set_aram(0x00F4, b"\x00\x00\x00\x00")
    out_path = os.path.join(PROBE_DIR, out_name)
    with open(out_path, "wb") as f:
        f.write(data)
    return out_path

if __name__ == "__main__":
    l1_base = os.path.join(ROOT, "Lufia1SNES/01 Departure.spc")
    l2_base = os.path.join(ROOT, "Lufia2SNES/101 Time of Judgement.spc")

    # 1. L1 Timing + KON/KOFF/Tie/Rest/Delay (looping every ~2s so Mesen & spcplay both see it)
    # prog 2 has ADSR=$FF/$E0 (flat hold)
    t_l1_timing = [
        0xF7, 0x00, 0x02,       # prog 2 (flat hold)
        0xF1, 0x00, 0x60,       # vol 96 (NOTE: 0x7F overflows DIV in $1E97!)
        0xF2, 0x00, 0x40,       # pan center
        0xFB,
        0x30, 0x18, 0x18, 0x7F, # C4 dur=24 gate=24 vel=127
        0x34, 0x18, 0x0C, 0x7F, # E4 dur=24 gate=12 (staccato)
        0x37, 0x18, 0x20, 0x7F, # G4 dur=24 gate=32 (tie)
        0x37, 0x18, 0x18, 0x7F, # G4 dur=24 gate=24 (same pitch -> tied!)
        0x30, 0x18, 0x00, 0x7F, # rest (gate=0) dur=24
        0xF0, 0x18, 0x00,       # $F0 delay dur=24
        0x3C, 0x30, 0x30, 0x7F, # C5 dur=48 gate=48
        0xFC, 0x00,
    ]
    patch_l1_song(l1_base, "l1_timing.spc", t_l1_timing)

    # 2. L1 Pitch + Detune ($F6)
    t_l1_pitch = [
        0xF7, 0x00, 0x02,
        0xF1, 0x00, 0x60,
        0xF2, 0x00, 0x40,
        0xFB,
        0xF6, 0x00, 0x80, 0x00, # detune=$80 (1.0x)
        0x30, 0x18, 0x18, 0x7F, # C4
        0xF6, 0x00, 0x88, 0x00, # detune=$88 (+8/128)
        0x30, 0x18, 0x18, 0x7F, # C4 detuned
        0xF6, 0x00, 0x40, 0x00, # detune=$40 (0.5x = -1 oct)
        0x30, 0x18, 0x18, 0x7F, # C3
        0xFC, 0x00,
    ]
    patch_l1_song(l1_base, "l1_pitch_detune.spc", t_l1_pitch)

    # 3. L1 Vol ($F1) + Pan ($F2)
    t_l1_vol_pan = [
        0xF7, 0x00, 0x02,
        0xFB,
        0xF1, 0x00, 0x7E, 0xF2, 0x00, 0x40, 0x30, 0x18, 0x18, 0x7F, # vol=126 pan=center
        0xF1, 0x00, 0x40, 0xF2, 0x00, 0x40, 0x30, 0x18, 0x18, 0x7F, # vol=64 pan=center
        0xF1, 0x00, 0x60, 0xF2, 0x00, 0x00, 0x30, 0x18, 0x18, 0x7F, # vol=96 pan=0x00
        0xF1, 0x00, 0x60, 0xF2, 0x00, 0x7F, 0x30, 0x18, 0x18, 0x7F, # vol=96 pan=0x7F
        0xFC, 0x00,
    ]
    patch_l1_song(l1_base, "l1_vol_pan.spc", t_l1_vol_pan)

    # 4. L1 ADSR ($FF 0B..0E)
    t_l1_adsr = [
        0xF7, 0x00, 0x02,
        0xF1, 0x00, 0x60, 0xF2, 0x00, 0x40,
        0xFF, 0x0B, 0x0F, # AR=15
        0xFF, 0x0C, 0x07, # DR=7
        0xFF, 0x0D, 0x04, # SL=4
        0xFF, 0x0E, 0x10, # SR=16
        0xFB,
        0x30, 0x30, 0x30, 0x7F,
        0xFC, 0x00,
    ]
    patch_l1_song(l1_base, "l1_adsr.spc", t_l1_adsr)

    # 5. L1 Echo + Noise + PMON ($FF 00..04, 11..17)
    t_l1_echo = [
        0xF7, 0x00, 0x02,
        0xF1, 0x00, 0x60, 0xF2, 0x00, 0x40,
        0xFF, 0x00, 0x04, # EDL=4
        0xFF, 0x01, 0x40, # EFB=64
        0xFF, 0x02, 0x01, # FIR=1
        0xFF, 0x16, 0x40, # EVOL L/R=64
        0xFF, 0x03, 0x00, # EON on ch0
        0xFF, 0x14, 0x10, # Noise clock=16
        0xFB,
        0xFF, 0x15, 0x00, # Noise off
        0x30, 0x18, 0x18, 0x7F,
        0xFF, 0x11, 0x00, # Noise on
        0x30, 0x18, 0x18, 0x7F,
        0xFC, 0x00,
    ]
    patch_l1_song(l1_base, "l1_echo_noise.spc", t_l1_echo)

    # 6. L2 LFO (Vibrato + Tremolo)
    # Use $FF 16 (Vib Depth), $FF 18 (Vib Rate), $FF 15 (Trem Depth), $FF 17 (Trem Rate)
    # Set $FF 0B 00 (SR=0 hold) after $F7 prog 0
    t_l2_lfo = [
        0xF7, 0x00, 0x00, # prog 0
        0xFF, 0x0B, 0x00, # SR=0 (hold)
        0xF1, 0x00, 0x60, # vol=96
        0xF2, 0x00, 0x40, # pan=center
        0xF0, 0x00, 0x60, # LFO depth=96
        0xFF, 0x16, 0x40, # Vibrato depth=64
        0xFF, 0x18, 0x10, # Vibrato rate=16
        0xFF, 0x15, 0x40, # Tremolo depth=64
        0xFF, 0x17, 0x10, # Tremolo rate=16
        0xFB,
        0x30, 0x60, 0x60, 0x7F, # C4 dur=96
        0xFC, 0x00,
    ]
    patch_l2_song(l2_base, "l2_lfo.spc", t_l2_lfo)

    # 7. L2 Tempo ($F4) + Rest ($F3) + Echo + Phase Invert ($FF 19..1E)
    t_l2_misc = [
        0xF7, 0x00, 0x00,
        0xFF, 0x0B, 0x00,
        0xF4, 0x00, 0x90, # Tempo Timer0 = 0x90 (half speed!)
        0xF1, 0x00, 0x60, 0xF2, 0x00, 0x40,
        0xFF, 0x19, 0x00, # Voice Phase invert L
        0xFB,
        0x30, 0x18, 0x18, 0x7F,
        0xF3, 0x18,       # Rest 24 ticks
        0xFC, 0x00,
    ]
    patch_l2_song(l2_base, "l2_tempo_rest_phase.spc", t_l2_misc)
    print("Built all probes in", PROBE_DIR)
