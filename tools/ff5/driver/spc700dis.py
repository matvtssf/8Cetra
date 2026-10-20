#!/usr/bin/env python3
"""spc700dis.py - a complete, self-checking SPC700 disassembler.

Written for the FF5 AKAO V3 driver disassembly (scratch/ff5/driver/).

The opcode table below is written out by hand from the SPC700 instruction
matrix.  It is NOT trusted on its own: `validate_against_mesen()` parses the
independent Mesen2 SPC700 core
(F:\\InfinityTester\\SNES Version\\mesen-mcp\\Core\\SNES\\Spc.Instructions.cpp)
and compares, opcode by opcode, (a) that the opcode exists there, and (b) that
the instruction LENGTH derived from the addressing-mode call in Mesen matches
the length this table claims.  Mesen's code is GPL and is only read here; no
Mesen source is copied into this repository.

Usage:
    import spc700dis
    ins = spc700dis.decode(aram, pc)     # -> Instruction
    spc700dis.disasm_range(aram, 0x200, 0x40)
"""

from __future__ import annotations

import dataclasses
import re
from typing import Dict, List, Optional, Tuple

# ---------------------------------------------------------------------------
# operand kinds emitted in the mnemonic text; the number of operand BYTES is
# implied by the kind (see OPERAND_BYTES).
# ---------------------------------------------------------------------------
#   none    - no operand
#   i8      - #$nn
#   d8      - $nn            (direct page)
#   a16     - $nnnn          (absolute)
#   rel8    - $nnnn          (branch target, pc-relative, signed)
#   up8     - $nn00          (PCALL page)
#   dx      - $nn+X
#   dy      - $nn+Y
#   ax      - $nnnn+X
#   ay      - $nnnn+Y
#   indx    - (X)
#   indy    - (Y)
#   dxind   - [$nn+X]
#   dindy   - [$nn]+Y
#   bit8    - $nn.n          (dp.bit, bit from opcode high bits)
#   bit16   - $nnnn.n        (abs.bit)
#   d2      - $nn,$nn        (dp(dest),dp(src))
#   axind   - [$nnnn+X]      (JMP)
#   imm8    - #$nn

OPLEN = {
    "none": 0, "i8": 1, "d8": 1, "a16": 2, "rel8": 1, "up8": 1,
    "dx": 1, "dy": 1, "ax": 2, "ay": 2, "indx": 0, "indy": 0,
    "dxind": 1, "dindy": 1, "bit8": 1, "bit16": 2, "d2": 2, "axind": 2,
}

