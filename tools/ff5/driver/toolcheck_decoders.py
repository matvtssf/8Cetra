"""Do the CURRENT FF5 agents' SPC700 decoders have the opcode-length bugs?

This is a legitimate audit action: docs/24's own method note says a decode that steps over
one instruction makes every later xref a lie. If a teammate's decoder has a wrong length for
a frequent opcode, then every cross-reference, every handler address and every "[M]" number
derived from a disassembly is suspect - and, worse, the error is silent.

The check is mechanical and does not depend on reading their prose: extract each decoder's
opcode-length notion and compare it, per opcode, against (a) the published ISA listing and
(b) this audit's table. 12 opcodes are the interesting ones - the ones where my first
from-memory table and the previous round's table disagreed, because those are demonstrably
easy to get wrong.

Read-only. Nothing here writes outside scratch/ff5/audit/.
"""
from __future__ import annotations
from pathlib import Path

import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import spc700  # noqa: E402

ROOT = str(Path(__file__).resolve().parents[3])

TARGETS = [
    ("task-1 driver-analyst", r"scratch\ff5\driver\spc700dis.py"),
    ("task-6 envelopes-echo", r"scratch\ff5\echo\spc700dis.py"),
    ("task-2 trace-engineer", r"scratch\ff5\trace\spc700run.py"),
    ("prev round (FF4)", r"scratch\mod_disasm.py"),
    ("prev round (FF4 eon)", r"scratch\eon_disasm.py"),
]

# the opcodes that separate a right table from a wrong one; observed byte frequency in the
# FF5 driver region $0200-$19FF is given so the blast radius is visible
SUSPECT = [0x06, 0x26, 0x46, 0x66, 0x86, 0xA6, 0xC6, 0xE6,
           0x5E, 0xF8, 0xF9, 0xFC, 0x32]


def freq(code: bytes) -> dict[int, int]:
    return {o: code.count(o) for o in SUSPECT}


def scan_text(path: str) -> dict[str, object]:
    """Best-effort extraction of a decoder's opcode table from source text."""
    src = open(path, encoding="utf-8", errors="replace").read()
    info: dict[str, object] = {"bytes": len(src), "lines": src.count("\n") + 1}
    # count how the file mentions each suspect opcode at all
    mentions = {}
    for o in SUSPECT:
        pats = [f"0x{o:02X}", f"0x{o:02x}", f"{o}", f"{o:02X}"]
        n = sum(src.count(p) for p in pats[:2])
        mentions[o] = n
    info["mentions"] = mentions
    # try to find a table of the form 0xNN: (..., len) or {0xNN: (..., n)}
    info["has_op_table"] = bool(re.search(r"0x00\s*:", src))
    return info


def try_import_module(path: str):
    import importlib.util
    name = "probe_" + re.sub(r"\W", "_", os.path.basename(path))
    try:
        spec = importlib.util.spec_from_file_location(name, path)
        mod = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(mod)
        return mod
    except Exception as e:  # noqa: BLE001
        return e


def main() -> None:
    from spc import load_all
    spcs = load_all(os.path.join(ROOT, "FF5SNES"))
    code = spcs[0].aram[0x0200:0x1A00]
    f = freq(code)
    print("byte frequency of the suspect opcodes inside the FF5 driver region $0200-$19FF")
    print("(a wrong length on any of these desynchronises the decode at each real occurrence)")
    for o in SUSPECT:
        print(f"  ${o:02X}: {f[o]:4d} occurrences   {spc700.TABLE[o][0]} "
              f"({spc700.length(o)} byte)")
    print()

    for label, rel in TARGETS:
        path = os.path.join(ROOT, rel)
        print("=" * 78)
        print(f"{label}   {rel}")
        print("=" * 78)
        if not os.path.exists(path):
            print("  MISSING")
            continue
        info = scan_text(path)
        print(f"  {info['bytes']} bytes, {info['lines']} lines, "
              f"opcode-table-looking: {info['has_op_table']}")
        mod = try_import_module(path)
        if isinstance(mod, Exception):
            print(f"  cannot import (expected for a script): {type(mod).__name__}: {mod}")
            continue
        # look for any 256-entry mapping
        found = []
        for k, v in vars(mod).items():
            if isinstance(v, dict) and len(v) == 256:
                found.append((k, v))
        if not found:
            print("  no 256-entry table in module globals")
        for k, v in found:
            print(f"  table {k}: 256 entries")
            # try to get a length per opcode from common shapes
            bad = []
            for o in SUSPECT:
                val = v[o]
                ln = None
                if isinstance(val, int):
                    ln = val
                elif isinstance(val, (tuple, list)):
                    for item in val:
                        if isinstance(item, int) and 1 <= item <= 3:
                            ln = item
                            break
                    if ln is None and len(val) >= 2 and isinstance(val[1], int):
                        ln = 1 + val[1]
                if ln is not None and ln != spc700.length(o):
                    bad.append((o, ln))
            if bad:
                print(f"    DISAGREES with the published ISA on: "
                      f"{[(f'${o:02X}', f'{l} bytes vs {spc700.length(o)}') for o, l in bad]}")
            else:
                print("    no length disagreement on the 13 suspect opcodes "
                      "(either correct, or the shape could not be read)")
        print()


if __name__ == "__main__":
    main()
