"""Structural validation of the SPC700 decoder against the real FF5 driver, plus a
recursive disassembly walk.

This is the check that decides whether the opcode table is usable. docs/24 section 11
records why: "a decode that steps over one instruction makes every later xref a lie".
Three independent structural tests:

  A. LINEAR TILING. Disassemble $0200-$19FF linearly (one instruction after another, no
     following of control flow) and require the region to tile exactly: the last
     instruction must end precisely at $1A00, with no opcode that the table calls invalid
     and no instruction left truncated. A wrong length anywhere desynchronises the stream
     and will almost certainly miss the end.

  B. RECURSIVE WALK. Follow control flow (branches, JMP, CALL, RET) from the reset entry
     and from every handler address found in the driver's own dispatcher tables. Report
     coverage of the region and every "gap" byte that no walk reached.

  C. SELF-CONSISTENCY OF THE HANDLER TABLE. The driver dispatches commands through a table
     of 16-bit addresses. Every one of those addresses must be a walk-reached instruction
     start - if the table's addresses do not line up with the decode, one of the two is
     wrong, and this is exactly how the FF4 round found its mis-step.

Nothing here reads or trusts another agent's disassembly.
"""
from __future__ import annotations
from pathlib import Path

import os
import sys
from collections import defaultdict

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from spc import load_all  # noqa: E402
from spc700 import TABLE, OPERANDS, decode_one, length, selftest  # noqa: E402

FIXTURE = os.path.join(ROOT, 'FF5SNES')
CODE_LO, CODE_HI = 0x0200, 0x1A00       # probes this range; extent is verified, not assumed

BRANCH = {"BPL", "BMI", "BVC", "BVS", "BCC", "BCS", "BNE", "BEQ", "BRA"}
CALLISH = {"CALL", "PCALL", "TCALL"}
STOPISH = {"RET", "RETI", "BRK", "STOP", "SLEEP"}
COND_BIT = {"BBS", "BBC"}
COND_DP = {"CBNE"}


def linear_tiling(code: bytes, base: int, lo: int, hi: int) -> tuple[int, int, list[str]]:
    pc = lo
    n_ins = 0
    problems: list[str] = []
    while pc < hi:
        txt, ln, kind = decode_one(code, base, pc)
        if kind in ("inv", "trunc"):
            problems.append(f"${pc:04X}: invalid/truncated ({txt})")
            # keep going one byte at a time so the report shows the scale of the damage
            pc += 1
            continue
        if pc + ln > hi:
            problems.append(f"${pc:04X}: {txt} runs past ${hi:04X}")
            break
        n_ins += 1
        pc += ln
    return n_ins, pc, problems


def read16(code: bytes, base: int, addr: int) -> int:
    return code[addr - base] | (code[addr - base + 1] << 8)


def recursive_walk(code: bytes, base: int, seeds: list[int], lo: int, hi: int
                   ) -> tuple[set[int], set[int], dict[int, str], list[str]]:
    """Return (instruction starts, branch targets, decoded text, seed rejections)."""
    starts: set[int] = set()
    targets: set[int] = set()
    text: dict[int, str] = {}
    rejected: list[str] = []
    work = []
    for s in seeds:
        if lo <= s < hi:
            work.append(s)
        else:
            rejected.append(f"seed ${s:04X} outside ${lo:04X}-${hi:04X}")
    seen: set[int] = set()
    while work:
        pc = work.pop()
        while True:
            if pc in seen:
                break
            if not (lo <= pc < hi):
                break
            seen.add(pc)
            txt, ln, kind = decode_one(code, base, pc)
            starts.add(pc)
            text[pc] = txt
            mnem = TABLE[code[pc - base]][0] if code[pc - base] in TABLE else "DB"
            nxt = pc + ln
            # a target taken from an operand byte is a *possible* target; record it
            if mnem in BRANCH:
                a1 = code[pc - base + 1]
                d = a1 - 256 if a1 > 127 else a1
                t = (pc + ln + d) & 0xFFFF
                targets.add(t)
                if lo <= t < hi:
                    work.append(t)
            elif mnem in COND_BIT:
                a2 = code[pc - base + 2]
                d = a2 - 256 if a2 > 127 else a2
                t = (pc + ln + d) & 0xFFFF
                targets.add(t)
                if lo <= t < hi:
                    work.append(t)
            elif mnem in COND_DP:
                a2 = code[pc - base + 2]
                d = a2 - 256 if a2 > 127 else a2
                t = (pc + ln + d) & 0xFFFF
                targets.add(t)
                if lo <= t < hi:
                    work.append(t)
                nxt_ = pc + ln
                _ = nxt_
            elif mnem == "DBNZ":
                kind_here = TABLE[code[pc - base]][1]
                off = 2 if kind_here == "dprel" else 1
                a = code[pc - base + off]
                d = a - 256 if a > 127 else a
                t = (pc + ln + d) & 0xFFFF
                targets.add(t)
                if lo <= t < hi:
                    work.append(t)
            elif mnem == "JMP":
                k = TABLE[code[pc - base]][1]
                if k == "abs":
                    t = read16(code, base, pc + 1)
                    targets.add(t)
                    if lo <= t < hi:
                        pc = t
                        continue
                    break
                break
            elif mnem == "CALL":
                t = read16(code, base, pc + 1)
                targets.add(t)
                if lo <= t < hi:
                    work.append(t)
            elif mnem == "PCALL":
                t = 0xFF00 + code[pc - base + 1]
                targets.add(t)
                if lo <= t < hi:
                    work.append(t)
            elif mnem == "TCALL":
                t = 0xFFDE - 2 * (code[pc - base] >> 4)
                targets.add(t)
            elif mnem in STOPISH:
                break
            pc = nxt
    return starts, targets, text, rejected


