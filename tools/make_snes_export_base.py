#!/usr/bin/env python3
"""Generate the embedded SPC export bases for the FF4 / FF5 / FF6 / CT output drivers.

WHY THIS EXISTS
---------------
The user, 2026-10-18: "the user shouldn't have to 'supply their own base SPC' to grab its driver, why
aren't we supplying it for them?" The FF4/FF5/FF6 writers follow an UNEDITED `.spc` snapshot (its driver,
tables, sample bank and DSP state) and replace only the song's own bytes. Until now the user had to hand
the application a snapshot through an OPEN file picker. This tool builds the data the application can
supply itself: one complete, unedited snapshot per game, extracted from the reference snapshots the user
already provided.

WHAT IT WRITES
--------------
One committed header per game, beside the other generated SNES headers:

    core/include/akseq/codec/snes/ff4_export_base_generated.h
    core/include/akseq/codec/snes/ff5_export_base_generated.h
    core/include/akseq/codec/snes/ff6_export_base_generated.h
    core/include/akseq/codec/snes/ct_export_base_generated.h
    core/include/akseq/codec/snes/rd_export_base_generated.h

Each holds `kFf{4,5,6}ExportBase` / `kCtExportBase` / `kRdExportBase`, a `std::array<std::uint8_t, 65920>`
= the FULL `.spc` image (0x100-byte header + 0x10000 ARAM + 0x80 DSP), plus a comment naming the source
snapshot, its sha256 and the free song region. The application exposes them through
`suppliedSnesExportBase()` in `core/include/akseq/codec/snes/snes_export_base.h`.

WHICH SNAPSHOT IS CHOSEN
------------------------
The encoder writes the new song into the base snapshot's own song region and must never overwrite a
sample. A larger region lets more/longer songs be written, so for each game this reads every fixture
snapshot (`FF4SNES/*.spc`, `FF5SNES/*.spc`, `FF6SNES/*.spc`, `CTSNES/*.spc` - the user's own files,
gitignored) and picks the one with the LARGEST usable song region. The region is computed the way each
encoder computes it, not guessed:

  * FF4 (`ff4_spc_encode.cpp::readBaseFacts`): song start = the smallest non-zero of the eight track
    pointers at ARAM $2000; limit = the smallest present S-DSP sample-directory start above that region
    (DIR page = DSP register $5D, entries 0..79); capacity = limit - start. The encoder skips directory
    entries at or below its own base song's end, and a valid snapshot has no stale entry inside the song
    region, so "above the region start" and "above the base song's end" select the same limit.
  * FF5 (`ff5_spc_encode.cpp::Ff5Encoder::run`): the song always starts at ARAM $1C14; limit = the first
    present sample-directory start at or above it (FF5 directory = DSP register $5D page, 42 entries);
    capacity = limit - $1C14.
  * FF6 (`ff6_spc_encode.cpp::ff6SpcSongRegionCapacity`): the track region always starts at ARAM $1C24;
    the V4 header at $1C00 gives D/E (span = (E - D) mod 0x10000); capacity runs to the first byte that
    is not $FF after the region's own span plus the ROM's two-byte inter-song gap.
  * CT (`ff6_spc_encode.cpp::ff6SpcSongRegionCapacity` through the V4-CT probe): Chrono Trigger's
    rearranged V4-CT driver uploads its song to ARAM $2024 (its sequence-init immediate is
    `e8 24 8d 20 9a 00`, located by its own bytes because the loader's address moves in one rip), so the
    V4 header is at $2000 and the capacity is the same "own span + two-byte gap + $FF fill" scan as FF6's.
    A snapshot is accepted as CT's only when that CT immediate is present AND FF6's `e8 24 8d 1c` is not,
    so an FF6 snapshot dropped into CTSNES/ can never become the CT base.
  * RD (`rd_spc_encode.cpp::rdSpcSongRegionCapacity`/`probeRdSpc` and the shared V4 encoder's BsGame
    branch): Radical Dreamers' AKAO SNES V4 **BSGAME** driver uploads the song to ARAM $2424 (header
    $2400). Its captures do NOT put `$FF` fill after the base song's span - the game's sequence upload
    window is reused, so the byte after E is routinely other data - so FF6's fill scan would understate
    the region. The only boundary that must never be crossed is the resident sample bank: limit = the
    smallest used S-DSP sample-directory START above $2424 (DIR page = DSP register $5D; the DIR entry is
    START at +0 and LOOP at +2, so use the START word). Measured 24/24: region $2424..$3EFF, capacity
    6876 bytes. A snapshot is accepted only when the BSGAME command-length table, the V4 pitch table and
    the V4 note ladder are all at their measured driver-relative offsets and its own V4 header names 1..8
    in-region tracks.

The chosen snapshot is copied as-is. Nothing is synthesised, patched or re-sampled here: the application
supplies the user's own unedited image, exactly as the writers require.

PROVENANCE
----------
The fixtures are the user's own `.spc` captures and are never committed (.gitignore). The generated
headers are reference data extracted from those files for this application's own writer; they are not a
ROM and are not a redistribution of a game image. This follows the existing precedent for the generated
SNES headers (`make_ff5_rom_songs.py`, `make_ff6_slot_map.py`, ...).

USAGE
-----
    python tools/make_snes_export_base.py                    # write the four headers
    python tools/make_snes_export_base.py --report           # print the candidates and the choice, write nothing
    python tools/make_snes_export_base.py --only ct          # write only one driver's header (repeatable)

The header text is deterministic (same fixtures => byte-identical files), so a regeneration is a no-op in
git when nothing changed. `--only` exists because a fixture set that gained or lost a snapshot would move
the OLD bases' chosen source too; regenerating one driver's base must not silently rewrite another's.
"""

