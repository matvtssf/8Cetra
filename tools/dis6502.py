"""A small 6502 disassembler, enough to read an NES music engine out of a ROM.

    python tools/dis6502.py <rom.nes> <startCPU> <endCPU> [prgOffsetOfCpu8000Hex]

Addresses are CPU addresses in the $8000-$FFFF window of a bank; an iNES header is
skipped, and the fourth argument says which PRG file offset maps to CPU $8000 for
the bank you want (bank $0D of FF2 = 0x34000).

Linear sweep only: it does not follow flow, so bytes that are data are printed as
instructions and must be read as data. Start at a known instruction boundary - a
routine entry, or an instruction whose address you already know (e.g. a
length-table reference, B9/BD lo hi).

VALIDATED, not assumed: pointed at FF3 bank $36 CPU $826F with base 0x6C000 it
reproduces everything8215's annotated listing (`scratch/quantam/ff3j.asm`) byte for
byte and instruction for instruction. Repeat that check if the table is edited.

Worked example, FF2's engine (bank $0D, $9800-$9E0C; docs/37 §2.3.1):

    python tools/dis6502.py "FF123NES/Final Fantasy II (USA) (Proto).nes" 9971 9B10 34000
"""
import sys

IMP, ACC, IMM, ZP, ZPX, ZPY, IZX, IZY, ABS, ABX, ABY, IND, REL = range(13)

OPS = {}


def _row(opcodes, entries):
    for i, e in enumerate(entries):
        if e:
            OPS[opcodes[i]] = e


# Each row is one high nibble, 16 entries, None = undocumented/illegal.
_rows = [
    # 0x00
    [(0x00, "BRK", IMP), (0x01, "ORA", IZX), None, None, None, (0x05, "ORA", ZP),
     (0x06, "ASL", ZP), None, (0x08, "PHP", IMP), (0x09, "ORA", IMM), (0x0A, "ASL", ACC),
     None, None, (0x0D, "ORA", ABS), (0x0E, "ASL", ABS), None],
    # 0x10
    [(0x10, "BPL", REL), (0x11, "ORA", IZY), None, None, None, (0x15, "ORA", ZPX),
     (0x16, "ASL", ZPX), None, (0x18, "CLC", IMP), (0x19, "ORA", ABY), None, None, None,
     (0x1D, "ORA", ABX), (0x1E, "ASL", ABX), None],
    # 0x20
    [(0x20, "JSR", ABS), (0x21, "AND", IZX), None, None, (0x24, "BIT", ZP), (0x25, "AND", ZP),
     (0x26, "ROL", ZP), None, (0x28, "PLP", IMP), (0x29, "AND", IMM), (0x2A, "ROL", ACC),
     None, (0x2C, "BIT", ABS), (0x2D, "AND", ABS), (0x2E, "ROL", ABS), None],
    # 0x30
    [(0x30, "BMI", REL), (0x31, "AND", IZY), None, None, None, (0x35, "AND", ZPX),
     (0x36, "ROL", ZPX), None, (0x38, "SEC", IMP), (0x39, "AND", ABY), None, None, None,
     (0x3D, "AND", ABX), (0x3E, "ROL", ABX), None],
    # 0x40
    [(0x40, "RTI", IMP), (0x41, "EOR", IZX), None, None, None, (0x45, "EOR", ZP),
     (0x46, "LSR", ZP), None, (0x48, "PHA", IMP), (0x49, "EOR", IMM), (0x4A, "LSR", ACC),
     None, (0x4C, "JMP", ABS), (0x4D, "EOR", ABS), (0x4E, "LSR", ABS), None],
    # 0x50
    [(0x50, "BVC", REL), (0x51, "EOR", IZY), None, None, None, (0x55, "EOR", ZPX),
     (0x56, "LSR", ZPX), None, (0x58, "CLI", IMP), (0x59, "EOR", ABY), None, None, None,
     (0x5D, "EOR", ABX), (0x5E, "LSR", ABX), None],
    # 0x60
    [(0x60, "RTS", IMP), (0x61, "ADC", IZX), None, None, None, (0x65, "ADC", ZP),
     (0x66, "ROR", ZP), None, (0x68, "PLA", IMP), (0x69, "ADC", IMM), (0x6A, "ROR", ACC),
     None, (0x6C, "JMP", IND), (0x6D, "ADC", ABS), (0x6E, "ROR", ABS), None],
    # 0x70
    [(0x70, "BVS", REL), (0x71, "ADC", IZY), None, None, None, (0x75, "ADC", ZPX),
     (0x76, "ROR", ZPX), None, (0x78, "SEI", IMP), (0x79, "ADC", ABY), None, None, None,
     (0x7D, "ADC", ABX), (0x7E, "ROR", ABX), None],
    # 0x80
    [None, (0x81, "STA", IZX), None, None, (0x84, "STY", ZP), (0x85, "STA", ZP),
     (0x86, "STX", ZP), None, (0x88, "DEY", IMP), None, (0x8A, "TXA", IMP), None,
     (0x8C, "STY", ABS), (0x8D, "STA", ABS), (0x8E, "STX", ABS), None],
    # 0x90
    [(0x90, "BCC", REL), (0x91, "STA", IZY), None, None, (0x94, "STY", ZPX), (0x95, "STA", ZPX),
     (0x96, "STX", ZPY), None, (0x98, "TYA", IMP), (0x99, "STA", ABY), (0x9A, "TXS", IMP),
     None, None, (0x9D, "STA", ABX), None, None],
    # 0xA0
    [(0xA0, "LDY", IMM), (0xA1, "LDA", IZX), (0xA2, "LDX", IMM), None, (0xA4, "LDY", ZP),
     (0xA5, "LDA", ZP), (0xA6, "LDX", ZP), None, (0xA8, "TAY", IMP), (0xA9, "LDA", IMM),
     (0xAA, "TAX", IMP), None, (0xAC, "LDY", ABS), (0xAD, "LDA", ABS), (0xAE, "LDX", ABS), None],
    # 0xB0
    [(0xB0, "BCS", REL), (0xB1, "LDA", IZY), None, None, (0xB4, "LDY", ZPX), (0xB5, "LDA", ZPX),
     (0xB6, "LDX", ZPY), None, (0xB8, "CLV", IMP), (0xB9, "LDA", ABY), (0xBA, "TSX", IMP),
     None, (0xBC, "LDY", ABX), (0xBD, "LDA", ABX), (0xBE, "LDX", ABY), None],
    # 0xC0
    [(0xC0, "CPY", IMM), (0xC1, "CMP", IZX), None, None, (0xC4, "CPY", ZP), (0xC5, "CMP", ZP),
     (0xC6, "DEC", ZP), None, (0xC8, "INY", IMP), (0xC9, "CMP", IMM), (0xCA, "DEX", IMP),
     None, (0xCC, "CPY", ABS), (0xCD, "CMP", ABS), (0xCE, "DEC", ABS), None],
    # 0xD0
    [(0xD0, "BNE", REL), (0xD1, "CMP", IZY), None, None, None, (0xD5, "CMP", ZPX),
     (0xD6, "DEC", ZPX), None, (0xD8, "CLD", IMP), (0xD9, "CMP", ABY), None, None, None,
     (0xDD, "CMP", ABX), (0xDE, "DEC", ABX), None],
    # 0xE0
    [(0xE0, "CPX", IMM), (0xE1, "SBC", IZX), None, None, (0xE4, "CPX", ZP), (0xE5, "SBC", ZP),
     (0xE6, "INC", ZP), None, (0xE8, "INX", IMP), (0xE9, "SBC", IMM), (0xEA, "NOP", IMP),
     None, (0xEC, "CPX", ABS), (0xED, "SBC", ABS), (0xEE, "INC", ABS), None],
    # 0xF0
    [(0xF0, "BEQ", REL), (0xF1, "SBC", IZY), None, None, None, (0xF5, "SBC", ZPX),
     (0xF6, "INC", ZPX), None, (0xF8, "SED", IMP), (0xF9, "SBC", ABY), None, None, None,
     (0xFD, "SBC", ABX), (0xFE, "INC", ABX), None],
]
for hi, row in enumerate(_rows):
    for lo, e in enumerate(row):
        if e:
            opcode, mnem, mode = e
            OPS[opcode] = (mnem, mode)

