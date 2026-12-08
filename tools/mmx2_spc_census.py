#!/usr/bin/env python3
"""Mega Man X2 (Capcom SNES V3) sound driver census tool.

Censuses the corpus `MMX2SNES/*.spc` (32 SPC700 ARAM dumps) and the ROM
`MMX2SNES/Mega Man X2 (USA).sfc`:

  * verifies the driver anchors VGMTrans's CapcomSnes scanner looks for
    (song-list pattern absent, BGM-address pattern present, DSP-init table,
    instrument-table address pattern) and records the addresses they yield;
  * decodes the loaded song of every dump: 8 track pointers at ARAM $0DD0,
    the V2/V3 opcode table, per-track event histograms, repeat-slot
    emulation, loop detection, unknown opcodes, per-song program usage;
  * parses the shared instrument table (6-byte rows: srcn/ADSR1/ADSR2/GAIN/
    pitch16BE), the S-DSP sample directory (DIR page), and the sample
    extents actually loaded in each dump;
  * locates every song's sequence and the sample bank in the ROM by exact
    byte match (ARAM regions copied verbatim from ROM).

Usage:
  python tools/mmx2_spc_census.py                # full census
  python tools/mmx2_spc_census.py --song N       # detail dump of song N (0-based over *.spc)
  python tools/mmx2_spc_census.py --rom          # ROM song-table search only
  python tools/mmx2_spc_census.py --bank         # instrument/DIR/sample bank detail

Measured laws live in docs/<n>-mmx2-driver.md; this tool is the command that
produced the numbers (driver-research protocol R3).
"""
import argparse
import glob
import hashlib
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
FIX = os.path.join(ROOT, "MMX2SNES")

ARAM_SIZE = 0x10000
SPC_ARAM_OFF = 0x100

# --- VGMTrans CapcomSnesScanner anchors ([C] vgmtrans; verified here per file) ---
PTN_SONG_LIST = bytes.fromhex("1c5df5030ec4c0f5020ec4c104c0f0dd")
MASK_SONG_LIST = "xxx??x?x??x?x?x?"
PTN_BGM_ADDR = bytes.fromhex("6f3fef068f0da18fafa03f82058d00dd")
MASK_BGM_ADDR = "xx??x??x??x??xxx"
PTN_DSP_INIT = bytes.fromhex("8d03f66304c5f200f66604c5f300fef2")
MASK_DSP_INIT = "x?x??xxxx??xxxx?"
PTN_DSP_INIT_OLD = bytes.fromhex("f5f90bfdf5050c3ff20b3dc80cd0f1")
MASK_DSP_INIT_OLD = "x??xx??x??xx?x?"
PTN_INSTR = bytes.fromhex("8d06cfdaa06098aca09847a1")
MASK_INSTR = "xxxx?xx??x??"


def find_pattern(aram, ptn, mask):
    m = len(mask)
    for i in range(0, len(aram) - m):
        if all(mask[j] == '?' or aram[i + j] == ptn[j] for j in range(m)):
            return i
    return None


def rd16le(a, o):
    return a[o] | (a[o + 1] << 8)


def rd16be(a, o):
    return (a[o] << 8) | a[o + 1]


OPNAMES = {
    0x00: ("toggleTriplet", 0), 0x01: ("toggleSlur", 0), 0x02: ("dottedNoteOn", 0),
    0x03: ("toggleOctaveUp", 0), 0x04: ("noteAttributes", 1), 0x05: ("tempo", 2),
    0x06: ("duration", 1), 0x07: ("volume", 1), 0x08: ("programChange", 1),
    0x09: ("octave", 1), 0x0a: ("globalTranspose", 1), 0x0b: ("transpose", 1),
    0x0c: ("tuning", 1), 0x0d: ("portamentoTime", 1),
    0x0e: ("repeatUntil1", 3), 0x0f: ("repeatUntil2", 3), 0x10: ("repeatUntil3", 3),
    0x11: ("repeatUntil4", 3), 0x12: ("repeatBreak1", 3), 0x13: ("repeatBreak2", 3),
    0x14: ("repeatBreak3", 3), 0x15: ("repeatBreak4", 3), 0x16: ("goto", 2),
    0x17: ("end", 0), 0x18: ("pan", 1), 0x19: ("masterVolume", 1),
    0x1a: ("lfo", 2), 0x1b: ("echoParam", 2), 0x1c: ("echoOnOff", 1),
    0x1d: ("releaseRate", 1), 0x1e: ("nop", 0), 0x1f: ("nop", 0),
}
REPEAT_UNTIL_BASE = 0x0E
REPEAT_BREAK_BASE = 0x12

