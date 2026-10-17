"""THE STRONGEST CROSS-CHECK AVAILABLE: compare my decoder against driver-analyst's decode
hash, byte for byte, over the whole driver region.

driver-analyst reports:
    region $0200-$18FF, 70 roots, 2695 instructions, code bytes 5659,
    reached $0200 to $181A, gaps $181B-$18FF, unresolved targets 0,
    DECODE SHA-256 = 78937cbeb535d6eae45aba3b51550004d748ad073111286983621194087700e5
covering every reached instruction as  addr(2 bytes big-endian) : length(1) : instruction bytes,
addresses ascending.

If their walk has NO internal gaps inside $0200-$181A (they report the only gap as
$181B-$18FF), then the reached instruction set IS the set of instruction starts of a linear
tiling of $0200-$181A - provided that tiling ends exactly on $181B. So I can compute the same
hash with MY decoder without reproducing their walk, and a match means two independently
written decoders agree on all 5659 code bytes.

This is worth more than any count agreement: as driver-analyst says, a count can agree while
the SPLIT differs. A hash over (start, length, bytes) cannot.

I do NOT read their code to do this. The format is from their message.
"""
from __future__ import annotations
from pathlib import Path

import hashlib
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from spc import load_all  # noqa: E402
from spc700 import TABLE, decode_one  # noqa: E402

ROOT = str(Path(__file__).resolve().parents[3])
FIXTURE = os.path.join(ROOT, "FF5SNES")
LO, HI = 0x0200, 0x181B
THEIR_HASH = "78937cbeb535d6eae45aba3b51550004d748ad073111286983621194087700e5"


def main() -> None:
    aram = load_all(FIXTURE)[0].aram

    print("STEP 1 - linear tiling of $0200-$181A with MY decoder")
    pc = LO
    starts: list[tuple[int, int, bytes]] = []
    while pc < HI:
        txt, ln, kind = decode_one(aram, 0, pc)
        starts.append((pc, ln, bytes(aram[pc:pc + ln])))
        pc += ln
    print(f"  instructions : {len(starts)}")
    print(f"  ended at     : ${pc:04X}   (want exactly ${HI:04X})")
    code_bytes = sum(ln for _a, ln, _b in starts)
    print(f"  code bytes   : {code_bytes}")
    print(f"  driver-analyst reports 2695 instructions and 5659 code bytes over $0200-$181A")
    exp = None
    for name in ("spc700",):
        pass
    print()

    print("STEP 2 - the hash, in their stated format (addr BE16 : length : bytes, ascending)")
    h = hashlib.sha256()
    for a, ln, b in starts:
        h.update(a.to_bytes(2, "big"))
        h.update(bytes([ln]))
        h.update(b)
    mine = h.hexdigest()
    print(f"  mine         : {mine}")
    print(f"  theirs       : {THEIR_HASH}")
    print(f"  MATCH        : {mine == THEIR_HASH}")
    print()

    if mine != THEIR_HASH:
        print("STEP 3 - localising the disagreement, instruction by instruction")
        print("  Their hash cannot be inverted, so the comparison must be structural instead:")
        print("  the counts and the end address are the parts that are checkable without their set.")
        print(f"    instruction count: mine {len(starts)}, theirs 2695 -> "
              f"{'AGREE' if len(starts) == 2695 else 'DIFFER'}")
        print(f"    code byte count  : mine {code_bytes}, theirs 5659 -> "
              f"{'AGREE' if code_bytes == 5659 else 'DIFFER'}")
        print(f"    end address      : mine ${pc:04X}, theirs $181B -> "
              f"{'AGREE' if pc == 0x181B else 'DIFFER'}")
        print()
        print("  If the counts agree and the hash does not, the difference is in the SPLIT or in")
        print("  the FORMAT, not in the byte count - which is exactly the case a count cannot see")
        print("  and the reason the hash was worth computing. Reported as a disagreement.")
    else:
        print("  => TWO INDEPENDENTLY WRITTEN DECODERS AGREE ON ALL "
              f"{code_bytes} CODE BYTES OF $0200-$181A.")

    print()
    print("STEP 4 - the independent structural checks, for the record")
    # every instruction start must be reachable as a branch target or follow one
    print(f"  instructions        : {len(starts)}")
    print(f"  distinct opcodes used: {len({b[0] for _a, _l, b in starts})} of 256")
    from collections import Counter
    c = Counter(ln for _a, ln, _b in starts)
    print(f"  length histogram    : {dict(sorted(c.items()))}")
    print(f"  (a wrong length anywhere shifts every later instruction; a full-region hash that")
    print(f"   matches is therefore sensitive to exactly the class of error that matters)")


if __name__ == "__main__":
    main()