from __future__ import annotations

import argparse
import hashlib
import struct
import sys
from dataclasses import dataclass
from pathlib import Path
from typing import Callable, Optional

REPO_ROOT = Path(__file__).resolve().parent.parent

# The .spc container: 0x100-byte header, 0x10000 ARAM, 0x80 DSP registers. `snes_spc.h`'s static_asserts
# are the same three numbers; this is the writer's input contract, so a file of another shape is skipped.
HEADER_BYTES = 0x100
ARAM_BYTES = 0x10000
DSP_BYTES = 0x80
SNAPSHOT_BYTES = HEADER_BYTES + ARAM_BYTES + DSP_BYTES  # 65920
SPC_SIGNATURE = b"SNES-SPC700 Sound File Data"

# The four writers' fixed layout facts, from the encoder sources named in the module docstring.
FF4_SONG_HEADER = 0x2000  # eight little-endian track pointers
FF5_SONG_DATA = 0x1C14  # every FF5 song's stream base
FF6_SONG_HEADER = 0x1C00  # V4 header: D, E, ...
FF6_TRACK_REGION = 0x1C24  # the driver's own sequence-init immediate names this base
FF6_INTER_SONG_GAP = 2
# Chrono Trigger's rearranged V4-CT driver: the same 36-byte V4 header shape at ARAM $2000 and its song
# upload base $2024 (docs/94 §2.4; measured in all 92 CT `.spc` rips in this tree).
CT_SONG_HEADER = 0x2000
CT_TRACK_REGION = 0x2024
CT_INTER_SONG_GAP = 2
# CT's sequence-init immediate (`mov a,#$24 / mov y,#$20 / ...`), the one identity Python can check
# without porting the driver-table probe. It is searched for rather than assumed at an address because
# one CT rip's driver image sits $18 lower (docs/94 §2.4: $0C96 in 91 files, $0C99 in one).
CT_SEQUENCE_INIT = bytes.fromhex("e8248d209a00")

