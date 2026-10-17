"""Cross-check this audit's SPC700 opcode LENGTHS against the previous round's independent
disassembler (scratch/mod_disasm.py, written for the FF4 round by a different session).

Why this is the right kind of check: the tiling null test showed a boundary-tiling test
catches only 0.3% of single-opcode length errors, so the opcode map cannot be validated by
tiling. It can be validated against a second implementation with independent provenance.
mod_disasm.py is such an implementation - it is not one of the current FF5 agents' files.

Any LENGTH disagreement is load-bearing: a wrong length desynchronises every instruction
after it, which is precisely the failure docs/24 section 11 was written about. Mnemonic
disagreements with the same length are cosmetic and are listed separately.
"""
from __future__ import annotations
from pathlib import Path

import importlib.util
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

ROOT = str(Path(__file__).resolve().parents[3])


def load_mod_disasm(path: str):
    spec = importlib.util.spec_from_file_location("mod_disasm", path)
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def main() -> None:
    import spc700

    path = os.path.join(ROOT, "scratch", "mod_disasm.py")
    print(f"second implementation: {path}")
    md = load_mod_disasm(path)
    op = getattr(md, "OP", None)
    if op is None:
        # fall back to scanning module globals for a 256-entry opcode dict
        cands = [k for k, v in vars(md).items()
                 if isinstance(v, dict) and len(v) == 256 and all(isinstance(x, int) for x in v)]
        print(f"  no OP dict; 256-key dicts found: {cands}")
        op = vars(md)[cands[0]]
    print(f"  entries: {len(op)}")
    print()

    mine_len = {o: spc700.length(o) for o in range(256)}
    theirs_len = {o: 1 + op[o][1] for o in range(256)}
    mine_mn = {o: spc700.TABLE[o][0] for o in range(256)}
    theirs_mn = {o: op[o][0].split()[0] for o in range(256)}

    len_bad = [(o, mine_len[o], theirs_len[o]) for o in range(256) if mine_len[o] != theirs_len[o]]
    print(f"LENGTH DISAGREEMENTS: {len(len_bad)}")
    for o, a, b in len_bad:
        print(f"  ${o:02X}: mine {mine_len[o]} bytes ({mine_mn[o]}), "
              f"mod_disasm {theirs_len[o]} bytes ({op[o][0]})")
    print()

    mn_bad = [o for o in range(256) if mine_mn[o] != theirs_mn[o] and mine_len[o] == theirs_len[o]]
    print(f"MNEMONIC-ONLY DISAGREEMENTS (same length, cosmetic): {len(mn_bad)}")
    for o in mn_bad:
        print(f"  ${o:02X}: mine {mine_mn[o]:6s} mod_disasm {op[o][0]}")
    print()

    print(f"total length agreement: {256 - len(len_bad)}/256")
    print()
    if len_bad:
        print("CONSEQUENCE: a length error in either table desynchronises a linear decode from")
        print("that opcode onward. Both tables are used to read the SAME ISA, so at most one of")
        print("them can be right at each disagreement; the published ISA listing arbitrates.")
        print()
        # count how often the disputed opcodes actually occur in the FF5 driver
        from spc import load_all
        spcs = load_all(os.path.join(ROOT, 'FF5SNES'))
        code = spcs[0].aram[0x0200:0x1A00]
        for o, a, b in len_bad:
            n = code.count(o)
            print(f"  ${o:02X} occurs {n} time(s) in the FF5 driver region $0200-$19FF")


if __name__ == "__main__":
    main()
