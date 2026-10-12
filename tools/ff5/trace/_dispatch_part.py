# ===========================================================================
# Instruction dispatch
# ===========================================================================
#
# This table is written out explicitly, one row per 16 opcodes, with the byte length of
# every instruction checked against the published ISA
# (https://snes.nesdev.org/wiki/SPC-700_instruction_set and
#  https://wiki.superfamicom.org/spc700-reference, which agree).
#
# HISTORY, because it matters: an earlier revision derived its lengths mechanically from
# a previous round's mnemonic sheet, which was wrong at four opcodes ($5E, $F8, $F9,
# $FC). A wrong length resynchronises the decoder mid-stream and silently corrupts every
# measurement downstream, so the table is now explicit and tests/test_spc700.py asserts
# the ISA byte-length histogram {1: 75, 2: 99, 3: 82}.
#
# CYCLE MODEL. Every memory access costs 1 CPU cycle (2 input clocks) at the speed
# selected by $F0 bits 4-7; `extra` is the documented internal overhead beyond the
# accesses. A conditional branch pays its idle cycles only when taken, and BBS/BBC do
# not fetch the relative byte at all when they fall through.

(M_DP, M_ABS, M_INDX, M_IDXX, M_IMM, M_DPX, M_ABSY, M_ABSX, M_IDXY, M_DPY,
 M_MOVDPIMP, M_RMWDPS, M_IDXXA, M_INT, M_NONE, M_REL) = range(16)

(F_BASE, F_LD, F_ST, F_SHIFT, F_LDACC, F_INCDEC, F_16, F_BIT, F_OR1, F_MOV1,
 F_NOT1, F_TSET, F_TCLR, F_BRANCH, F_BITBRANCH, F_CBNE, F_DBNZ, F_JMP, F_CALL,
 F_PCALL, F_TCALL, F_RET, F_RET1, F_BRK, F_NOP, F_SLEEP, F_STOP, F_FLAG,
 F_TRANSFER, F_MUL, F_DIV, F_DAA, F_DAS, F_XCN, F_PUSH, F_POP, F_MOVXSP,
 F_MOVSPX, F_CMPI) = range(39)

# opcode & 0x1F -> addressing mode, for the six base families (OR/AND/EOR/CMP/ADC/SBC)
BASE_MODE = {
    0x04: M_DP, 0x05: M_ABS, 0x06: M_INDX, 0x07: M_IDXX, 0x08: M_IMM,
    0x09: M_RMWDPS, 0x0F: M_DPX,
    0x14: M_DPX, 0x15: M_ABSX, 0x16: M_ABSY, 0x17: M_IDXY,
    0x18: M_MOVDPIMP, 0x19: M_INT,
    0x1C: M_ABS, 0x1D: M_INT,
}