# RADICAL DREAMERS' AKAO SNES V4 **BSGAME** driver (the `rd` output driver). The driver image sits at
# ARAM $0200 in all 24 reference captures and the four tables the writer's probe checks are at fixed
# driver-relative offsets (measured on all 24; docs/137): command-length table at driver+$1664 = ARAM
# $1864, V4 pitch table at driver+$1DF5 = $1FF5, V4 note ladder at driver+$1E3B = $203B, and the vcmd
# address table at driver+$15EC = $17EC. The song is uploaded at ARAM $2424 with its 36-byte V4 header
# directly below at $2400 (the driver's own sequence-init block `e5 00 24 ... e8 24 8d 24 9a 00 da 00`
# relocates every track pointer against `$2424 - D`).
RD_DRIVER_BASE = 0x0200
RD_COMMAND_LENGTHS = 0x1664  # driver-relative
RD_PITCH_TABLE = 0x1DF5
RD_NOTE_LADDER = 0x1E3B
RD_SONG_HEADER = 0x2400
RD_TRACK_REGION = 0x2424
RD_PITCH_VALUES = (0x0879, 0x08FA, 0x0983, 0x0A14, 0x0AAD, 0x0B50,
                   0x0BFC, 0x0CB2, 0x0D74, 0x0E41, 0x0F1A, 0x1000)
# The BSGAME command table, the driver's own bytes at ARAM $1864 (VGMTrans BSGAME_VCMD_LEN_TABLE);
# verified 24/24 by `rd_region` below before a snapshot may become the base.
RD_BSGAME_COMMAND_LENGTHS = bytes([
    0x01, 0x02, 0x01, 0x02, 0x02, 0x03, 0x00, 0x03, 0x00, 0x02, 0x00, 0x01, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x00,
    0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x01, 0x01, 0x01, 0x00, 0x00, 0x00, 0x00, 0x01,
    0x02, 0x01, 0x02, 0x01, 0x03, 0x02, 0x01, 0x01, 0x01, 0x03, 0x00, 0x00, 0x01, 0x00, 0x00,
])
RD_V4_NOTE_LADDER = bytes([0xC0, 0x60, 0x40, 0x48, 0x30, 0x20, 0x24, 0x18, 0x10, 0x0C, 0x08, 0x06, 0x04, 0x03])


OUT_DIR = REPO_ROOT / "core" / "include" / "akseq" / "codec" / "snes"

FIXTURE_DIRS = {
    "ff4": REPO_ROOT / "FF4SNES",
    "ff5": REPO_ROOT / "FF5SNES",
    "ff6": REPO_ROOT / "FF6SNES",
    "ct": REPO_ROOT / "CTSNES",
    "rd": REPO_ROOT / "RDSNES",
}

BASE_NAMES = {
    "ff4": "kFf4ExportBase",
    "ff5": "kFf5ExportBase",
    "ff6": "kFf6ExportBase",
    "ct": "kCtExportBase",
    "rd": "kRdExportBase",
}

# WHAT THE GENERATED HEADER CALLS EACH DRIVER. The three SNES bases keep their original prose word for
# word, so regenerating them from an unchanged fixture set is a no-op in git.
DRIVER_LABELS = {"ff4": "FF4", "ff5": "FF5", "ff6": "FF6", "ct": "CHRONO TRIGGER (V4-CT)",
                 "rd": "RADICAL DREAMERS (V4-BSGAME)"}
DRIVER_SCAN_LABELS = {"ff4": "FF4", "ff5": "FF5", "ff6": "FF6", "ct": "CT (V4-CT)",
                      "rd": "RD (V4-BSGAME)"}
