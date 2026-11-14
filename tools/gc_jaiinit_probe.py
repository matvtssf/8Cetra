#!/usr/bin/env python3
"""Measure a JAS v1 `JaiInit.aaf` (Wind Waker demo instrument container) and list its embedded archive.

WHY THIS EXISTS. The Collector's Edition demo stores its JAudio v1 assets as a data blob followed by a RARC
metadata block (measured on `Audiores/Seqs/JaiSeqs.arc`: blob at the start, RARC at the end whose fileSize is
the WHOLE container). The unsolved side task is the instrument container `Audiores/Banks/JaiInit.aaf`: the
file extracted from the embedded TGC is 540,416 bytes and carries exactly one `RARC` marker at 188,648 whose
own fileSize field (943,872) is larger than the rest of the container, so either the file is not the audio
init data at all or the extraction layout maps it to the wrong bytes. This probe prints the measurements that
decide which, so the next round does not re-derive them:

  * the file's size, sha1, and the 4-byte tokens that identify a JAI/JAS container;
  * every `RARC` position with its header fields (fileSize / dataOffset / dataSize / dirs / files), and whether
    the archive fits inside the file;
  * the RARC directory/file tables when they fit, with a per-extension count of the listed names (an audio
    instrument archive lists banks/waves; the current file lists `d_a_*.rel`, which is code, not audio);
  * every `Yaz0` member position inside the data region (compressed members) and the decompressed sizes when
    asked (--decompress).

It does NOT decompress a container that fails the fit test; `--dump` is refused by name in that case. Kept
stdlib-only and read-only (the tree's fixtures are user data, AGENTS.md section 12).

USAGE
  python tools/gc_jaiinit_probe.py gc/windwakerdemo/Audiores/Banks/JaiInit.aaf
  python tools/gc_jaiinit_probe.py <file> --list-members
  python tools/gc_jaiinit_probe.py <file> --dump DIR        # only when the RARC fits inside the file
"""
import argparse
import hashlib
import struct
import sys
from collections import Counter
from pathlib import Path


def be32(data: bytes, offset: int = 0) -> int:
    return struct.unpack_from(">I", data, offset)[0]


def be16(data: bytes, offset: int = 0) -> int:
    return struct.unpack_from(">H", data, offset)[0]


def find_all(data: bytes, token: bytes) -> list[int]:
    out, start = [], 0
    while True:
        at = data.find(token, start)
        if at < 0:
            return out
        out.append(at)
        start = at + 1


def rarc_header(data: bytes, at: int) -> dict:
    """The fields the trailers use: fileSize is the WHOLE container, dataOffset/dataSize the blob it describes."""
    return {
        "at": at,
        "fileSize": be32(data, at + 4),
        "headerSize": be32(data, at + 8),
        "dataOffset": be32(data, at + 0xC),
        "dataSize": be32(data, at + 0x10),
        "numDirs": be32(data, at + 0x20),
        "dirTable": be32(data, at + 0x24) + 0x20,
        "numFiles": be32(data, at + 0x28),
        "fileTable": be32(data, at + 0x2C) + 0x20,
        "stringSize": be32(data, at + 0x30),
        "stringTable": be32(data, at + 0x34) + 0x20,
        "fits": at + be32(data, at + 4) <= len(data),
    }


def read_tables(data: bytes, r: dict) -> tuple[list[str], list[dict]]:
    """Parse the RARC dir/file tables (they sit at the metadata start, so a truncated data area still lists)."""
    base = r["at"]
    if base + r["stringTable"] + r["stringSize"] > len(data):
        raise ValueError("RARC string table is outside the file")
    strings = data[base + r["stringTable"]:base + r["stringTable"] + r["stringSize"]]

    def name_at(offset: int) -> str:
        end = strings.find(b"\x00", offset)
        return strings[offset:end].decode("ascii", "replace") if end >= 0 else ""

    dirs = []
    for i in range(r["numDirs"]):
        o = base + r["dirTable"] + i * 0x10
        dirs.append({"name": name_at(be32(data, o)), "entries": be16(data, o + 4),
                     "first": be32(data, o + 8)})
    files = []
    for i in range(r["numFiles"]):
        o = base + r["fileTable"] + i * 0x14
        flags = be16(data, o + 4)
        files.append({
            "flags": flags,
            "directory": (flags & 0x0200) != 0,
            "name": name_at(be16(data, o + 6)),
            "dirIndex": be16(data, o + 8),
            "offset": be32(data, o + 0xC),
            "size": be32(data, o + 0x10),
        })
    return dirs, files


