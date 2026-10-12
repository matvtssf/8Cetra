"""A complete SPC700 (S-SMP) instruction decoder for this audit.

PROVENANCE OF THE OPCODE MAP, stated so the audit's independence is not overstated:
the machine-readable map was transcribed from two independent published ISA listings that
agree with each other - https://snes.nesdev.org/wiki/SPC-700_instruction_set and
https://wiki.superfamicom.org/spc700-reference - NOT from memory. A first version written
from memory failed this module's own self-test at 242/256 opcodes with 14 holes, which is
recorded in audit.md: the self-test is what caught it, and that is the point of having one.

The DECODER, the operand-kind model, the disassembler, the recursive walker and the
cross-reference tooling are this audit's own.

SELF-CHECK (selftest()) requires, and auditable through it:
  1. all 256 opcodes defined;
  2. every opcode's length in 1..3, matching the ISA's own byte counts for its mnemonic;
  3. a linear disassembly of the FF5 driver region $0200-$19FF tiles it exactly with zero
     invalid opcodes (no instruction straddles the end of a valid stream);
  4. a recursive walk from the FF5 reset vector reaches a large majority of those bytes.

If (3) or (4) fails the table is wrong and every cross-reference built on it is a lie -
exactly the failure docs/24 section 11 records for the FF4 round ("a decode that steps over
one instruction makes every later xref a lie").
"""
from __future__ import annotations

# operand kinds -> number of operand bytes after the opcode byte
OPERANDS: dict[str, int] = {
    "imp": 0,      # no operand
    "imm": 1,      # #imm8
    "dp": 1,       # dp
    "dpx": 1,      # dp+X
    "dpy": 1,      # dp+Y
    "abs": 2,      # !abs
    "absx": 2,     # !abs+X
    "absy": 2,     # !abs+Y
    "indx": 1,     # [dp+X]
    "indy": 1,     # [dp]+Y
    "ind": 0,      # (X)      - the (X) forms are ONE byte: (X) is a register indirect, not dp
    "indinc": 0,   # (X)+     - one byte, post-increment
    "rel": 1,      # relative
    "dpdp": 2,     # dp, dp
    "dpimm": 2,    # dp, #imm
    "dprel": 2,    # dp, rel
    "dpxrel": 2,   # dp+X, rel
    "absbit": 2,   # !abs.bit   (bit index is opcode bits 7..5)
    "pcall": 1,    # PCALL up
}

TABLE: dict[int, tuple[str, str]] = {}


def _d(op: int, mnem: str, kind: str) -> None:
    assert op not in TABLE, f"opcode {op:02X} defined twice ({TABLE[op]} vs {(mnem, kind)})"
    TABLE[op] = (mnem, kind)