# The one sentence that names the writer, wrapped exactly as the committed FF4/FF5/FF6 headers wrap it.
BASE_SENTENCES = {
    "ff4": [
        '// its driver, why aren\'t we supplying it for them?" The FF4/FF5/FF6 writers follow an',
        "// UNEDITED .spc snapshot and replace only the song's own bytes. This is that snapshot,",
        "// supplied by the application so Export never asks the user for one.",
    ],
    "ff5": [
        '// its driver, why aren\'t we supplying it for them?" The FF4/FF5/FF6 writers follow an',
        "// UNEDITED .spc snapshot and replace only the song's own bytes. This is that snapshot,",
        "// supplied by the application so Export never asks the user for one.",
    ],
    "ff6": [
        '// its driver, why aren\'t we supplying it for them?" The FF4/FF5/FF6 writers follow an',
        "// UNEDITED .spc snapshot and replace only the song's own bytes. This is that snapshot,",
        "// supplied by the application so Export never asks the user for one.",
    ],
    "ct": [
        '// its driver, why aren\'t we supplying it for them?" The Chrono Trigger (V4-CT) writer',
        "// follows an UNEDITED .spc snapshot and replaces only the song's own bytes. This is that",
        "// snapshot, supplied by the application so Export never asks the user for one.",
    ],
    "rd": [
        '// its driver, why aren\'t we supplying it for them?" The Radical Dreamers (V4-BSGAME) writer',
        "// follows an UNEDITED .spc snapshot and replaces only the song's own bytes. This is that",
        "// snapshot, supplied by the application so Export never asks the user for one.",
    ],
}

# The FF6 driver's sequence-init immediate (docs/49 §3): `e8 24 8d 1c` at ARAM $0ACD. Snapshots of the V4
# family whose driver sits elsewhere (Romancing SaGa 2, Chrono Trigger) will not carry these bytes at that
# address; the FF6 fixtures are preferred by this signal, but it is a PREFERENCE, not the region rule - the
# encoder's own probe is the final validation and the export proof runs it.
FF6_SEQUENCE_INIT_AT = 0x0ACD
FF6_SEQUENCE_INIT = bytes.fromhex("e8248d1c")


@dataclass
class Candidate:
    driver: str
    path: Path
    snapshot: bytes
    region_start: int
    region_limit: int
    note: str
    # True when the snapshot carries a positive identity signal for the game whose driver we want, above and
    # beyond "it was in this folder": today only FF6 checks the documented sequence-init immediate. Snapshots
    # without it are still valid V4 images and are kept as a fallback, but a preferred one wins when present.
    preferred: bool = True

    @property
    def region_bytes(self) -> int:
        return self.region_limit - self.region_start


def read_snapshot(path: Path) -> Optional[bytes]:
    """The first 65,920 bytes of an `.spc`, or None when the file is not a full SPC image."""
    try:
        data = path.read_bytes()
    except OSError as exc:  # a permission problem is a skip, not a crash
        print(f"  skip {path.name}: {exc}", file=sys.stderr)
        return None
    if len(data) < SNAPSHOT_BYTES:
        print(f"  skip {path.name}: {len(data)} byte(s), shorter than a full SPC image", file=sys.stderr)
        return None
    if not data.startswith(SPC_SIGNATURE):
        print(f"  skip {path.name}: missing the SPC signature", file=sys.stderr)
        return None
    return data[:SNAPSHOT_BYTES]


def aram(snapshot: bytes) -> bytes:
    return snapshot[HEADER_BYTES : HEADER_BYTES + ARAM_BYTES]


def dsp(snapshot: bytes) -> bytes:
    return snapshot[HEADER_BYTES + ARAM_BYTES :]


def u16(data: bytes, at: int) -> int:
    return struct.unpack_from("<H", data, at)[0]


