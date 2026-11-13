#!/usr/bin/env python3
"""Generate `core/include/akseq/codec/snes/ct_sfx_samples_generated.h` - Chrono Trigger's NINE
RESIDENT SOUND-EFFECT SAMPLES, measured from the game's own sound-effect oracle.

WHY AN ORACLE AND NOT THE CARTRIDGE ALONE. The nine samples are boot-resident ARAM and their bytes are
in the cartridge (ROM 0x740B6), but the (start, loop) pair the S-DSP is given and the slots the effects
select are RUNTIME state: the .spc captures are the only witness of what the driver actually loaded. So
this tool measures the oracle (183 captures + soundfx.txt, the Chrono Compendium pack compiled by Dirtie
and named by JLukas, 2005), cross-checks every fact against the cartridge, and bakes the result.

WHAT IS MEASURED, and each finding is a hard check rather than a printed observation:
  * the DSP's directory page (register $5D) is $1E00 in ALL 183 captures, and DIR slots 0-8 are IDENTICAL
    in all of them (the resident SFX set). The pack ships exactly the game's 183 listed effects (see the
    effect census: 181 first-word streams + 2 effects whose first word is null and whose SECOND word is the
    stream, 0x67 and 0x80); each capture's dp $8E is the effect id and dp $1E/$20 the driver's cursors;
  * each slot's BRR stream walks from its DIR start to the first END-flagged block; the payload is found
    at EXACTLY ONE ROM address, in a contiguous 513-byte block at ROM 0x740B6; the ROM block walked in
    order reproduces the nine rows;
  * every END block carries END=1 and LOOP=1; the DIR loop offset is 27 bytes (+3 whole BRR blocks) for
    slots 1,2,3,4,6,7,8 and 0 (loop == start, a whole-sample loop) for slots 0 and 5;
  * THE PER-SLOT TUNING WORDS at ARAM $1F00 are identical in all 183 captures: 00E1 C8C4 00E1 00E1 0000
    007A 0019 0000 005A. Under the format's law with base key 69 they are unity keys 71 74 71 71 69 62 67
    69 64 with cents -23 45 -23 -23 0 -25 -39 0 22 - NOT unity 72. The live S-DSP registers prove that law
    is the HARDWARE's pitch law (effect 0x88 slot 5 key 79 reads 10832; 0x4B slot 2 key 72 reads 4280 and
    slot 6 key 83 reads 10088). The BANK row's unity is the word law with the transcoder's STORED-RATE FOLD
    subtracted, because the chip consumes (pitch/4096)*44100 stored frames a second: measured stored rates
    are 56000 Hz for seven rows (fold +4 semitones +14 cents) and 28000 Hz for slots 0/5 (-8 +14), so
    without the fold every effect selecting them plays 12*log2(44100/storedRate) cents wrong - Cursor
    (slot 2, key 77) played 413.6 cents flat before it. The rate is a property of the encoded bank row and
    is deliberately NOT baked into this table;
  * THE DEFAULT PROGRAM for the 17 effects that never issue $DC is DIR slot 2 (hardware plays SRCN 2 for
    0x4B and 0xFE), so the bank's programMap[2] must be the slot-2 row; the decode side emits program 2;
  * the effect table at ROM 0x7430B lists 183 effects (181 first-word streams, 2 second-word-only, 170 with
    both words); walking every stream with the ROM's own CT command widths - following $E9/$EA JumpToSfx
    destinations through the same table - terminates all of them, and yields the $DC program operands
    ("which DIR slot does this effect select") plus the $E2 loop counts (0 = infinite);
  * the measured census is pinned: 53 effects carry an infinite $E2 loop; soundfx.txt's [LOOPS] markers
    name 51 of them and the two extras are measured (`E3`, `F4`); per-slot effect counts are pinned too.

THE LOOP DECISION. `hasLoop` is the END block's LOOP bit for every row, so all nine rows loop, including
the two loop-at-start whole-sample loops. The one-shot flags in `library/banks/ct.sample_library.json`
(slots 0 and 5) come from the INSTRUMENT library's different rule (it requires an interior DIR loop
point) and are not edited here: that file is the user's and is read-only for this pipeline. The reason the
effects bank must not inherit them is measured: slots 0 and 5 are selected by effects whose streams carry
an infinite loop (sustained effects), so a one-shot row cuts those sounds off.

FIXTURES. This generator hard-fails on census drift; it needs the gitignored oracle pack and the CT
cartridge. Override the locations with AKSEQ_CT_SFX_ORACLE and AKSEQ_CT_ROM (defaults below).

REGENERATE:  python tools/make_ct_sfx_samples.py
THEN:        python tools/check_generated_provenance.py --write   (re-stamps the digest line)
"""
import hashlib
import io
import math
import os
import re
import struct
import sys
from pathlib import Path

ROOT = str(Path(__file__).resolve().parent.parent)
ORACLE = os.environ.get("AKSEQ_CT_SFX_ORACLE", r"I:\Music Work\SPC\CTSoundFX")
ROM_PATH = os.environ.get("AKSEQ_CT_ROM", os.path.join(ROOT, "CTSNES", "Chrono Trigger (USA).sfc"))
OUT = os.path.join(ROOT, "core", "include", "akseq", "codec", "snes", "ct_sfx_samples_generated.h")
GENERATOR_REL = "tools/make_ct_sfx_samples.py"

