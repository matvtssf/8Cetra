#!/usr/bin/env python3
"""Generate the PSX disc-song title table: sequence SHA-256 -> the title the PSF set carries.

WHY THIS IS A GENERATED HEADER. A PSX disc keeps the SNTp songs as raw overlays (bank + sequence) with no
title anywhere in them; the titles exist only in the fixture set the project already ships its naming work
against (`CTPSX/*.psf` and `FFAPSX/FF6/*.psf`, whose file names carry the game's own track names). So a
detector on a user's disc finds a song by CONTENT -- the SHA-256 of its sequence bytes -- and looks the
title up here. The header holds hashes and title text only, never fixture bytes.

WHAT A SONG IS, for this table. A `.psf` here is a PS-X EXE image whose text is one SNTp overlay: a
descriptor (`u32 2, u32 0x0C, u32 seq_off`), the SNTp bank at +0x0C, then the sequence at `seq_off`. The
sequence region is the bytes from `seq_off` to the end of the overlay, with trailing zero padding trimmed
(the disc pads the region to the next overlay); the hash is SHA-256 over that trimmed region. The disc scan
(applied by `codec/psx/sntp_iso.cpp`) trims the same padding, so the same bytes hash the same way whether
they came from a .psf or a disc file.

USAGE
    python tools/make_psx_song_titles.py            # rewrite the generated header
    python tools/make_psx_song_titles.py --report   # print counts, no write

FIXTURES (gitignored; see .gitignore and docs/README): CTPSX/ct.psflib beside CTPSX/*.psf and
FFAPSX/FF6/ff6.psflib beside FFAPSX/FF6/*.psf. A missing fixture directory regenerates that game's table as
empty and says so -- the committed tables are what the build uses.
"""
from __future__ import annotations

import hashlib
import os
import re
import struct
import sys
import zlib

TOOLS_DIR = os.path.dirname(os.path.abspath(__file__))
REPO_ROOT = os.path.dirname(TOOLS_DIR)
OUT = os.path.join(REPO_ROOT, "core", "include", "akseq", "codec", "psx", "psx_song_titles_generated.h")

GAMES = {
    "ctpsx": os.path.join(REPO_ROOT, "CTPSX"),
    "ff6psx": os.path.join(REPO_ROOT, "FFAPSX", "FF6"),
}
TITLE_PREFIX = re.compile(r"^\d+[A-Za-z]?\s+")


def psf_sequence(path: str):
    """(sha256 hex of the trimmed sequence, title) for one SNTp .psf, or None when it is not one."""
    with open(path, "rb") as handle:
        raw = handle.read()
    if raw[:3] != b"PSF":
        return None
    compressed = struct.unpack_from("<I", raw, 8)[0]
    program = zlib.decompress(raw[16:16 + compressed])
    text_size = struct.unpack_from("<I", program, 0x1C)[0]
    overlay = program[0x800:0x800 + text_size]
    if len(overlay) < 12:
        return None
    bank_offset = struct.unpack_from("<I", overlay, 4)[0]
    seq_offset = struct.unpack_from("<I", overlay, 8)[0]
    if bank_offset != 0x0C or not (0x10 <= seq_offset < len(overlay)):
        return None
    if overlay[0x0C:0x10] != b"SNTp":
        return None
    seq = overlay[seq_offset:].rstrip(b"\x00")
    if len(seq) < 4 or seq[0] not in (0x22, 0x23) or seq[1] != 0x30 or not (1 <= seq[3] <= 64):
        return None
    stem = os.path.splitext(os.path.basename(path))[0]
    title = TITLE_PREFIX.sub("", stem).strip()
    return hashlib.sha256(seq).hexdigest(), (title or stem)


def scan_game(directory: str):
    """[(sha256, title)] for the game's .psf set, deduplicated by sequence hash (first name wins)."""
    if not os.path.isdir(directory):
        print("  missing fixture directory: %s (table left empty)" % directory)
        return []
    rows, seen = [], set()
    for name in sorted(os.listdir(directory)):
        if not name.lower().endswith(".psf"):
            continue
        found = psf_sequence(os.path.join(directory, name))
        if found is None:
            continue
        sha, title = found
        if sha in seen:
            continue
        seen.add(sha)
        rows.append((sha, title))
    rows.sort()
    return rows


def generator_digest() -> str:
    # The scheme tools/check_generated_provenance.py verifies: sha256 over sorted "relpath\0content".
    rel = "tools/make_psx_song_titles.py"
    hasher = hashlib.sha256()
    hasher.update(rel.encode("utf-8") + b"\0")
    with open(os.path.join(REPO_ROOT, rel), "rb") as handle:
        hasher.update(handle.read())
    return hasher.hexdigest()


def emit(tables: dict[str, list[tuple[str, str]]]) -> str:
    lines = [
        "// GENERATED FILE -- do not edit by hand. Regenerate with",
        "// GENERATED-PROVENANCE generator-sha256=%s generators=tools/make_psx_song_titles.py"
        % generator_digest(),
        "//     python tools/make_psx_song_titles.py",
        "//",
        "// WHERE THESE COME FROM. The PSX SNTp songs carry no title on the disc, so the title names in the",
        "// fixture sets are the only ones the project has: each `CTPSX/*.psf` / `FFAPSX/FF6/*.psf` is one",
        "// SNTp overlay whose text holds bank + sequence, and its file name carries the track name. This",
        "// table records SHA-256 over the sequence bytes (trailing zero padding trimmed) so a detector can",
        "// find the same song inside a disc image by CONTENT -- never by file name, offset or order. Only",
        "// hashes and title text are committed; no fixture byte ships in this header.",
        "//",
        "// COUNT: %s -- regenerated %s"
        % (", ".join("%s %d" % (game, len(rows)) for game, rows in tables.items()), "by the generator"),
        "#pragma once",
        "",
        "#include <cstddef>",
        "",
        "namespace akseq::codec::psx {",
        "",
        "struct PsxSongTitle {",
        "  const char* sha256;",
        "  const char* title;",
        "};",
        "",
    ]
    names = {"ctpsx": "kCtPsxSongTitles", "ff6psx": "kFf6PsxSongTitles"}
    for game, rows in tables.items():
        lines.append("// %s: %d sequence(s)" % (game, len(rows)))
        lines.append("inline constexpr PsxSongTitle %s[] = {" % names[game])
        for sha, title in rows:
            escaped = title.replace("\\", "\\\\").replace('"', '\\"')
            lines.append('    {"%s", "%s"},' % (sha, escaped))
        lines.append("};")
        lines.append("inline constexpr std::size_t %sCount = %d;"
                     % (names[game], len(rows)))
        lines.append("")
    lines.append("}  // namespace akseq::codec::psx")
    lines.append("")
    return "\n".join(lines)


def main(argv: list[str]) -> int:
    tables = {game: scan_game(path) for game, path in GAMES.items()}
    for game, rows in tables.items():
        print("%s: %d sequence title(s)" % (game, len(rows)))
    if "--report" in argv:
        return 0
    text = emit(tables)
    os.makedirs(os.path.dirname(OUT), exist_ok=True)
    with open(OUT, "w", encoding="utf-8", newline="\n") as handle:
        handle.write(text)
    print("wrote %s" % OUT)
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv))