# (mnemonic, operand-kind, bit-index-encoding)
#   bit8/bit16: 'lo' = bit number in opcode bits 5..7 (SET1/CLR1/BBS/BBC and
#               the OR1/AND1/EOR1/MOV1/NOT1 family use bit in bits 5..7 of the
#               low nibble-extended opcode), 'hi' = bit number in bits 5..7 too
#               but the opcode's low nibble is the row (same thing here).
#
# Table layout matches the canonical 16x16 SPC700 matrix.
_ROW: List[Tuple[str, str]] = [
    # 0x_0
    ("NOP", "none"), ("TCALL", "tcall"), ("SET1", "bit8"), ("BBS", "d8r"),
    ("OR", "d8"), ("OR", "a16"), ("OR", "indx"), ("OR", "dxind"),
    ("OR", "i8"), ("OR", "d2"), ("OR1", "bit16"), ("ASL", "d8"),
    ("ASL", "a16"), ("PUSH", "push"), ("TSET1", "a16"), ("BRK", "none"),
    # 0x_1
    ("BPL", "rel8"), ("TCALL", "tcall"), ("CLR1", "bit8"), ("BBC", "d8r"),
    ("OR", "dx"), ("OR", "ax"), ("OR", "ay"), ("OR", "dindy"),
    ("OR", "d2i"), ("OR", "indxy"), ("DECW", "d8"), ("ASL", "dx"),
    ("ASL", "none"), ("DEC", "none"), ("CMP", "axr"), ("JMP", "axind"),
    # 0x_2
    ("CLRP", "none"), ("TCALL", "tcall"), ("SET1", "bit8"), ("BBS", "d8r"),
    ("AND", "d8"), ("AND", "a16"), ("AND", "indx"), ("AND", "dxind"),
    ("AND", "i8"), ("AND", "d2"), ("OR1", "bit16n"), ("ROL", "d8"),
    ("ROL", "a16"), ("PUSH", "push"), ("CBNE", "d8r"), ("BRA", "rel8"),
    # 0x_3
    ("BMI", "rel8"), ("TCALL", "tcall"), ("CLR1", "bit8"), ("BBC", "d8r"),
    ("AND", "dx"), ("AND", "ax"), ("AND", "ay"), ("AND", "dindy"),
    ("AND", "d2i"), ("AND", "indxy"), ("INCW", "d8"), ("ROL", "dx"),
    ("ROL", "none"), ("INC", "none"), ("CMP", "d8x"), ("CALL", "a16"),
    # 0x_4
    ("SETP", "none"), ("TCALL", "tcall"), ("SET1", "bit8"), ("BBS", "d8r"),
    ("EOR", "d8"), ("EOR", "a16"), ("EOR", "indx"), ("EOR", "dxind"),
    ("EOR", "i8"), ("EOR", "d2"), ("AND1", "bit16"), ("LSR", "d8"),
    ("LSR", "a16"), ("PUSH", "push"), ("TCLR1", "a16"), ("PCALL", "up8"),
    # 0x_5
    ("BVC", "rel8"), ("TCALL", "tcall"), ("CLR1", "bit8"), ("BBC", "d8r"),
    ("EOR", "dx"), ("EOR", "ax"), ("EOR", "ay"), ("EOR", "dindy"),
    ("EOR", "d2i"), ("EOR", "indxy"), ("CMPW", "d8"), ("LSR", "dx"),
    ("LSR", "none"), ("MOV", "x_a"), ("CMP", "ayr"), ("JMP", "a16"),
    # 0x_6
    ("CLRC", "none"), ("TCALL", "tcall"), ("SET1", "bit8"), ("BBS", "d8r"),
    ("CMP", "d8"), ("CMP", "a16"), ("CMP", "indx"), ("CMP", "dxind"),
    ("CMP", "i8"), ("CMP", "d2"), ("AND1", "bit16n"), ("ROR", "d8"),
    ("ROR", "a16"), ("PUSH", "push"), ("DBNZ", "d8r"), ("RET", "none"),
    # 0x_7
    ("BVS", "rel8"), ("TCALL", "tcall"), ("CLR1", "bit8"), ("BBC", "d8r"),
    ("CMP", "dx"), ("CMP", "ax"), ("CMP", "ay"), ("CMP", "dindy"),
    ("CMP", "d2i"), ("CMP", "indxy"), ("ADDW", "d8"), ("ROR", "dx"),
    ("ROR", "none"), ("MOV", "a_x"), ("CMP", "d8y"), ("RET1", "none"),
    # 0x_8
    ("SETC", "none"), ("TCALL", "tcall"), ("SET1", "bit8"), ("BBS", "d8r"),
    ("ADC", "d8"), ("ADC", "a16"), ("ADC", "indx"), ("ADC", "dxind"),
    ("ADC", "i8"), ("ADC", "d2"), ("EOR1", "bit16"), ("DEC", "d8"),
    ("DEC", "a16"), ("MOV", "y_i"), ("POP", "pop"), ("MOV", "d_i"),
    # 0x_9
    ("BCC", "rel8"), ("TCALL", "tcall"), ("CLR1", "bit8"), ("BBC", "d8r"),
    ("ADC", "dx"), ("ADC", "ax"), ("ADC", "ay"), ("ADC", "dindy"),
    ("ADC", "d2i"), ("ADC", "indxy"), ("SUBW", "d8"), ("DEC", "dx"),
    ("DEC", "none"), ("MOV", "x_sp"), ("DIV", "none"), ("XCN", "none"),
    # 0x_A
    ("EI", "none"), ("TCALL", "tcall"), ("SET1", "bit8"), ("BBS", "d8r"),
    ("SBC", "d8"), ("SBC", "a16"), ("SBC", "indx"), ("SBC", "dxind"),
    ("SBC", "i8"), ("SBC", "d2"), ("MOV1", "bit16c"), ("INC", "d8"),
    ("INC", "a16"), ("CMP", "y_i"), ("POP", "pop"), ("MOV", "indxp_a"),
    # 0x_B
    ("BCS", "rel8"), ("TCALL", "tcall"), ("CLR1", "bit8"), ("BBC", "d8r"),
    ("SBC", "dx"), ("SBC", "ax"), ("SBC", "ay"), ("SBC", "dindy"),
    ("SBC", "d2i"), ("SBC", "indxy"), ("MOVW", "ya_d"), ("INC", "dx"),
    ("INC", "none"), ("MOV", "sp_x"), ("DAS", "none"), ("MOV", "a_indxp"),
    # 0x_C
    ("DI", "none"), ("TCALL", "tcall"), ("SET1", "bit8"), ("BBS", "d8r"),
    ("MOV", "d_a"), ("MOV", "a_a"), ("MOV", "indx_a"), ("MOV", "dxind_a"),
    ("CMP", "x_i"), ("MOV", "ax_x"), ("MOV1", "bit16c2"), ("MOV", "d_y"),
    ("MOV", "a_y"), ("MOV", "x_i2"), ("POP", "pop"), ("MUL", "none"),
    # 0x_D
    ("BNE", "rel8"), ("TCALL", "tcall"), ("CLR1", "bit8"), ("BBC", "d8r"),
    ("MOV", "dx_a"), ("MOV", "ax_a"), ("MOV", "ay_a"), ("MOV", "dindy_a"),
    ("MOV", "d_x"), ("MOV", "dy_x"), ("MOVW", "d_ya"), ("MOV", "dx_y"),
    ("DEC", "none"), ("MOV", "a_y2"), ("CBNE", "dxr"), ("DAA", "none"),
    # 0x_E
    ("CLRV", "none"), ("TCALL", "tcall"), ("SET1", "bit8"), ("BBS", "d8r"),
    ("MOV", "a_d"), ("MOV", "a_a2"), ("MOV", "a_indx"), ("MOV", "a_dxind"),
    ("MOV", "a_i"), ("MOV", "x_a2"), ("NOT1", "bit16"), ("MOV", "y_d"),
    ("MOV", "y_a"), ("NOTC", "none"), ("POP", "pop"), ("SLEEP", "none"),
    # 0x_F
    ("BEQ", "rel8"), ("TCALL", "tcall"), ("CLR1", "bit8"), ("BBC", "d8r"),
    ("MOV", "a_dx"), ("MOV", "a_ax"), ("MOV", "a_ay"), ("MOV", "a_dindy"),
    ("MOV", "x_d"), ("MOV", "x_dy"), ("MOV", "d_d"), ("MOV", "y_dx"),
    ("INC", "none"), ("MOV", "y_a2"), ("DBNZ", "y_r"), ("SLEEP", "none"),
]