# ---- the measured cartography (scratch/ctsfx/HANDOFF.md, probe11/probe12/probe13; re-proved here) ----
ORACLE_SPC_COUNT = 183
DIR_PAGE_ARAM = 0x1E00
RESIDENT_SLOT_COUNT = 9
RESIDENT_ROM = 0x740B6
RESIDENT_LENGTH = 513  # 36+90+45+63+45+18+45+90+81 bytes = 57 whole BRR blocks
RESIDENT_END_ROM = RESIDENT_ROM + RESIDENT_LENGTH
EFFECT_TABLE_ROM = 0x07430B
EFFECT_TABLE_ENTRIES = 256
# THE LISTED EFFECTS: 183 of the 256 table entries are a game effect. 181 have a first-word stream; two
# (0x67, 0x80) have a NULL first word and a valid SECOND-word stream, and the oracle captures prove the
# driver plays them (67.spc: dp $8E = 0x67, dp $20 = $37BB = $37B6 + 5; 80.spc: dp $8E = 0x80,
# dp $20 = $3A85 = $3A76 + 15). The other 73 entries are fully null (id 0x3F is named by the pack but has a
# null entry, so it is not listed). 170 of the 183 have BOTH words, i.e. a second voice stream.
EFFECT_LISTED_COUNT = 183
EFFECT_FIRST_WORD_COUNT = 181
EFFECT_BOTH_WORDS_COUNT = 170
EFFECT_SECOND_WORD_ONLY_IDS = (0x67, 0x80)
EFFECT_FULLY_NULL_COUNT = EFFECT_TABLE_ENTRIES - EFFECT_LISTED_COUNT
STREAM_ROM = 0x07470B
STREAM_ARAM = 0x3300
STREAM_BYTES = 0x1400
COMMAND_TABLE_ROM = 0x73891
CT_FIRST_COMMAND = 0xC4
# CT's 60 operand widths for $C4..$FF (core/src/codec/snes/akao_snes_v4.cpp, measured at ROM 0x73891).
CT_COMMAND_LENGTHS = [
    1, 2, 1, 2, 2, 3, 0, 3, 0, 2, 0, 1, 0, 0, 0, 0, 0, 0, 1, 0, 0, 1, 1, 1, 1, 1,
    1, 1, 1, 0, 1, 0, 0, 0, 0, 0, 1, 1, 1, 0, 0, 0, 0, 0, 1, 2, 1, 2, 1, 3, 2, 2,
    2, 1, 3, 0, 0, 1, 0, 0,
]
CT_END_OPCODES = {0xEB, 0xEC, 0xED, 0xEE, 0xEF, 0xFE, 0xFF}
CT_JUMP_OPCODES = (0xE9, 0xEA)  # JumpToSfxLo / JumpToSfxHi: u16 destination = table[id].first/.second
CT_INFINITE_EFFECT_COUNT = 53
CT_LOOPS_NAME_COUNT = 51
# Infinite-loop effects that soundfx.txt does NOT mark [LOOPS] (measured; see the report).
CT_INFINITE_WITHOUT_MARKER = (0xE3, 0xF4)
# Per-slot effect counts over the 183 listed effects ($DC operands, jumps followed). Index = DIR slot.
CT_EFFECTS_PER_SLOT = {0: 17, 1: 23, 2: 3, 3: 28, 4: 47, 5: 19, 6: 22, 7: 19, 8: 9,
                       16: 11, 32: 4, 33: 2, 34: 1, 38: 1}
# The sustained (infinite-$E2) users of the nine resident slots: the evidence for the loop decision.
CT_SUSTAINED_USERS = {
    0: (0x50, 0x5E, 0x71, 0xBE, 0xBF),
    1: (0x41, 0x42, 0x50, 0x5D, 0x86, 0x92, 0xAF, 0xC3, 0xCB, 0xCE, 0xD1, 0xD9, 0xDA),
    2: (0x85, 0x92),
    3: (0x41, 0x5E, 0x62, 0x64, 0x69, 0x71, 0x75, 0xA0, 0xA1, 0xA7),
    4: (0x41, 0x46, 0x47, 0x69, 0x92, 0xA2, 0xB4, 0xBB, 0xBE, 0xC0, 0xCF, 0xD0, 0xD8, 0xD9, 0xDB),
    5: (0x6C, 0x88, 0xBB, 0xC0, 0xC3, 0xE0),
    6: (0x4B, 0x58, 0x62, 0xA0, 0xA1, 0xA2, 0xBF, 0xD2, 0xD8),
    7: (0x44, 0x64, 0x85, 0xA0, 0xCF, 0xD0, 0xE8, 0xE9),
    8: (0x42, 0x50, 0xA0),
}
# The nine resident rows: (dirSlot, aramStart, aramLoop, lengthBytes, loopOffsetBytes, endHeader,
# sha1 prefix). All nine END blocks are END=1 LOOP=1; the decided `hasLoop` for the bank is that bit.
EXPECTED_ROWS = [
    (0, 0x4700, 0x4700, 36, 0, 0x8B, "dca1f2f4"),
    (1, 0x4724, 0x473F, 90, 27, 0x8B, "b68df814"),
    (2, 0x477E, 0x4799, 45, 27, 0x9B, "cdd091d3"),
    (3, 0x47AB, 0x47C6, 63, 27, 0x7B, "b498c058"),
    (4, 0x47EA, 0x4805, 45, 27, 0xBB, "a64e6372"),
    (5, 0x4817, 0x4817, 18, 0, 0x97, "598d6641"),
    (6, 0x4829, 0x4844, 45, 27, 0x9B, "0ae82337"),
    (7, 0x4856, 0x4871, 90, 27, 0x7B, "09573013"),
    (8, 0x48B0, 0x48CB, 81, 27, 0x8B, "a7f73a25"),
]
# The two .spc files whose effect-table FIRST word is null: their SECOND word is the stream, and the
# oracle captures prove the driver plays them (dp $8E = the id, and dp $20 = second + a small cursor).
EFFECT_SECOND_WORD_ONLY_CAPTURES = (0x67, 0x80)
# THE DRIVER'S PER-SLOT TUNING WORDS. CT's instrument loader copies a two-byte word per SRC slot from ARAM
# $1F00 (docs/94 section 2.5; the loader immediate names the page, and the shifted 314 rip names the same
# address, so the table is not driver-relative). MEASURED identical in all 183 captures, little-endian:
TUNING_TABLE_ARAM = 0x1F00
EXPECTED_TUNING_WORDS = (0x00E1, 0xC8C4, 0x00E1, 0x00E1, 0x0000, 0x007A, 0x0019, 0x0000, 0x005A)
# The unity key / fine cents each word implies under the format's law with base key 69 (same formula as
# `akseq::play::snesTuningKeyForWord`). These are the values the resident SFX bank must use; the
# Mesen cross-check in docs/131 pins them against live pitch registers.
EXPECTED_TUNING_KEYS = (71, 74, 71, 71, 69, 62, 67, 69, 64)
EXPECTED_TUNING_CENTS = (-23, 45, -23, -23, 0, -25, -39, 0, 22)


