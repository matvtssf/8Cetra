#!/usr/bin/env python3
"""Generate the FF6 sample-library CONTENT IDS the `.spc` name join needs.

WHY THIS TABLE EXISTS
=====================
An FF6 `.spc` snapshot names its samples two ways. The song's ID666 title joins a snapshot to a
ROM song ordinal, whose `kFf6SlotMap` row names each DIR slot; but the title is metadata a dumper
wrote and can be EMPTY (`999 Train.spc`) or garbage (`216 uh.spc` is `"??"`), and several ROM songs
were extracted from a UNION of snapshots (`116`/`999 Train`, `999 Rumbling`/`999 Strong Wind`,
`314a`-`314c`, `315b`/`3.15`) so their extra captures have no title to join on at all.

The extraction answered "which snapshot is this" for 163 of 166 snapshots BY CONTENT (see
`library/banks/ff6.sample_library.json` `counts.snapshotsResolvedByContent`). This table is the same
knowledge in a form the import path can use at run time: per library row, the length and an
FNV-1a 64 fingerprint of the row's whole BRR stream (directory start through the END-flagged
block, leading silent block included). Walking a snapshot's own DIR ($5D << 8) and fingerprinting
what each slot points at therefore recovers the library ROW each slot really holds -- so every
loaded sample can be named with the game's own library name even when the title says nothing.

WHY FNV-1a 64 AND NOT THE MANIFEST'S sha1
=========================================
The manifest carries a full sha1 per row, but the C++ core has SHA-256 only (`base::Sha256`); the
bank code already has an FNV-1a 64 primitive for the CT content join (`snes_auto_bank.cpp`), so the
fingerprint reuses it. A row is identified only when BOTH the length AND the 64-bit fingerprint
match, and the generator refuses two rows that share a key, so a false row identity needs a
fingerprint collision; the chance for any non-library stream against the 71-row table is
<= 71 / 2^64 and the code additionally requires a unique hit.

WHERE THE BYTES COME FROM
=========================
`library/banks/ff6.sample_library.json`'s `brr` field names the row's own cached stream
(`scratch/ff6/samples/brr/NNN.brr`, the same cache the manifest was built from); when that cache is
absent the ROM record at `romAddress`/`lengthBytes` is read instead. Either way the generator
VERIFIES the bytes against the manifest's own `sha1` and `lengthBytes` before emitting a row, so a
stale cache cannot be baked in silently.

Regenerate with: python tools/make_ff6_sample_content_ids.py
"""
from __future__ import annotations

import hashlib
import json
import pathlib
import sys

DEFAULT_LIBRARY = pathlib.Path("library/banks/ff6.sample_library.json")
DEFAULT_OUT = pathlib.Path("core/include/akseq/codec/snes/ff6_sample_content_ids_generated.h")
DEFAULT_ROM = pathlib.Path("FF6SNES/Final Fantasy VI (Japan).sfc")

FNV_OFFSET = 0xCBF29CE484222325
FNV_PRIME = 0x100000001B3
U16_MAX = 0xFFFF


def fnv1a64(data: bytes) -> int:
    value = FNV_OFFSET
    for byte in data:
        value = ((value ^ byte) * FNV_PRIME) & 0xFFFFFFFFFFFFFFFF
    return value


def load_row_bytes(row: dict, rom: bytes | None) -> bytes:
    cached = pathlib.Path(row["brr"])
    if cached.exists():
        return cached.read_bytes()
    if rom is not None:
        start = int(row["romAddress"])
        length = int(row["lengthBytes"])
        if start + length <= len(rom):
            return rom[start:start + length]
    return b""


