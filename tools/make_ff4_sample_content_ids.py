#!/usr/bin/env python3
"""Generate the FF4 cartridge sample CONTENT IDS the `.spc` name join needs.

WHY THIS TABLE EXISTS
=====================
An FF4 `.spc` snapshot carries NO sample names and no per-song sample manifest. What it carries is
the driver's runtime record table at ARAM `$1F00` (DIR entries `0x40 + k`, 4 bytes each: BRR start,
BRR loop) pointing at the BRR blocks the driver uploaded for the song. `buildFf4SpcBankForImport`
turns each record into one articulation keyed by program `0x40 + k`, which is exactly what the V1
converter emits when it has no ROM manifest -- so the SOUND is right, but every row was named
`Sample NN` and the instrument catalogue's names (`library/banks/ff4.names.json`: strings, flute,
timpani, ...) could never be attached.

The missing join is "which CARTRIDGE SAMPLE is this record's payload". The cartridge names its 22
instrument samples by id (BRR pointer table at `0x024942 + id*3`, entry 0 unused, each entry a
24-bit bank-relative pointer to `u16 length` + the BRR blocks). Measured over all 67 snapshots in
`FF4SNES/`: 414 of the 521 non-empty records are BYTE-IDENTICAL to one of those 22 payloads, and
the ids they resolve to are the documented per-song manifests (`01 The Prelude` records 0-2 ->
4, 1, 7, which `docs/24` §4 records as ROM song 21's manifest and `docs/108` re-measured). The
rest are records left over from a previously loaded song (the APU's record table is not cleared
between songs), which is why they match nothing and must stay unnamed.

WHY FNV-1a 64 AND A UNIQUE HIT
==============================
The core has SHA-256 only, but `snes_auto_bank.cpp` already carries an FNV-1a 64 primitive for the
CT and FF6 content joins. A record is identified only when BOTH its length and its 64-bit
fingerprint match exactly one of the 22 rows, so a false identity needs a 64-bit collision with a
row that also shares its length. All 22 keys are distinct (refused here otherwise).

WHERE THE BYTES COME FROM
=========================
`FF4SNES/Final Fantasy IV (Japan).sfc`, the fixture this project already reads for every other FF4
table. The parser below is `akao_bank.cpp`'s `addPtrOffset` + BRR-table read, transcribed.

Regenerate with: python tools/make_ff4_sample_content_ids.py
"""
from __future__ import annotations

import hashlib
import pathlib
import sys

DEFAULT_ROM = pathlib.Path("FF4SNES/Final Fantasy IV (Japan).sfc")
DEFAULT_OUT = pathlib.Path("core/include/akseq/codec/snes/ff4_sample_content_ids_generated.h")

SOUND_BASE = 0x024000
BRR_POINTER_FIELD = 0x03
SAMPLE_COUNT = 22

FNV_OFFSET = 0xCBF29CE484222325
FNV_PRIME = 0x100000001B3

# The lengths measured for the 22 instrument samples (docs/24 §4.0, and this generator's own run).
# Pinned so a different or trimmed image is REFUSED rather than silently baking another game's table.
EXPECTED_LENGTHS = [
    6048, 270, 774, 9009, 2880, 432, 387, 7884, 1512, 9009, 5364,
    3942, 1359, 4788, 4788, 4869, 1971, 2259, 1134, 1863, 3942, 1395,
]


def read_le24(data: bytes, at: int) -> int:
    return data[at] | (data[at + 1] << 8) | (data[at + 2] << 16)


def add_ptr_offset(value: int) -> int:
    """The SNES bank-relative pointer form, `akao_bank.cpp`'s `addPtrOffset` verbatim."""
    low = value & 0xFF
    mid_high = (value >> 8) & 0xFFFF
    if mid_high < 0x0040:
        mid_high += 0x04C0
    elif mid_high < 0x00C0:
        mid_high += 0x0540
    elif mid_high < 0x0140:
        mid_high += 0x05C0
    elif mid_high < 0x01C0:
        mid_high += 0x0640
    else:
        mid_high += 0x06C0
    mid_high &= 0xFFFF
    full = (mid_high << 8) | low
    bank = (full >> 16) & 0xFF
    addr = full & 0xFFFF
    return bank * 0x8000 + (addr - 0x8000)


def fnv1a64(data: bytes) -> int:
    value = FNV_OFFSET
    for byte in data:
        value = ((value ^ byte) * FNV_PRIME) & 0xFFFFFFFFFFFFFFFF
    return value


def cartridge_samples(rom: bytes) -> list[bytes]:
    if len(rom) < SOUND_BASE + 0x1000:
        raise SystemExit("the ROM is shorter than the FF4 sound data")
    table = add_ptr_offset(read_le24(rom, SOUND_BASE + BRR_POINTER_FIELD))
    if table + (SAMPLE_COUNT + 1) * 3 > len(rom):
        raise SystemExit("the FF4 BRR pointer table does not land inside the ROM")
    rows: list[bytes] = []
    for sample_id in range(1, SAMPLE_COUNT + 1):
        at = add_ptr_offset(read_le24(rom, table + sample_id * 3))
        if at + 2 > len(rom):
            raise SystemExit(f"sample {sample_id}: pointer lands outside the ROM")
        length = rom[at] | (rom[at + 1] << 8)
        if length < 9 or at + 2 + length > len(rom):
            raise SystemExit(f"sample {sample_id}: length {length} is not a BRR stream inside the ROM")
        rows.append(rom[at + 2:at + 2 + length])
    return rows