def tuning_key_for_word(word):
    """The AKAO SNES tuning law, restated here exactly as `akseq::play::snesTuningKeyForWord` computes it:
    pitch_scale = (t1 <= 0x7F ? 1 + t1/256 : t1/256) + t2/65536, semitones = 12*log2(scale), the residual
    normalised into [-0.5, 0.5) semitones, unity key = 69 - whole semitones, fine = residual*100 cents.
    Python's round() is banker's; the C++ uses std::lround (half away from zero), so round explicitly."""
    t1 = word & 0xFF
    t2 = (word >> 8) & 0xFF
    scale = (1.0 + t1 / 256.0) if t1 <= 0x7F else (t1 / 256.0)
    scale += t2 / 65536.0
    if scale <= 0.0:
        return 72, 0
    semitones = math.log2(scale) * 12.0
    coarse = math.floor(semitones) if semitones >= 0.0 else math.ceil(semitones)
    fine = semitones - coarse
    if fine >= 0.5:
        coarse += 1
        fine -= 1.0
    elif fine <= -0.5:
        coarse -= 1
        fine += 1.0
    cents = int(math.floor(fine * 100.0 + 0.5)) if fine >= 0.0 else -int(
        math.floor(-fine * 100.0 + 0.5))
    return 69 - int(coarse), cents

failures = []


def fail(message):
    failures.append(message)
    print("FAIL: " + message)


def sha1_hex(data):
    return hashlib.sha1(data).hexdigest()


def walk_brr(image, start, limit_blocks=1024):
    """Walk whole 9-byte BRR blocks from `start` to the first END-flagged block.

    Returns (lengthBytes, blocks, endHeader) or (None, blocks, None) when no END block is found."""
    at = start
    blocks = 0
    while at + 9 <= len(image) and blocks < limit_blocks:
        header = image[at]
        blocks += 1
        at += 9
        if header & 1:
            return at - start, blocks, header
    return None, blocks, None


def read_u16(image, at):
    return struct.unpack_from("<H", image, at)[0]


def read_u16_from(data, at):
    return data[at] | (data[at + 1] << 8)


def parse_spc(path):
    data = open(path, "rb").read()
    if len(data) < 0x10100 + 0x80:
        fail("%s is too short to be an .spc (%d bytes)" % (os.path.basename(path), len(data)))
        return None
    return data[0x100:0x10100], data[0x10100:0x10180]


def walk_effect_stream(rom, start, seen=None, depth=0, infinite=None, programs=None):
    """Walk ONE command stream, following $E9/$EA through the effect table.

    Returns True when the walk reaches an End opcode (or a null jump destination). Collects the $DC
    program operands and whether any $E2 LoopStart has count 0 (an infinite loop)."""
    if seen is None:
        seen = set()
    if infinite is None:
        infinite = []
    if programs is None:
        programs = []
    if depth > 8 or start in seen or len(seen) > 4096:
        return False
    seen.add(start)
    pc = start
    for _ in range(40000):
        if not (STREAM_ARAM <= pc < STREAM_ARAM + STREAM_BYTES):
            return False
        at = STREAM_ROM + (pc - STREAM_ARAM)
        opcode = rom[at]
        if opcode in CT_END_OPCODES:
            return True
        if opcode in CT_JUMP_OPCODES:
            index = rom[at + 1]
            second = opcode == 0xEA
            destination = read_u16(rom, EFFECT_TABLE_ROM + 4 * index + (2 if second else 0))
            if destination == 0:
                return True
            return walk_effect_stream(rom, destination, seen, depth + 1, infinite, programs)
        if opcode < CT_FIRST_COMMAND:
            pc += 1
            continue
        width = CT_COMMAND_LENGTHS[opcode - CT_FIRST_COMMAND]
        if opcode == 0xDC and width == 1:
            programs.append(rom[at + 1])
        elif opcode == 0xE2 and width == 1:
            infinite.append(rom[at + 1] == 0)
        pc += 1 + width
    return False


def parse_sound_effects_txt(path):
    """The oracle's name list: id -> name, and the ids it marks [LOOPS]."""
    names = {}
    marked = set()
    for line in io.open(path, encoding="latin-1"):
        match = re.match(r"^([0-9A-F]{2}) (.*)$", line.strip())
        if not match:
            continue
        ident = int(match.group(1), 16)
        names[ident] = match.group(2)
        if "[LOOPS]" in match.group(2):
            marked.add(ident)
    return names, marked


def measure_oracle():
    """All 183 captures: the DIR page, the canonical slots 0-8, and each slot's walked payload."""
    if not os.path.isdir(ORACLE):
        fail("the oracle directory is missing: " + ORACLE)
        return None
    files = sorted(f for f in os.listdir(ORACLE) if f.lower().endswith(".spc"))
    if len(files) != ORACLE_SPC_COUNT:
        fail("oracle .spc count is %d, the table was measured on %d" % (len(files), ORACLE_SPC_COUNT))
    if not os.path.isfile(os.path.join(ORACLE, "soundfx.txt")):
        fail("the oracle name list is missing: " + os.path.join(ORACLE, "soundfx.txt"))
        return None
    ids = sorted(int(os.path.splitext(f)[0], 16) for f in files)
    canonical = None
    canonical_tuning = None
    for name in files:
        parsed = parse_spc(os.path.join(ORACLE, name))
        if parsed is None:
            continue
        aram, dsp = parsed
        page = dsp[0x5D] << 8
        if page != DIR_PAGE_ARAM:
            fail("%s: DIR page is $%04X, the resident set was measured at $%04X"
                 % (name, page, DIR_PAGE_ARAM))
            continue
        slots = []
        for slot in range(RESIDENT_SLOT_COUNT):
            entry_at = page + 4 * slot
            start = read_u16(aram, entry_at)
            loop = read_u16(aram, entry_at + 2)
            slots.append((start, loop))
        key = tuple(slots)
        if canonical is None:
            canonical = key
            canonical_aram = aram
            canonical_name = name
        elif key != canonical:
            fail("%s: DIR slots 0-8 differ from %s - the resident set is not identical in every "
                 "capture" % (name, canonical_name))
        # THE PER-SLOT TUNING WORDS: two LE bytes per slot at ARAM $1F00, identical in every capture.
        words = tuple(read_u16(aram, TUNING_TABLE_ARAM + 2 * slot)
                      for slot in range(RESIDENT_SLOT_COUNT))
        if canonical_tuning is None:
            canonical_tuning = words
            canonical_tuning_name = name
        elif words != canonical_tuning:
            fail("%s: ARAM $%04X tuning words %s differ from %s's %s - the per-slot tuning table is not "
                 "identical in every capture"
                 % (name, TUNING_TABLE_ARAM, ["%04X" % w for w in words], canonical_tuning_name,
                    ["%04X" % w for w in canonical_tuning]))
    if canonical is None:
        fail("no .spc capture could be read")
        return None
    # The slots beyond the resident set vary by capture (song loads); only slots 0-8 are the resident
    # set. Slot 16 is the driver's PWM pulse, measured separately in docs/94 section 6; it is not one
    # of the nine.
    rows = []
    for slot, (start, loop) in enumerate(canonical):
        length, blocks, end_header = walk_brr(canonical_aram, start)
        if length is None:
            fail("oracle slot %d: no END-flagged BRR block from ARAM $%04X" % (slot, start))
            continue
        payload = canonical_aram[start:start + length]
        word = canonical_tuning[slot]
        unity, cents = tuning_key_for_word(word)
        rows.append({
            "dirSlot": slot,
            "aramStart": start,
            "aramLoop": loop,
            "lengthBytes": length,
            "blocks": blocks,
            "loopOffsetBytes": (loop - start) & 0xFFFF,
            "endHeader": end_header,
            "sha1": sha1_hex(payload),
            "payload": payload,
            "tuningWord": word,
            "unityKey": unity,
            "fineTuneCents": cents,
        })
    return {"files": files, "ids": ids, "rows": rows, "canonicalName": canonical_name,
            "tuningWords": canonical_tuning}