def ff4_region(snapshot: bytes) -> Optional[tuple[int, int, str]]:
    """FF4's song region, computed as `readBaseFacts` does."""
    mem = aram(snapshot)
    pointers = [u16(mem, FF4_SONG_HEADER + 2 * i) for i in range(8)]
    active = [pointer for pointer in pointers if pointer]
    if not active:
        return None
    start = min(active)
    header_end = FF4_SONG_HEADER + 16
    if start < header_end or start >= ARAM_BYTES:
        return None  # no song region to write into
    directory_page = dsp(snapshot)[0x5D] << 8
    starts: list[int] = []
    for slot in range(80):
        at = directory_page + 4 * slot
        if at + 3 >= ARAM_BYTES:
            break
        sample_start = u16(mem, at)
        if sample_start in (0, 0xFFFF) or sample_start <= start:
            continue
        starts.append(sample_start)
    if starts:
        limit = min(starts)
        note = f"first sample-directory start above the region: ${limit:04X}"
    else:
        limit = 0xC000  # `findSampleStart`'s documented conservative fallback
        note = "no sample-directory entry found; conservative $C000 cap"
    if limit <= start:
        return None
    return start, limit, note


def ff5_region(snapshot: bytes) -> Optional[tuple[int, int, str]]:
    """FF5's song region, computed as `Ff5Encoder::run` does."""
    mem = aram(snapshot)
    directory_page = dsp(snapshot)[0x5D] << 8
    limit = ARAM_BYTES
    for slot in range(42):
        at = directory_page + 4 * slot
        if at + 4 > ARAM_BYTES:
            break
        sample_start = u16(mem, at)
        if sample_start in (0, 0xFFFF):
            continue
        if sample_start < FF5_SONG_DATA:
            continue
        limit = min(limit, sample_start)
    if limit <= FF5_SONG_DATA:
        return None
    return FF5_SONG_DATA, limit, f"first present sample start: ${limit:04X}"


def ff6_region(snapshot: bytes) -> Optional[tuple[int, int, str]]:
    """FF6's song region, computed as `ff6SpcSongRegionCapacity` does."""
    mem = aram(snapshot)
    d = u16(mem, FF6_SONG_HEADER)
    e = u16(mem, FF6_SONG_HEADER + 2)
    span = (e - d) & 0xFFFF
    if span < 1:
        return None
    if FF6_TRACK_REGION + span > ARAM_BYTES:
        return None
    scan = min(FF6_TRACK_REGION + span + FF6_INTER_SONG_GAP, ARAM_BYTES)
    while scan < ARAM_BYTES and mem[scan] == 0xFF:
        scan += 1
    if scan <= FF6_TRACK_REGION:
        return None
    note = (f"own span {span} byte(s) + $FF fill; "
            f"{'sequence-init immediate present' if mem[FF6_SEQUENCE_INIT_AT:FF6_SEQUENCE_INIT_AT + 4] == FF6_SEQUENCE_INIT else 'sequence-init immediate not at $0ACD'}")
    return FF6_TRACK_REGION, scan, note