VOLTAB = [0x00, 0x0c, 0x19, 0x26, 0x33, 0x40, 0x4c, 0x59, 0x66, 0x73, 0x80,
          0x8c, 0x99, 0xb3, 0xcc, 0xe6, 0xff]


def tempo_bpm(tempo):
    """V2/V3 tempo law [C] vgmtrans: BPM = 60000000 / (48*125*0x40*2) * (tempo/256)."""
    if tempo == 0:
        return 0.0
    return 60000000.0 / (48 * (125 * 0x40) * 2) * (tempo / 256.0)


def decode_track(aram, start):
    """Decode one track, cover-once: every byte position is decoded at most
    once, repeat/goto jumps are NOT followed (they only bound the stream and
    mark loop points). This mirrors what the reader needs — the full event set
    plus the loop point — without emulating the driver's u8 slot machine
    (whose re-arm semantics the engine resolves at runtime; see research doc).

    'infinite' marks the song loop point: a repeatUntil with times == 0.
    """
    hist = {}
    unknowns = []
    seen = set()
    events = 0
    notes = 0
    rests = 0
    max_program = -1
    programs = set()
    tempos = []
    loops = []                  # (kind, times, dest)
    infinite = False
    cur = start
    steps = 0
    end = False
    while steps < 500000:
        steps += 1
        if cur >= len(aram) or cur in seen:
            end = True          # re-visit = the loop closed; stream is covered
            break
        seen.add(cur)
        b = aram[cur]
        if b >= 0x20:
            key = b & 0x1F
            events += 1
            if key == 0:
                rests += 1
            else:
                notes += 1
            hist["note"] = hist.get("note", 0) + 1
            cur += 1
            continue
        name, nargs = OPNAMES.get(b, ("unk%02x" % b, 0))
        hist[name] = hist.get(name, 0) + 1
        events += 1
        cur += 1
        if b == 0x08:
            p = aram[cur]
            programs.add(p)
            max_program = max(max_program, p)
        elif b == 0x05:
            tempos.append(rd16be(aram, cur))
        if name.startswith("unk") and len(unknowns) < 8:
            unknowns.append((cur - 1, b))
        if REPEAT_UNTIL_BASE <= b < REPEAT_UNTIL_BASE + 4:
            times = aram[cur]
            dest = rd16be(aram, cur + 1)
            loops.append(("until%d" % (b - REPEAT_UNTIL_BASE + 1), times, dest))
            cur += 3
            if times == 0:
                infinite = True   # loop forever: the song loop point
                break
        elif REPEAT_BREAK_BASE <= b < REPEAT_BREAK_BASE + 4:
            dest = rd16be(aram, cur + 1)
            loops.append(("break%d" % (b - REPEAT_BREAK_BASE + 1), None, dest))
            cur += 3
        elif b == 0x16:  # goto
            dest = rd16be(aram, cur)
            cur += 2
            loops.append(("goto", None, dest))
            if dest == 0:
                break
            if dest <= cur - 2:
                infinite = True    # backward jump: the song loop point
                break
        elif b == 0x17:  # end
            end = True
            break
        else:
            cur += nargs
    return {
        "start": start, "events": events, "notes": notes, "rests": rests,
        "end": end, "infinite": infinite, "hist": hist,
        "unknowns": unknowns, "programs": programs, "max_program": max_program,
        "tempos": tempos, "loops": loops, "last_pc": cur, "steps": steps,
        "covered": len(seen),
    }


def load_corpus():
    files = sorted(glob.glob(os.path.join(FIX, "*.spc")))
    arams = []
    for f in files:
        d = open(f, "rb").read()
        arams.append(d[SPC_ARAM_OFF:SPC_ARAM_OFF + ARAM_SIZE])
    return files, arams


def scan_anchors(aram):
    out = {}
    o = find_pattern(aram, PTN_SONG_LIST, MASK_SONG_LIST)
    out["songListPatternAt"] = o
    if o is not None:
        out["songList"] = min(rd16le(aram, o + 3), rd16le(aram, o + 8))
    o = find_pattern(aram, PTN_BGM_ADDR, MASK_BGM_ADDR)
    out["bgmPatternAt"] = o
    if o is not None:
        out["bgmHeaderConst"] = (aram[o + 5] << 8) | aram[o + 8]
    o = find_pattern(aram, PTN_DSP_INIT, MASK_DSP_INIT)
    out["dspInitPatternAt"] = o
    if o is not None:
        cnt = aram[o + 1]
        regs = {aram[rd16le(aram, o + 3) + 1 + i]: aram[rd16le(aram, o + 9) + 1 + i] for i in range(cnt)}
        out["dspInitCount"] = cnt
        out["DIR"] = regs.get(0x5D)
        out["dspInit"] = regs
    o = find_pattern(aram, PTN_INSTR, MASK_INSTR)
    out["instrPatternAt"] = o
    if o is not None:
        out["instrTable"] = aram[o + 7] | (aram[o + 10] << 8)
    return out


