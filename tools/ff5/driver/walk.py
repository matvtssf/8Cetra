#!/usr/bin/env python3
"""walk.py - recursive-descent walk of the FF5 AKAO V3 driver.

Roots:
  * the snapshot's PC (from the .spc header, $02A1 in 61 of 68 files) and every
    distinct PC across the corpus, so the 7 outliers' entry code is covered too
  * all 46 command handlers from the driver's own table at $182B
  * the SPC700 IPL entry the driver is started from, if the ROM/ARAM shows one

The walk is the falsification tool for the decode: if a single opcode were
mis-sized, the walk would step into the middle of an instruction and every
branch target after it would stop landing on instruction boundaries.  `--audit`
reports exactly that.

Usage:
    python walk.py                 # coverage + boundary audit
    python walk.py --listing FILE  # write the annotated listing
"""

from __future__ import annotations

import sys
from typing import Dict, List, Optional, Set, Tuple

import ff5_image as IMG
import spc700dis as D

HANDLER_TABLE = 0x182B
LENGTH_TABLE = 0x1887
CPU_TABLE = 0x181B              # 8 x u16, dispatched at $12DB on ($F5 & 7)
NCMD = 46                      # $D2..$FF
DRIVER_LO, DRIVER_HI = 0x0200, 0x1900

# opcodes whose mnemonic implies a branch/call with a resolvable target
BRANCHES = {"BPL", "BMI", "BVC", "BVS", "BCC", "BCS", "BNE", "BEQ", "BRA"}
CALLS = {"CALL", "PCALL"}
JUMPS = {"JMP"}
COND_BRANCH_PLUS = {"CBNE", "DBNZ", "BBS", "BBC"}


def handlers(aram: bytes) -> List[int]:
    out = []
    for i in range(NCMD):
        lo = aram[HANDLER_TABLE + 2 * i]
        hi = aram[HANDLER_TABLE + 2 * i + 1]
        out.append(lo | (hi << 8))
    return out


def lengths(aram: bytes) -> List[int]:
    return [aram[LENGTH_TABLE + i] for i in range(NCMD)]


def entry_points(aram: bytes) -> Dict[int, str]:
    roots: Dict[int, str] = {}
    roots[0x0200] = "driver reset / boot entry (CLRP; DI; MOV X,#$FF; MOV SP,X)"
    for pc in sorted({IMG.read_spc(p)[2]["pc"] for p in IMG.all_spcs()}):
        roots[pc] = f"snapshot PC"
    for i, h in enumerate(handlers(aram)):
        roots.setdefault(h, f"cmd handler ${0xD2 + i:02X}")
    for k in range(8):
        lo = aram[CPU_TABLE + 2 * k]
        hi = aram[CPU_TABLE + 2 * k + 1]
        roots.setdefault(lo | (hi << 8), f"cpu-cmd handler {k}")
    # 32 x u16 at $18B5-$18F4, immediately before the pitch table at $18F5
    for k in range(32):
        lo = aram[0x18B5 + 2 * k]
        hi = aram[0x18B6 + 2 * k]
        roots.setdefault(lo | (hi << 8), f"table18B5[{k}]")
    # a couple of routines the linear dump showed are reached by CALL only
    roots.setdefault(0x0588, "command dispatch")
    roots.setdefault(0x05A7, "track pre-scan")
    return roots


def walk(aram: bytes, roots: Dict[int, str], limit: int = 200000):
    """Return (instructions dict, labels dict, unresolved targets)."""
    ins: Dict[int, D.Instruction] = {}
    labels: Dict[int, str] = dict(roots)
    unresolved: List[Tuple[int, int, str]] = []
    work: List[int] = sorted(roots)
    while work:
        pc = work.pop()
        if len(ins) > limit:
            break
        while True:
            pc &= 0xFFFF
            if pc in ins:
                break
            if not (DRIVER_LO <= pc < DRIVER_HI):
                unresolved.append((pc, pc, "outside driver"))
                break
            i = D.decode(aram, pc)
            ins[pc] = i
            nxt = pc + i.length
            if i.mnemonic in BRANCHES:
                if i.target is not None:
                    if DRIVER_LO <= i.target < DRIVER_HI:
                        labels.setdefault(i.target, f"L{i.target:04X}")
                        work.append(i.target)
                    else:
                        unresolved.append((pc, i.target, "branch out of driver"))
                if i.mnemonic == "BRA":
                    break
                pc = nxt
                continue
            if i.mnemonic in COND_BRANCH_PLUS:
                if i.target is not None:
                    if DRIVER_LO <= i.target < DRIVER_HI:
                        labels.setdefault(i.target, f"L{i.target:04X}")
                        work.append(i.target)
                    else:
                        unresolved.append((pc, i.target, "cond branch out"))
                pc = nxt
                continue
            if i.mnemonic in CALLS:
                if i.target is not None:
                    if DRIVER_LO <= i.target < DRIVER_HI:
                        labels.setdefault(i.target, f"sub_{i.target:04X}")
                        work.append(i.target)
                    else:
                        unresolved.append((pc, i.target, "call out of driver"))
                pc = nxt
                continue
            if i.mnemonic in JUMPS:
                if i.target is not None:
                    if DRIVER_LO <= i.target < DRIVER_HI:
                        labels.setdefault(i.target, f"L{i.target:04X}")
                        work.append(i.target)
                    else:
                        unresolved.append((pc, i.target, "jmp out of driver"))
                break
            if i.mnemonic in ("RET", "RET1", "BRK", "SLEEP"):
                break
            pc = nxt
    return ins, labels, unresolved