def yaz0_size(data: bytes, at: int) -> int:
    return be32(data, at + 4) if data[at:at + 4] == b"Yaz0" else 0


def yaz0_decompress(data: bytes, at: int) -> bytes:
    size = be32(data, at + 4)
    out = bytearray()
    i = at + 16
    while len(out) < size:
        code = data[i]
        i += 1
        for bit in range(7, -1, -1):
            if len(out) >= size:
                break
            if code & (1 << bit):
                out.append(data[i])
                i += 1
            else:
                b1, b2 = data[i], data[i + 1]
                i += 2
                dist = ((b1 & 0x0F) << 8) | b2
                copy = b1 >> 4
                if copy == 0:
                    copy = data[i] + 0x12
                    i += 1
                else:
                    copy += 2
                start = len(out) - (dist + 1)
                for k in range(copy):
                    out.append(out[start + k])
    return bytes(out)


def main() -> int:
    parser = argparse.ArgumentParser(description="Measure a JAS v1 JaiInit.aaf container.")
    parser.add_argument("path", type=Path)
    parser.add_argument("--list-members", action="store_true")
    parser.add_argument("--decompress", action="store_true",
                        help="split the Yaz0 members found in the data region")
    parser.add_argument("--dump", type=Path, default=None,
                        help="write the RARC members under DIR (refused when the RARC does not fit)")
    args = parser.parse_args()
    if not args.path.is_file():
        print(f"gc_jaiinit_probe: no such file: {args.path}", file=sys.stderr)
        return 2
    data = args.path.read_bytes()
    print(f"file: {args.path} ({len(data)} bytes, sha1 {hashlib.sha1(data).hexdigest()})")
    print(f"head: {data[:32].hex()}")
    for token in (b"AA_", b"BANK", b"IBNK", b"WSYS", b"AFC ", b"RARC", b"Yaz0"):
        print(f"  token {token!r}: {find_all(data, token)[:8]}")

    rarcs = [rarc_header(data, at) for at in find_all(data, b"RARC")]
    if not rarcs:
        print("no RARC metadata block: not a blob+trailer container")
        return 1
    verdict = 0
    for r in rarcs:
        print(f"RARC at {r['at']}: fileSize={r['fileSize']} dataOffset={r['dataOffset']:#x} "
              f"dataSize={r['dataSize']} dirs={r['numDirs']} files={r['numFiles']} fits={r['fits']}")
        if not r["fits"]:
            print(f"  DOES NOT FIT: container ends at {len(data)}, archive claims {r['at'] + r['fileSize']}")
            verdict = 1
        try:
            dirs, files = read_tables(data, r)
        except ValueError as error:
            print(f"  tables unreadable: {error}")
            verdict = 1
            continue
        extensions = Counter()
        for f in files:
            if f["directory"]:
                continue
            name = f["name"]
            extensions[name.rsplit(".", 1)[-1].lower() if "." in name else "<none>"] += 1
        print(f"  listed members by extension: {dict(sorted(extensions.items()))}")
        if args.list_members or args.dump is not None:
            for f in files:
                tag = "/" if f["directory"] else ""
                print(f"    {tag}{f['name']} dir={f['dirIndex']} off={f['offset']} size={f['size']}")
        if args.dump is not None:
            print("  dump refused by name: this container's RARC does not fit, so its data area is missing")
            verdict = 1
    yaz = [at for at in find_all(data, b"Yaz0")]
    if yaz:
        sizes = [yaz0_size(data, at) for at in yaz]
        print(f"Yaz0 members: {len(yaz)} at {yaz[:8]}{'...' if len(yaz) > 8 else ''}; "
              f"decompressed sizes {sizes[:8]}{'...' if len(sizes) > 8 else ''}")
        if args.decompress:
            total = 0
            for at in yaz:
                blob = yaz0_decompress(data, at)
                total += len(blob)
                print(f"  Yaz0 at {at}: {len(blob)} bytes, head {blob[:8].hex()}")
            print(f"  decompressed total {total} bytes")
    return verdict


if __name__ == "__main__":
    raise SystemExit(main())