# ---------------------------------------------------------------------------
# Lengths.  Derived from the canonical operand-byte count per form.  Kept as
# an explicit per-opcode list (rather than computed) so that the Mesen
# cross-check compares two independently written descriptions.
# ---------------------------------------------------------------------------
# form -> operand bytes
FORM_BYTES: Dict[str, int] = {
    "none": 0, "i8": 1, "d8": 1, "a16": 2, "rel8": 1, "up8": 1,
    "dx": 1, "dxind": 1, "d2": 2, "d2i": 2, "bit8": 1, "bit16": 2,
    "indx": 0, "indxy": 0, "indxp_a": 0, "a_indxp": 0, "indx_a": 0,
    "ax": 2, "ay": 2, "axr": 2, "ayr": 2, "axind": 2, "bit16n": 2,
    "bit16c": 2, "bit16c2": 2, "d8r": 2, "dxr": 2, "y_r": 1, "d8x": 1,
    "d8y": 1, "ax_x": 2, "ay_x": 2, "ay_a": 2, "ax_a": 2,
    "x_a": 0, "a_x": 0, "x_i": 1, "y_i": 1, "x_i2": 1, "d_i": 2,
    "d_a": 1, "a_a": 2, "a_a2": 2, "a_i": 1, "d_y": 1, "a_y": 2,
    "d_x": 1, "d_d": 2, "dx_a": 1, "dx_y": 1, "dindy_a": 1,
    "a_d": 1, "a_dx": 1, "a_ax": 2, "a_ay": 2, "a_dxind": 1,
    "a_dindy": 1, "x_a2": 2, "x_d": 1, "x_dy": 1, "x_sp": 0,
    "sp_x": 0, "y_d": 1, "y_a": 2, "y_dx": 1, "y_a2": 0, "ya_d": 1,
    "d_ya": 1, "indx_a": 0, "dxind_a": 1, "indxp_a": 0, "a_indxp": 0,
    "indxy": 0, "a_y2": 0, "a_y": 2, "a_x2": 2, "dindy": 1, "a_indx": 0,
    "tcall": 0, "push": 0, "pop": 0, "dy_x": 1,
}