def check_row_facts(row):
    expected = EXPECTED_ROWS[row["dirSlot"]]
    slot = row["dirSlot"]
    checks = [
        ("ARAM start", row["aramStart"], expected[1]),
        ("DIR loop", row["aramLoop"], expected[2]),
        ("length", row["lengthBytes"], expected[3]),
        ("loop offset", row["loopOffsetBytes"], expected[4]),
        ("END block header", row["endHeader"], expected[5]),
        ("sha1 prefix", row["sha1"][:8], expected[6]),
    ]
    for label, actual, want in checks:
        if actual != want:
            fail("oracle slot %d: %s is %r, the table was measured with %r"
                 % (slot, label, actual, want))
    if (row["endHeader"] & 1) == 0 or (row["endHeader"] & 2) == 0:
        fail("oracle slot %d: END block 0x%02X does not carry END=1 LOOP=1 - the whole per-row "
             "`hasLoop` decision is the END block's LOOP bit and must not silently change"
             % (slot, row["endHeader"]))
    if row["loopOffsetBytes"] % 9 != 0:
        fail("oracle slot %d: loop offset %d is not a whole BRR block"
             % (slot, row["loopOffsetBytes"]))
    # THE TUNING WORD AND THE LAW IT IMPLIES: both pinned, because the bank's pitch depends on them and a
    # changed word (or a changed law) is exactly the census drift this generator must stop.
    if row["tuningWord"] != EXPECTED_TUNING_WORDS[slot]:
        fail("oracle slot %d: ARAM $%04X tuning word is 0x%04X, the table was measured with 0x%04X"
             % (slot, TUNING_TABLE_ARAM, row["tuningWord"], EXPECTED_TUNING_WORDS[slot]))
    if (row["unityKey"], row["fineTuneCents"]) != (EXPECTED_TUNING_KEYS[slot],
                                                   EXPECTED_TUNING_CENTS[slot]):
        fail("oracle slot %d: tuning word 0x%04X gives unity %d / %d cents under the law, the table was "
             "measured with unity %d / %d cents"
             % (slot, row["tuningWord"], row["unityKey"], row["fineTuneCents"],
                EXPECTED_TUNING_KEYS[slot], EXPECTED_TUNING_CENTS[slot]))


def check_rom(rom, oracle):
    """The cartridge block: the nine payloads at ROM 0x740B6, contiguous, each unique in the image."""
    if len(rom) < RESIDENT_END_ROM:
        fail("the cartridge is %d bytes, shorter than the resident block at 0x%06X"
             % (len(rom), RESIDENT_END_ROM))
        return
    at = RESIDENT_ROM
    for row in oracle["rows"]:
        slot = row["dirSlot"]
        if at != RESIDENT_ROM + sum(r["lengthBytes"] for r in oracle["rows"][:slot]):
            fail("oracle slot %d: the contiguous ROM walk is at 0x%06X, the row table expects the "
                 "sum of the previous lengths" % (slot, at))
        length, _, end_header = walk_brr(rom, at)
        if length != row["lengthBytes"]:
            fail("ROM walk at 0x%06X gives length %r, the oracle row says %d"
                 % (at, length, row["lengthBytes"]))
            continue
        payload = rom[at:at + length]
        if payload != row["payload"]:
            fail("ROM bytes at 0x%06X are not the oracle slot %d payload" % (at, slot))
        if end_header != row["endHeader"]:
            fail("ROM END block at 0x%06X is 0x%02X, the oracle says 0x%02X"
                 % (at + length - 9, end_header, row["endHeader"]))
        occurrences = []
        found = rom.find(payload)
        while found >= 0 and len(occurrences) < 4:
            occurrences.append(found)
            found = rom.find(payload, found + 1)
        if occurrences != [at]:
            fail("oracle slot %d payload occurs at %s in the ROM, expected exactly 0x%06X"
                 % (slot, ["0x%06X" % o for o in occurrences], at))
        row["romAddress"] = at
        at += length
    if at != RESIDENT_END_ROM:
        fail("the resident block ends at 0x%06X, the measured table says 0x%06X"
             % (at, RESIDENT_END_ROM))


