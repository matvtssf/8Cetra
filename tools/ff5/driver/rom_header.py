"""Is there a 512-byte copier header on the FF5 ROM? Decided from the ROM's own internal header.

WHY THIS MATTERS, and why I am checking it rather than accepting either figure:
the "single implied base" argument computes base = rom_offset - aram_address. A constant
slicing offset shifts EVERY rom_offset by the same amount, so it shifts the implied base by
that amount too and does NOT break the consistency test. In other words the single-base test
is structurally BLIND to a wrong copier-header size: it can prove "ARAM is a contiguous copy
of ROM with a constant offset", but it cannot, on its own, pin the ABSOLUTE offset.

My run sliced 512 bytes and got base 0x10AA02. The Lead reports 0x10AC02. The difference is
exactly 0x200 = 512, i.e. we disagree about the copier header and the consistency test cannot
tell us who is right. The ROM's own internal header can.

A LoROM SNES ROM carries its internal header at 0x7FC0 inside the ROM image, a HiROM one at
0xFFC0. If the file has a 512-byte copier header prepended, those appear at 0x81C0 / 0x101C0
instead. The check is: find which offset holds a plausible internal header (21-byte title,
then a map-mode byte, then the licence/version bytes), and whether the file size is a power
of two.
"""
from __future__ import annotations
from pathlib import Path

import os

ROM = os.path.join(str(Path(__file__).resolve().parents[3]), 'FF5SNES', 'Final Fantasy V (Japan).sfc')


def main() -> None:
    raw = open(ROM, "rb").read()
    print(f"file: {os.path.basename(ROM)}")
    print(f"  size = {len(raw)} bytes = 0x{len(raw):X}")
    for p in (15, 16, 17, 18, 19, 20, 21, 22, 23, 24):
        if len(raw) == (1 << p):
            print(f"  size is EXACTLY 2^{p} ({1 << p})  <== a power of two")
    print(f"  size - 512 = {len(raw) - 512} = 0x{len(raw) - 512:X} "
          f"(a copier-header'd 2 MiB ROM would be {1 << 21} + 512 = {(1 << 21) + 512})")
    print()

    print("candidate internal-header locations:")
    for label, off in (("LoROM @0x7FC0", 0x7FC0), ("HiROM @0xFFC0", 0xFFC0),
                       ("LoROM +512 @0x81C0", 0x81C0), ("HiROM +512 @0x101C0", 0x101C0)):
        if off + 0x20 > len(raw):
            print(f"  {label}: past end of file")
            continue
        title = raw[off:off + 21]
        printable = all(32 <= c < 127 for c in title)
        txt = "".join(chr(c) if 32 <= c < 127 else "." for c in title)
        mm = raw[off + 0x15]
        romtype = raw[off + 0x16]
        romsize = raw[off + 0x17]
        print(f"  {label}: title={txt!r}")
        print(f"      all printable: {printable}   map-mode=${mm:02X} "
              f"(LoROM=$20/$30, HiROM=$21/$31)   romtype=${romtype:02X} "
              f"romsize=${romsize:02X} (2^{romsize} KiB)")
        ok = printable and mm in (0x20, 0x21, 0x30, 0x31)
        print(f"      PLAUSIBLE INTERNAL HEADER: {ok}")
    print()

    print("verdict logic:")
    lo = raw[0x7FC0:0x7FC0 + 21]
    hi = raw[0xFFC0:0xFFC0 + 21]
    lo_ok = all(32 <= c < 127 for c in lo)
    hi_ok = all(32 <= c < 127 for c in hi)
    print(f"  @0x7FC0 printable: {lo_ok} -> {lo!r}")
    print(f"  @0xFFC0 printable: {hi_ok} -> {hi!r}")
    print()
    print("  The file size being exactly 2^21 argues there is NO copier header, because a")
    print("  headered dump would be 2^21 + 512. Whichever location holds a printable title")
    print("  is the ROM's true start-of-image convention.")
    print()
    print("  CONSEQUENCE FOR THE BASE CLAIM: if there is no copier header, then the correct")
    print("  slicing offset is 0 and the implied base is 0x200 HIGHER than my run reported.")
    print("  The single-base consistency test cannot distinguish these - both are internally")
    print("  consistent - so the absolute base must be quoted together with the slicing")
    print("  offset it assumes, or it is not a well-defined number.")


if __name__ == "__main__":
    main()
