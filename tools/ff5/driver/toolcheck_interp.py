"""Does task-2's INTERPRETER inherit the previous round's wrong opcode lengths?

scratch/ff5/trace/gen_table.py says, in its own docstring:

    "Generate OPCODE_TABLE from scratch/mod_disasm.py's reference table.
     scratch/mod_disasm.py carries a complete 256-opcode SPC700 table with mnemonic text
     and operand byte counts. Rather than hand-type 256 rows (which produced transcription
     slips twice), we derive our table mechanically from that one and only keep a naming map."

That is a defensible engineering choice - derive from an existing table, don't retype 256
rows. But the table it derives from is the one compare_tables.py shows is WRONG in four
places against both published ISA listings ($5E, $F8, $F9, $FC), and $F8/$FC are frequent.

If the interpreter's table inherits those four, then every CPU step from the first real
occurrence of one of them is decoding the wrong instruction stream, and every [M] number
produced by that interpreter is suspect. That is exactly the failure mode docs/24 section 11
warns about: "a decode that steps over one instruction makes every later xref a lie".

This script extracts task-2's OPCODE_TABLE - both from the generated text and from the live
module if importable - and compares all 256 lengths against the published ISA. It also
compares against the previous round's table, so the inheritance is either proven or refuted
rather than inferred from a docstring.
"""
from __future__ import annotations
from pathlib import Path

import ast
import importlib.util
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import spc700  # noqa: E402

ROOT = str(Path(__file__).resolve().parents[3])
GEN = os.path.join(ROOT, "scratch", "ff5", "trace", "generated_table.txt")
RUN = os.path.join(ROOT, "scratch", "ff5", "trace", "spc700run.py")
MOD = os.path.join(ROOT, "scratch", "mod_disasm.py")


def load_prev() -> dict[int, int]:
    src = open(MOD, encoding="utf-8").read()
    m = re.search(r"OP = \{(.*?)\n\}", src, re.S)
    out = {}
    for op_s, _name, n in re.findall(r"0x([0-9A-Fa-f]{2}):\s*\(\"([^\"]*)\",\s*(\d+)\)", m.group(1)):
        out[int(op_s, 16)] = int(n)
    return out


def load_generated() -> list[tuple[str, int]]:
    src = open(GEN, encoding="utf-8").read()
    # OPCODE_TABLE = ( ... )  with tuples
    m = re.search(r"OPCODE_TABLE\s*=\s*\((.*)\)\s*$", src, re.S | re.M)
    body = m.group(1)
    pairs = re.findall(r"\(\s*\"([^\"]*)\"\s*,\s*(\d+)\s*\)", body)
    return [(n, int(k)) for n, k in pairs]


def load_live() -> list[tuple[str, int]] | None:
    spec = importlib.util.spec_from_file_location("spc700run", RUN)
    mod = importlib.util.module_from_spec(spec)
    try:
        spec.loader.exec_module(mod)
    except Exception as e:  # noqa: BLE001
        print(f"  (live import failed: {type(e).__name__}: {e})")
        return None
    t = getattr(mod, "OPCODE_TABLE", None)
    if t is None:
        return None
    return [(str(a), int(b)) for a, b in t]


def report(label: str, lens: list[int]) -> list[int]:
    bad = [(o, lens[o], spc700.length(o)) for o in range(256) if lens[o] != spc700.length(o)]
    print(f"  {label}: {256 - len(bad)}/256 lengths match the published ISA")
    for o, got, want in bad:
        freq = None
        print(f"    ${o:02X}: table says {got} byte(s), ISA says {want} "
              f"({spc700.TABLE[o][0]})")
    return [b[0] for b in bad]


def main() -> None:
    from spc import load_all
    spcs = load_all(os.path.join(ROOT, "FF5SNES"))
    code = spcs[0].aram[0x0200:0x1A00]

    prev = load_prev()
    prev_lens = [1 + prev[o] for o in range(256)]
    print("previous round's table (scratch/mod_disasm.py) vs the published ISA")
    prev_bad = report("mod_disasm", prev_lens)
    print()

    gen = load_generated()
    print(f"task-2 generated_table.txt: {len(gen)} rows")
    if len(gen) != 256:
        print(f"  WRONG ROW COUNT: {len(gen)} (expected 256)")
    gen_lens = [1 + gen[o][1] for o in range(len(gen))]
    if len(gen) == 256:
        print("task-2 OPCODE_TABLE (from generated_table.txt) vs the published ISA")
        gen_bad = report("generated", gen_lens)
        print()
        inherited = sorted(set(gen_bad) & set(prev_bad))
        print(f"  lengths wrong in the previous table : {[f'${o:02X}' for o in sorted(prev_bad)]}")
        print(f"  lengths wrong in task-2's generated : {[f'${o:02X}' for o in sorted(gen_bad)]}")
        print(f"  INHERITED (wrong in both)           : {[f'${o:02X}' for o in inherited]}")
        print()
        if gen_bad:
            print("  FREQUENCY of the wrong opcodes in the FF5 driver region $0200-$19FF:")
            for o in sorted(gen_bad):
                print(f"    ${o:02X}: {code.count(o)} occurrence(s) of the byte "
                      f"(upper bound; some are operands, not opcodes)")

    live = load_live()
    if live is not None:
        print()
        print(f"task-2 OPCODE_TABLE (live module): {len(live)} rows")
        if len(live) == 256:
            live_lens = [1 + live[o][1] for o in range(256)]
            print("task-2 OPCODE_TABLE (live) vs the published ISA")
            report("live", live_lens)

    print()
    print("=" * 78)
    print("VERDICT")
    print("=" * 78)
    if len(gen) == 256 and gen_bad:
        fatal = [o for o in gen_bad if code.count(o) >= 5]
        print(f"  task-2's interpreter table disagrees with the ISA on {len(gen_bad)} opcode(s).")
        if fatal:
            print(f"  Of those, {len(fatal)} occur 5+ times in the driver region: "
                  f"{[f'${o:02X}' for o in fatal]}")
            print("  An interpreter with these lengths does not execute the driver's real")
            print("  instruction stream, so its DSP-write traces are not the driver's writes.")
    elif len(gen) == 256:
        print("  task-2's interpreter table agrees with the published ISA on all 256 opcodes.")
        print("  The inheritance from mod_disasm.py did NOT carry the four errors across.")
    print()
    print("  NOTE this is a TOOL check, not a claim audit. It is reported to the owner now so")
    print("  the fix lands while they still have context.")


if __name__ == "__main__":
    main()