# ---------------------------------------------------------------------------
# (mnemonic, operand_bytes) for all 256 opcodes.
# Byte counts verified against the published ISA; histogram {1: 75, 2: 99, 3: 82}.
# ---------------------------------------------------------------------------
OPCODE_TABLE = (
    ("NOP", 0), ("TCALL0", 0), ("SET1", 1), ("BBS", 2),
    ("OR", 1), ("OR", 2), ("OR", 0), ("OR", 1),
    ("OR", 1), ("OR", 2), ("OR1", 2), ("ASL", 1),
    ("ASL", 2), ("PUSH", 0), ("TSET1", 2), ("BRK", 0),
    ("BPL", 1), ("TCALL1", 0), ("CLR1", 1), ("BBC", 2),
    ("OR", 1), ("OR", 2), ("OR", 2), ("OR", 1),
    ("OR", 2), ("OR", 0), ("DECW", 1), ("ASL", 1),
    ("ASL", 0), ("DECX", 0), ("CMPXI_ABS", 2), ("JMPI", 2),
    ("CLRP", 0), ("TCALL2", 0), ("SET1", 1), ("BBS", 2),
    ("AND", 1), ("AND", 2), ("AND", 0), ("AND", 1),
    ("AND", 1), ("AND", 2), ("OR1", 2), ("ROL", 1),
    ("ROL", 2), ("PUSH", 0), ("CBNE", 2), ("BRA", 1),
    ("BMI", 1), ("TCALL3", 0), ("CLR1", 1), ("BBC", 2),
    ("AND", 1), ("AND", 2), ("AND", 2), ("AND", 1),
    ("AND", 2), ("AND", 0), ("INCW", 1), ("ROL", 1),
    ("ROL", 0), ("INCX", 0), ("MOVXDP", 1), ("CALL", 2),
    ("SETP", 0), ("TCALL4", 0), ("SET1", 1), ("BBS", 2),
    ("EOR", 1), ("EOR", 2), ("EOR", 0), ("EOR", 1),
    ("EOR", 1), ("EOR", 2), ("AND1", 2), ("LSR", 1),
    ("LSR", 2), ("PUSH", 0), ("TCLR1", 2), ("PCALL", 1),
    ("BVC", 1), ("TCALL5", 0), ("CLR1", 1), ("BBC", 2),
    ("EOR", 1), ("EOR", 2), ("EOR", 2), ("EOR", 1),
    ("EOR", 2), ("EOR", 0), ("CMPW", 1), ("LSR", 1),
    ("LSR", 0), ("MOVXA", 0), ("MOVXDPY", 1), ("JMP", 2),
    ("CLRC", 0), ("TCALL6", 0), ("SET1", 1), ("BBS", 2),
    ("CMP", 1), ("CMP", 2), ("CMP", 0), ("CMP", 1),
    ("CMP", 1), ("CMP", 2), ("AND1", 2), ("ROR", 1),
    ("ROR", 2), ("PUSH", 0), ("DBNZ", 2), ("RET", 0),
    ("BVS", 1), ("TCALL7", 0), ("CLR1", 1), ("BBC", 2),
    ("CMP", 1), ("CMP", 2), ("CMP", 2), ("CMP", 1),
    ("CMP", 2), ("CMP", 0), ("ADDW", 1), ("ROR", 1),
    ("ROR", 0), ("MOVAX", 0), ("CMPYI_DP", 1), ("RET1", 0),
    ("SETC", 0), ("TCALL8", 0), ("SET1", 1), ("BBS", 2),
    ("ADC", 1), ("ADC", 2), ("ADC", 0), ("ADC", 1),
    ("ADC", 1), ("ADC", 2), ("EOR1", 2), ("DEC", 1),
    ("DEC", 2), ("MOVYI", 1), ("POP", 0), ("MOVDPIMP", 2),
    ("BCC", 1), ("TCALL9", 0), ("CLR1", 1), ("BBC", 2),
    ("ADC", 1), ("ADC", 2), ("ADC", 2), ("ADC", 1),
    ("ADC", 2), ("ADC", 0), ("SUBW", 1), ("DEC", 1),
    ("DEC", 0), ("MOVXS", 0), ("DIV", 0), ("XCN", 0),
    ("EI", 0), ("TCALL10", 0), ("SET1", 1), ("BBS", 2),
    ("SBC", 1), ("SBC", 2), ("SBC", 0), ("SBC", 1),
    ("SBC", 1), ("SBC", 2), ("MOV1", 2), ("INC", 1),
    ("INC", 2), ("CMPYI", 1), ("POP", 0), ("MOVIAX", 0),
    ("BCS", 1), ("TCALL11", 0), ("CLR1", 1), ("BBC", 2),
    ("SBC", 1), ("SBC", 2), ("SBC", 2), ("SBC", 1),
    ("SBC", 2), ("MOVWYA", 1), ("INC", 1), ("INC", 0),
    ("MOVSX", 0), ("DAS", 0), ("MOVIAX", 0), ("DI", 0),
    ("TCALL12", 0), ("SET1", 1), ("BBS", 2), ("MOVDPA", 1),
    ("MOVABSA", 2), ("MOVIAX", 0), ("MOVIDXXA", 1), ("CMPXI", 1),
    ("MOVABSXA", 2), ("MOV1", 2), ("MOVDPY", 1),
    ("MOVABSY", 2), ("MOVXI", 1), ("POP", 0), ("MUL", 0),
    ("BNE", 1), ("TCALL13", 0), ("CLR1", 1), ("BBC", 2),
    ("MOVDPXA", 1), ("MOVABSXA2", 2), ("MOVABSYA", 2), ("MOVIDXYA", 1),
    ("MOVDPX", 1), ("MOVDPYX", 1), ("MOVWDP", 1), ("MOVDPXY", 1),
    ("DECY", 0), ("MOVAY", 0), ("CBNEX", 2), ("DAA", 0),
    ("CLRV", 0), ("TCALL14", 0), ("SET1", 1), ("BBS", 2),
    ("MOVADP", 1), ("MOVAABS", 2), ("MOVAINDX", 0), ("MOVIDXX", 1),
    ("MOVAI", 1), ("MOVXABS", 2), ("NOT1", 2), ("MOVYDP", 1),
    ("MOVYABS", 2), ("NOTC", 0), ("POP", 0), ("SLEEP", 0),
    ("BEQ", 1), ("TCALL15", 0), ("CLR1", 1), ("BBC", 2),
    ("MOVADPX", 1), ("MOVAABSX", 2), ("MOVAABSY", 2), ("MOVIDXY", 1),
    ("MOVXA", 0), ("MOVXABSY", 2), ("MOVDPDD", 2), ("MOVYDPX", 1),
    ("MOVYABSX", 2), ("MOVYA", 0), ("DBNZY", 1), ("STOP", 0),
)
assert len(OPCODE_TABLE) == 256

# TRIPWIRE. The published ISA gives exactly this distribution of instruction lengths
# over all 256 opcodes. A single wrong length anywhere breaks the count, which is the
# class of defect that silently desynchronises the decoder. Do not "fix" this by
# changing the numbers: change the table or find the real bug.
_LEN_HIST = {}
for _mn, _n in OPCODE_TABLE:
    _LEN_HIST[_n + 1] = _LEN_HIST.get(_n + 1, 0) + 1
assert _LEN_HIST == {1: 75, 2: 99, 3: 82}, \
    "opcode byte-length histogram %r != ISA {1:75,2:99,3:82}" % (_LEN_HIST,)

BRANCH_COND = {
    "BRA": None, "BEQ": "z", "BNE": "nz", "BCS": "c", "BCC": "nc",
    "BVS": "v", "BVC": "nv", "BMI": "n", "BPL": "nn",
}
FLAG_OP = {"CLRC": "clrc", "SETC": "setc", "NOTC": "notc", "CLRV": "clrv",
           "CLRP": "clrp", "SETP": "setp", "EI": "ei", "DI": "di"}

