#!/usr/bin/env python3
"""psf_selfcontained.py -- build a SELF-CONTAINED .minipsf with NO _lib tag.

Promoted from `scratch/psfmcp-recon/build_selfcontained.py` (verified during the
PSF-SPU-Player recon). It is the tool that turns a (lib + minipsf) pair -- which
only plays when the .psflib sits beside it -- into one file that carries its own
sample bank.

Why it is needed
----------------
PSF-SPU-Player's audacious provider loads a minipsf's sample bank through the `_lib`
tag (`ao_get_lib` -> `<songdir><libname>`). A converted, portable FF4->FF7 file must
instead carry that bank INLINE, or it cannot be played anywhere except next to the
original FF7 .psflib.

It reproduces, on disk, exactly what eng_psf.cc does in RAM:

    eng_psf.cc:
        memcpy(&psx_ram[offset/4], lib_decoded  + 2048, plength);   // library first
        memcpy(&psx_ram[offset/4], file         + 2048, plength);   // main file OVER it
        PC/GP/SP = library's                                        // lines 152-154

so the merged image = library text with the song's text patched on top, and the
PS-X EXE header taken from the library. The output carries no `_lib` tag, so
corlett.cc skips the library load entirely (`if (c->lib[0] != 0) { ... }`,
eng_psf.cc:109).

Verified: a merged no-_lib file traces BYTE-IDENTICALLY to the original
lib+minipsf pair across all four trace channels (`w`, `v`, `c`, `s`).

Usage
-----
    python tools/psf_selfcontained.py <lib.psflib> <song.minipsf> <out.minipsf> [notags]

Exit codes: 0 ok | 1 failure (message on stderr).
"""
import struct
import sys
import zlib

EXE_HDR = 2048


def read_psf(path):
    """Return (program_bytes, tags_dict).

    NOTE the header is NOT magic/ver/res/csize/usize. corlett.cc:111-113 reads:
        res_area    = LE32 @0x04
        comp_length = LE32 @0x08
        comp_crc    = LE32 @0x0C   <-- CRC32 of the COMPRESSED bytes, not a size
    and corlett_decode REJECTS the file if the CRC does not match (line 122-124), so
    it must be written correctly. The uncompressed length is whatever zlib yields
    (DECOMP_MAX_SIZE is just an upper bound, line 127-129).
    """
    with open(path, "rb") as fh:
        b = fh.read()
    if b[:3] != b"PSF":
        raise ValueError("not a PSF container (missing PSF magic): %s" % path)
    res = struct.unpack("<I", b[4:8])[0]
    csize = struct.unpack("<I", b[8:12])[0]
    crc = struct.unpack("<I", b[12:16])[0]
    comp = b[16 + res:16 + res + csize]
    if zlib.crc32(comp) & 0xFFFFFFFF != crc:
        raise ValueError("comp_crc mismatch in %s (header 0x%08X)" % (path, crc))
    prog = zlib.decompress(comp)

    tags = {}
    off = 16 + csize + res
    if len(b) - off >= 5 and b[off:off + 5] == b"[TAG]":
        for line in b[off + 5:].split(b"\n"):
            line = line.split(b"\x00")[0]
            if not line.strip():
                continue
            k, _, v = line.decode("latin1").partition("=")
            tags[k.strip()] = v
    return prog, tags


def exe_fields(prog):
    if prog[:8] != b"PS-X EXE":
        raise ValueError("not a PS-X EXE image (missing 'PS-X EXE' magic)")
    pc, gp = struct.unpack("<II", prog[0x10:0x18])
    taddr, tsize = struct.unpack("<II", prog[0x18:0x20])
    sp = struct.unpack("<I", prog[0x30:0x34])[0]
    return {"pc": pc, "gp": gp, "sp": sp,
            "addr": taddr & 0x3FFFFFFF, "addr_raw": taddr, "size": tsize,
            "text": prog[EXE_HDR:EXE_HDR + tsize]}


def merge(lib_path, song_path, out_path, tags_extra=None, write_tag_block=True):
    lib_prog, lib_tags = read_psf(lib_path)
    song_prog, song_tags = read_psf(song_path)
    L = exe_fields(lib_prog)
    S = exe_fields(song_prog)

    base = L["addr"]
    end = max(base + len(L["text"]), S["addr"] + len(S["text"]))
    image = bytearray(end - base)
    image[0:len(L["text"])] = L["text"]
    off = S["addr"] - base
    image[off:off + len(S["text"])] = S["text"]

    # PS-X EXE header from the library (matches eng_psf.cc:152-154 for PC/GP/SP)
    hdr = bytearray(lib_prog[:EXE_HDR])
    struct.pack_into("<I", hdr, 0x18, L["addr_raw"])
    struct.pack_into("<I", hdr, 0x1C, len(image))
    prog = bytes(hdr) + bytes(image)

    comp = zlib.compress(prog, 9)
    out = bytearray(b"PSF\x01")
    out += struct.pack("<III", 0, len(comp), zlib.crc32(comp) & 0xFFFFFFFF)
    out += comp
    if write_tag_block:
        lines = ["utf8=1"]
        # deliberately NO _lib / _lib2..9
        src = dict(song_tags)
        src.pop("_lib", None)
        for k, v in src.items():
            lines.append("%s=%s" % (k, v))
        lines.append("_selfcontained=1")
        if tags_extra:
            lines.extend("%s=%s" % kv for kv in tags_extra.items())
        out += b"[TAG]" + ("\n".join(lines) + "\n").encode("latin1")
    with open(out_path, "wb") as fh:
        fh.write(bytes(out))

    print("merged: base=0x%08x libText=%d songAt=0x%08x songText=%d -> image=%d"
          % (base, len(L["text"]), S["addr"], len(S["text"]), len(image)))
    print("  PC=0x%08x GP=0x%08x SP=0x%08x textAddr=0x%08x textSize=%d"
          % (L["pc"], L["gp"], L["sp"], base, len(image)))
    print("  _lib present: %s | tag block: %s | wrote %s (%d bytes)"
          % ("_lib" in song_tags, write_tag_block, out_path, len(out)))
    return out_path


def main(argv):
    if len(argv) < 4:
        print(__doc__.strip().split("Usage")[-1].strip(), file=sys.stderr)
        return 2
    lib_path, song_path, out_path = argv[1], argv[2], argv[3]
    write_tags = not (len(argv) > 4 and argv[4] == "notags")
    try:
        merge(lib_path, song_path, out_path, write_tag_block=write_tags)
    except (ValueError, OSError) as exc:
        print("FAIL: %s" % exc, file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