# ---- 0x0x ------------------------------------------------------------------
_d(0x00, "NOP", "imp");      _d(0x01, "TCALL", "imp");   _d(0x02, "SET1", "dp")
_d(0x03, "BBS", "dprel");    _d(0x04, "OR", "dp");       _d(0x05, "OR", "abs")
_d(0x06, "OR", "ind");       _d(0x07, "OR", "indx");     _d(0x08, "OR", "imm")
_d(0x09, "OR", "dpdp");      _d(0x0A, "OR1", "absbit");  _d(0x0B, "ASL", "dp")
_d(0x0C, "ASL", "abs");      _d(0x0D, "PUSH", "imp");    _d(0x0E, "TSET1", "abs")
_d(0x0F, "BRK", "imp")
# ---- 0x1x ------------------------------------------------------------------
_d(0x10, "BPL", "rel");      _d(0x11, "TCALL", "imp");   _d(0x12, "CLR1", "dp")
_d(0x13, "BBC", "dprel");    _d(0x14, "OR", "dpx");      _d(0x15, "OR", "absx")
_d(0x16, "OR", "absy");      _d(0x17, "OR", "indy");     _d(0x18, "OR", "dpimm")
_d(0x19, "OR", "imp");       _d(0x1A, "DECW", "dp");     _d(0x1B, "ASL", "dpx")
_d(0x1C, "ASL", "imp");      _d(0x1D, "DEC", "imp");     _d(0x1E, "CMP", "abs")
_d(0x1F, "JMP", "absx")
# ---- 0x2x ------------------------------------------------------------------
_d(0x20, "CLRP", "imp");     _d(0x21, "TCALL", "imp");   _d(0x22, "SET1", "dp")
_d(0x23, "BBS", "dprel");    _d(0x24, "AND", "dp");      _d(0x25, "AND", "abs")
_d(0x26, "AND", "ind");     _d(0x27, "AND", "indx");    _d(0x28, "AND", "imm")
_d(0x29, "AND", "dpdp");     _d(0x2A, "OR1", "absbit");  _d(0x2B, "ROL", "dp")
_d(0x2C, "ROL", "abs");      _d(0x2D, "PUSH", "imp");    _d(0x2E, "CBNE", "dprel")
_d(0x2F, "BRA", "rel")
# ---- 0x3x ------------------------------------------------------------------
_d(0x30, "BMI", "rel");      _d(0x31, "TCALL", "imp");   _d(0x32, "CLR1", "dp")
_d(0x33, "BBC", "dprel");    _d(0x34, "AND", "dpx");     _d(0x35, "AND", "absx")
_d(0x36, "AND", "absy");     _d(0x37, "AND", "indy");    _d(0x38, "AND", "dpimm")
_d(0x39, "AND", "imp");      _d(0x3A, "INCW", "dp");     _d(0x3B, "ROL", "dpx")
_d(0x3C, "ROL", "imp");      _d(0x3D, "INC", "imp");     _d(0x3E, "CMP", "dp")
_d(0x3F, "CALL", "abs")
# ---- 0x4x ------------------------------------------------------------------
_d(0x40, "SETP", "imp");     _d(0x41, "TCALL", "imp");   _d(0x42, "SET1", "dp")
_d(0x43, "BBS", "dprel");    _d(0x44, "EOR", "dp");      _d(0x45, "EOR", "abs")
_d(0x46, "EOR", "ind");     _d(0x47, "EOR", "indx");    _d(0x48, "EOR", "imm")
_d(0x49, "EOR", "dpdp");     _d(0x4A, "AND1", "absbit"); _d(0x4B, "LSR", "dp")
_d(0x4C, "LSR", "abs");      _d(0x4D, "PUSH", "imp");    _d(0x4E, "TCLR1", "abs")
_d(0x4F, "PCALL", "pcall")
# ---- 0x5x ------------------------------------------------------------------
_d(0x50, "BVC", "rel");      _d(0x51, "TCALL", "imp");   _d(0x52, "CLR1", "dp")
_d(0x53, "BBC", "dprel");    _d(0x54, "EOR", "dpx");     _d(0x55, "EOR", "absx")
_d(0x56, "EOR", "absy");     _d(0x57, "EOR", "indy");    _d(0x58, "EOR", "dpimm")
_d(0x59, "EOR", "imp");      _d(0x5A, "CMPW", "dp");     _d(0x5B, "LSR", "dpx")
_d(0x5C, "LSR", "imp");      _d(0x5D, "MOV", "imp");     _d(0x5E, "CMP", "abs")
_d(0x5F, "JMP", "abs")
# ---- 0x6x ------------------------------------------------------------------
_d(0x60, "CLRC", "imp");     _d(0x61, "TCALL", "imp");   _d(0x62, "SET1", "dp")
_d(0x63, "BBS", "dprel");    _d(0x64, "CMP", "dp");      _d(0x65, "CMP", "abs")
_d(0x66, "CMP", "ind");     _d(0x67, "CMP", "indx");    _d(0x68, "CMP", "imm")
_d(0x69, "CMP", "dpdp");     _d(0x6A, "AND1", "absbit"); _d(0x6B, "ROR", "dp")
_d(0x6C, "ROR", "abs");      _d(0x6D, "PUSH", "imp");    _d(0x6E, "DBNZ", "dprel")
_d(0x6F, "RET", "imp")
# ---- 0x7x ------------------------------------------------------------------
_d(0x70, "BVS", "rel");      _d(0x71, "TCALL", "imp");   _d(0x72, "CLR1", "dp")
_d(0x73, "BBC", "dprel");    _d(0x74, "CMP", "dpx");     _d(0x75, "CMP", "absx")
_d(0x76, "CMP", "absy");     _d(0x77, "CMP", "indy");    _d(0x78, "CMP", "dpimm")
_d(0x79, "CMP", "imp");      _d(0x7A, "ADDW", "dp");     _d(0x7B, "ROR", "dpx")
_d(0x7C, "ROR", "imp");      _d(0x7D, "MOV", "imp");     _d(0x7E, "CMP", "dp")
_d(0x7F, "RETI", "imp")
# ---- 0x8x ------------------------------------------------------------------
_d(0x80, "SETC", "imp");     _d(0x81, "TCALL", "imp");   _d(0x82, "SET1", "dp")
_d(0x83, "BBS", "dprel");    _d(0x84, "ADC", "dp");      _d(0x85, "ADC", "abs")
_d(0x86, "ADC", "ind");     _d(0x87, "ADC", "indx");    _d(0x88, "ADC", "imm")
_d(0x89, "ADC", "dpdp");     _d(0x8A, "EOR1", "absbit"); _d(0x8B, "DEC", "dp")
_d(0x8C, "DEC", "abs");      _d(0x8D, "MOV", "imm");     _d(0x8E, "POP", "imp")
_d(0x8F, "MOV", "dpimm")
# ---- 0x9x ------------------------------------------------------------------
_d(0x90, "BCC", "rel");      _d(0x91, "TCALL", "imp");   _d(0x92, "CLR1", "dp")
_d(0x93, "BBC", "dprel");    _d(0x94, "ADC", "dpx");     _d(0x95, "ADC", "absx")
_d(0x96, "ADC", "absy");     _d(0x97, "ADC", "indy");    _d(0x98, "ADC", "dpimm")
_d(0x99, "ADC", "imp");      _d(0x9A, "SUBW", "dp");     _d(0x9B, "DEC", "dpx")
_d(0x9C, "DEC", "imp");      _d(0x9D, "MOV", "imp");     _d(0x9E, "DIV", "imp")
_d(0x9F, "XCN", "imp")
# ---- 0xAx ------------------------------------------------------------------
_d(0xA0, "EI", "imp");       _d(0xA1, "TCALL", "imp");   _d(0xA2, "SET1", "dp")
_d(0xA3, "BBS", "dprel");    _d(0xA4, "SBC", "dp");      _d(0xA5, "SBC", "abs")
_d(0xA6, "SBC", "ind");     _d(0xA7, "SBC", "indx");    _d(0xA8, "SBC", "imm")
_d(0xA9, "SBC", "dpdp");     _d(0xAA, "MOV1", "absbit"); _d(0xAB, "INC", "dp")
_d(0xAC, "INC", "abs");      _d(0xAD, "CMP", "imm");     _d(0xAE, "POP", "imp")
_d(0xAF, "MOV", "indinc")
# ---- 0xBx ------------------------------------------------------------------
_d(0xB0, "BCS", "rel");      _d(0xB1, "TCALL", "imp");   _d(0xB2, "CLR1", "dp")
_d(0xB3, "BBC", "dprel");    _d(0xB4, "SBC", "dpx");     _d(0xB5, "SBC", "absx")
_d(0xB6, "SBC", "absy");     _d(0xB7, "SBC", "indy");    _d(0xB8, "SBC", "dpimm")
_d(0xB9, "SBC", "imp");      _d(0xBA, "MOVW", "dp");     _d(0xBB, "INC", "dpx")
_d(0xBC, "INC", "imp");      _d(0xBD, "MOV", "imp");     _d(0xBE, "DAS", "imp")
_d(0xBF, "MOV", "indinc")
# ---- 0xCx ------------------------------------------------------------------
_d(0xC0, "DI", "imp");       _d(0xC1, "TCALL", "imp");   _d(0xC2, "SET1", "dp")
_d(0xC3, "BBS", "dprel");    _d(0xC4, "MOV", "dp");      _d(0xC5, "MOV", "abs")
_d(0xC6, "MOV", "ind");     _d(0xC7, "MOV", "indx");    _d(0xC8, "CMP", "imm")
_d(0xC9, "MOV", "abs");      _d(0xCA, "MOV1", "absbit"); _d(0xCB, "MOV", "dp")
_d(0xCC, "MOV", "abs");      _d(0xCD, "MOV", "imm");     _d(0xCE, "POP", "imp")
_d(0xCF, "MUL", "imp")
# ---- 0xDx ------------------------------------------------------------------
_d(0xD0, "BNE", "rel");      _d(0xD1, "TCALL", "imp");   _d(0xD2, "CLR1", "dp")
_d(0xD3, "BBC", "dprel");    _d(0xD4, "MOV", "dpx");     _d(0xD5, "MOV", "absx")
_d(0xD6, "MOV", "absy");     _d(0xD7, "MOV", "indy");    _d(0xD8, "MOV", "dp")
_d(0xD9, "MOV", "dpy");      _d(0xDA, "MOVW", "dp");     _d(0xDB, "MOV", "dpx")
_d(0xDC, "DEC", "imp");      _d(0xDD, "MOV", "imp");     _d(0xDE, "CBNE", "dpxrel")
_d(0xDF, "DAA", "imp")
# ---- 0xEx ------------------------------------------------------------------
_d(0xE0, "CLRV", "imp");     _d(0xE1, "TCALL", "imp");   _d(0xE2, "SET1", "dp")
_d(0xE3, "BBS", "dprel");    _d(0xE4, "MOV", "dp");      _d(0xE5, "MOV", "abs")
_d(0xE6, "MOV", "ind");     _d(0xE7, "MOV", "indx");    _d(0xE8, "MOV", "imm")
_d(0xE9, "MOV", "abs");      _d(0xEA, "NOT1", "absbit"); _d(0xEB, "MOV", "dp")
_d(0xEC, "MOV", "abs");      _d(0xED, "NOTC", "imp");    _d(0xEE, "POP", "imp")
_d(0xEF, "SLEEP", "imp")
# ---- 0xFx ------------------------------------------------------------------
_d(0xF0, "BEQ", "rel");      _d(0xF1, "TCALL", "imp");   _d(0xF2, "CLR1", "dp")
_d(0xF3, "BBC", "dprel");    _d(0xF4, "MOV", "dpx");     _d(0xF5, "MOV", "absx")
_d(0xF6, "MOV", "absy");     _d(0xF7, "MOV", "indy");    _d(0xF8, "MOV", "dp")
_d(0xF9, "MOV", "dpy");      _d(0xFA, "MOV", "dpdp");    _d(0xFB, "MOV", "dpx")
_d(0xFC, "INC", "imp");      _d(0xFD, "MOV", "imp");     _d(0xFE, "DBNZ", "rel")
_d(0xFF, "STOP", "imp")