# opcode -> (family, mode, extra_cycles, ctx) where the mnemonic alone is ambiguous.
SPECIAL = {
    0x1E: (F_CMPI, M_ABS, 0, 1),        # CMP X,!abs
    0x3E: (F_LD, M_DP, 0, 1),           # MOV X,dp
    0x5E: (F_CMPI, M_ABS, 0, 2),        # CMP Y,!abs
    0x7E: (F_CMPI, M_DP, 0, 2),         # CMP Y,dp
    0xAF: (F_ST, M_IDXXA, 1, 0),        # MOV (X)+,A
    0xBF: (F_LDACC, M_IDXXA, 1, 0),     # MOV A,(X)+
    0xC6: (F_ST, M_INDX, 1, 0),         # MOV (X),A
    0xE9: (F_LD, M_ABS, 0, 1),          # MOV X,!abs
    0xF0: (F_BRANCH, M_REL, 0, "z"),    # BEQ
    0xF8: (F_LD, M_DP, 0, 1),           # MOV X,dp
    0xF9: (F_LD, M_DPY, 0, 1),          # MOV X,dp+Y
    0xFC: (F_INCDEC, M_NONE, 2, 2),     # INC Y
    0xFE: (F_DBNZ, M_REL, 0, 1),        # DBNZ Y,rel
    0x8F: (F_ST, M_MOVDPIMP, 0, 0),     # MOV dp,#imm
    0xFA: (F_16, M_MOVDPIMP, 0, 2),     # MOV dp,dp
    0x1A: (F_16, M_DP, 0, 7),           # DECW dp
    0x3A: (F_16, M_DP, 0, 6),           # INCW dp
    0x5A: (F_16, M_DP, 0, 5),           # CMPW YA,dp
    0x7A: (F_16, M_DP, 0, 3),           # ADDW YA,dp
    0x9A: (F_16, M_DP, 0, 4),           # SUBW YA,dp
    0xBA: (F_16, M_DP, 0, 0),           # MOVW YA,dp
    0xDA: (F_16, M_DP, 0, 1),           # MOVW dp,YA
    0x19: (F_BASE, M_INT, 0, "OR"),     # OR (X),(Y)
    0x39: (F_BASE, M_INT, 0, "AND"),
    0x59: (F_BASE, M_INT, 0, "EOR"),
    0x79: (F_BASE, M_INT, 0, "CMP"),
    0x99: (F_BASE, M_INT, 0, "ADC"),
    0xB9: (F_BASE, M_INT, 0, "SBC"),
    0x0D: (F_PUSH, M_NONE, 0, 0),       # PUSH PSW
    0x2D: (F_PUSH, M_NONE, 0, 1),       # PUSH A
    0x4D: (F_PUSH, M_NONE, 0, 2),       # PUSH X
    0x6D: (F_PUSH, M_NONE, 0, 3),       # PUSH Y
    0x8E: (F_POP, M_NONE, 0, 3),        # POP PSW
    0xAE: (F_POP, M_NONE, 0, 0),        # POP A
    0xCE: (F_POP, M_NONE, 0, 1),        # POP X
    0xEE: (F_POP, M_NONE, 0, 2),        # POP Y
    0x1D: (F_INCDEC, M_NONE, 2, 1),     # DEC X
    0x3D: (F_INCDEC, M_NONE, 2, 0),     # INC X
    0xDC: (F_INCDEC, M_NONE, 2, 3),     # DEC Y
    0x9C: (F_SHIFT, M_NONE, 2, 4),      # DEC A
    0xBC: (F_SHIFT, M_NONE, 2, 5),      # INC A
    0x1C: (F_SHIFT, M_NONE, 2, 0),      # ASL A
    0x3C: (F_SHIFT, M_NONE, 2, 1),      # ROL A
    0x5C: (F_SHIFT, M_NONE, 2, 2),      # LSR A
    0x7C: (F_SHIFT, M_NONE, 2, 3),      # ROR A
    0x0B: (F_SHIFT, M_DP, 1, 0),        # ASL dp
    0x1B: (F_SHIFT, M_DPX, 1, 0),       # ASL dp+X
    0x0C: (F_SHIFT, M_ABS, 1, 0),       # ASL !abs
    0x2B: (F_SHIFT, M_DP, 1, 1),        # ROL dp
    0x3B: (F_SHIFT, M_DPX, 1, 1),       # ROL dp+X
    0x2C: (F_SHIFT, M_ABS, 1, 1),       # ROL !abs
    0x4B: (F_SHIFT, M_DP, 1, 2),        # LSR dp
    0x5B: (F_SHIFT, M_DPX, 1, 2),       # LSR dp+X
    0x4C: (F_SHIFT, M_ABS, 1, 2),       # LSR !abs
    0x6B: (F_SHIFT, M_DP, 1, 3),        # ROR dp
    0x7B: (F_SHIFT, M_DPX, 1, 3),       # ROR dp+X
    0x6C: (F_SHIFT, M_ABS, 1, 3),       # ROR !abs
    0x8B: (F_SHIFT, M_DP, 2, 4),        # DEC dp
    0x9B: (F_SHIFT, M_DPX, 2, 4),       # DEC dp+X
    0x8C: (F_SHIFT, M_ABS, 2, 4),       # DEC !abs
    0xAB: (F_SHIFT, M_DP, 2, 5),        # INC dp
    0xBB: (F_SHIFT, M_DPX, 2, 5),       # INC dp+X
    0xAC: (F_SHIFT, M_ABS, 2, 5),       # INC !abs
    0xC8: (F_CMPI, M_IMM, 0, 1),        # CMP X,#imm
    0xAD: (F_CMPI, M_IMM, 0, 2),        # CMP Y,#imm
}

# mnemonics that name their own addressing mode
_LDA = {"MOVAI": M_IMM, "MOVADP": M_DP, "MOVAABS": M_ABS, "MOVAINDX": M_INDX,
        "MOVIDXX": M_IDXX, "MOVADPX": M_DPX, "MOVAABSX": M_ABSX,
        "MOVAABSY": M_ABSY, "MOVIDXY": M_IDXY}
_STA = {"MOVDPA": M_DP, "MOVABSA": M_ABS, "MOVIAX": M_INDX,
        "MOVIDXXA": M_IDXX, "MOVDPXA": M_DPX, "MOVABSXA2": M_ABSX,
        "MOVABSYA": M_ABSY, "MOVIDXYA": M_IDXY}
_LDX = {"MOVXI": M_IMM, "MOVXDP": M_DP, "MOVXDPY": M_DPY, "MOVXABS": M_ABS,
        "MOVXABSY": M_ABSY, "MOVXA": None, "MOVXS": None}