def _build_table():
    """Return {opcode: (mnemonic, form)} for all 256 opcodes."""
    if len(_ROW) != 256:
        raise ValueError(f"_ROW has {len(_ROW)} entries, expected 256")
    missing = sorted({f for _m, f in _ROW if f not in FORM_BYTES})
    if missing:
        raise ValueError(f"_ROW uses forms with no byte count: {missing}")
    table = {}
    for op, (mn, form) in enumerate(_ROW):
        table[op] = (mn, form)
    return table


OPCODES = _build_table()


def length_of(op: int) -> int:
    return 1 + FORM_BYTES[OPCODES[op][1]]


# ---------------------------------------------------------------------------
@dataclasses.dataclass
class Instruction:
    addr: int
    op: int
    mnemonic: str
    form: str
    length: int
    bytes: bytes
    text: str
    target: Optional[int] = None      # branch / call / jump destination
    xrefs: Tuple[int, ...] = ()       # absolute addresses referenced


def _fmt_bit(op: int) -> int:
    return (op >> 5) & 7


def _s8(v: int) -> int:
    return v - 256 if v >= 128 else v


def decode(mem: bytes, pc: int) -> Instruction:
    """Decode one instruction at pc.  Never raises for a valid pc."""
    pc &= 0xFFFF
    op = mem[pc]
    mn, form = OPCODES[op]
    raw = bytes(mem[(pc + i) & 0xFFFF] for i in range(length_of(op)))
    b1 = raw[1] if len(raw) > 1 else 0
    b2 = raw[2] if len(raw) > 2 else 0
    w = b1 | (b2 << 8)
    tgt = None
    xrefs: List[int] = []
    txt = mn

    def dp(o: int) -> str:
        return f"${o:02X}"

    if form == "none":
        if mn in ("ASL", "LSR", "ROL", "ROR", "INC", "DEC", "XCN", "DAA",
                  "DAS", "MUL", "DIV"):
            txt = f"{mn} A" if mn in ("ASL", "LSR", "ROL", "ROR", "INC", "DEC") else mn
    elif form == "tcall":
        txt = f"TCALL {op >> 4}"
    elif form == "push":
        txt = f"PUSH {['PSW','A','X','Y'][op >> 5]}"
    elif form == "pop":
        txt = f"POP {['PSW','A','X','Y'][(op >> 5) - 4]}"
    elif form == "dy_x":
        txt = f"MOV ${b1:02X}+Y,X"
    elif form == "i8":
        txt = f"{mn} #${b1:02X}"
    elif form == "up8":
        txt = f"PCALL ${b1:02X}00"
    elif form == "d8":
        txt = f"{mn} ${b1:02X}"
    elif form == "d8x":
        txt = f"{mn} X,${b1:02X}"
    elif form == "d8y":
        txt = f"{mn} Y,${b1:02X}"
    elif form == "d8r":
        tgt = (pc + 3 + _s8(b2)) & 0xFFFF
        if mn in ("BBS", "BBC"):
            txt = f"{mn} ${b1:02X}.{_fmt_bit(op)},${tgt:04X}"
        else:
            txt = f"{mn} ${b1:02X},${tgt:04X}"
    elif form == "dxr":
        txt = f"{mn} ${b1:02X}+X,${(pc + 3 + _s8(b2)) & 0xFFFF:04X}"
        tgt = (pc + 3 + _s8(b2)) & 0xFFFF
    elif form == "y_r":
        txt = f"{mn} Y,${(pc + 2 + _s8(b1)) & 0xFFFF:04X}"
        tgt = (pc + 2 + _s8(b1)) & 0xFFFF
    elif form == "rel8":
        tgt = (pc + 2 + _s8(b1)) & 0xFFFF
        txt = f"{mn} ${tgt:04X}"
    elif form == "a16":
        txt = f"{mn} ${w:04X}"
        xrefs.append(w)
        if mn in ("CALL", "JMP"):
            tgt = w
    elif form == "axr":
        txt = f"{mn} X,${w:04X}"
        xrefs.append(w)
    elif form == "ayr":
        txt = f"{mn} Y,${w:04X}"
        xrefs.append(w)
    elif form == "dx":
        # only the ALU "A" ops spell the accumulator; INC/DEC/ASL/LSR/ROL/ROR
        # take the direct-page operand alone.
        acc = mn in ("OR", "AND", "EOR", "CMP", "ADC", "SBC", "MOV")
        txt = f"{mn} A,${b1:02X}+X" if acc else f"{mn} ${b1:02X}+X"
    elif form == "ax":
        txt = f"{mn} A,${w:04X}+X"
        xrefs.append(w)
    elif form == "ay":
        txt = f"{mn} A,${w:04X}+Y"
        xrefs.append(w)
    elif form == "indx":
        txt = f"{mn} A,(X)"
    elif form == "indxy":
        txt = f"{mn} (X),(Y)"
    elif form == "dxind":
        txt = f"{mn} A,[${b1:02X}+X]"
    elif form == "dindy":
        txt = f"{mn} A,[${b1:02X}]+Y"
    elif form in ("bit8",):
        txt = f"{mn} ${b1:02X}.{_fmt_bit(op)}"
    elif form in ("bit16", "bit16n", "bit16c", "bit16c2"):
        neg = "/" if form == "bit16n" else ""
        bit = (w >> 13) & 7 if form.startswith("bit16") else 0
        addr = w & 0x1FFF
        if form == "bit16c2":
            txt = f"{mn} ${addr:04X}.{bit},C"
        elif form == "bit16c":
            txt = f"{mn} C,${addr:04X}.{bit}"
        else:
            txt = f"{mn} C,{neg}${addr:04X}.{bit}"
        xrefs.append(addr)
    elif form == "d2":
        txt = f"{mn} ${b2:02X},${b1:02X}"
    elif form == "d2i":
        txt = f"{mn} ${b2:02X},#${b1:02X}"
    elif form == "axind":
        txt = f"{mn} [${w:04X}+X]"
        tgt = w
        xrefs.append(w)
    elif form == "a16":
        txt = f"{mn} ${w:04X}"
    elif form in ("x_a",):
        txt = "MOV X,A"
    elif form in ("a_x",):
        txt = "MOV A,X"
    elif form in ("x_sp",):
        txt = "MOV X,SP"
    elif form in ("sp_x",):
        txt = "MOV SP,X"
    elif form == "x_i":
        txt = f"{mn} X,#${b1:02X}"
    elif form == "x_i2":
        txt = f"{mn} X,#${b1:02X}"
    elif form == "y_i":
        txt = f"{mn} Y,#${b1:02X}"
    elif form == "d_i":
        txt = f"MOV ${b2:02X},#${b1:02X}"
    elif form == "d_a":
        txt = f"MOV ${b1:02X},A"
    elif form == "a_a":
        txt = f"MOV ${w:04X},A"
        xrefs.append(w)
    elif form == "a_a2":
        txt = f"MOV A,${w:04X}"
        xrefs.append(w)
    elif form == "a_i":
        txt = f"MOV A,#${b1:02X}"
    elif form == "d_y":
        txt = f"MOV ${b1:02X},Y"
    elif form == "a_y":
        txt = f"MOV ${w:04X},Y"
        xrefs.append(w)
    elif form == "a_y2":
        txt = "MOV A,Y"
    elif form == "d_x":
        txt = f"MOV ${b1:02X},X"
    elif form == "d_d":
        txt = f"MOV ${b2:02X},${b1:02X}"
    elif form == "dx_a":
        txt = f"MOV ${b1:02X}+X,A"
    elif form == "ax_a":
        txt = f"MOV ${w:04X}+X,A"
        xrefs.append(w)
    elif form == "ay_a":
        txt = f"MOV ${w:04X}+Y,A"
        xrefs.append(w)
    elif form == "dindy_a":
        txt = f"MOV [${b1:02X}]+Y,A"
    elif form == "dx_y":
        txt = f"MOV ${b1:02X}+X,Y"
    elif form == "ay_x":
        txt = f"MOV ${w:04X}+Y,X"
        xrefs.append(w)
    elif form == "ax_x":
        txt = f"MOV ${w:04X}+X,X"
        xrefs.append(w)
    elif form == "a_d":
        txt = f"MOV A,${b1:02X}"
    elif form == "a_dx":
        txt = f"MOV A,${b1:02X}+X"
    elif form == "a_ax":
        txt = f"MOV A,${w:04X}+X"
        xrefs.append(w)
    elif form == "a_ay":
        txt = f"MOV A,${w:04X}+Y"
        xrefs.append(w)
    elif form == "a_dxind":
        txt = f"MOV A,[${b1:02X}+X]"
    elif form == "a_dindy":
        txt = f"MOV A,[${b1:02X}]+Y"
    elif form == "a_indx":
        txt = "MOV A,(X)"
    elif form == "a_indxp":
        txt = "MOV A,(X)+"
    elif form == "indxp_a":
        txt = "MOV (X)+,A"
    elif form == "indx_a":
        txt = "MOV (X),A"
    elif form == "x_a2":
        txt = f"MOV X,${w:04X}"
        xrefs.append(w)
    elif form == "x_d":
        txt = f"MOV X,${b1:02X}"
    elif form == "x_dy":
        txt = f"MOV X,${b1:02X}+Y"
    elif form == "y_d":
        txt = f"MOV Y,${b1:02X}"
    elif form == "y_a2":
        txt = "MOV Y,A"
    elif form == "y_dx":
        txt = f"MOV Y,${b1:02X}+X"
    elif form == "ya_d":
        txt = f"MOVW YA,${b1:02X}"
    elif form == "d_ya":
        txt = f"MOVW ${b1:02X},YA"
    elif form == "bit8":
        pass
    else:
        txt = f"{mn} ?{form}"

    return Instruction(pc, op, mn, form, len(raw), raw, txt, tgt, tuple(xrefs))