def rd_region(snapshot: bytes) -> Optional[tuple[int, int, str]]:
    """Radical Dreamers' song region, the V4-BSGAME sibling of `ff6_region`.

    The base must be a snapshot of RD's own BSGAME driver. Python cannot port the whole probe, so it
    checks the four tables the probe checks, at the driver-relative offsets measured on all 24 captures
    (command lengths at driver+$1664, pitch table at +$1DF5, note ladder at +$1E3B), plus the V4 header at
    $2400. The region rule is NOT FF6's `$FF`-fill scan: RD captures leave other data after the song and
    the first byte after E is routinely not `$FF` (the game's sequence upload window is reused), so the
    only boundary that must never be crossed is the resident sample bank. The S-DSP DIR page (DSP $5D =
    $2200 in every capture) holds 4-byte entries: START at +0, LOOP at +2 (the Lead's correction of
    2026-10-24 - slot 0's START is $3F00 and its LOOP is $3F1B; using the loop word would claim 27 bytes
    of slot 0's sample). So limit = the smallest used DIR START above the region start, ignoring 0 and
    $FFFF, and capacity = limit - $2424 = 6876 bytes in all 24 captures.
    """
    mem = aram(snapshot)
    driver = RD_DRIVER_BASE
    if mem[driver + RD_COMMAND_LENGTHS: driver + RD_COMMAND_LENGTHS + len(RD_BSGAME_COMMAND_LENGTHS)] != \
            RD_BSGAME_COMMAND_LENGTHS:
        return None
    pitch = b"".join(struct.pack("<H", value) for value in RD_PITCH_VALUES)
    if mem[driver + RD_PITCH_TABLE: driver + RD_PITCH_TABLE + len(pitch)] != pitch:
        return None
    if mem[driver + RD_NOTE_LADDER: driver + RD_NOTE_LADDER + len(RD_V4_NOTE_LADDER)] != RD_V4_NOTE_LADDER:
        return None
    d = u16(mem, RD_SONG_HEADER)
    e = u16(mem, RD_SONG_HEADER + 2)
    span = (e - d) & 0xFFFF
    if span < 1 or RD_TRACK_REGION + span > ARAM_BYTES:
        return None
    present = 0
    for track in range(8):
        pointer = u16(mem, RD_SONG_HEADER + 4 + 2 * track)
        if pointer == e:  # a pointer equal to E is this format's NULL
            continue
        if ((pointer - d) & 0xFFFF) >= span:
            return None
        present += 1
    if present == 0:
        return None
    directory_page = dsp(snapshot)[0x5D] << 8
    # The S-DSP sample directory is a 256-byte table at the page the DIR register ($5D) names: 64 entries
    # of 4 bytes. It must NOT be iterated past slot 63: the next bytes ($2300/$2380) are the RD driver's
    # per-slot tuning page and per-program envelope page, which are not sample starts.
    if directory_page + 4 * 64 > ARAM_BYTES:
        return None
    starts = []
    for slot in range(64):
        at = directory_page + 4 * slot
        sample_start = u16(mem, at)  # START word; the LOOP word at +2 is not a boundary
        if sample_start in (0, 0xFFFF) or sample_start <= RD_TRACK_REGION:
            continue
        starts.append(sample_start)
    if not starts:
        return None
    limit = min(starts)
    if limit <= RD_TRACK_REGION:
        return None
    note = (f"first used S-DSP sample-directory START above the region: ${limit:04X} "
            f"(DIR page ${directory_page:04X}, 64 slots; entry = START word at +0, LOOP at +2); "
            f"own span {span} byte(s), which fits inside the {limit - RD_TRACK_REGION} byte(s) usable")
    return RD_TRACK_REGION, limit, note


def ct_region(snapshot: bytes) -> Optional[tuple[int, int, str]]:
    """Chrono Trigger's song region, the V4-CT sibling of `ff6_region`.

    The base must be a snapshot of CT's OWN rearranged driver: the FF6 identity immediate must be absent
    and CT's own `e8 24 8d 20 9a 00` must be there, because a base of the wrong variant would make the
    encoder refuse it (its probe checks the variant's tables) or - worse - write a song the CT driver
    cannot start. The song region then comes from the V4 header the CT driver uploads: the init routine's
    immediate names the track region ($2024 in the corpus, read from the immediate so the one $18-shifted
    rip still works), the header sits 0x24 bytes below it, and D/E give the song's own span.
    """
    mem = aram(snapshot)
    if mem[FF6_SEQUENCE_INIT_AT:FF6_SEQUENCE_INIT_AT + 4] == FF6_SEQUENCE_INIT:
        return None  # FF6's own driver, not CT's rearranged copy
    init = mem.find(CT_SEQUENCE_INIT)
    if init < 0:
        return None
    region = (mem[init + 3] << 8) | 0x24  # the immediate's `mov y,#$20` is the region's high byte
    header = region - 0x24
    if header < 0 or header + 0x24 > ARAM_BYTES:
        return None
    d = u16(mem, header)
    e = u16(mem, header + 2)
    span = (e - d) & 0xFFFF
    if span < 1 or region + span > ARAM_BYTES:
        return None
    present = 0
    for track in range(8):
        pointer = u16(mem, header + 4 + 2 * track)
        if pointer == e:  # a pointer equal to E is this format's NULL
            continue
        if ((pointer - d) & 0xFFFF) >= span:
            return None
        present += 1
    if present == 0:
        return None
    scan = min(region + span + CT_INTER_SONG_GAP, ARAM_BYTES)
    while scan < ARAM_BYTES and mem[scan] == 0xFF:
        scan += 1
    if scan <= region:
        return None
    note = (f"own span {span} byte(s) + $FF fill; CT sequence-init immediate at ARAM "
            f"${init:04X} (song base ${region:04X})")
    return region, scan, note