def main() -> int:
    library = json.loads(DEFAULT_LIBRARY.read_text(encoding="utf-8"))
    rows = sorted(library["samples"], key=lambda row: int(row["index"]))
    if not rows:
        print("no sample rows in the manifest", file=sys.stderr)
        return 1
    rom = DEFAULT_ROM.read_bytes() if DEFAULT_ROM.exists() else None
    if rom is None:
        print(f"note: {DEFAULT_ROM} absent; using the .brr cache only", file=sys.stderr)

    ids: list[tuple[int, int, int]] = []  # (1-based index, lengthBytes, fnv1a64)
    seen: dict[tuple[int, int], int] = {}
    for position, row in enumerate(rows):
        index = int(row["index"])
        if index != position + 1:
            print(f"manifest index {index} is not position {position + 1}; refusing a shifted table",
                  file=sys.stderr)
            return 1
        data = load_row_bytes(row, rom)
        if not data:
            print(f"row {index}: no bytes (cache absent and ROM record unreadable)", file=sys.stderr)
            return 1
        if len(data) != int(row["lengthBytes"]):
            print(f"row {index}: {len(data)} bytes, manifest says {row['lengthBytes']}", file=sys.stderr)
            return 1
        digest = hashlib.sha1(data).hexdigest()
        if digest != row["sha1"]:
            print(f"row {index}: sha1 {digest} != manifest {row['sha1']} -- stale content cache",
                  file=sys.stderr)
            return 1
        if len(data) > U16_MAX:
            print(f"row {index}: {len(data)} bytes does not fit the u16 length field", file=sys.stderr)
            return 1
        key = (len(data), fnv1a64(data))
        if key in seen:
            print(f"rows {seen[key]} and {index} share a content key; add a verifier", file=sys.stderr)
            return 1
        seen[key] = index
        ids.append((index, len(data), key[1]))

    lines: list[str] = []
    lines.append("// Akao Sequencer - FF6 sample-library CONTENT IDS. GENERATED by")
    lines.append("// tools/make_ff6_sample_content_ids.py from library/banks/ff6.sample_library.json.")
    lines.append("//")
    lines.append("// DO NOT EDIT. Regenerate with: python tools/make_ff6_sample_content_ids.py")
    lines.append("//")
    lines.append("// WHAT IT IS. One (length, FNV-1a 64) key per library row, computed over the row's whole BRR")
    lines.append("// stream (directory start through the END-flagged block, leading silent block included). A")
    lines.append("// `.spc` snapshot's DIR page is runtime state that names no rows, but what each slot POINTS AT")
    lines.append("// is the row's content: walking a slot from its DIR start and fingerprinting it recovers the")
    lines.append("// library row the snapshot actually loads, so the bank can give every loaded sample the game's")
    lines.append("// own name even when the ID666 title is empty or the snapshot is one of the union captures.")
    lines.append("//")
    lines.append("// THE EXTRACTION'S OWN METHOD. The manifest was built by content-matching each snapshot's DIR walk")
    lines.append("// against the cartridge (`counts.snapshotsResolvedByContent` = 163/166); this table is that join")
    lines.append("// key in a form the import path can use without the cartridge.")
    lines.append("//")
    lines.append("// WHY FNV-1a 64 AND NOT sha1. The core has SHA-256 only; `snes_auto_bank.cpp` already carries an")
    lines.append("// FNV-1a 64 content primitive for the CT join. A row is only identified when BOTH keys match and")
    lines.append("// the hit is unique, so a false identity needs a 64-bit collision (<= 71 / 2^64 for a foreign")
    lines.append("// stream, and the generator refuses two rows that share a key).")
    lines.append("#pragma once")
    lines.append("")
    lines.append("#include <cstddef>")
    lines.append("#include <cstdint>")
    lines.append("")
    lines.append("namespace akseq::codec::snes {")
    lines.append("")
    lines.append("struct Ff6SampleContentId {")
    lines.append("  std::uint16_t lengthBytes = 0;")
    lines.append("  std::uint64_t fnv1a64 = 0;")
    lines.append("};")
    lines.append("")
    lines.append(f"inline constexpr std::size_t kFf6SampleContentIdCount = {len(ids)};")
    lines.append("")
    lines.append("// IN LIBRARY ORDER: position p names `ff6LibraryName(p)`.")
    lines.append(f"inline constexpr Ff6SampleContentId kFf6SampleContentIds[{len(ids)}] = {{")
    for index, length, fnv in ids:
        lines.append(f"    {{{length:4d}u, 0x{fnv:016X}ULL}},  // library index {index}")
    lines.append("};")
    lines.append("")
    lines.append("}  // namespace akseq::codec::snes")
    lines.append("")

    DEFAULT_OUT.parent.mkdir(parents=True, exist_ok=True)
    DEFAULT_OUT.write_text("\n".join(lines), encoding="utf-8")
    print(f"wrote {DEFAULT_OUT}: {len(ids)} content id(s), "
          f"{sum(length for _i, length, _f in ids)} bytes fingerprinted")
    return 0


if __name__ == "__main__":
    # Run from the repository root, like the other generators (paths above are repo-relative).
    raise SystemExit(main())