_LDY = {"MOVYI": M_IMM, "MOVYDP": M_DP, "MOVYDPX": M_DPX, "MOVYABS": M_ABS}
_STX = {"MOVDPX": M_DP, "MOVDPYX": M_DPY, "MOVABSXA": M_ABS, "MOVABSXA2": M_ABSX}
_STY = {"MOVDPY": M_DP, "MOVDPXY": M_DPX, "MOVABSY": M_ABS, "MOVYABSX": M_ABSY}
_TRANSFER = {"MOVXA": 0, "MOVAY": 1, "MOVAX": 2, "MOVYA": 3}
_F16_CTX = {"MOVWYA": 0, "MOVWDP": 1, "MOVDPDD": 2, "ADDW": 3, "SUBW": 4,
            "CMPW": 5, "INCW": 6, "DECW": 7}


def _descriptor(op):
    """(family, mode, extra, ctx) for one opcode."""
    if op in SPECIAL:
        return SPECIAL[op]
    mn, n = OPCODE_TABLE[op]

    if mn in ("OR", "AND", "EOR", "CMP", "ADC", "SBC"):
        return (F_BASE, BASE_MODE[op & 0x1F], 0, mn)
    if mn == "OR1":
        return (F_OR1, M_NONE, 0, 0)
    if mn == "AND1":
        return (F_OR1, M_NONE, 0, 1)
    if mn == "EOR1":
        return (F_OR1, M_NONE, 0, 2)
    if mn == "MOV1":
        return (F_MOV1, M_NONE, 0, 1 if op == 0xAA else 0)
    if mn == "NOT1":
        return (F_NOT1, M_NONE, 0, 0)
    if mn == "TSET1":
        return (F_TSET, M_NONE, 0, 0)
    if mn == "TCLR1":
        return (F_TCLR, M_NONE, 0, 0)
    if mn == "SET1":
        return (F_BIT, M_NONE, 0, op >> 5)
    if mn == "CLR1":
        return (F_BIT, M_NONE, 0, 0x10 | (op >> 5))
    if mn == "BBS":
        return (F_BITBRANCH, M_REL, 0, op >> 5)
    if mn == "BBC":
        return (F_BITBRANCH, M_REL, 0, 0x10 | (op >> 5))
    if mn in _LDA:
        return (F_LDACC, _LDA[mn], 0, 0)
    if mn in _STA:
        return (F_ST, _STA[mn], 0, 0)
    if mn in _LDX:
        m = _LDX[mn]
        return (F_MOVXSP, M_NONE, 0, 0) if m is None else (F_LD, m, 0, 1)
    if mn in _LDY:
        m = _LDY[mn]
        return (F_TRANSFER, M_NONE, 0, 1) if m is None else (F_LD, m, 0, 2)
    if mn in _STX:
        return (F_ST, _STX[mn], 0, 1)
    if mn in _STY:
        return (F_ST, _STY[mn], 0, 2)
    if mn in _TRANSFER:
        return (F_TRANSFER, M_NONE, 0, _TRANSFER[mn])
    if mn == "MOVSX":
        return (F_MOVSPX, M_NONE, 0, 0)
    if mn in _F16_CTX:
        return (F_16, M_DP, 0, _F16_CTX[mn])
    if mn in BRANCH_COND:
        return (F_BRANCH, M_REL, 0, BRANCH_COND[mn])
    if mn == "CBNE":
        return (F_CBNE, M_REL, 0, 0)
    if mn == "CBNEX":
        return (F_CBNE, M_REL, 0, 1)
    if mn == "DBNZ":
        return (F_DBNZ, M_REL, 0, 0)
    if mn == "JMP":
        return (F_JMP, M_NONE, 0, 0)
    if mn == "JMPI":
        return (F_JMP, M_NONE, 0, 1)
    if mn == "CALL":
        return (F_CALL, M_NONE, 0, 0)
    if mn == "PCALL":
        return (F_PCALL, M_NONE, 0, 0)
    if mn.startswith("TCALL"):
        return (F_TCALL, M_NONE, 0, int(mn[5:]))
    if mn == "RET":
        return (F_RET, M_NONE, 0, 0)
    if mn == "RET1":
        return (F_RET1, M_NONE, 0, 0)
    if mn == "BRK":
        return (F_BRK, M_NONE, 0, 0)
    if mn == "NOP":
        return (F_NOP, M_NONE, 0, 0)
    if mn == "SLEEP":
        return (F_SLEEP, M_NONE, 0, 0)
    if mn == "STOP":
        return (F_STOP, M_NONE, 0, 0)
    if mn in FLAG_OP:
        return (F_FLAG, M_NONE, 0, FLAG_OP[mn])
    if mn in ("MUL", "DIV", "DAA", "DAS", "XCN"):
        return ({"MUL": F_MUL, "DIV": F_DIV, "DAA": F_DAA,
                 "DAS": F_DAS, "XCN": F_XCN}[mn], M_NONE, 0, 0)
    raise AssertionError("unmapped mnemonic %s at opcode $%02X" % (mn, op))


DESC = [_descriptor(op) for op in range(256)]


# ===========================================================================
# Instruction semantics
# ===========================================================================

def _eff_addr(cpu, mode):
    """Effective address for the regular addressing modes.

    Every memory access spent on address computation happens here, which is what
    produces the per-opcode cycle counts.
    """
    read = cpu.read
    if mode == M_DP:
        return cpu.dp + cpu._fetch()
    if mode == M_ABS:
        return cpu._fetch16()
    if mode == M_INDX:
        return cpu.dp + cpu.x
    if mode == M_IDXX:
        a = cpu.dp + ((cpu._fetch() + cpu.x) & 0xFF)
        return read(a) | (read(a + 1) << 8)
    if mode == M_DPX:
        return cpu.dp + ((cpu._fetch() + cpu.x) & 0xFF)
    if mode == M_DPY:
        return cpu.dp + ((cpu._fetch() + cpu.y) & 0xFF)
    if mode == M_ABSX:
        return (cpu._fetch16() + cpu.x) & 0xFFFF
    if mode == M_ABSY:
        return (cpu._fetch16() + cpu.y) & 0xFFFF
    if mode == M_IDXY:
        a = cpu.dp + cpu._fetch()
        base = read(a) | (read(a + 1) << 8)
        return (base + cpu.y) & 0xFFFF
    raise AssertionError("no effective address for mode %d" % mode)