def disasm_range(mem: bytes, start: int, end: int,
                 labels: Optional[Dict[int, str]] = None) -> List[str]:
    out = []
    pc = start
    while pc < end:
        ins = decode(mem, pc)
        lab = (labels or {}).get(pc)
        if lab:
            out.append(f"{lab}:")
        hexb = " ".join(f"{b:02X}" for b in ins.bytes)
        out.append(f"{pc:04X}  {hexb:<11} {ins.text}")
        pc += ins.length
    return out


# ---------------------------------------------------------------------------
# Independent cross-check against Mesen2's SPC700 core.
# ---------------------------------------------------------------------------
_ADDR_FORMS = {
    "Addr_Imm": 1, "Addr_Dir": 1, "Addr_DirIdxX": 1, "Addr_DirIdxY": 1,
    "Addr_DirToDir": 2, "Addr_DirImm": 2, "Addr_DirIndIdxY": 1,
    "Addr_DirIdxXInd": 1, "Addr_Abs": 2, "Addr_AbsIdxX": 2,
    "Addr_AbsIdxY": 2, "Addr_AbsBit": 2, "Addr_Rel": 1, "Addr_IndX": 0,
    "Addr_IndY": 0, "Addr_IndXToIndY": 0, "Addr_AbsIdxXInd": 2,
}