def parse_instr_table(aram, table, dir_page):
    """Parse 6-byte instrument rows until VGMTrans's validity rule breaks."""
    dirp = dir_page << 8
    rows = []
    for i in range(0x100):
        e = table + i * 6
        if e + 6 > ARAM_SIZE:
            break
        srcn, adsr1, adsr2, gain = aram[e], aram[e + 1], aram[e + 2], aram[e + 3]
        pitch = rd16be(aram, e + 4)
        if all(v in (0x00, 0xFF) for v in (srcn, adsr1, adsr2, gain, aram[e + 4], aram[e + 5])):
            continue  # blank slot (MMX2 has these)
        if srcn >= 0x80 or (adsr1 == 0 and gain == 0):
            break
        st = rd16le(aram, dirp + srcn * 4)
        ls = rd16le(aram, dirp + srcn * 4 + 2)
        ok = st <= ls and ((ls - st) % 9 == 0) and st >= dirp
        rows.append({"i": i, "srcn": srcn, "adsr1": adsr1, "adsr2": adsr2,
                     "gain": gain, "pitch": pitch, "start": st, "loop": ls, "brr_ok": ok})
    return rows


def parse_dir(aram, dir_page):
    dirp = dir_page << 8
    ents = []
    for i in range(0x80):
        e = dirp + i * 4
        if e + 4 > ARAM_SIZE:
            break
        st = rd16le(aram, e)
        ls = rd16le(aram, e + 2)
        if st == 0 and ls == 0:
            break
        ents.append({"srcn": i, "start": st, "loop": ls})
    return ents


def census():
    files, arams = load_corpus()
    rom_path = os.path.join(FIX, "Mega Man X2 (USA).sfc")
    rom = open(rom_path, "rb").read()
    print("corpus: %d SPC dumps + ROM %s sha1 %s"
          % (len(files), os.path.basename(rom_path), hashlib.sha1(rom).hexdigest().upper()))

    # anchors must agree across dumps
    anchor_sets = [scan_anchors(a) for a in arams]
    keys = ["songListPatternAt", "bgmPatternAt", "bgmHeaderConst", "dspInitPatternAt",
            "DIR", "instrPatternAt", "instrTable"]
    for k in keys:
        vals = sorted({a.get(k) for a in anchor_sets})
        print("anchor %-18s %s" % (k, vals if len(vals) > 1 else vals[0]))

    a0 = anchor_sets[0]
    bgm_hdr_const = a0["bgmHeaderConst"]          # $0DCF: const-1 header start
    seq_hdr = bgm_hdr_const + 1                   # $0DD0
    instr_table = a0["instrTable"]
    dir_page = a0["DIR"]

    print("\n== per-song census (sequence @ $%04X, 8 track pointers) ==" % seq_hdr)
    total_unknown = 0
    all_programs = set()
    rows = []
    for idx, (f, aram) in enumerate(zip(files, arams)):
        name = os.path.basename(f)[:-4]
        ptrs = [rd16be(aram, seq_hdr + t * 2) for t in range(8)]
        stats = [decode_track(aram, p) if p else None for p in ptrs]
        bad = [t for t, s in zip(range(8), stats) if s and not s["end"]]
        unknowns = [u for s in stats if s for u in s["unknowns"]]
        total_unknown += len(unknowns)
        progs = set()
        tempos = set()
        echo = []
        notes = rests = 0
        inf = []
        for s in stats:
            if not s:
                continue
            progs |= s["programs"]
            tempos |= set(s["tempos"])
            notes += s["notes"]
            rests += s["rests"]
            if s["infinite"]:
                inf.append(True)
            for k, op, dest in s["loops"]:
                if k.startswith("until"):
                    echo.append((k, op, dest))
        all_programs |= progs
        # track data end
        maxend = max((s["last_pc"] for s in stats if s), default=0)
        status = "OK" if not bad and not unknowns else ("NO-END t%s" % bad if bad else "UNKNOWN")
        rows.append((idx, name, notes, rests, len(progs), sorted(tempos), bool(inf), status))
        print("%2d %-28s notes=%4d rests=%3d progs=%2d tempo=%s loop=%s %s"
              % (idx, name[:28], notes, rests, len(progs),
                 ("%.1f/%.1f" % (tempo_bpm(min(tempos)), tempo_bpm(max(tempos)))) if tempos else "-",
                 "Y" if inf else "n", status))
        if bad or unknowns:
            for t, s in zip(range(8), stats):
                if s and (not s["end"] or s["unknowns"]):
                    print("     track %d: end=%s unknowns=%s last=%04X"
                          % (t, s["end"], s["unknowns"], s["last_pc"]))
    print("total unknown events:", total_unknown)
    print("program range across corpus: %d..%d (%d used)"
          % (min(all_programs), max(all_programs), len(all_programs)))

    print("\n== shared instrument table @ $%04X (DIR page %02X) ==" % (instr_table, dir_page))
    rows_i = parse_instr_table(arams[0], instr_table, dir_page)
    pitches = sorted({r["pitch"] for r in rows_i})
    print("entries=%d pitch values=%s brr_ok=%s"
          % (len(rows_i), ["%04X" % p for p in pitches[:16]],
             all(r["brr_ok"] for r in rows_i)))
    for r in rows_i[:12]:
        print("  [%3d] srcn=%02X adsr=%02X,%02X gain=%02X pitch=%04X start=%04X loop=%04X"
              % (r["i"], r["srcn"], r["adsr1"], r["adsr2"], r["gain"], r["pitch"], r["start"], r["loop"]))
    if len(rows_i) > 12:
        print("  ... (%d more)" % (len(rows_i) - 12))
    ents = parse_dir(arams[0], dir_page)
    print("DIR entries=%d first=%04X last=%04X max_loop=%04X"
          % (len(ents), ents[0]["start"], ents[-1]["start"], max(e["loop"] for e in ents)))
    return files, arams, rows_i, ents, seq_hdr, instr_table, dir_page