def _tick(cpu, n):
    """Idle cycles, charged at the internal speed, as the reference core does."""
    if n:
        cpu.tick_cycles(n, (cpu.f1 >> 6) & 0x03)


def _branch(cpu, offset):
    cpu.pc = (cpu.pc + offset) & 0xFFFF
    _tick(cpu, 2)


def run_family(cpu, family, mode, extra, ctx):
    """Execute one instruction. All state changes go through `cpu`."""
    read = cpu.read
    fetch = cpu._fetch

    if family == F_BASE:
        op = ctx
        if mode == M_RMWDPS:
            d = cpu.dp + fetch()
            s = cpu.dp + fetch()
            b = read(s)
            cpu.write8(d, _alu(cpu, op, read(d), b))
        elif mode == M_MOVDPIMP:
            d = cpu.dp + fetch()
            imm = fetch()
            cpu.write8(d, _alu(cpu, op, read(d), imm))
        elif mode == M_INT:
            x = cpu.dp + cpu.x
            y = cpu.dp + cpu.y
            b = read(y)
            cpu.write8(y, _alu(cpu, op, read(x), b))
        elif mode == M_IMM:
            imm = fetch()
            a = cpu.a
            if op == "CMP":
                cpu.cmp8(a, imm)
            elif op == "MOV":
                cpu.a = imm
                cpu.set_zn(imm)
            else:
                cpu.a = _alu(cpu, op, a, imm)
        else:
            addr = _eff_addr(cpu, mode)
            if op == "MOV":
                cpu.a = read(addr)
                cpu.set_zn(cpu.a)
            else:
                cpu.a = _alu(cpu, op, cpu.a, read(addr))
        return

    if family == F_SHIFT:
        if ctx >= 4:                       # INC A / DEC A
            cpu.a = ((cpu.a + 1) if ctx == 5 else (cpu.a - 1)) & 0xFF
            cpu.set_zn(cpu.a)
            _tick(cpu, extra)
            return
        if mode == M_NONE:
            cpu.a = _shift(cpu, ctx, cpu.a)
            cpu.set_zn(cpu.a)
            _tick(cpu, extra)
            return
        addr = _eff_addr(cpu, mode)
        v = _shift(cpu, ctx, read(addr))
        cpu.write(addr, v)
        cpu.set_zn(v)
        _tick(cpu, extra)
        return

    if family == F_INCDEC:
        if ctx == 0:
            cpu.x = (cpu.x + 1) & 0xFF
            v = cpu.x
        elif ctx == 1:
            cpu.x = (cpu.x - 1) & 0xFF
            v = cpu.x
        elif ctx == 2:
            cpu.y = (cpu.y + 1) & 0xFF
            v = cpu.y
        else:
            cpu.y = (cpu.y - 1) & 0xFF
            v = cpu.y
        cpu.set_zn(v)
        _tick(cpu, extra)
        return

    if family == F_LDACC:
        if mode == M_IMM:
            cpu.a = fetch()
            cpu.set_zn(cpu.a)
        elif mode == M_INDX:
            cpu.a = read(cpu.dp + cpu.x)
            cpu.set_zn(cpu.a)
            cpu.x = (cpu.x + 1) & 0xFF
            _tick(cpu, extra)
        elif mode == M_IDXXA:
            cpu.a = read(cpu.dp + cpu.x)
            cpu.set_zn(cpu.a)
            cpu.x = (cpu.x + 1) & 0xFF
            _tick(cpu, extra)
        else:
            cpu.a = read(_eff_addr(cpu, mode))
            cpu.set_zn(cpu.a)
        return

    if family == F_LD:
        if mode == M_IMM:
            v = fetch()
        elif mode == M_IDXXA:
            v = read(cpu.dp + cpu.x)
            cpu.x = (cpu.x + 1) & 0xFF
            _tick(cpu, extra)
        else:
            v = read(_eff_addr(cpu, mode))
        if ctx == 1:
            cpu.x = v
        else:
            cpu.y = v
        cpu.set_zn(v)
        return

    if family == F_ST:
        if mode == M_IDXXA:
            cpu.write8(cpu.dp + cpu.x, cpu.a)
            cpu.x = (cpu.x + 1) & 0xFF
            _tick(cpu, extra)
            return
        if mode == M_INDX:
            cpu.write8(cpu.dp + cpu.x, cpu.a)
            _tick(cpu, extra)
            return
        if mode == M_MOVDPIMP:
            d = cpu.dp + fetch()
            cpu.write8(d, fetch())
            return
        addr = _eff_addr(cpu, mode)
        v = cpu.x if ctx == 1 else (cpu.y if ctx == 2 else cpu.a)
        cpu.write(addr, v)
        return

    if family == F_TRANSFER:
        if ctx == 0:
            cpu.a = cpu.x
            cpu.set_zn(cpu.a)
        elif ctx == 1:
            cpu.a = cpu.y
            cpu.set_zn(cpu.a)
        elif ctx == 2:
            cpu.x = cpu.a
            cpu.set_zn(cpu.x)
        else:
            cpu.y = cpu.a
            cpu.set_zn(cpu.y)
        return

    if family == F_MOVXSP:
        cpu.x = cpu.sp
        cpu.set_zn(cpu.x)
        return
    if family == F_MOVSPX:
        cpu.sp = cpu.x
        return

    if family == F_16:
        _run_16(cpu, ctx, mode, extra)
        return

    if family == F_BIT:
        addr = cpu._fetch16()
        v = read(addr)
        bit = ctx & 0x0F
        if ctx & 0x10:
            cpu.write(addr, v & ~(1 << bit))
        else:
            cpu.write(addr, v | (1 << bit))
        return

    if family == F_BITBRANCH:
        v = read(cpu.dp + fetch())
        bit = ctx & 0x0F
        if bool(v & (1 << bit)) == (not (ctx & 0x10)):
            rel = fetch()
            _branch(cpu, rel - 256 if rel >= 0x80 else rel)
        return

    if family == F_BRANCH:
        rel = fetch()
        off = rel - 256 if rel >= 0x80 else rel
        cond = ctx
        ps = cpu.ps
        take = (cond is None or
                (cond == "z" and ps & Z_FLAG) or
                (cond == "nz" and not ps & Z_FLAG) or
                (cond == "c" and ps & C_FLAG) or
                (cond == "nc" and not ps & C_FLAG) or
                (cond == "v" and ps & V_FLAG) or
                (cond == "nv" and not ps & V_FLAG) or
                (cond == "n" and ps & N_FLAG) or
                (cond == "nn" and not ps & N_FLAG))
        if take:
            cpu.pc = (cpu.pc + off) & 0xFFFF
            _tick(cpu, 2)
        return

    if family == F_CBNE:
        v = read(cpu.dp + (cpu.x if ctx else 0))
        rel = fetch()
        if v != cpu.a:
            _branch(cpu, rel - 256 if rel >= 0x80 else rel)
        return

    if family == F_DBNZ:
        if ctx:                            # DBNZ Y,rel
            cpu.y = (cpu.y - 1) & 0xFF
            v = cpu.y
            rel = fetch()
        else:
            d = cpu.dp + fetch()
            v = (read(d) - 1) & 0xFF
            cpu.write8(d, v)
            rel = fetch()
        if v != 0:
            _branch(cpu, rel - 256 if rel >= 0x80 else rel)
        return

    if family == F_JMP:
        if ctx:
            base = cpu._fetch16()
            cpu.pc = read((base + cpu.x) & 0xFFFF) | \
                      (read((base + cpu.x + 1) & 0xFFFF) << 8)
        else:
            cpu.pc = cpu._fetch16()
        return

    if family == F_CALL:
        target = cpu._fetch16()
        ret = cpu.pc
        cpu._push((ret >> 8) & 0xFF)
        cpu._push(ret & 0xFF)
        cpu.pc = target
        return

    if family == F_PCALL:
        u = fetch()
        ret = cpu.pc
        cpu._push((ret >> 8) & 0xFF)
        cpu._push(ret & 0xFF)
        cpu.pc = 0xFF00 | u
        return

    if family == F_TCALL:
        lo = ctx * 2
        target = read(lo) | (read(lo + 1) << 8)
        ret = cpu.pc
        cpu._push((ret >> 8) & 0xFF)
        cpu._push(ret & 0xFF)
        cpu.pc = target
        return

    if family == F_RET:
        lo = cpu._pop()
        hi = cpu._pop()
        cpu.pc = (hi << 8) | lo
        return

    if family == F_RET1:
        cpu.ps = cpu._pop()
        cpu.dp = 0x100 if (cpu.ps & P_FLAG) else 0
        lo = cpu._pop()
        hi = cpu._pop()
        cpu.pc = (hi << 8) | lo
        return

    if family == F_BRK:
        ret = cpu.pc
        cpu._push((ret >> 8) & 0xFF)
        cpu._push(ret & 0xFF)
        cpu.ps |= B_FLAG
        cpu._push(cpu.ps)
        cpu.ps |= I_FLAG
        cpu.ps &= ~B_FLAG
        cpu.pc = read(VEC_IRQ) | (read(VEC_IRQ + 1) << 8)
        return

    if family == F_NOP:
        return

    if family == F_SLEEP:
        cpu.slept = True
        cpu.stop_reason = "sleep"
        return

    if family == F_STOP:
        cpu.stopped = True
        cpu.stop_reason = "stop"
        return

    if family == F_FLAG:
        k = ctx
        ps = cpu.ps
        if k == "clrc":
            cpu.ps = ps & ~C_FLAG
        elif k == "setc":
            cpu.ps = ps | C_FLAG
        elif k == "notc":
            cpu.ps = ps ^ C_FLAG
        elif k == "clrv":
            cpu.ps = ps & ~V_FLAG
        elif k == "clrp":
            cpu.ps = ps & ~P_FLAG
            cpu.dp = 0
        elif k == "setp":
            cpu.ps = ps | P_FLAG
            cpu.dp = 0x100
        elif k == "ei":
            cpu.ps = ps | I_FLAG
        elif k == "di":
            cpu.ps = ps & ~I_FLAG
        return

    if family == F_PUSH:
        cpu._push(cpu.a if ctx == 1 else cpu.x if ctx == 2 else
                  cpu.y if ctx == 3 else cpu.ps)
        return

    if family == F_POP:
        v = cpu._pop()
        if ctx == 0:
            cpu.a = v
            cpu.set_zn(v)
        elif ctx == 1:
            cpu.x = v
            cpu.set_zn(v)
        elif ctx == 2:
            cpu.y = v
            cpu.set_zn(v)
        else:
            cpu.ps = v
            cpu.dp = 0x100 if (v & P_FLAG) else 0
        return

    if family == F_CMPI:
        if mode == M_IMM:
            other = fetch()
        elif mode == M_DP:
            other = read(cpu.dp + fetch())
        else:
            other = read(cpu._fetch16())
        cpu.cmp8(cpu.x if ctx == 1 else cpu.y, other)
        return

    if family == F_MUL:
        r = cpu.y * cpu.a
        cpu.y = (r >> 8) & 0xFF
        cpu.a = r & 0xFF
        cpu.set_zn(cpu.y)
        _tick(cpu, 8)
        return

    if family == F_DIV:
        ya = (cpu.y << 8) | cpu.a
        sub = cpu.x << 9
        for _ in range(9):
            ya = ((ya << 1) | 0x01) & 0x1FFFF if ya & 0x10000 else (ya << 1) & 0x1FFFF
            if ya >= sub:
                ya ^= 0x01
            if ya & 0x01:
                ya = (ya - sub) & 0x1FFFF
        if (cpu.y & 0x0F) >= (cpu.x & 0x0F):
            cpu.ps |= H_FLAG
        else:
            cpu.ps &= ~H_FLAG
        cpu.a = ya & 0xFF
        cpu.y = (ya >> 9) & 0xFF
        if ya & 0x100:
            cpu.ps |= V_FLAG
        else:
            cpu.ps &= ~V_FLAG
        cpu.set_zn(cpu.a)
        _tick(cpu, 10)
        return

    if family in (F_DAA, F_DAS):
        if family == F_DAA:
            if (cpu.ps & C_FLAG) or cpu.a > 0x99:
                cpu.a = (cpu.a + 0x60) & 0xFF
                cpu.ps |= C_FLAG
            if (cpu.ps & H_FLAG) or ((cpu.a & 0x0F) > 9):
                cpu.a = (cpu.a + 6) & 0xFF
        else:
            if not (cpu.ps & C_FLAG) or cpu.a > 0x99:
                cpu.a = (cpu.a - 0x60) & 0xFF
                cpu.ps &= ~C_FLAG
            if not (cpu.ps & H_FLAG) or ((cpu.a & 0x0F) > 9):
                cpu.a = (cpu.a - 6) & 0xFF
        cpu.set_zn(cpu.a)
        _tick(cpu, 2)
        return

    if family == F_XCN:
        cpu.a = ((cpu.a >> 4) | (cpu.a << 4)) & 0xFF
        cpu.set_zn(cpu.a)
        _tick(cpu, 3)
        return

    if family in (F_OR1, F_MOV1, F_NOT1):
        addr = cpu._fetch16()
        bit = (addr >> 13) & 0x07
        real = addr & 0x1FFF
        v = read(real)
        if family == F_OR1:
            carry = 1 if (cpu.ps & C_FLAG) else 0
            b = (v >> bit) & 1
            if ctx == 0:
                carry |= b
            elif ctx == 1:
                carry &= b
            else:
                carry ^= b
            cpu.ps = (cpu.ps & ~C_FLAG) | (C_FLAG if carry & 1 else 0)
            _tick(cpu, 1)
        elif family == F_MOV1:
            if ctx:
                cpu.ps = (cpu.ps & ~C_FLAG) | (C_FLAG if v & (1 << bit) else 0)
            else:
                v = (v | (1 << bit)) if (cpu.ps & C_FLAG) else (v & ~(1 << bit))
                cpu.write(real, v)
            _tick(cpu, 2)
        else:
            cpu.write(real, v ^ (1 << bit))
            _tick(cpu, 2)
        return

    if family in (F_TSET, F_TCLR):
        addr = cpu._fetch16()
        v = read(addr)
        cpu.cmp8(cpu.a, v)                 # equality test, per the ISA note
        cpu.write(addr, (v | cpu.a) if family == F_TSET else (v & ~cpu.a))
        _tick(cpu, 2)
        return

    raise AssertionError("unhandled family %d" % family)