def main() -> int:
    if not DEFAULT_ROM.exists():
        print(f"the FF4 fixture is absent: {DEFAULT_ROM}", file=sys.stderr)
        return 1
    rom = DEFAULT_ROM.read_bytes()
    payloads = cartridge_samples(rom)
    lengths = [len(payload) for payload in payloads]
    if lengths != EXPECTED_LENGTHS:
        print("the image's 22 sample lengths are not the measured FF4 set:", file=sys.stderr)
        print(f"  read:     {lengths}", file=sys.stderr)
        print(f"  expected: {EXPECTED_LENGTHS}", file=sys.stderr)
        return 1

    ids = [(i + 1, len(payload), fnv1a64(payload)) for i, payload in enumerate(payloads)]
    seen: dict[tuple[int, int], int] = {}
    for sample_id, length, fingerprint in ids:
        key = (length, fingerprint)
        if key in seen:
            print(f"samples {seen[key]} and {sample_id} share a content key; refusing an ambiguous table",
                  file=sys.stderr)
            return 1
        seen[key] = sample_id

    total = hashlib.sha256(b"".join(payloads)).hexdigest()
    lines: list[str] = []
    lines.append("// Akao Sequencer - FF4 cartridge sample CONTENT IDS.")
    lines.append("// tools/make_ff4_sample_content_ids.py from FF4SNES/Final Fantasy IV (Japan).sfc.")
    lines.append("//")
    lines.append("// DO NOT EDIT. Regenerate with: python tools/make_ff4_sample_content_ids.py")
    lines.append("//")
    lines.append("// WHAT IT IS. One (length, FNV-1a 64) key per cartridge instrument sample (ids 1..22),")
    lines.append("// computed over the sample's whole BRR stream exactly as the cartridge stores it (`u16`")
    lines.append("// byte length at the pointer, then the blocks). A `.spc` does not name its samples: the")
    lines.append("// driver's runtime record table at ARAM `$1F00` holds BRR start/loop pairs only. Walking a")
    lines.append("// record from its start to its END-flagged block and fingerprinting those bytes recovers")
    lines.append("// the CARTRIDGE SAMPLE ID the record holds, so the bank builder can give the row the")
    lines.append("// game's own name (`library/banks/ff4.names.json`) instead of `Sample NN`.")
    lines.append("//")
    lines.append("// MEASURED. 414 of the 521 non-empty records across the 67 snapshots in FF4SNES/ match a")
    lines.append("// row exactly; the ids they resolve to are the documented per-song manifests (The")
    lines.append("// Prelude's records 0-2 -> 4, 1, 7 per docs/24 section 4 and docs/108). The records that")
    lines.append("// match nothing are the PREVIOUS song's leftovers -- the APU's record table is not")
    lines.append("// cleared between songs -- and they stay unnamed by design.")
    lines.append("//")
    lines.append("// A ROW IS IDENTIFIED ONLY WHEN LENGTH AND FINGERPRINT BOTH MATCH AND THE HIT IS UNIQUE.")
    lines.append("// The generator refuses two rows that share a key, so a false identity needs a 64-bit")
    lines.append("// collision against a same-length row.")
    lines.append("//")
    lines.append(f"// Sample bytes sha256 (all 22, in id order): {total}")
    lines.append("#pragma once")
    lines.append("")
    lines.append("#include <cstddef>")
    lines.append("#include <cstdint>")
    lines.append("")
    lines.append("namespace akseq::codec::snes {")
    lines.append("")
    lines.append("struct Ff4SampleContentId {")
    lines.append("  std::uint16_t lengthBytes = 0;")
    lines.append("  std::uint64_t fnv1a64 = 0;")
    lines.append("};")
    lines.append("")
    lines.append("// IN SAMPLE-ID ORDER: position p names sample id p + 1.")
    lines.append(f"inline constexpr std::size_t kFf4SampleContentIdCount = {SAMPLE_COUNT};")
    lines.append("")
    lines.append(f"inline constexpr Ff4SampleContentId kFf4SampleContentIds[{SAMPLE_COUNT}] = {{")
    for sample_id, length, fingerprint in ids:
        lines.append(f"    {{{length:5d}u, 0x{fingerprint:016X}ULL}},  // sample id {sample_id}")
    lines.append("};")
    lines.append("")
    lines.append("}  // namespace akseq::codec::snes")
    lines.append("")

    DEFAULT_OUT.write_text("\n".join(lines), encoding="utf-8", newline="\n")
    print(f"wrote {DEFAULT_OUT} ({SAMPLE_COUNT} rows, sha256 {total[:16]}...)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