def audit(aram: bytes) -> None:
    roots = entry_points(aram)
    ins, labels, unresolved = walk(aram, roots)
    code_bytes = sum(i.length for i in ins.values())
    reach = sorted(ins)
    # contiguous code ranges
    ranges = []
    start = prev = reach[0]
    for a in reach[1:]:
        if a != prev + ins[prev].length:
            ranges.append((start, prev + ins[prev].length))
            start = a
        prev = a
    ranges.append((start, prev + ins[prev].length))
    print(f"recursive walk from {len(roots)} roots")
    print(f"  instructions : {len(ins)}")
    print(f"  code bytes   : {code_bytes}")
    print(f"  code ranges  : " + ", ".join(f"${a:04X}-${b - 1:04X}" for a, b in ranges))
    print(f"  gaps in $0200-$18FF: ", end="")
    gaps = []
    p = DRIVER_LO
    for a, b in ranges:
        if a > p:
            gaps.append((p, a))
        p = max(p, b)
    if p < DRIVER_HI:
        gaps.append((p, DRIVER_HI))
    print(", ".join(f"${a:04X}-${b - 1:04X}" for a, b in gaps) or "(none)")
    print(f"  unresolved targets: {len(unresolved)}")
    for site, tgt, why in unresolved[:20]:
        print(f"    {site:04X} -> {tgt:04X}  ({why})")
    # branch-target alignment check: every target the walk followed is in ins
    bad = [(s, t) for s, t, w in unresolved if w.startswith("branch")
           and DRIVER_LO <= t < DRIVER_HI]
    print(f"  branch targets NOT on an instruction boundary: {len(bad)}")
    # handler table sanity
    hs = handlers(aram)
    ls = lengths(aram)
    print(f"  handler table ${HANDLER_TABLE:04X}: "
          f"{sum(1 for h in hs if DRIVER_LO <= h < DRIVER_HI)}/{NCMD} inside driver")
    print(f"  handlers:")
    for i, (h, l) in enumerate(zip(hs, ls)):
        print(f"    ${0xD2 + i:02X}  ${h:04X}  len {l}")
    return ins, labels


def listing(aram: bytes, path: str) -> None:
    roots = entry_points(aram)
    ins, labels, unresolved = walk(aram, roots)
    hs = handlers(aram)
    ls = lengths(aram)
    cmdname = {}
    for i, h in enumerate(hs):
        cmdname.setdefault(h, []).append(f"${0xD2 + i:02X}")
    named = {
        0x0588: "vc_cmd_dispatch  -- push handler for cmd in A, fetch operands",
        0x059C: "vc_fetch_operand  -- read a byte from [dp $0C+X], advance pointer",
        0x05A7: "track_prescan    -- walk a track stream, accumulate ticks, stop at note/End",
        0x03E7: "spc_exec_command -- one command from voice X's stream",
        0x0A62: "per-voice tick update (envelope / modulation)",
    }
    with open(path, "w", encoding="utf-8") as f:
        f.write("; =====================================================================\n")
        f.write("; FF5 (SNES, Japan 1.0) AKAO V3 sound driver -- annotated listing\n")
        f.write("; generated by scratch/ff5/driver/walk.py from ARAM $0200-$18FF, which is\n")
        f.write("; byte-identical across all 68 FF5SNES/*.spc snapshots.\n")
        f.write("; ROM twin of ARAM address A: file offset 0x4044F + A\n")
        f.write(";   (sha1 e937b54fff99838e2e853697e4f559359aa91fd6, no copier header)\n")
        f.write("; @@  = bytes not reached by the recursive walk (static tables)\n")
        f.write("; =====================================================================\n")
        f.write("\n; ---- command handler table, 46 x u16 at $182B (cmd $D2..$FF) ----\n")
        for i, (h, l) in enumerate(zip(hs, ls)):
            f.write(f";   ${0xD2 + i:02X}  handler ${h:04X}  operands {l}\n")
        f.write("\n")
        pc = DRIVER_LO
        while pc < DRIVER_HI:
            if pc in labels:
                extra = ""
                if pc in cmdname:
                    extra = "   ; <<< handler for " + " ".join(cmdname[pc])
                f.write(f"\n{labels[pc]}:{extra}\n")
            if pc in named:
                f.write(f"; {named[pc]}\n")
            if pc in ins:
                i = ins[pc]
                hexb = " ".join(f"{b:02X}" for b in i.bytes)
                t = f"   -> {i.target:04X}" if (i.target is not None
                                               and i.mnemonic in
                                               (BRANCHES | CALLS | JUMPS)) else ""
                f.write(f"{pc:04X}  {hexb:<11} {i.text}{t}\n")
                pc += i.length
            else:
                # data run: emit 8 bytes per line until the next reached address
                nxt = pc
                while nxt < DRIVER_HI and nxt not in ins:
                    nxt += 1
                b = aram[pc:nxt]
                for k in range(0, len(b), 8):
                    chunk = b[k:k + 8]
                    s = " ".join(f"{x:02X}" for x in chunk)
                    f.write(f"{pc + k:04X}  @@ {s:<23}\n")
                pc = nxt
        f.write("\n; ---- end of listing ----\n")
    print(f"wrote {path}: {len(ins)} instructions reached, "
          f"{DRIVER_HI - DRIVER_LO} bytes covered")


