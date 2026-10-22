#!/usr/bin/env python3
"""Build a SYNTHETIC Final Fantasy VII test disc from the gitignored FF7PSF/ fixture set.

TEST-ONLY TOOL. It exists so the application's ISO source can be exercised end to end on a machine
with no retail disc: the reader, the FF7 identification, the music scan/decode and the sound-effect
tab. No third-party dependencies (Python 3 standard library only), deterministic output.

WHAT IT WRITES, AND WHERE. Exactly one output tree: the path given on the command line (plus the
optional raw-2352 `.bin` and its `.cue` beside it). It never copies fixture data anywhere else, and
nothing it writes is committed: everything under `scratch/`/`build*/` is gitignored, and the fixture
itself (FF7PSF/) is gitignored too.

WHAT THE IMAGE CONTAINS
  * SOUND/INSTR.ALL, INSTR.DAT, INSTR2.ALL, INSTR2.DAT - sliced from the fixture psflib's own
    decompressed program image at the layout this round measured:
        load VMA 0x80010000, image 0x1e0000 bytes
        INSTR.ALL   at image +0x0e0000 (0x076000 bytes, i.e. ..0x156000)
        INSTR.DAT   at image +0x156000 (0x002000 bytes)
        INSTR2.ALL  at image +0x158000 (0x03e000 bytes, i.e. ..0x196000)
        INSTR2.DAT  at image +0x196000 (0x002000 bytes)
  * SOUND/EFFECT.ALL - a SYNTHETIC 0xC800-byte bank in the FF7 driver's own layout (1024 slots x two
    u16 stream offsets at 0, stream bytes at +0x1000, 0xFFFF = absent). The effect streams are
    composed here from documented AKAO command bytes; none of the retail bank's bytes are copied.
  * Module files carrying REAL AKAO sequences from the fixture's `*.minipsf` programs (each mini's
    decompressed program is a PS-X EXE whose text holds the sequence at VMA 0x801d0000; the blob is
    AKAO + header size bytes):
        FIELD/FLEVEL.DAT  several sequences, back to back        (uncompressed carrier)
        MINI/SENSUI.SND   one sequence                            (raw .SND, uncompressed)
        MINI/CHOCOBO.BIN  a DUPLICATE of one seeded sequence id   (proves scan dedupe)
        BATTLE/BATTLE.X   8-byte header + gzip of several sequences (FF7's real module carrier form)
  * SYSTEM.CNF with the US boot executable name, and SCUS_941.63 as a placeholder file (the reader
    only uses SYSTEM.CNF's BOOT line as identification evidence).

USAGE
  python tools/make_ff7_test_iso.py scratch/lead/ff7-synthetic.iso
  python tools/make_ff7_test_iso.py scratch/lead/ff7-synthetic.iso --raw-bin
  python tools/make_ff7_test_iso.py OUT.iso --fixture FF7PSF --seed-count 8

The disc is a valid ISO9660 image: 2048-byte user sectors, primary volume descriptor at LBA 16, a
terminator, both path tables, recursive directory records, extents and sizes in both-endian form.
`--raw-bin` also writes the same image as a raw 2352-byte Mode 2 Form 1 track plus a `.cue`, so both
disc forms the reader accepts can be exercised through the CLI.
"""

import argparse
import os
import struct
import sys
import zlib

REPO_ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DEFAULT_FIXTURE = os.path.join(REPO_ROOT, "FF7PSF")

# The fixture psflib's measured flattened program: the image the FF7 PSF set plays from.
IMAGE_LOAD_VMA = 0x80010000
IMAGE_BYTES = 0x1E0000
SEQUENCE_VMA = 0x801D0000
INSTR_ALL_OFFSET = 0x0E0000
INSTR_DAT_OFFSET = 0x156000
INSTR2_ALL_OFFSET = 0x158000
INSTR2_DAT_OFFSET = 0x196000
INSTR_DAT_BYTES = 0x2000
INSTR2_DAT_BYTES = 0x2000