LEN = {IMP: 1, ACC: 1, IMM: 2, ZP: 2, ZPX: 2, ZPY: 2, IZX: 2, IZY: 2,
       ABS: 3, ABX: 3, ABY: 3, IND: 3, REL: 2}


def fmt(mnem, mode, b, pc):
    if mode in (IMP, ACC):
        return mnem
    if mode == IMM:
        return f"{mnem} #${b[1]:02X}"
    if mode == ZP:
        return f"{mnem} ${b[1]:02X}"
    if mode == ZPX:
        return f"{mnem} ${b[1]:02X},X"
    if mode == ZPY:
        return f"{mnem} ${b[1]:02X},Y"
    if mode == IZX:
        return f"{mnem} (${b[1]:02X},X)"
    if mode == IZY:
        return f"{mnem} (${b[1]:02X}),Y"
    if mode == ABS:
        return f"{mnem} ${b[2]:02X}{b[1]:02X}"
    if mode == ABX:
        return f"{mnem} ${b[2]:02X}{b[1]:02X},X"
    if mode == ABY:
        return f"{mnem} ${b[2]:02X}{b[1]:02X},Y"
    if mode == IND:
        return f"{mnem} (${b[2]:02X}{b[1]:02X})"
    if mode == REL:
        off = b[1] - 256 if b[1] >= 128 else b[1]
        return f"{mnem} ${pc + 2 + off:04X}"
    return mnem


def main(rom_path, start, end, base):
    with open(rom_path, "rb") as fh:
        rom = fh.read()
    if rom[:4] == b"NES\x1a":
        rom = rom[16:]
    pc = start
    while pc < end:
        off = base + (pc - 0x8000)
        if off < 0 or off >= len(rom):
            break
        op = rom[off]
        e = OPS.get(op)
        if not e:
            print(f"${pc:04X}: {op:02X}          .byte ${op:02X}")
            pc += 1
            continue
        mnem, mode = e
        ln = LEN[mode]
        b = list(rom[off:off + ln])
        if len(b) < ln:
            break
        raw = " ".join(f"{x:02X}" for x in b)
        print(f"${pc:04X}: {raw:<9} {fmt(mnem, mode, b, pc)}")
        pc += ln


if __name__ == "__main__":
    # argv: rom startCPU endCPU [prgOffsetOfCpu8000Hex]
    main(sys.argv[1], int(sys.argv[2], 16), int(sys.argv[3], 16),
         int(sys.argv[4], 16) if len(sys.argv) > 4 else 0)
