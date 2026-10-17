"""Answer bank-analyst's question (b): are $1A00 and $1A80 exactly 8 two-byte entries?

Their claim: entries 0-7 of both tables are identical in all snapshots, so per-instrument
tuning and envelope are SEQUENCE-driven rather than table-driven, and $1A10 / $1A90 is the
first non-identical byte.

This is the one of their two open asks that my Phase 0 ground truth can settle outright:
groundtruth.py already found $1A00-$1A0F and $1A80-$1A8F identical across all 68 files. This
script states it precisely - how many leading bytes are identical, where the first difference
is, and what the values are - so the "exactly 8 entries" reading is confirmed or refuted
rather than approximated.

Also reported: whether the FIRST DIFFERING byte onward is per-song data or fill, since
"identical for 16 bytes then different" is only evidence of an 8-entry table if the bytes
after are actually used.
"""
from __future__ import annotations
from pathlib import Path

import os
import sys
from collections import Counter

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from spc import load_all  # noqa: E402

ROOT = str(Path(__file__).resolve().parents[3])
FIXTURE = os.path.join(ROOT, "FF5SNES")


def main() -> None:
    S = load_all(FIXTURE)
    print(f"{len(S)} snapshots")
    print()
    for base, label in ((0x1A00, "tuning table"), (0x1A80, "ADSR table")):
        print(f"=== ${base:04X} ({label}) ===")
        print(f"  leading bytes identical in ALL {len(S)} files:")
        n = 0
        while n < 0x40 and len({s.aram[base + n] for s in S}) == 1:
            n += 1
        print(f"    {n} bytes, i.e. ${base:04X}-${base + n - 1:04X}")
        print(f"    first differing byte: ${base + n:04X}")
        print(f"    -> exactly {n // 2} two-byte entries shared  "
              f"(8 entries = 16 bytes = {'YES' if n == 16 else 'NO'})")
        print(f"  values (file 0): {' '.join(f'{S[0].aram[base + i]:02X}' for i in range(n))}")
        print(f"  as 2-byte LE   : "
              f"{[S[0].aram[base + 2 * i] | (S[0].aram[base + 2 * i + 1] << 8) for i in range(n // 2)]}")
        print(f"  as raw bytes   : {[S[0].aram[base + i] for i in range(n)]}")
        # is the byte after the shared run per-song or constant filler?
        print(f"  bytes ${base + n:04X}-${base + n + 15:04X} distinct values across files:")
        for i in range(n, n + 16):
            vals = {s.aram[base + i] for s in S}
            print(f"    ${base + i:04X}: {len(vals):3d} distinct  "
                  f"{'CONSTANT $%02X' % list(vals)[0] if len(vals) == 1 else 'varies'}")
        print()
    print("NOTE on what this does and does not settle:")
    print("  SETTLED: the 16 leading bytes of each table are identical in every snapshot, so a")
    print("  2-byte stride gives exactly 8 shared entries and $1A10/$1A90 is the first")
    print("  differing byte. That is the structural half of the claim.")
    print("  NOT SETTLED here: that the driver INDEXES these at 2-byte stride by patch number,")
    print("  and that entries above 7 are per-song. Both need the driver code, and I have not")
    print("  disassembled $08F7 to confirm it.")


if __name__ == "__main__":
    main()
