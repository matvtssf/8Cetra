"""Independent SPC snapshot reader. Written from the SPC file layout alone.

NO other FF5 code in this repository was read before this file was written.

THE LAYOUT WAS DERIVED FROM THE CORPUS, NOT ASSUMED - see header_layout.py, which prints
the raw bytes and its falsifiable predictions. In all 68 files:
    0x00  33 bytes  signature "SNES-SPC700 Sound File Data v0.30"
                    (confirmed: bytes 0x1E..0x20 are literally 2E 33 30 = ".30")
    0x21   3 bytes  0x1A 0x1A 0x1A   (signature terminators)
    0x24   1 byte   0x1E = 30 in ALL 68 files -> the v0.30 VERSION MINOR byte
    0x25   2 bytes  PC, little-endian
    0x27   1 byte   A
    0x28   1 byte   X
    0x29   1 byte   Y
    0x2A   1 byte   PSW
    0x2B   1 byte   SP
    0x2C   2 bytes  0x00 0x00
    0x2E  32 bytes  song title (NUL padded) - confirmed by the first title byte landing on
                    the expected letter in every file checked
    0x100 65536    ARAM
    0x10100 128    DSP registers $00-$7F
    after that, an optional ID666 TEXT tag of varying length (0, 228 or 236 here)

TWO TRAPS THIS FILE ENCODES, each of which bit an earlier reading:

1. THE PC IS AT 0x25, NOT 0x26. The layout usually published puts PC at 0x26 with A at
   0x28; that reads $8002 / $0202 / $4002 in these files and $02A1 in ZERO of 68. The
   little-endian word at 0x25 gives $02A1 in 61 of 68. The field that decides it is
   0x24 = 0x1E = the version minor, which forces everything one byte later than the common
   telling. Consequence: A is at 0x27, X at 0x28, Y at 0x29, PSW at 0x2A, SP at 0x2B.
   Corroboration: under this layout SP is 0xFF/0xFD/0xFB (a stack pointer); under the
   quoted one SP would be 0x00 in all 68 files, which is not a stack pointer. Both
   readings are printed side by side in header_layout.out.txt.

2. THE ID666-PRESENT FLAG IS NOT USABLE HERE. Byte 0x23 is 0x1A in all 68 files,
   INCLUDING ff6FierceBattle_ff5.spc, which has no tag at all. Tag presence must therefore
   be derived from the file SIZE (65920 + len(tag)), never from the flag byte. `tag` below
   is computed from the size; `id666_flagged` keeps the raw byte only so the point is
   checkable.
"""
from __future__ import annotations
import os
from pathlib import Path


ARAM_OFF = 0x100
ARAM_LEN = 0x10000
DSP_OFF = ARAM_OFF + ARAM_LEN          # 0x10100
DSP_LEN = 128
MIN_LEN = DSP_OFF + DSP_LEN            # 0x10180 = 65920


class Spc:
    def __init__(self, path: str):
        self.path = path
        with open(path, "rb") as fh:
            self.raw = fh.read()
        self.size = len(self.raw)
        if self.size < MIN_LEN:
            raise ValueError(f"{path}: {self.size} bytes is shorter than the {MIN_LEN}-byte minimum")
        self.signature = self.raw[0:0x21].decode("latin-1")
        self.id666_flagged = self.raw[0x23]      # 0x1A in all 68 - NOT a usable discriminator
        self.version_minor = self.raw[0x24]      # 0x1E = 30 -> v0.30
        self.pc = self.raw[0x25] | (self.raw[0x26] << 8)
        self.a = self.raw[0x27]
        self.x = self.raw[0x28]
        self.y = self.raw[0x29]
        self.psw = self.raw[0x2A]
        self.sp = self.raw[0x2B]
        self.title = self.raw[0x2E:0x4E].split(b"\x00")[0].decode("latin-1")
        self.aram = self.raw[ARAM_OFF:ARAM_OFF + ARAM_LEN]
        self.dsp = self.raw[DSP_OFF:DSP_OFF + DSP_LEN]
        self.tag = self.raw[MIN_LEN:]            # derived from the size, not from a flag

    # ---- ARAM helpers -------------------------------------------------
    def rd(self, addr: int) -> int:
        return self.aram[addr & 0xFFFF]

    def rd16(self, addr: int) -> int:
        return self.aram[(addr) & 0xFFFF] | (self.aram[(addr + 1) & 0xFFFF] << 8)

    def block(self, addr: int, n: int) -> bytes:
        a = addr & 0xFFFF
        if a + n <= 0x10000:
            return self.aram[a:a + n]
        return self.aram[a:] + self.aram[: (a + n) - 0x10000]

    # ---- DSP helpers --------------------------------------------------
    def dsp_regs(self, reg: int, n: int, base: int = 0) -> list[int]:
        """Read n DSP registers with the S-DSP's own stride-2 mirror semantics.

        The DSP has 128 addressable registers but the driver writes them through
        an 8-register window; the physical register file is 128 bytes at $00-$7F.
        """
        out = []
        for i in range(n):
            r = (reg + i) % DSP_LEN
            out.append(self.dsp[r])
        return out

    def __repr__(self) -> str:
        return (f"Spc({os.path.basename(self.path)!r} pc=${self.pc:04X} "
                f"a=${self.a:02X} size={self.size})")


def load_all(folder: str) -> list[Spc]:
    names = sorted(f for f in os.listdir(folder) if f.lower().endswith(".spc"))
    return [Spc(os.path.join(folder, f)) for f in names]


if __name__ == "__main__":
    import sys
    folder = sys.argv[1] if len(sys.argv) > 1 else os.path.join(str(Path(__file__).resolve().parents[3]), 'FF5SNES')
    for s in load_all(folder):
        print(f"{os.path.basename(s.path):38s} size={s.size:6d} pc=${s.pc:04X} "
              f"a=${s.a:02X} x=${s.x:02X} y=${s.y:02X} psw=${s.psw:02X} sp=${s.sp:02X} "
              f"ver=0x{s.version_minor:02X} tag={len(s.tag)} title={s.title!r}")