# SOUND/EFFECT.ALL, from the FF7 driver's own loader (`system_akao_load_effect` copies 0xC800 bytes;
# `system_akao_sound_get_sequence` indexes 1024 slots of two u16 byte offsets at 0 and addresses the
# stream bytes at +0x1000).
EFFECT_ALL_BYTES = 0xC800
EFFECT_STREAM_BASE = 0x1000
EFFECT_SLOT_COUNT = 0x400


def _le16(value):
    return struct.pack("<H", value)


def _le32(value):
    return struct.pack("<I", value)


def _be32(value):
    return struct.pack(">I", value)


# ---------------------------------------------------------------------------
# The fixture: PSF1 program -> PS-X EXE text, and the song / instrument data
# ---------------------------------------------------------------------------


def read_psf(path):
    """Return (decompressed program bytes, tag bytes) from a PSF1 fixture file."""
    with open(path, "rb") as handle:
        blob = handle.read()
    if blob[:3] != b"PSF" or blob[3] != 0x01:
        raise ValueError("%s is not a PSF1 file" % path)
    reserved_size, program_size, _crc = struct.unpack_from("<III", blob, 4)
    program = zlib.decompress(blob[16 : 16 + program_size])
    tags = blob[16 + program_size :]
    return program, tags


def psx_exe_text(program, what):
    if program[:8] != b"PS-X EXE":
        raise ValueError("%s: the program is not a PS-X EXE" % what)
    text_vma, text_size = struct.unpack_from("<II", program, 0x18)
    text = program[0x800 : 0x800 + text_size]
    if len(text) != text_size:
        raise ValueError("%s: the PS-X EXE text is truncated" % what)
    return text_vma, text


def parse_tags(tags):
    values = {}
    for line in tags.decode("utf-8", "replace").splitlines():
        if "=" in line:
            key, value = line.split("=", 1)
            values.setdefault(key, value)
    return values


def fixture_image(fixture_dir):
    path = os.path.join(fixture_dir, "Final Fantasy 7.psflib")
    program, _tags = read_psf(path)
    text_vma, text = psx_exe_text(program, path)
    if text_vma != IMAGE_LOAD_VMA:
        raise ValueError("%s: text VMA is 0x%08X, expected 0x%08X" % (path, text_vma, IMAGE_LOAD_VMA))
    if len(text) < IMAGE_BYTES:
        raise ValueError("%s: text is %d bytes, shorter than the measured 0x%X image" % (path, len(text), IMAGE_BYTES))
    return text


def fixture_songs(fixture_dir, limit):
    """The first `limit` minipsf songs, in fixture name order: (id, title, raw AKAO blob)."""
    songs = []
    names = sorted(name for name in os.listdir(fixture_dir) if name.lower().endswith(".minipsf"))
    for name in names:
        path = os.path.join(fixture_dir, name)
        program, tags = read_psf(path)
        text_vma, text = psx_exe_text(program, path)
        sequence_offset = SEQUENCE_VMA - text_vma
        if sequence_offset < 0 or sequence_offset + 0x10 > len(text):
            raise ValueError("%s: no sequence at VMA 0x%08X" % (path, SEQUENCE_VMA))
        if text[sequence_offset : sequence_offset + 4] != b"AKAO":
            raise ValueError("%s: no AKAO header at VMA 0x%08X" % (path, SEQUENCE_VMA))
        song_id = struct.unpack_from("<H", text, sequence_offset + 4)[0]
        length = 0x10 + struct.unpack_from("<H", text, sequence_offset + 6)[0]
        blob = text[sequence_offset : sequence_offset + length]
        if len(blob) != length:
            raise ValueError("%s: the AKAO sequence is truncated" % path)
        title = parse_tags(tags).get("title", name)
        songs.append((song_id, title, blob))
        if len(songs) >= limit:
            break
    if not songs:
        raise ValueError("no *.minipsf files in %s" % fixture_dir)
    return songs