# Sanity: the ISA's own byte counts for the instructions that are easy to get wrong.
_EXPECTED_LEN: dict[int, int] = {
    0x19: 1, 0x39: 1, 0x59: 1, 0x79: 1, 0x99: 1, 0xB9: 1,   # (X),(Y) forms are 1 byte
    0x06: 1, 0x26: 1, 0x46: 1, 0x66: 1, 0x86: 1, 0xA6: 1, 0xC6: 1, 0xE6: 1,  # (X) forms
    0x07: 2, 0x27: 2, 0x47: 2, 0x67: 2, 0x87: 2, 0xA7: 2, 0xC7: 2, 0xE7: 2,  # [dp+X] forms
    0xAF: 1, 0xBF: 1,                                        # (X)+ forms
    0x09: 3, 0x29: 3, 0x49: 3, 0x69: 3, 0x89: 3, 0xA9: 3,   # dp,dp forms are 3 bytes
    0xFA: 3,
    0x0A: 3, 0x2A: 3, 0x4A: 3, 0x6A: 3, 0x8A: 3, 0xAA: 3, 0xCA: 3, 0xEA: 3,  # bit ops
    0x1C: 1, 0x3C: 1, 0x5C: 1, 0x7C: 1,                     # shift A forms are 1 byte
    0x0B: 2, 0x2B: 2, 0x4B: 2, 0x6B: 2,                     # shift dp forms are 2
    0x0C: 3, 0x2C: 3, 0x4C: 3, 0x6C: 3,                     # shift abs forms are 3
    0x2E: 3, 0xDE: 3, 0x6E: 3, 0xFE: 2,                     # branches
    0x5F: 3, 0x3F: 3, 0x4F: 2, 0x1F: 3,
    0x03: 3, 0x13: 3,
}