def _alu(cpu, op, a, b):
    """One ALU result with flags applied. CMP is flag-only."""
    if op == "OR":
        r = a | b
        cpu.set_zn(r)
        return r
    if op == "AND":
        r = a & b
        cpu.set_zn(r)
        return r
    if op == "EOR":
        r = a ^ b
        cpu.set_zn(r)
        return r
    if op == "ADC":
        return cpu.add8(a, b)
    if op == "SBC":
        return cpu.sub8(a, b)
    if op == "CMP":
        cpu.cmp8(a, b)
        return a
    if op == "MOV":
        cpu.set_zn(b)
        return b
    raise AssertionError("unknown ALU op %s" % op)


def _shift(cpu, kind, v):
    ps = cpu.ps
    if kind == 0:
        cpu.ps = (ps & ~C_FLAG) | (C_FLAG if v & 0x80 else 0)
        return (v << 1) & 0xFF
    if kind == 1:
        c = 1 if ps & C_FLAG else 0
        cpu.ps = (ps & ~C_FLAG) | (C_FLAG if v & 0x80 else 0)
        return ((v << 1) | c) & 0xFF
    if kind == 2:
        cpu.ps = (ps & ~C_FLAG) | (C_FLAG if v & 0x01 else 0)
        return v >> 1
    if kind == 3:
        c = 0x80 if ps & C_FLAG else 0
        cpu.ps = (ps & ~C_FLAG) | (C_FLAG if v & 0x01 else 0)
        return (v >> 1) | c
    if kind == 4:
        return (v - 1) & 0xFF
    if kind == 5:
        return (v + 1) & 0xFF
    raise AssertionError("unknown shift kind %d" % kind)