# ---------------------------------------------------------------------------
# SOUND/EFFECT.ALL: the driver's table + synthetic one-shot streams
# ---------------------------------------------------------------------------


def make_effect_all():
    """A synthetic EFFECT.ALL in the FF7 driver's layout.

    The effect streams are composed from documented AKAO command bytes (0xA1 load instrument, 0xA5
    octave, 0xA8 volume, 0xAA pan, 0xC2 reverb on, note bytes < 0x9A, 0xA0 finish). They are NOT
    copied from the retail bank, so this tool ships no game data beyond the fixture-derived sequences
    the caller asked it to seed.
    """
    streams = [
        bytes([0xA1, 0x04, 0xA5, 0x04, 0xA8, 0x60, 0xAA, 0x40, 0xC2, 0x50, 0xA0]),  # one note
        bytes([0xA1, 0x05, 0xA5, 0x03, 0xA8, 0x50, 0xB1, 0x20, 0x30, 0xA0]),  # another note
        bytes([0xA1, 0x06, 0xA5, 0x04, 0xAA, 0x30, 0x40, 0x20, 0xA0]),  # a short phrase
        bytes([0xA1, 0x04, 0xA5, 0x05, 0x50, 0x60, 0x70, 0xA0]),  # three-note phrase
    ]
    # Lay the streams out back to back from +0x1000; two sounds are two-layer (both streams at once).
    placements = {
        0: [0, 1],  # two one-note layers (the menu-beep shape from the public research thread)
        1: [2],
        2: [3],
        3: [1],
    }
    body = bytearray()
    stream_offset = {}
    for index, stream in enumerate(streams):
        stream_offset[index] = len(body)
        body += stream

    bank = bytearray(EFFECT_ALL_BYTES)
    for slot in range(EFFECT_SLOT_COUNT):
        struct.pack_into("<HH", bank, slot * 4, 0xFFFF, 0xFFFF)
    for sound_id, layers in placements.items():
        offsets = [stream_offset[layer] for layer in layers]
        first = offsets[0]
        second = offsets[1] if len(offsets) > 1 else 0xFFFF
        struct.pack_into("<HH", bank, sound_id * 4, first, second)
    bank[EFFECT_STREAM_BASE : EFFECT_STREAM_BASE + len(body)] = body
    return bytes(bank)


# ---------------------------------------------------------------------------
# ISO9660 writer (2048-byte user sectors)
# ---------------------------------------------------------------------------

ISO_SECTOR = 2048
VOLUME_ID = "FINAL FANTASY VII"
SYSTEM_ID = "PLAYSTATION"
FIXED_DATE = (97, 1, 31, 0, 0, 0, 0)  # year-1900, month, day, hour, minute, second, GMT offset
FIXED_DATE_TEXT = b"1997013100000000\x00"


def _dir_record(name, extent, size, flags):
    length = 33 + len(name)
    if len(name) % 2 == 0:
        length += 1  # pad to an even record length
    record = bytearray(length)
    record[0] = length
    record[1] = 0  # extended attribute record length
    record[2:6] = _le32(extent)
    record[6:10] = _be32(extent)
    record[10:14] = _le32(size)
    record[14:18] = _be32(size)
    record[18:25] = bytes(FIXED_DATE)
    record[25] = flags
    record[26] = 0
    record[27] = 0
    record[28:30] = _le16(1)
    record[30:32] = struct.pack(">H", 1)
    record[32] = len(name)
    record[33 : 33 + len(name)] = name
    return bytes(record)


def _path_table(entries, big_endian):
    out = bytearray()
    for name, extent, parent in entries:
        out.append(len(name))
        out.append(0)
        if big_endian:
            out += _be32(extent)
            out += struct.pack(">H", parent)
        else:
            out += _le32(extent)
            out += _le16(parent)
        out += name
        if len(name) % 2 == 1:
            out.append(0)
    return bytes(out)