def check_effect_census(rom, oracle):
    """The effect table, the slot usage census, and the sustained users of the nine rows."""
    if len(rom) < EFFECT_TABLE_ROM + 4 * EFFECT_TABLE_ENTRIES:
        fail("the cartridge is too short for the effect table at 0x%06X" % EFFECT_TABLE_ROM)
        return None
    widths = rom[COMMAND_TABLE_ROM:COMMAND_TABLE_ROM + 60]
    if bytes(CT_COMMAND_LENGTHS) != widths:
        fail("the cartridge command-length table at 0x%06X is not the CT table this walker uses"
             % COMMAND_TABLE_ROM)
    table = []
    for index in range(EFFECT_TABLE_ENTRIES):
        first = read_u16(rom, EFFECT_TABLE_ROM + 4 * index)
        second = read_u16(rom, EFFECT_TABLE_ROM + 4 * index + 2)
        table.append((first, second))
    # LISTED = EITHER word is a stream. Two effects have no first voice but do have a second one, and the
    # oracle captures prove the driver plays them (see EFFECT_SECOND_WORD_ONLY_IDS above), so a first-word
    # census would undercount the game's effects by two.
    listed = [i for i in range(EFFECT_TABLE_ENTRIES) if table[i][0] or table[i][1]]
    first_word = [i for i in listed if table[i][0]]
    second_word_only = [i for i in listed if not table[i][0]]
    both_words = [i for i in listed if table[i][0] and table[i][1]]
    if len(listed) != EFFECT_LISTED_COUNT:
        fail("the effect table lists %d effects, the measured census is %d"
             % (len(listed), EFFECT_LISTED_COUNT))
    if len(first_word) != EFFECT_FIRST_WORD_COUNT:
        fail("the effect table has %d first-word streams, the measured census is %d"
             % (len(first_word), EFFECT_FIRST_WORD_COUNT))
    if tuple(second_word_only) != EFFECT_SECOND_WORD_ONLY_IDS:
        fail("the second-word-only effects are %s, the measured census is %s"
             % (["%02X" % i for i in second_word_only],
                ["%02X" % i for i in EFFECT_SECOND_WORD_ONLY_IDS]))
    if len(both_words) != EFFECT_BOTH_WORDS_COUNT:
        fail("the effect table has %d entries with two streams, the measured census is %d"
             % (len(both_words), EFFECT_BOTH_WORDS_COUNT))
    if EFFECT_TABLE_ENTRIES - len(listed) != EFFECT_FULLY_NULL_COUNT:
        fail("the fully-null table entries number %d, the measured census is %d"
             % (EFFECT_TABLE_ENTRIES - len(listed), EFFECT_FULLY_NULL_COUNT))
    for index in listed:
        for word, label in ((table[index][0], "first"), (table[index][1], "second")):
            if word and not (STREAM_ARAM <= word < STREAM_ARAM + STREAM_BYTES):
                fail("effect 0x%02X's %s pointer $%04X is outside the stream region"
                     % (index, label, word))
    # The oracle ships one .spc for every listed effect, so the file-id set IS the census: 183 files.
    if len(oracle["ids"]) != len(listed) or set(oracle["ids"]) != set(listed):
        fail("the oracle's .spc ids are not the %d listed effects (files %d)"
             % (len(listed), len(oracle["ids"])))
    null_ids = tuple(sorted(set(range(EFFECT_TABLE_ENTRIES)) - set(listed)))
    if len(null_ids) != EFFECT_FULLY_NULL_COUNT:
        fail("the fully-null effect ids number %d, the measured census is %d"
             % (len(null_ids), EFFECT_FULLY_NULL_COUNT))

    names, loops_named = parse_sound_effects_txt(os.path.join(ORACLE, "soundfx.txt"))
    effects = []
    walk_failures = []
    for index in listed:
        programs, infinite, finished = [], [], True
        for start in (table[index][0], table[index][1]):
            if not (STREAM_ARAM <= start < STREAM_ARAM + STREAM_BYTES):
                continue
            if not walk_effect_stream(rom, start, programs=programs, infinite=infinite):
                finished = False
        if not finished:
            walk_failures.append(index)
        effects.append({
            "id": index,
            "programs": programs,
            "infinite": any(infinite),
        })
    if walk_failures:
        fail("effect stream walk did not terminate for %d entr(ies): %s"
             % (len(walk_failures), " ".join("%02X" % i for i in walk_failures)))
    infinite_ids = sorted(e["id"] for e in effects if e["infinite"])
    if len(infinite_ids) != CT_INFINITE_EFFECT_COUNT:
        fail("%d effects carry an infinite $E2 loop, the measured census is %d"
             % (len(infinite_ids), CT_INFINITE_EFFECT_COUNT))
    if len(loops_named) != CT_LOOPS_NAME_COUNT:
        fail("soundfx.txt marks %d effects [LOOPS], the measured census is %d"
             % (len(loops_named), CT_LOOPS_NAME_COUNT))
    if set(infinite_ids) - loops_named != set(CT_INFINITE_WITHOUT_MARKER):
        fail("infinite-loop effects not marked [LOOPS] are %s, the measured set is %s"
             % (["%02X" % i for i in sorted(set(infinite_ids) - loops_named)],
                ["%02X" % i for i in CT_INFINITE_WITHOUT_MARKER]))
    if loops_named - set(infinite_ids):
        fail("[LOOPS]-marked effects without an infinite loop are %s"
             % ["%02X" % i for i in sorted(loops_named - set(infinite_ids))])

    slot_counts = {}
    sustained_users = {}
    for effect in effects:
        for program in set(effect["programs"]):
            slot_counts[program] = slot_counts.get(program, 0) + 1
            if effect["infinite"]:
                sustained_users.setdefault(program, []).append(effect["id"])
    if slot_counts != CT_EFFECTS_PER_SLOT:
        fail("per-slot effect counts are %s, the measured census is %s"
             % (sorted(slot_counts.items()), sorted(CT_EFFECTS_PER_SLOT.items())))
    for slot, expected in CT_SUSTAINED_USERS.items():
        actual = tuple(sorted(sustained_users.get(slot, [])))
        if actual != expected:
            fail("slot %d's sustained users are %s, the measured set is %s"
                 % (slot, ["%02X" % i for i in actual], ["%02X" % i for i in expected]))
    return {
        "listed": listed,
        "firstWord": first_word,
        "secondWordOnly": second_word_only,
        "bothWords": both_words,
        "infinite": infinite_ids,
        "loopsNamed": loops_named,
        "slotCounts": slot_counts,
        "sustainedUsers": sustained_users,
        "table": table,
        "names": names,
    }


def provenance_line():
    digest = hashlib.sha256()
    path = os.path.join(ROOT, GENERATOR_REL)
    with open(path, "rb") as handle:
        source = handle.read()
    digest.update(GENERATOR_REL.encode("utf-8") + b"\0")
    digest.update(source)
    return ("// GENERATED-PROVENANCE generator-sha256=%s generators=%s"
            % (digest.hexdigest(), GENERATOR_REL))


