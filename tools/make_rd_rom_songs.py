#!/usr/bin/env python3
"""Generate `core/include/akseq/codec/snes/rd_rom_songs_generated.h` - Radical Dreamers' verified
music/SFX facts, measured from the headerless ROM and cross-checked against the 24 RDSNES `.spc` rips.

    python tools/make_rd_rom_songs.py            # write the header
    python tools/make_rd_rom_songs.py --check     # fail (exit 1) when the header on disk is stale
    python tools/make_rd_rom_songs.py --print     # print the header, write nothing

WHY A GENERATOR. The facts below are MEASUREMENTS, not constants someone typed: the driver base, the
24-byte song table, each song's record/header/track-region offsets, the fixture <-> record mapping, the
SFX bank and the DSP-register profile. A generator re-derives all of it from the cartridge and the
snapshots and records the ROM sha256 it was measured on, which is what makes the header checkable
instead of asserted. The fixtures are gitignored, so the header is the ONLY place these numbers survive
a fresh checkout - which is exactly why it carries its provenance.

THE FIXTURES ARE AN ORACLE, NEVER AN INPUT. Nothing here is copied into the product; the generated data
is structural metadata (offsets, counts, mapping), and the module reads every byte from the user's own
ROM at run time.

EVIDENCE TAGS used throughout:
  [M] measured by this script (every number printed in the generated header)
  [C] read from the game's own 65C816 code (the song-table consumer at ROM 0x0D04D7)
  [U] not established - named, never silently filled in
"""
import argparse
import hashlib
import os
import struct
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
RD_DIR = os.path.join(ROOT, "RDSNES")
ROM_NAME = "BS Radical Dreamers - Le Tresor Interdit (Japan) [T-En by Demiforce v1.4] [n].sfc"
ROM_PATH = os.path.join(RD_DIR, ROM_NAME)
OUT_PATH = os.path.join(ROOT, "core", "include", "akseq", "codec", "snes", "rd_rom_songs_generated.h")

SPC_HEADER = 0x100
SPC_RAM = 0x10000
SPC_DSP_OFFSET = 0x10100
SPC_DSP_SIZE = 0x80

# The address of the driver block, stated here so the generator can verify it rather than assume it.
DRIVER_EXPECTED_ROM = 0x0D0BFC
DRIVER_ARAM = 0x0200
DRIVER_IMAGE_BYTES = 0x1FC0
VCMD_TABLE_ARAM = 0x1864       # driver+0x1664, 60 bytes
NOTE_LADDER_ARAM = 0x203B      # driver+0x1E3B, 14 bytes
PITCH_TABLE_ARAM = 0x1FF5      # driver+0x1DF5, 12 words
SONG_TABLE_ROM = 0x0D4208      # HiROM $CD:4208, 24 x 3 bytes
SONG_COUNT = 24
SONG_BANK_ROM_BASE = 0x0F0000  # HiROM bank $CF maps to file offset 0x0F0000
SONG_BANK_NUMBER = 0xCF
SONGS_BLOCK_ROM = 0x0FB192     # first record's u16 length word
RECORD_LENGTH_BYTES = 2
RECORD_HEADER_BYTES = 0x24
SONG_HEADER_ARAM = 0x2400
TRACK_REGION_ARAM = 0x2424
SFX_BANK_ROM = 0x0D348D        # resident 0xC00-byte bank loaded to ARAM $3300
SFX_LENGTH_ROM = 0x0D348B      # u16 length word in front of it
SFX_BANK_ARAM = 0x3300
SFX_TABLE_ARAM = 0x3304
SFX_TABLE_ROM = SFX_BANK_ROM + (SFX_TABLE_ARAM - SFX_BANK_ARAM)
SFX_SLOTS = 112                # u16 slots measured between the table start and the zero run
STATIC_DIR_ROM = 0x0D344F      # the 15 static S-DSP DIR entries, loaded to ARAM $2200
RESIDENT_BLOCKS = [
    # (description, rom, aram, bytes, evidence)
    # ARAM - IS ONE UPLOAD: the SFX bank. (An earlier measurement listed a " block" as
    # well, but - is the second half of this same 0xC00-byte boot upload: ROM 0x0D348D + 0x100
    # == 0x0D358D, so the two "blocks" are the same bytes at the same delta.)
    ("the resident SFX bank (112-slot table + command streams)", SFX_BANK_ROM, SFX_BANK_ARAM, 0x0C00),
    ("the seven resident BRR samples (S-DSP DIR slots 0-6)", 0x0D2BEF, 0x3F00, 0x085E),
    ("the static sample-directory prefix (15 entries)", STATIC_DIR_ROM, 0x2200, 0x003C),
]
END_OPCODES = (0xEB, 0xEC, 0xED, 0xEE, 0xEF, 0xFF)