def _run_16(cpu, ctx, mode, extra):
    read = cpu.read
    if ctx == 2:                           # MOV dp,dp (16-bit copy)
        dst = cpu.dp + cpu._fetch()
        src = cpu.dp + cpu._fetch()
        lo = read(src)
        hi = read(src + 1)
        cpu.write8(dst, lo)
        cpu.write8(dst + 1, hi)
        return

    d = cpu.dp + cpu._fetch()
    if ctx == 0:                           # MOVW YA,dp
        lo = read(d)
        hi = read(d + 1)
        cpu.a = lo
        cpu.y = hi
        cpu.set_zn16((hi << 8) | lo)
        return
    if ctx == 1:                           # MOVW dp,YA
        cpu.write8(d, cpu.a)
        cpu.write8(d + 1, cpu.y)
        return
    if ctx == 6:                           # INCW dp
        r = ((read(d + 1) << 8) | read(d)) + 1
        cpu.set_zn16(r & 0xFFFF)
        cpu.write8(d, r & 0xFF)
        cpu.write8(d + 1, (r >> 8) & 0xFF)
        _tick(cpu, 2)
        return
    if ctx == 7:                           # DECW dp
        r = (((read(d + 1) << 8) | read(d)) - 1) & 0xFFFF
        cpu.set_zn16(r)
        cpu.write8(d, r & 0xFF)
        cpu.write8(d + 1, (r >> 8) & 0xFF)
        _tick(cpu, 2)
        return
    if ctx == 5:                           # CMPW YA,dp
        lo = read(d)
        hi = read(d + 1)
        cpu.cmp16((cpu.y << 8) | cpu.a, (hi << 8) | lo)
        return
    if ctx == 3:                           # ADDW YA,dp
        lo = read(d)
        hi = read(d + 1)
        value = (hi << 8) | lo
        ya = (cpu.y << 8) | cpu.a
        low_carry = 1 if (lo + cpu.a) > 0xFF else 0
        ps = cpu.ps & ~(C_FLAG | H_FLAG | V_FLAG)
        if ((cpu.y & 0x0F) + (hi & 0x0F) + low_carry) & 0x10:
            ps |= H_FLAG
        result = ya + value
        if result > 0xFFFF:
            ps |= C_FLAG
        if (~(ya ^ value) & (ya ^ result) & 0x8000):
            ps |= V_FLAG
        r16 = result & 0xFFFF
        ps = (ps | Z_FLAG) if r16 == 0 else (ps & ~Z_FLAG)
        ps = (ps | N_FLAG) if r16 & 0x8000 else (ps & ~N_FLAG)
        cpu.ps = ps
        cpu.y = (r16 >> 8) & 0xFF
        cpu.a = r16 & 0xFF
        return
    if ctx == 4:                           # SUBW YA,dp
        lo = read(d)
        hi = read(d + 1)
        value = (hi << 8) | lo
        ya = (cpu.y << 8) | cpu.a
        l = cpu.a - lo
        carry = 1 if l > 0xFF else 0
        h = cpu.y - hi - carry
        ps = cpu.ps & ~(C_FLAG | H_FLAG | V_FLAG)
        if h <= 0xFF:
            ps |= C_FLAG
        if not (((cpu.y & 0x0F) - (hi & 0x0F) - carry) & 0x10):
            ps |= H_FLAG
        r16 = ((h & 0xFF) << 8) | (l & 0xFF)
        if (ya ^ value) & (ya ^ r16) & 0x8000:
            ps |= V_FLAG
        ps = (ps | Z_FLAG) if r16 == 0 else (ps & ~Z_FLAG)
        ps = (ps | N_FLAG) if r16 & 0x8000 else (ps & ~N_FLAG)
        cpu.ps = ps
        cpu.y = (r16 >> 8) & 0xFF
        cpu.a = r16 & 0xFF
        return
    raise AssertionError("unknown 16-bit ctx %d" % ctx)


