# Lufia 1 + Lufia II SNES Audio Driver Research — Progress Log

**Status:** COMPLETE (Research-only)

## Completed Milestones
- **Phase 0 (Oracle Bring-up & Baseline):** Verified MOTW clean on `spcplay.exe` v2.21.3 and `Mesen.exe` fork 2.1.1; verified 35 Lufia 1 SPCs (`SFC` @ `$2800`) + ROM (`904bba17f5a37fdc714c91be80082444136586ea`) and 63 Lufia 2 SPCs (`S2C` @ `$4400`) + ROM (`a89931c1f29b161b8be717dfab4a4adb54b42b84`).
- **Phase 1 & 2 (Disassembly & Tables):** Disassembled Lufia 1 (`$0544-$0610`, `$16C3-$2310`) and Lufia 2 (`$0388-$0470`, `$356E-$4325`); extracted pitch, FIR, percussion, LFO half-sine, and instrument tables.
- **Phase 4 (Triangulated Probes):** Measured `l1_timing`, `l1_pitch_detune`, `l1_vol_pan` (with `$6D` mono bit cleared), `l1_adsr` (discovered L1 `$FF 0D/0E` ADSR2 bug), `l1_echo_noise` (Mesen WAV 48kHz), `l2_lfo` (2.00 Hz vibrato/tremolo), and `l2_misc` (`$F3` rest, `$F4` tempo, `$FF 19` phase invert).
- **Phase 5 (Corpus Census):** 35/35 Lufia 1 + 63/63 Lufia 2 songs walked cleanly with 0 unknown opcodes.
- **Phase 6 (ROM & SFX):** Located L1 driver (`$82:A6C7`), L1 SFX (`$05E8`, 64 entries), L2 driver+SFX (`$90:C30B`, `$09D2`, 143 entries), and verified LZ-compressed `SFC`/`S2C` ROM song headers (`$8C:A56F+`, `$A7:A1EF+`).
- **Phase 7 & 8 (Deliverables & Selfcheck):**
  - `docs/179-lufia-snes-audio-drivers.md`
  - `scratch/lufia/research/opcodes_lufia1.json` & `opcodes_lufia2.json`
  - `scratch/lufia/research/selfcheck.py` (passes normal mode; fails cleanly on `--deliberate-fail`)