def build_iso(files):
    """Build an ISO9660 image (2048-byte sectors) from {path: bytes}."""
    # Directory set and children.
    directories = {""}
    for path in files:
        parts = path.split("/")
        for depth in range(1, len(parts)):
            directories.add("/".join(parts[:depth]))
    directory_list = [""] + sorted(directories - {""})
    parent_of = {"" : ""}
    for directory in directory_list[1:]:
        parent_of[directory] = directory.rpartition("/")[0]

    files_by_dir = {directory: [] for directory in directory_list}
    for path in sorted(files):
        files_by_dir[path.rpartition("/")[0]].append(path.rpartition("/")[2])
    dirs_by_dir = {directory: [] for directory in directory_list}
    for directory in directory_list:
        if directory == "":
            continue
        parent = parent_of[directory]
        dirs_by_dir[parent].append(directory.rpartition("/")[2])

    # LBA layout: system area 0-15, PVD 16, terminator 17, path tables 18-19, directories, files.
    root_lba = 20
    dir_lba = {}
    next_lba = root_lba
    for directory in directory_list:
        dir_lba[directory] = next_lba
        next_lba += 1
    file_lba = {}
    for path in sorted(files):
        file_lba[path] = next_lba
        next_lba += (len(files[path]) + ISO_SECTOR - 1) // ISO_SECTOR
    total_sectors = next_lba
    image = bytearray(total_sectors * ISO_SECTOR)

    # Path tables (root first, then each directory level in path order).
    ordered = [(b"\x00", root_lba, 1)]
    for index, directory in enumerate(directory_list[1:], start=2):
        name = directory.rpartition("/")[2].encode("ascii")
        parent_index = directory_list.index(parent_of[directory]) + 1
        ordered.append((name, dir_lba[directory], parent_index))
    little_table = _path_table(ordered, big_endian=False)
    big_table = _path_table(ordered, big_endian=True)
    if len(little_table) > ISO_SECTOR or len(big_table) > ISO_SECTOR:
        raise ValueError("path table does not fit one sector")
    image[18 * ISO_SECTOR : 18 * ISO_SECTOR + len(little_table)] = little_table
    image[19 * ISO_SECTOR : 19 * ISO_SECTOR + len(big_table)] = big_table

    # Directory records.
    for directory in directory_list:
        parent = parent_of[directory]
        entries = []
        entries.append(_dir_record(b"\x00", dir_lba[directory], ISO_SECTOR, 0x02))
        entries.append(_dir_record(b"\x01", dir_lba[parent], ISO_SECTOR, 0x02))
        children = [(name, 0x02) for name in dirs_by_dir[directory]]
        children += [(name, 0x00) for name in files_by_dir[directory]]
        for name, flags in sorted(children):
            if flags == 0x02:
                full = (directory + "/" + name) if directory else name
                entries.append(_dir_record(name.encode("ascii"), dir_lba[full], ISO_SECTOR, flags))
            else:
                full = (directory + "/" + name) if directory else name
                entries.append(
                    _dir_record(name.encode("ascii") + b";1", file_lba[full], len(files[full]), flags)
                )
        data = b"".join(entries)
        if len(data) > ISO_SECTOR:
            raise ValueError("directory %r does not fit one sector" % directory)
        base = dir_lba[directory] * ISO_SECTOR
        image[base : base + len(data)] = data

    # File data.
    for path in sorted(files):
        base = file_lba[path] * ISO_SECTOR
        image[base : base + len(files[path])] = files[path]

    # Primary volume descriptor (sector 16).
    pvd = bytearray(ISO_SECTOR)
    pvd[0] = 1
    pvd[1:6] = b"CD001"
    pvd[6] = 1
    pvd[8:40] = SYSTEM_ID.encode("ascii").ljust(32, b" ")
    pvd[40:72] = VOLUME_ID.encode("ascii").ljust(32, b" ")
    pvd[80:84] = _le32(total_sectors)
    pvd[84:88] = _be32(total_sectors)
    pvd[120:122] = _le16(1)  # volume set size
    pvd[122:124] = struct.pack(">H", 1)
    pvd[124:126] = _le16(1)  # volume sequence number
    pvd[126:128] = struct.pack(">H", 1)
    pvd[128:130] = _le16(ISO_SECTOR)
    pvd[130:132] = struct.pack(">H", ISO_SECTOR)
    pvd[132:136] = _le32(len(little_table))  # path table size
    pvd[136:140] = _be32(len(little_table))
    pvd[140:144] = _le32(18)  # L path table LBA
    pvd[148:152] = _be32(19)  # M path table LBA
    pvd[156:190] = _dir_record(b"\x00", root_lba, ISO_SECTOR, 0x02)
    pvd[190:318] = b" " * 128  # volume set identifier
    pvd[318:446] = b" " * 128  # publisher
    pvd[446:574] = b" " * 128  # data preparer
    pvd[574:702] = b"AKSEQ TEST DISC".ljust(128, b" ")
    pvd[702:739] = b" " * 37  # copyright file identifier
    pvd[739:776] = b" " * 37  # abstract file identifier
    pvd[776:813] = b" " * 37  # bibliographic file identifier
    pvd[813:830] = FIXED_DATE_TEXT  # creation
    pvd[830:847] = FIXED_DATE_TEXT  # modification
    pvd[847:864] = b"0" * 16 + b"\x00"  # expiration (not specified)
    pvd[864:881] = b"0" * 16 + b"\x00"  # effective (not specified)
    pvd[881] = 1  # file structure version
    image[16 * ISO_SECTOR : 17 * ISO_SECTOR] = pvd

    terminator = bytearray(ISO_SECTOR)
    terminator[0] = 255
    terminator[1:6] = b"CD001"
    terminator[6] = 1
    image[17 * ISO_SECTOR : 18 * ISO_SECTOR] = terminator
    return bytes(image)


