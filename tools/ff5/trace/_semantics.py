# ===========================================================================
# Instruction semantics
# ===========================================================================
#
# Shared routines invoked by the generated closures above. One entry point per family;
# addressing-mode work happens in _eff_addr, which is what charges the memory accesses
# that make up each instruction's cycle count.

def _eff_addr(cpu, mode):
    """Effective address for the regular addressing modes."""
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
    """Idle cycles: internal overhead inside an instruction, charged as CPU cycles."""
    if n:
        cpu.tick_cycles(n)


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
            cpu.write8(d, _alu(cpu, op, read(d), read(s)))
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
        if mode == M_NONE and ctx >= 4:          # INC A / DEC A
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
        elif mode == M_INDX or mode == M_IDXXA:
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
        cpu.write(addr, cpu.x if ctx == 1 else (cpu.y if ctx == 2 else cpu.a))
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
        _run_16(cpu, ctx)
        return

    if family == F_BIT:
        addr = cpu._fetch16()
        v = read(addr)
        bit = ctx & 0x0F
        cpu.write(addr, (v & ~(1 << bit)) if (ctx & 0x10) else (v | (1 << bit)))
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
        if ctx:                                  # DBNZ Y,rel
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
        cpu.cmp8(cpu.a, v)                       # equality test, per the ISA note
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


def _run_16(cpu, ctx):
    """The 16-bit dp operations. `cpu.pc` must be positioned at the operand byte.

    The operand address is resolved through _eff_addr so the PC advances exactly once
    per operand byte no matter which entry point ran the instruction. Fetching it here
    instead made the PC skip a byte, so a caller that had already fetched the address
    read the wrong word (ADDW $00FF + $0001 came out $0101 instead of $0100).
    """
    read = cpu.read
    if ctx == 2:                           # MOV dp,dp (16-bit copy)
        dst = cpu.dp + cpu._fetch()
        src = cpu.dp + cpu._fetch()
        lo = read(src)
        hi = read(src + 1)
        cpu.write8(dst, lo)
        cpu.write8(dst + 1, hi)
        return

    d = _eff_addr(cpu, M_DP)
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
        # C is the carry out of bit 15 of the 16-bit sum. Note the sum must NOT be
        # given an extra carry-in: `ya + value` is a full 16-bit addition, so the carry
        # out of bit 7 is already inside it. Adding lowCarry again double-counted it and
        # made $00FF + $0001 come out $0101.
        word = ya + value
        if word > 0xFFFF:
            ps |= C_FLAG
        r16 = word & 0xFFFF
        if (~(ya ^ value) & (ya ^ r16) & 0x8000):
            ps |= V_FLAG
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
        # Borrow from the low byte. The reference core writes this as
        # `l > 0xFF` on a uint32_t of a-lo, which is only true when a < lo; in Python
        # a-lo simply goes negative, so the condition has to be spelled out. Getting it
        # wrong made SUBW $0100-$0001 return $01FF instead of $00FF.
        borrow = 1 if cpu.a < lo else 0
        h = cpu.y - hi - borrow
        ps = cpu.ps & ~(C_FLAG | H_FLAG | V_FLAG)
        if h <= 0xFF:
            ps |= C_FLAG
        if not (((cpu.y & 0x0F) - (hi & 0x0F) - borrow) & 0x10):
            ps |= H_FLAG
        r16 = ((h & 0xFF) << 8) | ((cpu.a - lo) & 0xFF)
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
_PUSH_WHAT = {0x2D: "A", 0x4D: "X", 0x6D: "Y", 0x0D: "PSW",
              0xAE: "A", 0xCE: "X", 0xEE: "Y", 0x8E: "PSW"}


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
        text = "%s %s" % (mn, _PUSH_WHAT[op])
    elif op == 0x8F:
        # operand order follows the ENCODING: <dp address> then <immediate>. Spelled out
        # explicitly because a bare `$F1F0` left a careful reader concluding the driver
        # never writes $FA/$FB, when $024D/$0250 are exactly those writes.
        text = "%-10s dp $%02X,#$%02X" % (mn, raw[1], raw[2])
    elif op == 0xFA:
        text = "%-10s dp $%02X,dp $%02X" % (mn, raw[1], raw[2])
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