def emit_header(oracle, census):
    rows = oracle["rows"]
    lines = []
    w = lines.append
    w("// Akao Sequencer - Chrono Trigger's NINE RESIDENT SOUND-EFFECT SAMPLES, measured from the")
    w("// game's own sound-effect oracle. GENERATED by tools/make_ct_sfx_samples.py.")
    w(provenance_line())
    w("//")
    w("// DO NOT EDIT. Regenerate with: python tools/make_ct_sfx_samples.py")
    w("//")
    w("// WHAT THIS TABLE IS. Chrono Trigger's sound effects play from nine samples the driver uploads at")
    w("// boot into S-DSP directory slots 0-8 (ARAM $4700-$48FF); the cartridge holds the same bytes in a")
    w("// contiguous %d-byte block at ROM 0x%06X. This table is the measured hardware data for those nine"
      % (RESIDENT_LENGTH, RESIDENT_ROM))
    w("// rows: where each sample lives (ARAM and ROM), how long its BRR stream is, the DIR (start, loop)")
    w("// pair the S-DSP is given, the END block's flags, and the loop decision the play-side resident-SFX")
    w("// bank makes (`hasLoop`).")
    w("//")
    w("// THE ORACLE. `I:\\Music Work\\SPC\\CTSoundFX`: the Chrono Trigger sound-effect pack compiled by")
    w("// Dirtie and named by JLukas (released through the Chrono Compendium, 2005; %d .spc captures plus"
      % len(oracle["files"]))
    w("// soundfx.txt). MEASURED over ALL %d captures: the DSP's DIR page (register $5D) is $%04X and DIR"
      % (len(oracle["files"]), DIR_PAGE_ARAM))
    w("// slots 0-8 are IDENTICAL in every one, so this is the resident set and not a per-capture guess.")
    w("// Each slot's payload is byte-identical to the ROM block and occurs at EXACTLY ONE ROM address; the")
    w("// ROM block walked in order reproduces the nine rows. The pack's %d captures are the game's %d listed"
      % (len(oracle["files"]), len(census["listed"])))
    w("// effects and nothing else: 181 have a first-word stream, and 0x67/0x80 have a NULL first word and a")
    w("// valid SECOND-word stream - the captures prove the driver plays them (67.spc: dp $8E = 0x67 and")
    w("// dp $20 = $37BB = $37B6 + 5; 80.spc: dp $8E = 0x80 and dp $20 = $3A85 = $3A76 + 15), so a first-word")
    w("// census would undercount the effects by two. Id 0x3F is named by the pack but its table entry is")
    w("// fully null, so it is not an effect and is not listed.")
    w("//")
    w("// THE TUNING WORDS ARE MEASURED, AND THEY ARE NOT UNITY. CT's instrument loader copies a two-byte")
    w("// word per SRC slot from ARAM $%04X (docs/94 section 2.5). In ALL %d captures slots 0-8 hold the same"
      % (TUNING_TABLE_ARAM, len(oracle["files"])))
    w("// nine words, little-endian: %s."
      % " ".join("%04X" % w for w in oracle["tuningWords"]))
    w("// Under the format's law with base key 69 (pitch_scale = (t1<=0x7F ? 1+t1/256 : t1/256) + t2/65536,")
    w("// semitones = 12*log2(scale), residual normalised into [-0.5,0.5)) they are unity keys")
    w("// %s with fine cents %s - NOT unity 72. THE LIVE S-DSP REGISTERS"
      % (" ".join("%d" % u for u in EXPECTED_TUNING_KEYS),
         " ".join("%d" % c for c in EXPECTED_TUNING_CENTS)))
    w("// PROVE THAT LAW IS THE HARDWARE's PITCH LAW: effect 0x88 slot 5 key 79 reads register 10832 (the")
    w("// word gives 10778), and 0x4B slot 2 key 72 / slot 6 key 83 read 4280 / 10088 (the words give 4282 /")
    w("// 10091). THE BANK'S ROW UNITY IS THAT WORD LAW WITH THE TRANSCODER'S STORED-RATE FOLD SUBTRACTED:")
    w("// unityKey = wordKey - rateShift.semitones, fineTuneCents = wordCents + rateShift.cents + the")
    w("// loop-length correction, because the chip consumes (pitch/4096)*44100 STORED frames a second and the")
    w("// transcoder stores seven of these rows at 56000 Hz (fold +4 semitones +14 cents) and slots 0/5 at")
    w("// 28000 Hz (-8 +14). MEASURED without the fold: Cursor (slot 2, key 77) played 413.6 cents flat - its")
    w("// app audible register 4501.5 against the hardware's 5716.2 - and slots 0/5 played 786.4 cents sharp.")
    w("// The rate is a property of the encoded BANK ROW, not of the cartridge sample, so it is deliberately")
    w("// not part of this table.")
    w("//")
    w("// THE DEFAULT PROGRAM IS DIR SLOT 2. Seventeen listed effects never issue $DC (00 04 06 08 40 4B 5C")
    w("// 75 7B 88 94 9D B0 D7 DF E7 FE); the Mesen traces show the hardware playing SRCN 2 for them (0x4B")
    w("// and 0xFE voice 0 both sound SRCN 2), so the decode side emits program 2 and this bank's")
    w("// `programMap[2]` is the slot-2 base row. Nothing here assumes slot 0.")
    w("//")
    w("// THE LOOP FACTS ARE HARDWARE, NOT POLICY:")
    w("//   * every END-flagged BRR block carries END=1 LOOP=1 (headers 0x8B 0x8B 0x9B 0x7B 0xBB 0x97")
    w("//     0x9B 0x7B 0x8B, slots 0-8);")
    w("//   * the DIR loop offset is 27 bytes (+3 whole BRR blocks) for slots 1,2,3,4,6,7,8; slots 0 and 5")
    w("//     have loop == start (offset 0), which is the S-DSP's WHOLE-SAMPLE LOOP, not a one-shot;")
    w("//   * the two loop-at-start rows are the tiny wavetables sha1 dca1f2f4 (36 bytes) and 598d6641")
    w("//     (18 bytes).")
    w("//")
    w("// THE DECISION: hasLoop = the END block's LOOP bit for every row (all nine loop), including the two")
    w("// whole-sample loops. THE INSTRUMENT LIBRARY'S ONE-SHOT FLAGS DO NOT TRANSFER TO THE EFFECTS BANK,")
    w("// and that is measured rather than taste:")
    w("//   * the CT effect bank selects these slots directly ($DC operands). Over the %d listed effects,"
      % len(census["listed"]))
    w("//     slot 0 is selected by %d effects and slot 5 by %d; the SUSTAINED ones (their streams carry an"
      % (census["slotCounts"].get(0, 0), census["slotCounts"].get(5, 0)))
    w("//     infinite $E2 loop) are %s for slot 0 and %s for slot 5."
      % (" ".join("%02X" % i for i in CT_SUSTAINED_USERS[0]),
         " ".join("%02X" % i for i in CT_SUSTAINED_USERS[5])))
    w("//     A one-shot row cuts a sustained sound off; the cartridge loops these samples from their start.")
    w("//   * the same content is resident in FF5/FF6, whose END blocks also say END=1 LOOP=1, so the")
    w("//     resident-SFX builder applies this one hardware rule to all four games.")
    w("//   * `library/banks/ct.sample_library.json` marks the equivalent rows hasLoop=false under the")
    w("//     INSTRUMENT library's different rule (it requires an interior DIR loop point). That file is the")
    w("//     user's and is READ-ONLY for this pipeline: the library is an instrument palette, while this")
    w("//     table feeds the bank that reproduces the cartridge's effects.")
    w("//")
    w("// THE MEASURED EFFECT CENSUS (pinned by the generator, which hard-fails on drift): %d .spc captures,"
      % len(oracle["files"]))
    w("// %d listed effects at ROM 0x%06X (%d with a first-word stream, %d second-word-only: %s; %d with"
      % (len(census["listed"]), EFFECT_TABLE_ROM, len(census["firstWord"]),
         len(census["secondWordOnly"]),
         " ".join("%02X" % i for i in census["secondWordOnly"]), len(census["bothWords"])))
    w("// both words, i.e. two voices). The other %d table entries are fully null. Streams are at ROM 0x%06X"
      % (EFFECT_FULLY_NULL_COUNT, STREAM_ROM))
    w("// (ARAM $%04X). Every stream terminates when walked with the cartridge's own CT command widths and"
      % STREAM_ARAM)
    w("// the $E9/$EA JumpToSfx destinations resolved through the same table. %d effects carry an infinite"
      % len(census["infinite"]))
    w("// $E2 loop; soundfx.txt marks %d [LOOPS] and the two extra infinite ones are %s."
      % (len(census["loopsNamed"]), " ".join("%02X" % i for i in CT_INFINITE_WITHOUT_MARKER)))
    w("//")
    w("// WHAT THIS TABLE DOES NOT CLAIM:")
    w("//   * NO NAMES. The oracle's names (soundfx.txt) are used only to cross-check which effects loop;")
    w("//     they are not baked here. Effect TITLES live in the separate ct_sfx_names_generated.h (the")
    w("//     import driver's table, docs/130 section 6), and `library/banks/ct.sample_library.json` is the")
    w("//     user's sample-naming file; neither is duplicated here.")
    w("//   * NO ROWS FOR PROGRAMS 32-38. Program 16 is the driver's PWM pulse and IS served by the")
    w("//     synthesized PWM row the CT music banks append (`appendCtPwmPulseRow`); 32/33/34/38 are")
    w("//     per-song samples the game's music loader loads, not boot-resident, so effects selecting them")
    w("//     cannot be served by the resident bank and that is stated as a limitation rather than invented.")
    w("//   * NO SAMPLE EDITING. The bytes are the cartridge's own; only the loop DECISION and POINT are")
    w("//     recorded, and the bank transcodes them through the same decodeBrr/transcode path as every")
    w("//     other SNES bank.")
    w("#pragma once")
    w("")
    w("#include <cstddef>")
    w("#include <cstdint>")
    w("")
    w("namespace akseq::codec::snes {")
    w("")
    w("// ONE RESIDENT SFX SAMPLE, as the hardware data describes it.")
    w("struct CtSfxSample {")
    w("  std::uint16_t aramStart = 0;       // ARAM address the DIR entry names (the sample's first block)")
    w("  std::uint16_t aramLoop = 0;        // ARAM address of the DIR loop point (== start for a whole-")
    w("                                     // sample loop)")
    w("  std::uint8_t dirSlot = 0;          // S-DSP DIR slot / SRCN, 0..8")
    w("  std::uint32_t romAddress = 0;      // FILE offset into the .sfc of the same bytes")
    w("  std::uint32_t lengthBytes = 0;     // walked BRR bytes, block 0 through the END-flagged block")
    w("  std::uint32_t loopOffsetBytes = 0; // bytes into the payload; 0 is a VALID whole-sample loop")
    w("  std::uint16_t tuningWord = 0;      // the driver's per-slot word from ARAM $1F00 (little-endian)")
    w("  std::int16_t unityKey = 72;        // the key that plays this row at its designed pitch")
    w("  std::int16_t fineTuneCents = 0;    // that word's residual cents (plus the loop correction in")
    w("                                     // the bank row; this field is the word's value alone)")
    w("  std::uint8_t hasLoop = 0;          // the DECIDED value: the END block's LOOP bit (all nine rows)")
    w("  std::uint8_t brrEndLoop = 0;       // the END block's LOOP bit as read from the BRR header")
    w("  std::uint32_t contentHash = 0;     // first 8 hex digits of the payload's sha1, as a number")
    w("};")
    w("")
    w("inline constexpr std::size_t kCtSfxSampleCount = %d;" % len(rows))
    w("inline constexpr std::uint16_t kCtSfxDirPageAram = 0x%04X;  // DSP register $5D in every capture"
      % DIR_PAGE_ARAM)
    w("inline constexpr std::uint16_t kCtSfxTuningTableAram = 0x%04X;  // two LE bytes per SRC slot"
      % TUNING_TABLE_ARAM)
    w("inline constexpr std::uint32_t kCtSfxResidentRomAddress = 0x%06X;  // the whole resident block"
      % RESIDENT_ROM)
    w("inline constexpr std::uint32_t kCtSfxResidentLengthBytes = %d;" % RESIDENT_LENGTH)
    w("inline constexpr std::size_t kCtSfxOracleCaptureCount = %d;" % len(oracle["files"]))
    w("inline constexpr std::size_t kCtSfxEffectCount = %d;  // listed effects (either table word is a stream)"
      % len(census["listed"]))
    w("inline constexpr std::size_t kCtSfxFirstWordEffectCount = %d;" % len(census["firstWord"]))
    w("inline constexpr std::size_t kCtSfxSecondWordOnlyEffectCount = %d;" % len(census["secondWordOnly"]))
    w("inline constexpr std::size_t kCtSfxBothWordEffectCount = %d;" % len(census["bothWords"]))
    w("inline constexpr std::size_t kCtSfxSustainedEffectCount = %d;" % len(census["infinite"]))
    w("")
    w("inline constexpr CtSfxSample kCtSfxSamples[kCtSfxSampleCount] = {")
    for row, expected in zip(rows, EXPECTED_ROWS):
        w("    {%uu, %uu, %u, 0x%06Xu, %uu, %uu, 0x%04Xu, %d, %d, %u, %u, 0x%su},  // slot %d, ARAM $%04X, "
          "ROM 0x%06X, tuning 0x%04X"
          % (row["aramStart"], row["aramLoop"], row["dirSlot"], row["romAddress"],
             row["lengthBytes"], row["loopOffsetBytes"], row["tuningWord"], row["unityKey"],
             row["fineTuneCents"], 1 if (row["endHeader"] & 2) else 0,
             1 if (row["endHeader"] & 2) else 0, expected[6], row["dirSlot"], row["aramStart"],
             row["romAddress"], row["tuningWord"]))
    w("};")
    w("")
    w("// The two loop-at-start rows, named for the tests and the report: they are the rows a")
    w("// `loopOffset != 0` rule turns into one-shots even though the cartridge loops them from their start.")
    w("inline constexpr std::size_t kCtSfxWholeSampleLoopRows = 2;  // DIR slots 0 and 5")
    w("")
    w("}  // namespace akseq::codec::snes")
    io.open(OUT, "w", encoding="utf-8", newline="\n").write("\n".join(lines) + "\n")