def to_raw_2352(image):
    """The same image as a raw 2352-byte Mode 2 Form 1 track (sector headers + 2048 user bytes)."""
    sectors = len(image) // ISO_SECTOR
    raw = bytearray()
    sync = b"\x00" + b"\xFF" * 10 + b"\x00"

    def bcd(value):
        return ((value // 10) << 4) | (value % 10)

    for lba in range(sectors):
        absolute = lba + 150  # the CD's 2-second lead-in
        minute = absolute // (60 * 75)
        second = (absolute // 75) % 60
        frame = absolute % 75
        raw += sync + bytes([bcd(minute), bcd(second), bcd(frame)])
        raw += b"\x02"  # mode 2
        raw += b"\x00\x00\x08\x00\x00\x00\x08\x00"  # subheader: data, Form 1
        raw += image[lba * ISO_SECTOR : (lba + 1) * ISO_SECTOR]
        raw += b"\x00" * 280  # EDC/ECC placeholder: our reader (and the tests) do not use it
    return bytes(raw)


def main(argv):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("output", help="path of the .iso to write (a .bin/.cue are written for --raw-bin)")
    parser.add_argument("--fixture", default=DEFAULT_FIXTURE, help="FF7PSF fixture directory (default: repo FF7PSF/)")
    parser.add_argument("--seed-count", type=int, default=6, help="how many minipsf songs to seed (default 6)")
    parser.add_argument("--raw-bin", action="store_true", help="also write a raw 2352-byte .bin plus its .cue")
    parser.add_argument("--no-effects", action="store_true", help="omit SOUND/EFFECT.ALL")
    args = parser.parse_args(argv)

    fixture_dir = os.path.abspath(args.fixture)
    if not os.path.isdir(fixture_dir):
        print("error: fixture directory not found: %s" % fixture_dir, file=sys.stderr)
        return 2
    if args.seed_count < 2:
        print("error: --seed-count must be at least 2 (one duplicate is seeded to prove dedupe)", file=sys.stderr)
        return 2

    image = fixture_image(fixture_dir)
    songs = fixture_songs(fixture_dir, args.seed_count)

    files = {}
    files["SYSTEM.CNF"] = b"BOOT=cdrom:\\SCUS_941.63;1\r\nTCB=4\r\nEVENT=10\r\nSTACK=801FFFF0\r\n"
    files["SCUS_941.63"] = b"AKSEQ synthetic FF7 test disc placeholder (not game code)\n"
    files["SOUND/INSTR.ALL"] = image[INSTR_ALL_OFFSET:INSTR_DAT_OFFSET]
    files["SOUND/INSTR.DAT"] = image[INSTR_DAT_OFFSET : INSTR_DAT_OFFSET + INSTR_DAT_BYTES]
    files["SOUND/INSTR2.ALL"] = image[INSTR2_ALL_OFFSET:INSTR2_DAT_OFFSET]
    files["SOUND/INSTR2.DAT"] = image[INSTR2_DAT_OFFSET : INSTR2_DAT_OFFSET + INSTR2_DAT_BYTES]
    if not args.no_effects:
        files["SOUND/EFFECT.ALL"] = make_effect_all()

    # Real AKAO sequences, in raw carriers and in one gzip carrier (FF7's module overlay form).
    padding = b"\x00" * 64
    field_module = bytearray()
    for _song_id, _title, blob in songs:
        field_module += blob + padding
    files["FIELD/FLEVEL.DAT"] = bytes(field_module)

    raw_song = songs[-1]
    files["MINI/SENSUI.SND"] = raw_song[2]

    duplicate = songs[0]
    files["MINI/CHOCOBO.BIN"] = duplicate[2]  # same AKAO id as FIELD/FLEVEL.DAT's first sequence

    gzip_songs = songs[1 : min(len(songs), 4)]
    module_payload = bytearray()
    for _song_id, _title, blob in gzip_songs:
        module_payload += blob + padding
    compressor = zlib.compressobj(9, zlib.DEFLATED, 31)  # 31 = gzip wrapper, MTIME 0 -> deterministic
    gzip_stream = compressor.compress(bytes(module_payload)) + compressor.flush()
    files["BATTLE/BATTLE.X"] = b"\x00" * 8 + gzip_stream  # FF7's module carrier: 8-byte header + gzip

    iso = build_iso(files)
    output = os.path.abspath(args.output)
    os.makedirs(os.path.dirname(output), exist_ok=True)
    with open(output, "wb") as handle:
        handle.write(iso)

    seeded = ", ".join("%d %s" % (song_id, title) for song_id, title, _blob in songs)
    print("wrote %s (%d bytes, %d sectors)" % (output, len(iso), len(iso) // ISO_SECTOR))
    print("  SOUND/INSTR.ALL/DAT + INSTR2.ALL/DAT from the psflib image")
    print("  FIELD/FLEVEL.DAT: %d AKAO sequences; MINI/SENSUI.SND: 1; MINI/CHOCOBO.BIN: duplicate id"
          % len(songs))
    print("  BATTLE/BATTLE.X: 8-byte header + gzip, %d sequences" % len(gzip_songs))
    if not args.no_effects:
        print("  SOUND/EFFECT.ALL: synthetic 0xC800-byte bank, 4 sound ids (0,1,2,3)")
    print("  seeded songs: %s" % seeded)

    if args.raw_bin:
        base, _extension = os.path.splitext(output)
        raw_path = base + ".bin"
        cue_path = base + ".cue"
        raw = to_raw_2352(iso)
        with open(raw_path, "wb") as handle:
            handle.write(raw)
        cue = 'FILE "%s" BINARY\n  TRACK 01 MODE2/2352\n    INDEX 01 00:00:00\n' % os.path.basename(raw_path)
        with open(cue_path, "w", encoding="ascii", newline="\n") as handle:
            handle.write(cue)
        print("wrote %s (%d bytes, raw 2352 Mode 2)" % (raw_path, len(raw)))
        print("wrote %s" % cue_path)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
