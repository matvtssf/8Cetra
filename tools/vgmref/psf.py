"""Minimal PSF1 container reader + image flattener, written for the VGMTrans
cross-reference tool.

This deliberately re-implements only what the reference converter needs: get the
flattened RAM image (base VMA 0x80010000 for the FF7 set) so we can hand the same
bytes to the VGMTrans-derived event walk that psfinfo hands to ours.

Layout, as this project's core/src/psf/psf_file.cpp reads it (checked against the
files, not from memory):
  0x00 'PSF'
  0x03 version (1)
  0x04 reserved[4]
  0x08 compressed size (u32 LE)
  0x0C program checksum (crc32 of the *uncompressed* program) -- NOT a length.
       Every FF7 minipsf here holds a plausible-looking non-zero value there, so
       reading it as a length fails loudly; verify against a wrong-size error.
  0x10 zlib stream, `compressed size` bytes
  tag section starts immediately at 0x10 + compressedSize and begins with
  "[TAG]" (no null padding in these files).
"""

from __future__ import annotations

import struct
import zlib
from pathlib import Path

PSF_BASE = 0x80010000
PSF_IMAGE_SIZE = 0x200000  # PS1 main RAM; FF7 libs assume this size


class PsfError(RuntimeError):
    pass


class PsfFile:
    def __init__(self, path: Path):
        self.path = Path(path)
        raw = self.path.read_bytes()
        if raw[:3] != b"PSF":
            raise PsfError(f"{self.path.name}: not a PSF file (sig {raw[:3]!r})")
        self.version = raw[3]
        (csize,) = struct.unpack_from("<I", raw, 8)
        (self.checksum,) = struct.unpack_from("<I", raw, 0x0C)
        self.compressed_size = csize
        if 16 + csize > len(raw):
            raise PsfError(
                f"{self.path.name}: compressed size {csize} runs past the {len(raw)}-byte file"
            )
        self.body = zlib.decompress(raw[16 : 16 + csize])
        self.tags = self._parse_tags(raw[16 + csize :])
        # A PS-X EXE starts with "PS-X EXE"; the load address lives at 0x18 and
        # the initial PC at 0x10 (text starts at 0x800).
        if self.body[:8] == b"PS-X EXE":
            if len(self.body) < 0x800:
                raise PsfError(f"{self.path.name}: PS-X EXE shorter than its 0x800 header")
            self.load_vma = struct.unpack_from("<I", self.body, 0x18)[0]
            self.entry_pc = struct.unpack_from("<I", self.body, 0x10)[0]
            self.text_size = struct.unpack_from("<I", self.body, 0x1C)[0]
            end = 0x800 + self.text_size
            if end > len(self.body):
                raise PsfError(
                    f"{self.path.name}: text section 0x800+0x{self.text_size:X} runs past "
                    f"the {len(self.body)}-byte program"
                )
            self.text = self.body[0x800:end]
        else:
            # Raw blob (some libraries store bare data); the caller supplies base.
            self.load_vma = PSF_BASE
            self.entry_pc = PSF_BASE
            self.text_size = len(self.body)
            self.text = self.body

    @staticmethod
    def _parse_tags(tail: bytes) -> dict[str, str]:
        i = tail.find(b"[TAG]")
        if i == -1:
            return {}
        text = tail[i + 5 :].decode("utf-8", errors="replace")
        tags: dict[str, str] = {}
        for line in text.splitlines():
            line = line.strip(" \t\r\n")
            if not line or "=" not in line:
                continue
            k, v = line.split("=", 1)
            k, v = k.strip(), v.strip(" \t\r\n")
            if k in tags:
                tags[k] += "\n" + v
            else:
                tags[k] = v
        return tags

    @property
    def libs(self) -> list[str]:
        out: list[str] = []
        for key in ("_lib", *[f"_lib{n}" for n in range(2, 20)]):
            v = self.tags.get(key)
            if v is None:
                continue
            out.extend(x.strip() for x in v.replace("\n", "\x01").split("\x01") if x.strip())
        return out


def _overlay(image: bytearray, text: bytes, vma: int) -> None:
    off = vma - PSF_BASE
    if off < 0 or off + len(text) > len(image):
        raise PsfError(
            f"text {len(text)} bytes at VMA 0x{vma:08X} does not fit the "
            f"{len(image)}-byte image (offset 0x{off:X})"
        )
    image[off : off + len(text)] = text


def flatten(path: Path) -> tuple[bytearray, list[str]]:
    """Lay a MiniPSF and its `_lib` chain into one RAM image.

    Mirrors core's `flatten`: the image spans [min textVma, max textVma+textSize)
    over every layer, libraries are applied first (deepest first), and the file
    that referenced them is applied on top.
    """
    order: list[str] = []
    layers: list[PsfFile] = []

    def load(p: Path, depth: int) -> None:
        if depth > 8:
            raise PsfError(f"_lib chain too deep at {p.name}")
        psf = PsfFile(p)
        names = psf.libs
        for i, name in enumerate(names):
            if i == 1:
                layers.append(psf)
            sub = p.parent / name
            if not sub.exists():
                raise PsfError(f"{p.name}: _lib entry {name} not found beside it")
            load(sub, depth + 1)
        if len(names) < 2:
            layers.append(psf)
        order.append(f"{p.name} @0x{psf.load_vma:08X} text 0x{psf.text_size:X}B depth {depth}")

    load(Path(path), 0)

    start = min(l.load_vma for l in layers)
    end = max(l.load_vma + l.text_size for l in layers)
    if end <= start:
        raise PsfError("flattened image would be empty")
    image = bytearray(end - start)
    for l in layers:
        _overlay(image, l.text, l.load_vma)
    return image, order


def find_akao(image: bytes, offset: int = 0) -> list[int]:
    out = []
    i = image.find(b"AKAO", offset)
    while i != -1:
        out.append(i)
        i = image.find(b"AKAO", i + 1)
    return out


if __name__ == "__main__":
    import sys

    for arg in sys.argv[1:]:
        p = Path(arg)
        psf = PsfFile(p)
        img, order = flatten(p)
        print(f"{p.name}: v{psf.version} csize={psf.compressed_size} "
              f"crc=0x{psf.checksum:08X} load=0x{psf.load_vma:08X} "
              f"text=0x{psf.text_size:X} tags={sorted(psf.tags)}")
        for o in order:
            print(f"   layer {o}")
        for off in find_akao(img):
            ident = struct.unpack_from("<H", img, off + 4)[0]
            size = struct.unpack_from("<H", img, off + 6)[0]
            print(f"   AKAO @ +0x{off:X} (vma 0x{PSF_BASE + off:08X}) "
                  f"id={ident} size=0x{size:X}")

    if len(sys.argv) > 1 and sys.argv[0].endswith("psf.py"):
        pass