_FUNC_DEF = re.compile(r"void Spc::(\w+)\s*\([^)]*\)\s*\{")


def _mesen_function_bodies(src: str) -> Dict[str, str]:
    """Split Mesen's source into {function name: body} by brace matching."""
    bodies: Dict[str, str] = {}
    for m in _FUNC_DEF.finditer(src):
        name = m.group(1)
        i = m.end() - 1
        depth = 0
        while i < len(src):
            if src[i] == "{":
                depth += 1
            elif src[i] == "}":
                depth -= 1
                if depth == 0:
                    break
            i += 1
        bodies[name] = src[m.end():i]
    return bodies


def validate_against_mesen(path: str, verbose: bool = False) -> Dict[str, object]:
    """Derive an instruction-length table from Mesen's own source and compare.

    For each `case 0xNN:` branch, operand bytes = bytes consumed by the
    `Addr_*()` helper it calls (link time / addressing mode) PLUS every
    `ReadOperandByte()` call inside the operation function(s) it invokes.
    Both are read out of Mesen's code -- nothing here is copied from the
    table in this module, so a disagreement is a real disagreement.
    """
    src = open(path, "r", encoding="utf-8", errors="replace").read()
    bodies = _mesen_function_bodies(src)

    pat = re.compile(r"case\s+0x([0-9A-Fa-f]{2}):\s*(.*?)break;", re.S)
    checked = 0
    mismatch: List[Tuple[int, str, Optional[str]]] = []
    notes: List[str] = []
    have = set()
    mesen_len: Dict[int, int] = {}

    for m in pat.finditer(src):
        op = int(m.group(1), 16)
        body = m.group(2)
        if "default:" in body:
            continue
        have.add(op)
        calls = re.findall(r"(\w+)\s*(?:<[^>]*>)?\s*\(\s*\)", body)
        nbytes = 0
        addrs = [c for c in calls if c.startswith("Addr_")]
        if len(set(addrs)) > 1:
            mismatch.append((op, f"mixed addressing {sorted(set(addrs))}", None))
            continue
        if addrs:
            nm = addrs[0]
            if nm not in _ADDR_FORMS:
                mismatch.append((op, f"unknown addressing {nm}", None))
                continue
            nbytes += _ADDR_FORMS[nm]
        for c in calls:
            if c.startswith("Addr_"):
                continue
            fb = bodies.get(c)
            if fb is None:
                continue          # template / not a plain void Spc::X()
            nbytes += fb.count("ReadOperandByte()")
        mesen_len[op] = nbytes
        mine = length_of(op) - 1
        checked += 1
        if mine != nbytes:
            mismatch.append((op, f"mesen={nbytes} mine={mine}",
                             OPCODES[op][0]))
        elif nbytes and verbose:
            notes.append(f"  {op:02X} {OPCODES[op][0]:<6} {nbytes} operand byte(s)")

    missing = [op for op in range(256) if op not in have]
    return {"ok": not mismatch and not missing, "checked": checked,
            "mismatch": mismatch, "missing": missing, "notes": notes,
            "mesen": mesen_len}