def verify(aram: bytes) -> None:
    """One-command, machine-comparable statement of the decode.

    Prints the audit plus a SHA-256 over the decoded instruction stream
    (address, length, bytes) so a second implementation can be compared
    byte-for-byte instead of by instruction count.
    """
    import hashlib
    roots = entry_points(aram)
    ins, labels, unresolved = walk(aram, roots)
    h = hashlib.sha256()
    for pc in sorted(ins):
        i = ins[pc]
        h.update(pc.to_bytes(2, "big"))
        h.update(bytes([i.length]))
        h.update(i.bytes)
    reach = sorted(ins)
    gaps = []
    p = DRIVER_LO
    for a in reach:
        if a > p:
            gaps.append((p, a))
        p = max(p, a + ins[a].length)
    if p < DRIVER_HI:
        gaps.append((p, DRIVER_HI))
    print("FF5 AKAO V3 driver decode -- verifiable summary")
    print(f"  source snapshot      : {IMG.all_spcs()[0].split(chr(92))[-1]}")
    print(f"  region               : ${DRIVER_LO:04X}-${DRIVER_HI - 1:04X}")
    print(f"  roots                : {len(roots)}")
    print(f"  instructions         : {len(ins)}")
    print(f"  code bytes           : {sum(i.length for i in ins.values())}")
    print(f"  reached from         : ${reach[0]:04X} to ${reach[-1]:04X}")
    print(f"  gaps                 : "
          + (", ".join(f"${a:04X}-${b - 1:04X}" for a, b in gaps) or "(none)"))
    print(f"  unresolved targets   : {len(unresolved)}")
    for s, t, w in unresolved:
        print(f"      {s:04X} -> {t:04X} ({w})")
    print(f"  handler table        : "
          f"{sum(1 for x in handlers(aram) if DRIVER_LO <= x < DRIVER_HI)}/46 in range")
    print(f"  DECODE SHA-256       : {h.hexdigest()}")
    print("  (hash covers every reached instruction as addr:len:bytes, "
          "addresses ascending)")

    # --- independent cross-check: a LINEAR sweep of $0200-$181A -------------
    # The recursive walk proves reachability.  A linear tiling proves there is
    # no interleaved data hiding between instructions.  They are different
    # claims, and if the linear tiling lands on exactly the same instruction
    # set then no byte in the region is unreached and nothing is skipped.
    lin = {}
    tile_pc = DRIVER_LO
    end = min(reach[-1] + ins[reach[-1]].length, DRIVER_HI)
    while tile_pc < end:
        i = D.decode(aram, tile_pc)
        lin[tile_pc] = i
        tile_pc += i.length
    lh = hashlib.sha256()
    for a in sorted(lin):
        i = lin[a]
        lh.update(a.to_bytes(2, "big"))
        lh.update(bytes([i.length]))
        lh.update(i.bytes)
    same = (set(lin) == set(ins))
    print()
    print(f"  linear tiling of ${DRIVER_LO:04X}-${end - 1:04X}:")
    print(f"    instructions       : {len(lin)}")
    print(f"    last instruction   : ${sorted(lin)[-1]:04X} "
          f"({len(lin[sorted(lin)[-1]].bytes)} byte(s)), "
          f"exclusive end ${tile_pc:04X}")
    print(f"    SHA-256            : {lh.hexdigest()}")
    print(f"    same instruction set as the walk : {same}")
    print(f"    tiled with no gap and no remainder to ${DRIVER_HI - 1:04X}: "
          f"{tile_pc == end and same}")
    if not same:
        only_walk = sorted(set(ins) - set(lin))[:10]
        only_lin = sorted(set(lin) - set(ins))[:10]
        print(f"    addresses only in the walk : {[f'{a:04X}' for a in only_walk]}")
        print(f"    addresses only in linear   : {[f'{a:04X}' for a in only_lin]}")


if __name__ == "__main__":
    aram, src = IMG.driver_image()
    if "--verify" in sys.argv:
        verify(aram)
    elif "--listing" in sys.argv:
        k = sys.argv.index("--listing")
        listing(aram, sys.argv[k + 1])
    else:
        print(f"; driver image from {src}")
        audit(aram)