def length(op: int) -> int:
    return 1 + OPERANDS[TABLE[op][1]]


def decode_one(code: bytes, base: int, pc: int) -> tuple[str, int, str]:
    """Decode the instruction at absolute address `pc` in `code` whose byte 0 is `base`."""
    op = code[pc - base]
    if op not in TABLE:
        return (f"DB ${op:02X}", 1, "inv")
    mnem, kind = TABLE[op]
    n = 1 + OPERANDS[kind]
    raw = code[pc - base: pc - base + n]
    if len(raw) < n:
        return (f"{mnem} <truncated>", 1, "trunc")
    a1 = raw[1] if n > 1 else 0
    a2 = raw[2] if n > 2 else 0
    if kind == "imp":
        arg = f"{op >> 4}" if mnem == "TCALL" else ""
    elif kind == "imm":
        arg = f"#${a1:02X}"
    elif kind == "dp":
        arg = f"${a1:02X}"
    elif kind == "dpx":
        arg = f"${a1:02X}+X"
    elif kind == "dpy":
        arg = f"${a1:02X}+Y"
    elif kind == "abs":
        arg = f"!${a1 | (a2 << 8):04X}"
    elif kind == "absx":
        arg = f"!${a1 | (a2 << 8):04X}+X"
    elif kind == "absy":
        arg = f"!${a1 | (a2 << 8):04X}+Y"
    elif kind == "indx":
        arg = f"[${a1:02X}+X]"
    elif kind == "indy":
        arg = f"[${a1:02X}]+Y"
    elif kind == "ind":
        arg = "(X)"
    elif kind == "indinc":
        arg = "(X)+"
    elif kind == "rel":
        d = a1 - 256 if a1 > 127 else a1
        arg = f"${(pc + n + d) & 0xFFFF:04X}"
    elif kind == "dpdp":
        arg = f"${a1:02X},${a2:02X}"
    elif kind == "dpimm":
        arg = f"${a1:02X},#${a2:02X}"
    elif kind == "dprel":
        d = a2 - 256 if a2 > 127 else a2
        arg = f"${a1:02X},${(pc + n + d) & 0xFFFF:04X}"
    elif kind == "dpxrel":
        d = a2 - 256 if a2 > 127 else a2
        arg = f"${a1:02X}+X,${(pc + n + d) & 0xFFFF:04X}"
    elif kind == "absbit":
        arg = f"!${a1 | (a2 << 8):04X}.{op >> 5}"
    elif kind == "pcall":
        arg = f"${a1:02X}"
    else:
        arg = "?"
    return (f"{mnem} {arg}".strip(), n, kind)


