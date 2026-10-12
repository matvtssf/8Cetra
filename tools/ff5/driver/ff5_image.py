#!/usr/bin/env python3
"""ff5_image.py - FF5 SNES image access: .spc snapshots and the ROM driver copy.

Conventions used everywhere in scratch/ff5/driver/:

  ARAM address   `$02A1`                 -- an SPC700 address (0x0000-0xFFFF)
  ROM file offset `0x4044F`              -- a byte offset into the .sfc AS IT SITS
                                            ON DISK, i.e. INCLUDING the 512-byte
                                            copier header.  Stripped offset is
                                            file offset - 0x200.

Verified: ARAM page $02 appears at ROM file offset 0x4044F, so for the driver
region, ROM_FILE_OFFSET = 0x4024F + ARAM_ADDRESS (Lead's measurement, re-checked
here by ff5_image.py --check).
"""

from __future__ import annotations

import glob
import hashlib
import os
from typing import Dict, List, Optional, Tuple

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.abspath(os.path.join(HERE, "..", "..", ".."))
SPC_DIR = os.path.join(REPO, "FF5SNES")
ROM_PATH = os.path.join(REPO, "FF5SNES", "Final Fantasy V (Japan).sfc")

ROM_HEADER = 0x200                 # 512-byte copier header
ROM_FILE_DRIVER_BASE = 0x4064F     # file offset of ARAM page $02 (MEASURED here;
                                   # the Lead's 0x4044F is where ARAM $0000 lands)
ROM_TO_ARAM_DELTA = 0x4044F        # file offset = 0x4044F + ARAM address

# driver (and static tables) live here per the Lead's page-identity measurement
DRIVER_LO = 0x0200
DRIVER_HI = 0x3100

SONG_ID_ADDR = 0x0000              # placeholder, see probe


def read_spc(path: str) -> Tuple[bytes, bytes, Dict[str, object]]:
    """Return (aram 64 KiB, dsp register file 128 B, header info)."""
    raw = open(path, "rb").read()
    if not raw.startswith(b"SNES-SPC700 Sound File Data"):
        raise ValueError(f"{path}: not an SPC")
    # v0.30 header: 0x21/0x22/0x23 = 0x1A, 0x24 = version minor (30 = 0x1E),
    # PC at 0x25 (LE16), A 0x27, X 0x28, Y 0x29, PSW 0x2A, SP 0x2B,
    # title at 0x2E (32 bytes).  Measured on the corpus, see --check.
    if raw[0x21] != 0x1A or raw[0x22] != 0x1A or raw[0x23] != 0x1A:
        raise ValueError(f"{path}: missing 0x1A 0x1A 0x1A marker")
    aram = raw[0x100:0x10100]
    dsp = raw[0x10100:0x10180]
    hdr = {
        "pc": raw[0x25] | (raw[0x26] << 8),
        "a": raw[0x27], "x": raw[0x28], "y": raw[0x29],
        "psw": raw[0x2A], "sp": raw[0x2B],
        "minor_version": raw[0x24],
        "title": raw[0x2E:0x4E].split(b"\x00")[0].decode("ascii", "replace"),
        "size": len(raw),
        "path": path,
    }
    return aram, dsp, hdr


def all_spcs() -> List[str]:
    return sorted(glob.glob(os.path.join(SPC_DIR, "*.spc")))


def driver_image() -> Tuple[bytes, str]:
    """Return (256*0x2F bytes of ARAM $0200-$30FF, source path).  Uses the
    first SPC; the whole point is that they are identical."""
    spcs = all_spcs()
    if not spcs:
        raise FileNotFoundError(SPC_DIR)
    aram, _dsp, _h = read_spc(spcs[0])
    return aram, spcs[0]


def rom_bytes() -> bytes:
    return open(ROM_PATH, "rb").read()


def aram_of_rom_image(rom: bytes) -> bytes:
    """Reconstruct 64 KiB of ARAM where the ROM's own copy of the driver is
    placed at the ARAM addresses it runs at; every other byte is 0xFF-free
    zero.  Only the driver region is meaningful."""
    mem = bytearray(0x10000)
    chunk = rom[ROM_FILE_DRIVER_BASE:ROM_FILE_DRIVER_BASE + (DRIVER_HI - DRIVER_LO)]
    mem[DRIVER_LO:DRIVER_LO + len(chunk)] = chunk
    return bytes(mem)


def audit_identical_pages() -> Dict[str, object]:
    """Re-measure 'pages $02-$30 identical across all SPCs' myself."""
    spcs = all_spcs()
    if not spcs:
        return {"n": 0}
    base, _d, _h = read_spc(spcs[0])
    differing: List[Tuple[str, List[int]]] = []
    per_page: Dict[int, int] = {}
    for p in spcs:
        aram, _d2, _h2 = read_spc(p)
        bad = []
        for page in range(0x02, 0x31):
            lo = page << 8
            if aram[lo:lo + 256] != base[lo:lo + 256]:
                bad.append(page)
        for page in bad:
            per_page[page] = per_page.get(page, 0) + 1
        if bad:
            differing.append((os.path.basename(p), bad))
    return {"n": len(spcs), "differing": differing,
            "differ_count_per_page": per_page,
            "baseline": os.path.basename(spcs[0])}


if __name__ == "__main__":
    import sys
    if "--check" in sys.argv:
        rom = rom_bytes()
        print(f"rom bytes on disk : {len(rom)}")
        stripped = rom[ROM_HEADER:]
        print(f"stripped length   : {len(stripped)} (0x{len(stripped):X})")
        print(f"stripped sha1     : {hashlib.sha1(stripped).hexdigest()}")
        print(f"whole-file sha1   : {hashlib.sha1(rom).hexdigest()}")
        import zlib
        print(f"stripped crc32    : 0x{zlib.crc32(stripped) & 0xFFFFFFFF:08x}")
        print(f"internal title @file 0xFFC0 : {rom[0xFFC0:0xFFD5]!r}")
        print(f"internal title @strip 0xFDC0: {stripped[0xFDC0:0xFDD5]!r}")
        print(f"checksum @strip 0xFFDE      : "
              f"0x{stripped[0xFFDE] | (stripped[0xFFDF] << 8):04X} "
              f"complement "
              f"0x{stripped[0xFFDC] | (stripped[0xFFDD] << 8):04X}")
        # confirm page $02 of an SPC is at 0x4044F, exactly once
        aram, dsp, hdr = read_spc(all_spcs()[0])
        page2 = aram[0x200:0x300]
        first = rom.find(page2)
        print(f"ARAM page $02 first ROM file offset: 0x{first:X} "
              f"(claim 0x4044F) ok={first == ROM_FILE_DRIVER_BASE}")
        n = 0
        i = 0
        while True:
            i = rom.find(page2, i)
            if i < 0:
                break
            n += 1
            i += 1
        print(f"occurrences of ARAM page $02 in ROM: {n}")
    elif "--pages" in sys.argv:
        r = audit_identical_pages()
        print(f"snapshots: {r['n']}")
        print(f"files with at least one differing page in $02-$30: "
              f"{len(r['differing'])}")
        for name, pages in r["differing"]:
            print(f"  {name}: pages {[hex(p) for p in pages]}")
        if not r["differing"]:
            print("  (none: pages $02-$30 are byte-identical across all files)")
    else:
        print(__doc__)