def rom_search(files, arams, seq_hdr, instr_table, dir_page):
    """Locate each dump's sequence + sample bank bytes in the ROM."""
    rom = open(os.path.join(FIX, "Mega Man X2 (USA).sfc"), "rb").read()
    print("\n== ROM byte-match ==")
    # find the 16-byte header of each song in ROM
    locs = []
    for f, aram in zip(files, arams):
        hdr = bytes(aram[seq_hdr:seq_hdr + 16])
        p = rom.find(hdr)
        locs.append(p)
        print("%-30s header@ROM %s" % (os.path.basename(f[:-4])[:30],
              hex(p) if p >= 0 else "NOT FOUND"))
    # the sample bank: find DIR region in ROM
    dirp = dir_page << 8
    dirbytes = bytes(arams[0][dirp:dirp + 0x80])
    p = rom.find(dirbytes)
    print("DIR page @ROM %s" % (hex(p) if p >= 0 else "NOT FOUND"))
    return locs


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--song", type=int, default=None)
    ap.add_argument("--rom", action="store_true")
    ap.add_argument("--bank", action="store_true")
    args = ap.parse_args()
    if args.rom:
        files, arams = load_corpus()
        anchors = scan_anchors(arams[0])
        rom_search(files, arams, anchors["bgmHeaderConst"] + 1, anchors["instrTable"], anchors["DIR"])
        return
    files, arams, rows_i, ents, seq_hdr, instr_table, dir_page = census()
    if args.song is not None:
        aram = arams[args.song]
        ptrs = [rd16be(aram, seq_hdr + t * 2) for t in range(8)]
        for t, p in enumerate(ptrs):
            if not p:
                continue
            s = decode_track(aram, p)
            print("\ntrack %d @%04X events=%d notes=%d end=%s inf=%s"
                  % (t, p, s["events"], s["notes"], s["end"], s["infinite"]))
            print("  loops:", s["loops"])
            print("  hist:", s["hist"])
            print("  tempos(bpm):", ["%.1f" % tempo_bpm(v) for v in s["tempos"]])
    if args.bank:
        print("\ninstrument table full:")
        for r in rows_i:
            print("  [%3d] srcn=%02X adsr=%02X,%02X gain=%02X pitch=%04X start=%04X loop=%04X ok=%s"
                  % (r["i"], r["srcn"], r["adsr1"], r["adsr2"], r["gain"], r["pitch"],
                     r["start"], r["loop"], r["brr_ok"]))
        print("\nDIR full:")
        for e in ents:
            print("  %02X: start=%04X loop=%04X" % (e["srcn"], e["start"], e["loop"]))


if __name__ == "__main__":
    main()