REGION_READERS: dict[str, Callable[[bytes], Optional[tuple[int, int, str]]]] = {
    "ff4": ff4_region,
    "ff5": ff5_region,
    "ff6": ff6_region,
    "ct": ct_region,
    "rd": rd_region,
}

# The order the tool writes them in (a stable listing; `--only` overrides it).
DRIVERS = ("ff4", "ff5", "ff6", "ct", "rd")


def collect(driver: str) -> list[Candidate]:
    directory = FIXTURE_DIRS[driver]
    if not directory.is_dir():
        print(f"{driver}: fixture directory {directory} is missing", file=sys.stderr)
        return []
    reader = REGION_READERS[driver]
    candidates: list[Candidate] = []
    for path in sorted(directory.glob("*.spc")):
        snapshot = read_snapshot(path)
        if snapshot is None:
            continue
        region = reader(snapshot)
        if region is None:
            continue
        start, limit, note = region
        preferred = True
        if driver == "ff6":
            # The documented FF6/V4 driver carries `e8 24 8d 1c` (load X, set the song base to $1C24) at
            # ARAM $0ACD. A V4-family snapshot whose driver sits elsewhere (RS2, Chrono Trigger) will not,
            # so this is the one identity check Python can make without porting the driver-table probe.
            preferred = aram(snapshot)[FF6_SEQUENCE_INIT_AT:FF6_SEQUENCE_INIT_AT + 4] == FF6_SEQUENCE_INIT
        candidates.append(Candidate(driver, path, snapshot, start, limit, note, preferred))
    return candidates


def choose(candidates: list[Candidate]) -> Optional[Candidate]:
    """Largest usable song region; preferred snapshots first, ties broken by file name.

    The name tie-break is deliberately ASCENDING: the games' own numbered songs (`01 The Prelude.spc`,
    `101 Ahead on our Way.spc`, `315a Ending Theme (part 1).spc`) sort before the diagnostic/hacked copies
    that also sit in these folders, so a tie picks the ordinary reference capture. The output is
    deterministic: same fixtures in, same header out.
    """
    if not candidates:
        return None
    pool = [c for c in candidates if c.preferred] or candidates
    best_region = max(c.region_bytes for c in pool)
    tied = [c for c in pool if c.region_bytes == best_region]
    return min(tied, key=lambda c: c.path.name)