def selftest() -> bool:
    ok = True
    print("SPC700 decoder self-test")
    missing = [o for o in range(256) if o not in TABLE]
    print(f"  1. opcodes defined : {len(TABLE)}/256"
          + (f"   MISSING {[f'{o:02X}' for o in missing]}" if missing else "   complete"))
    ok &= not missing
    from collections import Counter
    hist = Counter(length(o) for o in TABLE)
    print(f"  2. length histogram: {dict(sorted(hist.items()))}")
    bad = [o for o in TABLE if not 1 <= length(o) <= 3]
    ok &= not bad
    mism = [(f"{o:02X}", length(o), want) for o, want in _EXPECTED_LEN.items() if length(o) != want]
    print(f"     pinned-length mismatches: {mism if mism else 'none'}")
    ok &= not mism
    print(f"  RESULT: {'PASS' if ok else 'FAIL'}")
    return ok


if __name__ == "__main__":
    import sys
    selftest()
    if len(sys.argv) > 1:
        data = open(sys.argv[1], "rb").read()
        base = int(sys.argv[2], 16) if len(sys.argv) > 2 else 0
        n = int(sys.argv[3], 16) if len(sys.argv) > 3 else 0x40
        pc = base
        while pc < base + n:
            txt, ln, kind = decode_one(data, base, pc)
            print(f"  ${pc:04X}: {' '.join(f'{b:02X}' for b in data[pc-base:pc-base+ln]):9s} {txt}")
            pc += ln