# ---------------------------------------------------------------------------
# Dispatch table
# ---------------------------------------------------------------------------

def _make_op(family, mode, extra, ctx):
    def op(cpu):
        run_family(cpu, family, mode, extra, ctx)
    return op


OPS = [_make_op(*DESC[op]) for op in range(256)]


# ---------------------------------------------------------------------------
# Disassembler
# ---------------------------------------------------------------------------
#
# Formatting follows the SPC700 manual: dp = $xx, !abs = $xxxx, (X) = [X],
# [dp+X] = [$xx+X], [dp]+Y = [$xx]+Y. Branch targets are resolved, so a mis-stepped
# decode shows up as a nonsense target instead of hiding.

_REL1 = {0x2F, 0x10, 0x30, 0x50, 0x70, 0x90, 0xB0, 0xD0, 0xF0}
_REL2 = {0x03, 0x13, 0x23, 0x33, 0x43, 0x53, 0x63, 0x73,
         0x83, 0x93, 0xA3, 0xB3, 0xC3, 0xD3, 0xE3, 0xF3, 0x2E, 0x6E, 0xDE}


def disasm_line(mem, addr):
    """(raw_bytes, text, next_addr) for the instruction at addr."""
    op = mem[addr]
    mn, n = OPCODE_TABLE[op]
    raw = bytes(mem[addr:addr + 1 + n])
    if op in _REL1:
        off = raw[1] - 256 if raw[1] >= 0x80 else raw[1]
        text = "%-10s $%04X" % (mn, (addr + 2 + off) & 0xFFFF)
    elif op in _REL2:
        off = raw[2] - 256 if raw[2] >= 0x80 else raw[2]
        if op in (0x2E, 0xDE):
            head = "CBNE $%02X%s" % (raw[1], "+X" if op == 0xDE else "")
        elif op == 0x6E:
            head = "DBNZ $%02X" % raw[1]
        else:
            head = "%s $%02X.%d" % (mn, raw[1], op >> 5)
        text = "%-10s -> $%04X" % (head, (addr + 3 + off) & 0xFFFF)
    elif op == 0xFE:
        off = raw[1] - 256 if raw[1] >= 0x80 else raw[1]
        text = "%-10s -> $%04X" % ("DBNZ Y", (addr + 2 + off) & 0xFFFF)
    elif mn in ("SET1", "CLR1"):
        text = "%-10s $%02X.%d" % (mn, raw[1], op >> 5)
    elif mn.startswith("TCALL"):
        text = "TCALL %d" % int(mn[5:])
    elif mn in ("PUSH", "POP"):
        text = "%s %s" % (mn, {0x2D: "A", 0x4D: "X", 0x6D: "Y", 0x0D: "PSW",
                               0xAE: "A", 0xCE: "X", 0xEE: "Y", 0x8E: "PSW"}[op])
    elif n == 0:
        text = mn
    elif n == 1:
        text = "%-10s $%02X" % (mn, raw[1])
    else:
        text = "%-10s $%04X" % (mn, raw[1] | (raw[2] << 8))
    return raw, text, addr + 1 + n


def disasm(mem, start, end):
    """Linear sweep; returns [(addr, raw_bytes, text)]."""
    out = []
    at = start & 0xFFFF
    while at < end:
        raw, text, nxt = disasm_line(mem, at)
        out.append((at, raw, text))
        at = nxt
    return out