def sha256_hex(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def emit_header(driver: str, chosen: Candidate, scanned: int) -> str:
    name = BASE_NAMES[driver]
    source_sha = sha256_hex(chosen.path.read_bytes())
    snapshot_sha = sha256_hex(chosen.snapshot)
    lines: list[str] = []
    lines.append("// GENERATED FILE - do not edit by hand.")
    lines.append("// Regenerate with: python tools/make_snes_export_base.py")
    lines.append("//")
    lines.append(f"// THE DRIVER BASE 8CETRA SUPPLIES FOR THE {DRIVER_LABELS[driver]} OUTPUT DRIVER.")
    lines.append("//")
    lines.append("// The user, 2026-10-18: \"the user shouldn't have to 'supply their own base SPC' to grab")
    lines.extend(BASE_SENTENCES[driver])
    lines.append("//")
    lines.append(f"// SOURCE SNAPSHOT: {chosen.path.name} ({scanned} fixtures scanned for "
                 f"{DRIVER_SCAN_LABELS[driver]}; this")
    lines.append("// one has the largest usable song region, which is the room the writer has for the song).")
    lines.append(f"// source file sha256:    {source_sha}")
    lines.append(f"// embedded image sha256: {snapshot_sha}  (the first {SNAPSHOT_BYTES} bytes, what is emitted below)")
    lines.append(f"// song region:           ARAM ${chosen.region_start:04X}..${chosen.region_limit - 1:04X}, "
                 f"{chosen.region_bytes} byte(s) usable")
    lines.append(f"// region rule:           {chosen.note}")
    lines.append("//")
    lines.append("// REFERENCE DATA extracted from the user's own reference snapshot; the fixtures are")
    lines.append("// gitignored and never committed, and this is not a ROM or a redistributable game image.")
    lines.append(f"// The layout is exactly the .spc container (0x100 header + 0x10000 ARAM + 0x80 DSP),")
    lines.append(f"// the same {SNAPSHOT_BYTES}-byte shape `SpcSnapshot::fromBytes` validates.")
    lines.append("#pragma once")
    lines.append("")
    lines.append("#include <array>")
    lines.append("#include <cstdint>")
    lines.append("")
    lines.append("namespace akseq::codec::snes {")
    lines.append("")
    lines.append(f"inline constexpr std::array<std::uint8_t, {SNAPSHOT_BYTES}> {name} = {{")
    for at in range(0, SNAPSHOT_BYTES, 16):
        chunk = chosen.snapshot[at : at + 16]
        lines.append("    " + ", ".join(f"0x{byte:02X}" for byte in chunk) + ",")
    lines.append("};")
    lines.append("")
    lines.append("}  // namespace akseq::codec::snes")
    lines.append("")
    return "\n".join(lines)


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--report", action="store_true",
                        help="print the candidates and the chosen snapshot per game; write no headers")
    parser.add_argument("--only", action="append", choices=list(DRIVERS), metavar="DRIVER",
                        help="write (or report) only this driver's base; repeatable. Default: all four")
    args = parser.parse_args(argv)
    drivers = tuple(args.only) if args.only else DRIVERS

    if args.report:
        for driver in drivers:
            candidates = collect(driver)
            print(f"{driver}: {len(candidates)} usable snapshot(s), "
                  f"{sum(1 for c in candidates if c.preferred)} preferred")
            for candidate in sorted(candidates, key=lambda c: (-c.region_bytes, c.path.name))[:5]:
                marker = " " if candidate.preferred else "!"
                print(f" {marker}{candidate.region_bytes:6d} byte region at ${candidate.region_start:04X}  "
                      f"{candidate.path.name}  [{candidate.note}]")
            chosen = choose(candidates)
            if chosen is None:
                print(f"{driver}: NO USABLE SNAPSHOT")
            else:
                print(f"  chosen: {chosen.path.name}  "
                      f"({chosen.region_bytes} byte(s), sha256 {sha256_hex(chosen.snapshot)[:16]}...)")
        return 0

    failures = 0
    OUT_DIR.mkdir(parents=True, exist_ok=True)
    for driver in drivers:
        candidates = collect(driver)
        chosen = choose(candidates)
        if chosen is None:
            print(f"{driver}: FAILED - no usable fixture snapshot in {FIXTURE_DIRS[driver]}", file=sys.stderr)
            failures += 1
            continue
        output = OUT_DIR / f"{driver}_export_base_generated.h"
        text = emit_header(driver, chosen, len(candidates))
        if output.exists() and output.read_text(encoding="utf-8") == text:
            print(f"{driver}: up to date ({output.name})")
            continue
        output.write_text(text, encoding="utf-8", newline="\n")
        print(f"{driver}: wrote {output.relative_to(REPO_ROOT)}  "
              f"source={chosen.path.name} region={chosen.region_bytes} byte(s) "
              f"({chosen.region_start:#06x}..{chosen.region_limit - 1:#06x})")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