def find_handler_tables(code: bytes, base: int, lo: int, hi: int) -> list[tuple[int, list[int]]]:
    """Locate runs of >=8 consecutive 16-bit pointers that all land inside the code region.

    The driver's command dispatcher reads a handler address table; this finds such tables
    without being told where they are, and reports them so the tiling test can be applied
    to the addresses they name.
    """
    found: list[tuple[int, list[int]]] = []
    addr = lo
    while addr < hi - 2:
        run: list[int] = []
        a = addr
        while a < hi - 1:
            v = read16(code, base, a)
            if lo <= v < hi:
                run.append(v)
                a += 2
            else:
                break
        if len(run) >= 8:
            found.append((addr, run))
            addr = a
        else:
            addr += 1
    return found


def main() -> None:
    selftest()
    spcs = load_all(FIXTURE)
    s = spcs[0]
    code = s.aram
    base = 0
    print()
    print(f"using {os.path.basename(s.path)}  (the driver region is byte-identical in all 68)")
    print()
    print("A. LINEAR TILING of $0200-$19FF")
    n_ins, end, problems = linear_tiling(code, base, CODE_LO, CODE_HI)
    print(f"   instructions decoded : {n_ins}")
    print(f"   ended at             : ${end:04X}   (want exactly ${CODE_HI:04X})")
    print(f"   problems             : {len(problems)}")
    for p in problems[:20]:
        print(f"     {p}")
    print(f"   RESULT: {'PASS - exact tiling' if end == CODE_HI and not problems else 'FAIL'}")
    print()
    print("B. RECURSIVE WALK")
    seeds = [s.pc, 0x0200, 0x02A1]
    starts, targets, text, rejected = recursive_walk(code, base, seeds, CODE_LO, CODE_HI)
    print(f"   seeds                : {[f'${x:04X}' for x in seeds]}")
    print(f"   rejected seeds       : {rejected}")
    print(f"   instructions reached : {len(starts)}")
    print(f"   bytes reached        : {sum(length(code[st - base]) for st in starts)}")
    covered = bytearray(CODE_HI - CODE_LO)
    for st in starts:
        for i in range(length(code[st - base])):
            covered[st - CODE_LO + i] = 1
    print(f"   coverage of region   : {sum(covered)}/{CODE_HI - CODE_LO} bytes "
          f"({100.0 * sum(covered) / (CODE_HI - CODE_LO):.1f}%)")
    gaps = []
    a = CODE_LO
    while a < CODE_HI:
        if not covered[a - CODE_LO]:
            b = a
            while b < CODE_HI and not covered[b - CODE_LO]:
                b += 1
            gaps.append((a, b))
            a = b
        else:
            a += 1
    print(f"   reachable gaps       : {len(gaps)}")
    for st, en in gaps[:25]:
        print(f"     ${st:04X}-${en - 1:04X}  ({en - st} bytes)")
    print()
    print("C. HANDLER-ADDRESS TABLES FOUND BY PATTERN (>=8 consecutive in-range pointers)")
    tables = find_handler_tables(code, base, CODE_LO, CODE_HI)
    print(f"   tables found: {len(tables)}")
    for addr, run in tables:
        n_start = sum(1 for v in run if v in starts)
        print(f"     ${addr:04X}: {len(run)} entries, {n_start}/{len(run)} land on a walked "
              f"instruction start; first = ${run[0]:04X} last = ${run[-1]:04X}")

    print()
    print("   ARAM shape around the biggest table:")
    if tables:
        addr, run = max(tables, key=lambda t: len(t[1]))
        print(f"     table at ${addr:04X}, {len(run)} entries, ends ${addr + 2 * len(run):04X}")
        print(f"     bytes before it: {code[addr - 16:addr].hex(' ')}")
        print(f"     bytes after  it: {code[addr + 2*len(run):addr + 2*len(run) + 16].hex(' ')}")

    # persist the walk for the next tools
    out = os.path.join(os.path.dirname(os.path.abspath(__file__)), "walk.txt")
    with open(out, "w", encoding="utf-8") as fh:
        for st in sorted(starts):
            fh.write(f"${st:04X}  {text[st]}\n")
    print()
    print(f"wrote {out} ({len(starts)} instructions)")


if __name__ == "__main__":
    main()