def print_report(oracle, census):
    rows = oracle["rows"]
    print("\nCT resident SFX samples (oracle: %s)" % ORACLE)
    print("  %-4s %-6s %-6s %-4s %-7s %-5s %-4s %-6s %-5s %-10s %-6s %-5s %s" % (
        "slot", "ARAM", "loop", "off", "len", "blks", "END", "LOOP", "has", "ROM", "tune",
        "unity", "cents"))
    for row in rows:
        print("  %-4d $%04X $%04X %-4d %-7d %-5d 0x%02X   %-4d %-6d 0x%06X 0x%04X %-5d %d" % (
            row["dirSlot"], row["aramStart"], row["aramLoop"], row["loopOffsetBytes"],
            row["lengthBytes"], row["blocks"], row["endHeader"],
            1 if row["endHeader"] & 2 else 0, row["hasLoop"], row["romAddress"], row["tuningWord"],
            row["unityKey"], row["fineTuneCents"]))
    print("  resident block: ROM 0x%06X..0x%06X (%d bytes, %d whole BRR blocks)"
          % (RESIDENT_ROM, RESIDENT_END_ROM, RESIDENT_LENGTH, RESIDENT_LENGTH // 9))
    print("  tuning words (ARAM $%04X, identical in all %d captures): %s"
          % (TUNING_TABLE_ARAM, len(oracle["files"]),
             " ".join("%04X" % w for w in oracle["tuningWords"])))
    print("  law: base key 69 -> unity %s, cents %s (the BANK then subtracts the row's stored-rate fold; "
          "this table records the word law only)"
          % (" ".join("%d" % u for u in EXPECTED_TUNING_KEYS),
             " ".join("%d" % c for c in EXPECTED_TUNING_CENTS)))
    print("  loop decision: %d of %d rows loop (hasLoop = the END block's LOOP bit); %d loop-at-start"
          % (sum(r["hasLoop"] for r in rows), len(rows),
             sum(1 for r in rows if r["loopOffsetBytes"] == 0)))
    print("\neffect census (ROM table 0x%06X): %d entries, %d listed effects"
          % (EFFECT_TABLE_ROM, EFFECT_TABLE_ENTRIES, len(census["listed"])))
    print("  first-word streams: %d; second-word-only: %s; two-voice entries: %d; fully-null: %d"
          % (len(census["firstWord"]),
             " ".join("%02X" % i for i in census["secondWordOnly"]), len(census["bothWords"]),
             EFFECT_FULLY_NULL_COUNT))
    print("  infinite-$E2 effects: %d; [LOOPS] markers: %d; marked-but-not-infinite: none; "
          "infinite-but-unmarked: %s"
          % (len(census["infinite"]), len(census["loopsNamed"]),
             " ".join("%02X" % i for i in CT_INFINITE_WITHOUT_MARKER)))
    print("  resident-slot sustained users:")
    for slot in range(RESIDENT_SLOT_COUNT):
        users = census["sustainedUsers"].get(slot, [])
        print("    slot %d: %2d effect(s), sustained: %s"
              % (slot, census["slotCounts"].get(slot, 0),
                 " ".join("%02X" % i for i in users) or "-"))
    print("  slots the effects also select but the resident bank cannot serve: 32/33/34/38 (per-song "
          "samples); DIR slot 16 is the PWM pulse, served by a synthesized PWM row")



def main():
    rom = open(ROM_PATH, "rb").read() if os.path.isfile(ROM_PATH) else None
    if rom is None:
        print("FAIL: the CT cartridge is missing: " + ROM_PATH)
        print("      (needed to cross-check the oracle; set AKSEQ_CT_ROM to regenerate)")
        return 1
    oracle = measure_oracle()
    if oracle is None:
        return 1
    if len(oracle["rows"]) != RESIDENT_SLOT_COUNT:
        fail("the oracle yielded %d resident rows, the table is for %d"
             % (len(oracle["rows"]), RESIDENT_SLOT_COUNT))
    for row in oracle["rows"]:
        check_row_facts(row)
        row["hasLoop"] = 1 if (row["endHeader"] & 2) else 0
    check_rom(rom, oracle)
    census = check_effect_census(rom, oracle)
    if failures:
        print("\n%d check(s) failed; the generated header was NOT written." % len(failures))
        return 1
    emit_header(oracle, census)
    print_report(oracle, census)
    print("\nwrote %s" % OUT)
    print("THE HEADER'S PROVENANCE LINE IS CHANGING BY CONSTRUCTION: after editing this generator run")
    print("  python tools/check_generated_provenance.py --write   (the lead adds this header's mapping)")
    return 0


if __name__ == "__main__":
    sys.exit(main())