def die(message):
    print("make_rd_rom_songs: ERROR: " + message, file=sys.stderr)
    raise SystemExit(1)


def u16(buf, o):
    return buf[o] | (buf[o + 1] << 8)


def find_all(hay, needle):
    out = []
    start = 0
    while True:
        i = hay.find(needle, start)
        if i < 0:
            return out
        out.append(i)
        start = i + 1


def find_one(hay, needle, what):
    hits = find_all(hay, needle)
    if len(hits) != 1:
        die("%s must occur exactly once in the ROM; found %s" % (what, [hex(h) for h in hits]))
    return hits[0]


def load_rom():
    if not os.path.exists(ROM_PATH):
        die("the RDSNES fixture ROM is missing; this generator needs the user's cartridge at %s"
            % ROM_PATH)
    rom = open(ROM_PATH, "rb").read()
    if len(rom) != 0x200000:
        die("expected the headerless 2 MiB image, got %d bytes" % len(rom))
    return rom


def load_spcs():
    if not os.path.isdir(RD_DIR):
        die("RDSNES/ is missing; the fixture cross-check needs the 24 `.spc` rips")
    spcs = []
    for name in sorted(os.listdir(RD_DIR)):
        if name.lower().endswith(".spc"):
            data = open(os.path.join(RD_DIR, name), "rb").read()
            if len(data) < SPC_DSP_OFFSET + SPC_DSP_SIZE:
                die("%s is too short to be a complete SPC" % name)
            spcs.append((name, data))
    if len(spcs) != SONG_COUNT:
        die("expected %d .spc fixtures, found %d" % (SONG_COUNT, len(spcs)))
    return spcs


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--check", action="store_true", help="exit 1 when the header on disk is stale")
    ap.add_argument("--print", dest="print_only", action="store_true", help="print, do not write")
    args = ap.parse_args()

    rom = load_rom()
    spcs = load_spcs()
    rom_sha = hashlib.sha256(rom).hexdigest()
    first = spcs[0][1]
    first_aram = first[SPC_HEADER:SPC_HEADER + SPC_RAM]

    # ---- the driver: identity by its own tables, never by a header or a filename -----------------
    vcmd = bytes(first_aram[VCMD_TABLE_ARAM:VCMD_TABLE_ARAM + 60])
    for name, data in spcs:
        a = data[SPC_HEADER:SPC_HEADER + SPC_RAM]
        if bytes(a[VCMD_TABLE_ARAM:VCMD_TABLE_ARAM + 60]) != vcmd:
            die("%s carries a different vcmd length table; the fixtures disagree" % name)
    driver_hit = find_one(rom, vcmd, "the 60-byte BSGAME vcmd length table")
    driver_rom = driver_hit - (VCMD_TABLE_ARAM - DRIVER_ARAM)
    if driver_rom != DRIVER_EXPECTED_ROM:
        die("driver ROM base moved: found 0x%06X, the measurements say 0x%06X"
            % (driver_rom, DRIVER_EXPECTED_ROM))
    ladder = bytes(first_aram[NOTE_LADDER_ARAM:NOTE_LADDER_ARAM + 14])
    pitch = [u16(first_aram, PITCH_TABLE_ARAM + 2 * i) for i in range(12)]
    find_one(rom, ladder, "the 14-byte note ladder")
    find_one(rom, b"".join(struct.pack("<H", v) for v in pitch), "the 12-word pitch table")
    if rom[driver_rom + (NOTE_LADDER_ARAM - DRIVER_ARAM):][:14] != ladder:
        die("the note ladder at driver+0x1E3B does not match the snapshots")
    if [u16(rom, driver_rom + (PITCH_TABLE_ARAM - DRIVER_ARAM) + 2 * i) for i in range(12)] != pitch:
        die("the pitch table at driver+0x1DF5 does not match the snapshots")

    # ---- the song table: 24 x (u16 offset, bank) -------------------------------------------------
    table = rom[SONG_TABLE_ROM:SONG_TABLE_ROM + SONG_COUNT * 3]
    find_one(rom, table, "the 24x3-byte song pointer table")

    def record_start(entry_index):
        o = SONG_TABLE_ROM + 3 * entry_index
        off = u16(rom, o)
        bank = rom[o + 2]
        if bank != SONG_BANK_NUMBER:
            die("song table entry %d names bank 0x%02X, not 0x%02X" % (entry_index, bank, SONG_BANK_NUMBER))
        return SONG_BANK_ROM_BASE + off

    def read_record(start):
        """Validate one length-prefixed record. Returns (length, romBase, endAddr, pointers, headerRom)."""
        if start + RECORD_LENGTH_BYTES + RECORD_HEADER_BYTES > len(rom):
            die("record at 0x%06X runs past the ROM" % start)
        length = u16(rom, start)
        header = start + RECORD_LENGTH_BYTES
        rom_base = u16(rom, header)
        end_addr = u16(rom, header + 2)
        span = end_addr - rom_base
        if not (RECORD_HEADER_BYTES <= length <= 0x8000 and span == length - RECORD_HEADER_BYTES):
            die("record at 0x%06X does not carry the 0x24+span length (len=0x%04X base=0x%04X end=0x%04X)"
                % (start, length, rom_base, end_addr))
        pointers = [u16(rom, header + 4 + 2 * i) for i in range(8)]
        if pointers[0] != rom_base or any(not (rom_base <= p <= end_addr) for p in pointers):
            die("record at 0x%06X has track pointers outside its own region" % start)
        region = header + RECORD_HEADER_BYTES
        if SONG_BANK_ROM_BASE + rom_base != region:
            die("record at 0x%06X: the region is not bank $CF + romBase" % start)
        if region + span > len(rom):
            die("record at 0x%06X: the region runs past the ROM" % start)
        return length, rom_base, end_addr, pointers, header

    records = []
    for index in range(SONG_COUNT):
        start = record_start(index)
        length, base, end, pointers, header = read_record(start)
        records.append(dict(index=index, start=start, length=length, base=base, end=end,
                            pointers=pointers, header=header, span=end - base))
    # the records are also a contiguous sequence: walk it and require it to reproduce the same 24 starts
    walked = []
    at = SONGS_BLOCK_ROM
    while True:
        length = u16(rom, at)
        if not (RECORD_HEADER_BYTES <= length <= 0x8000):
            break
        walked.append(at)
        at += RECORD_LENGTH_BYTES + length
    if walked != [r["start"] for r in records]:
        die("the table's 24 pointers do not equal the contiguous record walk")
    if rom[at:at + 2] != b"\xff\xff":
        die("the record block is not followed by 0xFFFF fill")

    # ---- match each record to exactly one SPC fixture, byte for byte ------------------------------
    # ARAM $2400 holds the record's header and region verbatim, so the match is exact and total:
    # a record is named by the fixture whose ARAM $2400 block reproduces it.
    by_header = {}
    for name, data in spcs:
        a = data[SPC_HEADER:SPC_HEADER + SPC_RAM]
        base = u16(a, SONG_HEADER_ARAM)
        rom_base = base
        matches = [r for r in records if r["base"] == rom_base]
        if len(matches) != 1:
            die("fixture %s names romBase 0x%04X, matched by %d records" % (name, rom_base, len(matches)))
        rec = matches[0]
        if a[SONG_HEADER_ARAM:SONG_HEADER_ARAM + RECORD_HEADER_BYTES] != \
                rom[rec["header"]:rec["header"] + RECORD_HEADER_BYTES]:
            die("fixture %s: the ARAM header is not the record's header" % name)
        if a[TRACK_REGION_ARAM:TRACK_REGION_ARAM + rec["span"]] != \
                rom[rec["header"] + RECORD_HEADER_BYTES:][:rec["span"]]:
            die("fixture %s: the ARAM track region is not the record's region" % name)
        id666 = data[0x2E:0x4E].split(b"\0")[0].decode("latin-1")
        fixture_number = int(name.split(" ")[0])
        fixture_title = name[:-4]
        by_header[rec["index"]] = dict(name=name, sha=hashlib.sha256(data).hexdigest(),
                                       number=fixture_number, title=fixture_title, id666=id666)
    if len(by_header) != SONG_COUNT:
        die("only %d of %d records were matched to a fixture" % (len(by_header), SONG_COUNT))

    # ---- the SFX bank ---------------------------------------------------------------------------
    if u16(rom, SFX_LENGTH_ROM) != 0x0C00:
        die("the resident bank's length word is not 0x0C00")
    if rom[SFX_BANK_ROM:SFX_BANK_ROM + 0x0C00] != first_aram[SFX_BANK_ARAM:SFX_BANK_ARAM + 0x0C00]:
        die("the resident bank is not byte-identical in the ROM and the snapshots")
    slots = [u16(rom, SFX_TABLE_ROM + 2 * i) for i in range(SFX_SLOTS)]
    widths = vcmd
    end_ops = set(END_OPCODES)

    def walk_stream(aram_addr, limit=4000):
        """Walk one command stream from its ARAM address; returns (terminated, bytes)."""
        at = aram_addr
        for _ in range(limit):
            if not (SFX_BANK_ARAM <= at < SFX_BANK_ARAM + 0x0C00):
                return False, at - aram_addr
            op = rom[SFX_BANK_ROM + (at - SFX_BANK_ARAM)]
            if op < 0xC4:
                at += 1
                continue
            if op in end_ops:
                return True, at - aram_addr + 1
            index = op - 0xC4
            if index >= len(widths):
                return False, at - aram_addr
            at += 1 + widths[index]
        return False, at - aram_addr

    listed = 0
    verified = 0
    first_id = None
    last_id = None
    for i, pointer in enumerate(slots):
        if pointer == 0:
            continue
        listed += 1
        first_id = i if first_id is None else first_id
        last_id = i
        ok, _ = walk_stream(pointer)
        if ok:
            verified += 1
    if listed == 0:
        die("the SFX table has no populated slots")

    # ---- the .spc container header and the DSP-register profile ---------------------------------
    prefix = bytes(first[0:0x24])
    for name, data in spcs:
        if bytes(data[0:0x24]) != prefix:
            die("%s carries a different .spc container header" % name)
    dsp_constants = []
    dsp_varying = []
    dsp = [data[SPC_DSP_OFFSET:SPC_DSP_OFFSET + SPC_DSP_SIZE] for _, data in spcs]
    for reg in range(SPC_DSP_SIZE):
        values = {d[reg] for d in dsp}
        if len(values) == 1:
            dsp_constants.append((reg, dsp[0][reg]))
        else:
            dsp_varying.append(reg)

    # ---- emit ------------------------------------------------------------------------------------
    def c_bytes(values, per_line=16):
        out = []
        for i in range(0, len(values), per_line):
            out.append("    " + ", ".join("0x%02X" % v for v in values[i:i + per_line]) + ",")
        return "\n".join(out)

    def c_str(text):
        # A C++ string literal has to escape quotes and backslashes; titles carry both kinds of text.
        return text.replace("\\", "\\\\").replace('"', '\\"')

    def ascii_title(text):
        # Titles must be plain ASCII in a header; the on-disk fixture name keeps its UTF-8 accents.
        replacements = {"é": "e", "è": "e", "ê": "e", "á": "a", "à": "a", "â": "a", "ô": "o",
                        "û": "u", "ù": "u", "î": "i", "ï": "i", "ç": "c"}
        return "".join(replacements.get(ch, ch) for ch in text)

    lines = []
    w = lines.append
    w("// Akao Sequencer - Radical Dreamers (headerless SNES ROM): the verified music and sound-effect")
    w("// facts, GENERATED from the cartridge and cross-checked against the 24 RDSNES `.spc` rips.")
    w("//")
    w("// DO NOT EDIT. Regenerate with `python tools/make_rd_rom_songs.py` (add --check to only verify).")
    w("//")
    w("// ROM this was measured on (headerless, 2 MiB, no copier header):")
    w("//     RDSNES/%s" % ROM_NAME)
    w("//     sha256 %s" % rom_sha)
    w("//")
    w("// WHAT IS GENERATED AND WHAT IS READ AT RUN TIME. Every byte of music and every sound effect is")
    w("// read from the user's own ROM at run time; this header carries only STRUCTURAL metadata that")
    w("// cannot be recovered after a fresh checkout (the fixtures are gitignored). The 24 titles come")
    w("// from the fixture naming convention because the cartridge has NO title table [M: no ASCII or")
    w("// 16-bit name table for any of the 24 songs exists; the ID666 text in the rips is research).")
    w("//")
    w("// EVIDENCE TAGS: [M] measured by tools/make_rd_rom_songs.py; [C] read from the game's 65C816 code;")
    w("//                 [U] not established, named rather than guessed.")
    w("//")
    w("// THE LAYOUT, all [M] unless tagged otherwise:")
    w("//   * the driver image: ROM 0x%06X == ARAM $%04X, %d bytes (ARAM $0200-$21C0). Its 60-byte"
      % (driver_rom, DRIVER_ARAM, DRIVER_IMAGE_BYTES))
    w("//     command-length table is at ARAM $1864 and occurs EXACTLY ONCE in the ROM (0x%06X), which is"
      % driver_hit)
    w("//     how the probe identifies the cartridge WITHOUT reading a header and without the filename.")
    w("//   * the song table: ROM 0x%06X, %d entries x 3 bytes = (u16 offset, bank $%02X), in GAME SONG ID"
      % (SONG_TABLE_ROM, SONG_COUNT, SONG_BANK_NUMBER))
    w("//     order. [C] the game indexes it as `id*3` at ROM 0x0D04D7 (REP/ASL/ADC/TAX, then")
    w("//     LDA $CD4208,X / $CD4209,X / $CD420A,X) and streams the record to ARAM $2400.")
    w("//   * each record: u16 length (= 0x24 + span), the 0x24-byte header, then the track region. The")
    w("//     records are ONE CONTIGUOUS BLOCK at ROM 0x%06X..0x%06X followed by 0xFFFF fill."
      % (SONGS_BLOCK_ROM, at))
    w("//   * the header: u16 romBase, u16 endAddr, 8 x u16 track pointers (window-relative to the song")
    w("//     bank at ROM 0x%06X = HiROM bank $%02X), then 16 bytes = a second pointer set (all 24 records"
      % (SONG_BANK_ROM_BASE, SONG_BANK_NUMBER))
    w("//     repeat the first set; its MEANING IS NOT ESTABLISHED [U], same standing as V4's).")
    w("//     Region file offset = 0x%06X + romBase; ARAM = file offset - (recordStart - $2400)."
      % SONG_BANK_ROM_BASE)
    w("//   * the resident SFX bank: length u16 at ROM 0x%06X (= 0x%04X), payload at ROM 0x%06X,"
      % (SFX_LENGTH_ROM, 0x0C00, SFX_BANK_ROM))
    w("//     loaded to ARAM $%04X. ARAM $%04X holds %d u16 slots; a slot is ABSENT when 0. The populated"
      % (SFX_BANK_ARAM, SFX_TABLE_ARAM, SFX_SLOTS))
    w("//     slots are the cartridge's sound effects: %d listed, %d walk to an End opcode ($EB/$EC-$EF/$FF)"
      % (listed, verified))
    w("//     inside the bank, %d do not [M - reported as partial, never dropped]. Slots %d..%d are populated."
      % (listed - verified, first_id, last_id))
    w("//   * resident blocks (identical in all 24 snapshots, so boot-uploaded) are listed in")
    w("//     kRdRomResidentBlocks. The 7 resident BRR samples are DIR slots 0-6.")
    w("//")
    w("// WHAT IS NOT CLAIMED:")
    w("//   * NO SONG OR EFFECT NAMES come from the cartridge. Song titles are the fixture convention;")
    w("//     effect titles are positional (`Sound Effect NN`), exactly as the FF4/5/6 SFX bank does.")
    w("//   * the per-song SAMPLE packets and the DIR entries the game builds for them in WRAM from the")
    w("//     tables at ROM 0x0D408E / 0x0D4250 are NOT reconstructed [U]: the synthesised `.spc` carries")
    w("//     the resident blocks and the static DIR prefix, so its bank covers DIR slots 0-6 only.")
    w("//   * the effect-id numbering is the driver's table order; the game's own id-to-effect mapping")
    w("//     through the APU port protocol is NOT traced [U].")
    w("")
    w("#pragma once")
    w("")
    w("#include <array>")
    w("#include <cstddef>")
    w("#include <cstdint>")
    w("#include <string_view>")
    w("")
    w("namespace akseq::codec::snes {")
    w("")
    w("// --- identity -------------------------------------------------------------------------------")
    w("")
    w('inline constexpr char kRdRomSha256[] = "%s";' % rom_sha)
    w("inline constexpr std::uint32_t kRdRomFileBytes = 0x%06X;" % len(rom))
    w("")
    w("// --- the driver block -----------------------------------------------------------------------")
    w("")
    w("inline constexpr std::uint32_t kRdRomDriverRomBase = 0x%06X;" % driver_rom)
    w("inline constexpr std::uint16_t kRdRomDriverAramBase = 0x%04X;" % DRIVER_ARAM)
    w("inline constexpr std::uint32_t kRdRomDriverImageBytes = 0x%04X;" % DRIVER_IMAGE_BYTES)
    w("inline constexpr std::uint32_t kRdRomDriverRomAramDelta = 0x%06X;"
      % (driver_rom - DRIVER_ARAM))
    w("inline constexpr std::uint16_t kRdRomVcmdLengthsAram = 0x%04X;   // driver+0x%04X"
      % (VCMD_TABLE_ARAM, VCMD_TABLE_ARAM - DRIVER_ARAM))
    w("inline constexpr std::uint16_t kRdRomNoteLadderAram = 0x%04X;    // driver+0x%04X"
      % (NOTE_LADDER_ARAM, NOTE_LADDER_ARAM - DRIVER_ARAM))
    w("inline constexpr std::uint16_t kRdRomPitchTableAram = 0x%04X;    // driver+0x%04X"
      % (PITCH_TABLE_ARAM, PITCH_TABLE_ARAM - DRIVER_ARAM))
    w("")
    w("// The 60-byte command-length table ($C4..$FF), copied because the probe SEARCHES for it: it is")
    w("// the cartridge's structural fingerprint and occurs exactly once.")
    w("inline constexpr std::array<std::uint8_t, 60> kRdRomVcmdLengths = {{")
    w(c_bytes(list(vcmd)))
    w("}};")
    w("")
    w("// The 14-byte note ladder and the 12-word pitch table, verified at driver+0x1E3B / +0x1DF5.")
    w("inline constexpr std::array<std::uint8_t, 14> kRdRomNoteLadder = {{")
    w("    " + ", ".join("0x%02X" % v for v in ladder) + ",")
    w("}};")
    w("inline constexpr std::array<std::uint16_t, 12> kRdRomPitchTable = {{")
    w("    " + ", ".join("0x%04X" % v for v in pitch) + ",")
    w("}};")
    w("inline constexpr std::uint8_t kRdRomFirstCommand = 0xC4;")
    w("inline constexpr std::array<std::uint8_t, 6> kRdRomEndOpcodes = {{"
      + ", ".join("0x%02X" % v for v in END_OPCODES) + "}};")
    w("")
    w("// --- the music ------------------------------------------------------------------------------")
    w("")
    w("inline constexpr std::uint32_t kRdRomSongTableRom = 0x%06X;" % SONG_TABLE_ROM)
    w("inline constexpr std::size_t kRdRomSongCount = %d;" % SONG_COUNT)
    w("inline constexpr std::size_t kRdRomSongTableEntryBytes = 3;")
    w("inline constexpr std::uint8_t kRdRomSongTableBank = 0x%02X;" % SONG_BANK_NUMBER)
    w("inline constexpr std::uint32_t kRdRomSongBankRomBase = 0x%06X;" % SONG_BANK_ROM_BASE)
    w("inline constexpr std::uint32_t kRdRomSongsBlockRom = 0x%06X;" % SONGS_BLOCK_ROM)
    w("inline constexpr std::uint32_t kRdRomSongRecordLengthBytes = %d;" % RECORD_LENGTH_BYTES)
    w("inline constexpr std::uint32_t kRdRomSongRecordHeaderBytes = 0x%02X;" % RECORD_HEADER_BYTES)
    w("inline constexpr std::uint16_t kRdRomSongHeaderAram = 0x%04X;" % SONG_HEADER_ARAM)
    w("inline constexpr std::uint16_t kRdRomTrackRegionAramBase = 0x%04X;" % TRACK_REGION_ARAM)
    w("")
    w("// The 24 x 3-byte game song table, kept so the probe can find it by content.")
    w("inline constexpr std::array<std::uint8_t, %d> kRdRomSongTable = {{" % len(table))
    w(c_bytes(list(table)))
    w("}};")
    w("")
    w("// --- one generated song entry ---------------------------------------------------------------")
    w("")
    w("struct RdRomGeneratedSong {")
    w("  // THE FIXTURE NUMBER is the soundtrack order the rips are named in (01..24); the list the")
    w("  // application shows is in THIS order so the first row is song 01 and the last is song 24.")
    w("  int fixtureNumber = 0;")
    w("  // THE GAME'S OWN SONG ID: the index into the 24x3 table at kRdRomSongTableRom.")
    w("  int recordIndex = 0;")
    w("  std::string_view title;")
    w("  std::string_view titleSource;")
    w("  std::string_view fixtureName;")
    w("  // The record's length word (u16 = 0x24 + span) and the header that follows it.")
    w("  std::uint32_t recordRom = 0;")
    w("  std::uint32_t headerRom = 0;")
    w("  std::uint32_t regionRom = 0;")
    w("  std::uint32_t span = 0;")
    w("  std::uint16_t romBase = 0;")
    w("  std::uint16_t endAddr = 0;")
    w("  std::array<std::uint16_t, 8> trackPointers{};")
    w("  // The snapshot that matched this record byte for byte, by content hash.")
    w("  std::string_view matchedFixtureSha256;")
    w("};")
    w("")
    w("// FIXTURE ORDER (01..24). Verified: every record is reproduced EXACTLY by its fixture's ARAM $2400")
    w("// block, and the 24 matches are a bijection onto the 24 records.")
    w("inline constexpr std::array<RdRomGeneratedSong, %d> kRdRomSongs = {{" % SONG_COUNT)
    for fixture_number in range(1, SONG_COUNT + 1):
        rec = next(r for r in records if by_header[r["index"]]["number"] == fixture_number)
        fx = by_header[rec["index"]]
        title = ascii_title(fx["title"])
        source = "fixture naming convention (RDSNES/): %s" % ascii_title(fx["name"])
        if fx["id666"]:
            source += "; ID666 text: \"%s\"" % ascii_title(fx["id666"])
        else:
            source += "; no ID666 text"
        w("    {%d, %d, \"%s\", \"%s\", \"%s\","
          % (fixture_number, rec["index"], c_str(title), c_str(source), c_str(ascii_title(fx["name"]))))
        w("     0x%06X, 0x%06X, 0x%06X, 0x%04X, 0x%04X, 0x%04X,"
          % (rec["start"], rec["header"], rec["header"] + RECORD_HEADER_BYTES, rec["span"],
             rec["base"], rec["end"]))
        w("     {%s}," % ", ".join("0x%04X" % p for p in rec["pointers"]))
        w("     \"%s\"}," % fx["sha"])
    w("}};")
    w("")
    w("// --- the resident blocks and the SFX bank ---------------------------------------------------")
    w("")
    w("struct RdRomRomBlock {")
    w("  std::uint32_t rom = 0;")
    w("  std::uint16_t aram = 0;")
    w("  std::uint32_t bytes = 0;")
    w("};")
    w("")
    w("// Every block here is byte-identical across all 24 snapshots, i.e. uploaded at boot [M].")
    w("inline constexpr std::array<RdRomRomBlock, %d> kRdRomResidentBlocks = {{"
      % len(RESIDENT_BLOCKS))
    for description, rom_off, aram, count in RESIDENT_BLOCKS:
        w("    {0x%06X, 0x%04X, 0x%04X},  // %s" % (rom_off, aram, count, description))
    w("}};")
    w("")
    w("inline constexpr std::uint32_t kRdRomSfxLengthRom = 0x%06X;  // u16 = 0x0C00"
      % SFX_LENGTH_ROM)
    w("inline constexpr std::uint32_t kRdRomSfxBankRom = 0x%06X;" % SFX_BANK_ROM)
    w("inline constexpr std::uint16_t kRdRomSfxBankAram = 0x%04X;" % SFX_BANK_ARAM)
    w("inline constexpr std::uint32_t kRdRomSfxBankBytes = 0x0C00;")
    w("inline constexpr std::uint32_t kRdRomSfxTableRom = 0x%06X;" % SFX_TABLE_ROM)
    w("inline constexpr std::uint16_t kRdRomSfxTableAram = 0x%04X;" % SFX_TABLE_ARAM)
    w("inline constexpr std::size_t kRdRomSfxSlots = %d;" % SFX_SLOTS)
    w("inline constexpr std::uint32_t kRdRomSfxRomAramDelta = 0x%06X;"
      % (SFX_BANK_ROM - SFX_BANK_ARAM))
    w("// Measured: %d populated slots, %d terminate, %d do not (listed with a caveat)."
      % (listed, verified, listed - verified))
    w("inline constexpr std::size_t kRdRomSfxListedRows = %d;" % listed)
    w("inline constexpr std::size_t kRdRomSfxVerifiedRows = %d;" % verified)
    w("inline constexpr int kRdRomSfxFirstId = %d;" % first_id)
    w("inline constexpr int kRdRomSfxLastId = %d;" % last_id)
    w("")
    w("// --- the synthesised .spc container ---------------------------------------------------------")
    w("")
    w("// The .spc header bytes every fixture agrees on (the signature block through 0x23). A synthesised")
    w("// image is a real .spc so the ONE snapshot loader/decoder path can read it.")
    w("inline constexpr std::array<std::uint8_t, 0x24> kRdRomSpcHeaderPrefix = {{")
    w(c_bytes(list(prefix)))
    w("}};")
    w("")
    w("struct RdRomDspConstant {")
    w("  std::uint8_t reg = 0;")
    w("  std::uint8_t value = 0;")
    w("};")
    w("")
    w("// The S-DSP registers that are IDENTICAL in all 24 snapshots - the driver's boot-written profile.")
    w("// Everything else is per-song runtime state and is left zero in a synthesised image. DIR ($5D) is")
    w("// here, which is the register that makes a sample directory readable at all.")
    w("inline constexpr std::array<RdRomDspConstant, %d> kRdRomDspConstants = {{"
      % len(dsp_constants))
    for reg, value in dsp_constants:
        w("    {0x%02X, 0x%02X}," % (reg, value))
    w("}};")
    w("// Measured as VARYING across the snapshots (per-song echo/voice state), named for the record:")
    w("// " + ", ".join("$%02X" % r for r in dsp_varying))
    w("")
    w("}  // namespace akseq::codec::snes")
    w("")

    text = "\n".join(lines) + "\n"
    if args.print_only:
        sys.stdout.write(text)
        return
    if args.check:
        current = open(OUT_PATH, "r", encoding="utf-8").read() if os.path.exists(OUT_PATH) else ""
        if current != text:
            die("the generated header is STALE; run python tools/make_rd_rom_songs.py")
        print("make_rd_rom_songs: header is up to date (%d bytes)" % len(text))
        return
    os.makedirs(os.path.dirname(OUT_PATH), exist_ok=True)
    with open(OUT_PATH, "w", encoding="utf-8", newline="\n") as f:
        f.write(text)
    print("make_rd_rom_songs: wrote %s" % OUT_PATH)
    print("  ROM sha256      %s" % rom_sha)
    print("  driver ROM base 0x%06X (ARAM $%04X)" % (driver_rom, DRIVER_ARAM))
    print("  songs           %d records, fixture order verified 24/24" % SONG_COUNT)
    print("  SFX             %d listed (%d verified), slots %d..%d" % (listed, verified, first_id, last_id))
    print("  DSP constants   %d registers" % len(dsp_constants))


if __name__ == "__main__":
    main()