if __name__ == "__main__":
    import sys
    if len(sys.argv) > 1 and sys.argv[1] == "--table":
        mp = (r"F:\InfinityTester\SNES Version\mesen-mcp\Core\SNES"
              r"\Spc.Instructions.cpp")
        r = validate_against_mesen(mp)
        ml = r["mesen"]
        print("op  mnemonic            operands  mine  mesen")
        bad = 0
        for op in range(256):
            if op not in ml:
                continue
            m = length_of(op) - 1
            if m != ml[op]:
                bad += 1
            print(f"${op:02X}  {OPCODES[op][0]:<8} {OPCODES[op][1]:<12} "
                  f"{m:>5} {ml[op]:>6}" + ("   <-- MISMATCH" if m != ml[op] else ""))
        print(f"mismatches: {bad}")
    elif len(sys.argv) > 1 and sys.argv[1] == "--four":
        mp = (r"F:\InfinityTester\SNES Version\mesen-mcp\Core\SNES"
              r"\Spc.Instructions.cpp")
        r = validate_against_mesen(mp)
        ml = r["mesen"]
        for op in (0x5E, 0xF8, 0xF9, 0xFC):
            print(f"  ${op:02X}  {OPCODES[op][0]:<5} mine={length_of(op)}  "
                  f"mesen={ml[op] + 1}  agree={length_of(op) == ml[op] + 1}")
    elif len(sys.argv) > 1 and sys.argv[1] == "--validate":
        mp = (sys.argv[2] if len(sys.argv) > 2 else
              r"F:\InfinityTester\SNES Version\mesen-mcp\Core\SNES"
              r"\Spc.Instructions.cpp")
        r = validate_against_mesen(mp)
        print(f"mesen cross-check: checked={r['checked']} "
              f"ok={r['ok']}")
        for op, msg, mn in r["mismatch"]:
            print(f"  MISMATCH {op:02X} {mn}: {msg}")
        if r["missing"]:
            print("  MISSING opcodes in Mesen switch: "
                  + " ".join(f"{o:02X}" for o in r["missing"]))
        # length histogram, a quick sanity shape check
        from collections import Counter
        c = Counter(length_of(o) for o in range(256))
        print("length histogram:", dict(sorted(c.items())))
        print(f"total: {sum(k*v for k,v in c.items())} bytes over 256 opcodes")
    else:
        print(__doc__)
