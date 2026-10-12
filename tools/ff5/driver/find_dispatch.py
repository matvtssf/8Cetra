#!/usr/bin/env python3
"""find_dispatch.py - locate the FF5 AKAO V3 command length table and dispatch.

HYPOTHESIS UNDER TEST (from VGMTrans AkaoSnesScanner.cpp:436, FF5_VCMD_LEN_TABLE):
    $D2..$FF operand counts are
      01 02 01 02 02 03 00 03 00 02 00 01 00 00 00 00 00 00 01 00 00 01 01 01
      01 01 01 01 01 00 01 00 00 01 02 01 02 02 01 03 02 02 00 00 00 00
    Because FF4's identical structure (a 48/46-byte table indexed by cmd-$D2)
    sits inside the driver as plain bytes, the same should be true here.
"""

from __future__ import annotations

import os
import sys

import ff5_image as IMG

VGMTRANS_FF5_VCMD_LEN = bytes([
    0x01, 0x02, 0x01, 0x02, 0x02, 0x03, 0x00, 0x03, 0x00, 0x02, 0x00, 0x01,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x01, 0x01, 0x01,
    0x01, 0x01, 0x01, 0x01, 0x01, 0x00, 0x01, 0x00, 0x00, 0x01, 0x02, 0x01,
    0x02, 0x02, 0x01, 0x03, 0x02, 0x02, 0x00, 0x00, 0x00, 0x00])


def identical_pages() -> None:
    """Which ARAM pages are byte-identical across all 68 snapshots?"""
    spcs = IMG.all_spcs()
    base, _d, _h = IMG.read_spc(spcs[0])
    per_page = {}
    for p in spcs:
        aram, _d2, _h2 = IMG.read_spc(p)
        for page in range(0x00, 0x31):
            lo = page << 8
            if aram[lo:lo + 256] != base[lo:lo + 256]:
                per_page.setdefault(page, []).append(os.path.basename(p))
    print("ARAM page identity across all 68 snapshots")
    print("  page : files that DIFFER from the first snapshot")
    for page in range(0x00, 0x31):
        d = per_page.get(page, [])
        tag = "identical" if not d else f"differs in {len(d)} file(s)"
        ex = "" if not d else "  e.g. " + d[0]
        print(f"  ${page:02X}  {tag}{ex}")
    ident = [p for p in range(0x31) if p not in per_page]
    print(f"  identical pages: {[hex(p) for p in ident]}")


def find_len_table() -> None:
    aram, src = IMG.driver_image()
    print(f"\ncommand length table search in {os.path.basename(src)}")
    hits = []
    for start in range(0x200, 0x3100 - len(VGMTRANS_FF5_VCMD_LEN)):
        if aram[start:start + len(VGMTRANS_FF5_VCMD_LEN)] == VGMTRANS_FF5_VCMD_LEN:
            hits.append(start)
    print(f"  VGMTrans FF5_VCMD_LEN_TABLE ({len(VGMTRANS_FF5_VCMD_LEN)} bytes) "
          f"exact matches in $0200-$30FF: {[hex(h) for h in hits]}")
    if not hits:
        # try with a two-byte gap tolerance (different minor versions)
        for start in range(0x200, 0x3100 - len(VGMTRANS_FF5_VCMD_LEN)):
            seg = aram[start:start + len(VGMTRANS_FF5_VCMD_LEN)]
            same = sum(1 for a, b in zip(seg, VGMTRANS_FF5_VCMD_LEN) if a == b)
            if same >= len(VGMTRANS_FF5_VCMD_LEN) - 2:
                print(f"  near match at {start:04X}: "
                      f"{same}/{len(VGMTRANS_FF5_VCMD_LEN)} bytes agree")
                print(f"    driver : {' '.join(f'{b:02X}' for b in seg)}")
                print(f"    vgmtrans: {' '.join(f'{b:02X}' for b in VGMTRANS_FF5_VCMD_LEN)}")
    return hits


if __name__ == "__main__":
    if "--pages" in sys.argv:
        identical_pages()
    else:
        identical_pages()
        find_len_table()
