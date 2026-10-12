#!/usr/bin/env python3
"""census_probe.py - walk one FF5 track with the driver's own length table.

Enough of a walker to answer three questions the conversion plan depends on:
  * what `$F3` (Tempo) operands songs actually use, and what BPM the derived
    law gives them;
  * which commands actually occur, so the mapping table can be ordered by need;
  * whether the length decomposition is exercised at all.

This is a probe, not the decoder - task-12's `decodeFf5SpcSong` is authoritative
and this exists to sanity-check the tempo arithmetic before it is written into
the converter.
"""

from __future__ import annotations

import sys
from collections import Counter

import ff5_image as IMG

LEN_ADDR = 0x1887          # 46 command operand counts, cmd - $D2
NOTE_LEN_ADDR = 0x192F     # 15 note duration lengths
CMD_NAMES = {
    0xD2: "Volume", 0xD3: "VolumeFade", 0xD4: "Pan", 0xD5: "PanFade",
    0xD6: "PitchSlide", 0xD7: "VibratoOn", 0xD8: "VibratoOff",
    0xD9: "TremoloOn", 0xDA: "TremoloOff", 0xDB: "PanLfoOn", 0xDC: "PanLfoOff",
    0xDD: "NoiseFreq", 0xDE: "NoiseOn", 0xDF: "NoiseOff", 0xE0: "PitchModOn",
    0xE1: "PitchModOff", 0xE2: "EchoOn", 0xE3: "EchoOff", 0xE4: "Octave",
    0xE5: "OctaveUp", 0xE6: "OctaveDown", 0xE7: "TransposeAbs",
    0xE8: "TransposeRel", 0xE9: "Tuning", 0xEA: "ProgChange", 0xEB: "AdsrAR",
    0xEC: "AdsrDR", 0xED: "AdsrSL", 0xEE: "AdsrSR", 0xEF: "AdsrDefault",
    0xF0: "LoopStart", 0xF1: "LoopEnd", 0xF2: "End", 0xF3: "Tempo",
    0xF4: "TempoFade", 0xF5: "EchoVolume", 0xF6: "EchoVolumeFade",
    0xF7: "EchoFeedbackFir", 0xF8: "MasterVolume", 0xF9: "LoopBreak",
    0xFA: "Goto", 0xFB: "CpuCtlJump", 0xFC: "End", 0xFD: "End", 0xFE: "End",
    0xFF: "End",
}


def walk(path: str, budget: int = 200000):
    aram, dsp, hdr = IMG.read_spc(path)
    lens = [aram[LEN_ADDR + i] for i in range(46)]
    starts = []
    for t in range(8):
        dp = 0x0C + 2 * t
        starts.append(aram[dp] | (aram[dp + 1] << 8))
    counts: Counter = Counter()
    tempos = []
    per_track_notes = []
    for t in range(8):
        pc = starts[t]
        if pc == 0:
            per_track_notes.append(0)
            continue
        # A track ends before the next track that starts above it: the pointers
        # are ascending within a song's copied chunk, which is a far tighter
        # bound than any fixed span and is what the earlier version got wrong.
        above = [s for s in starts if s > pc]
        end = (min(above) if above else pc + 0x800)
        steps = 0
        notes = 0
        while pc < end and steps < budget:
            op = aram[pc]
            steps += 1
            if op < 0xD2:
                counts[("note", op // 15)] += 1
                notes += 1
                pc += 1
                continue
            counts[("cmd", op)] += 1
            n = lens[op - 0xD2]
            if op == 0xF3:
                tempos.append(aram[pc + 1])
            if op in (0xF2, 0xFC, 0xFD, 0xFE, 0xFF):
                break
            if op == 0xFA and n == 2:
                pc = aram[pc + 1] | (aram[pc + 2] << 8)
                continue
            pc += 1 + n
        per_track_notes.append(notes)
    return hdr, counts, tempos, per_track_notes


def bpm_for(tempo: int, timer_hz: float = 8000.0 / (256 - 0x24)) -> float:
    """note ticks/s = timer_hz * tempo / 256 ; 48 ticks per beat."""
    return 60.0 * timer_hz * tempo / 256.0 / 48.0


if __name__ == "__main__":
    names = sys.argv[1:] or ["218 The Silent", "101 Ahead", "107 The Battle"]
    for want in names:
        p = [x for x in IMG.all_spcs() if want.lower() in x.lower()]
        if not p:
            print(f"no snapshot matching {want!r}")
            continue
        hdr, counts, tempos, per = walk(p[0])
        print(f"\n=== {p[0].split(chr(92))[-1]}  ({hdr['title']})")
        print(f"  notes per track: {per}   total {sum(per)}")
        print(f"  $F3 Tempo events: {len(tempos)}  operands {tempos[:10]}")
        for tp in tempos[:4]:
            print(f"    operand {tp:3d} -> {bpm_for(tp):6.2f} BPM at target $24"
                  f"  (or {bpm_for(tp)*48/24:6.2f} if the grid is 24/beat)")
        cmds = sorted(k[1] for k in counts if k[0]=='cmd')
        print(f"  distinct commands: {len(cmds)} -> "
              + " ".join(f"${c:02X}" for c in cmds))
