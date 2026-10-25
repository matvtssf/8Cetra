#!/usr/bin/env python3
"""conv_brr_probe.py -- independent, stdlib-only SPC / BRR bank evidence for the conversion round.

WHY IT EXISTS. The conversion/export acceptance claims are all of the form "the exported .spc
carries the SOURCE game's ORIGINAL BRR bytes, not the target's and not a BRR decode/re-encode".
Nothing in the application prints the bytes, and `psfinfo` refuses a `.spc` outright (it is a PSF
tool), so the claim needs a reader outside both: this file.

WHAT IT READS. An SPC snapshot is a 0x100-byte header, then 64 KiB of ARAM, then the 128 S-DSP
registers -- `core/include/akseq/codec/snes/snes_spc.h` (`kSpcSnapshotSize` = 0x10200). The
hardware's own sample directory is register $5D (`DIR`), a page number; each 4-byte entry is
(start, loop) as ARAM addresses, and a BRR stream is 9-byte blocks that end at the block whose
header bit 0 is set. Both facts are implemented here straight from the hardware, not from the
application's code, so a match is evidence and not a restatement.

MODES

  spc-info <spc>                  every directory slot the hardware would read, walked to END,
                                  with the payload's sha256; refuses nothing, invents nothing
  spc-slot <spc> <slot>           one slot, with a hex preview and the loop/END flags
  spc-vs-base <spc> --driver D    compare against the application's supplied export base for
                                  driver D (parsed from the generated header: kFf4ExportBase ...)
  spc-vs-rom <spc> <rom> [--game ff4|ff6]
                                  compare every slot's payload against the cartridge records
                                  (the extractor is a port of `extractSnesBrrBankFromRom`, whose
                                  rules are documented in snes_brr_bank.h)
  spc-vs-spc <a> <b>              sample-payload hash-set comparison between two snapshots
  rom-bank <rom> [--json]         the cartridge-extracted bank: offsets, lengths, hashes
  aram <spc> <start> <length>     a raw ARAM range's sha256 (hex addresses accepted)
  digest <spc>                    one digest over the whole walked bank, for before/after lines

Every mode prints a short human summary and supports `--json` for the raw record.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import re
import sys
from pathlib import Path

SPC_HEADER = 0x100
SPC_ARAM = 0x10000
SPC_DSP = 0x80
SPC_MIN_SIZE = SPC_HEADER + SPC_ARAM + SPC_DSP  # 0x10200
SIGNATURE = b"SNES-SPC700 Sound File Data"

DIR_REG = 0x5D      # S-DSP register: sample directory page
ESA_REG = 0x6D      # S-DSP register: echo buffer page (NOT sample data -- see snes_brr_bank.cpp)

BRR_BLOCK = 9
END_FLAG = 0x01
LOOP_FLAG = 0x02

REPO = Path(__file__).resolve().parent.parent


def sha256(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


class Spc:
    """One SPC snapshot, split the way the hardware splits it."""

    def __init__(self, path: Path):
        self.path = path
        raw = path.read_bytes()
        if len(raw) < SPC_MIN_SIZE:
            raise SystemExit(f"FAIL: {path} is {len(raw)} bytes, shorter than the 0x{SPC_MIN_SIZE:X} SPC snapshot")
        if not raw.startswith(SIGNATURE):
            raise SystemExit(f"FAIL: {path} does not begin with the SPC signature (first bytes {raw[:8]!r})")
        self.raw = raw
        self.header = raw[:SPC_HEADER]
        self.aram = raw[SPC_HEADER:SPC_HEADER + SPC_ARAM]
        self.dsp = raw[SPC_HEADER + SPC_ARAM:SPC_MIN_SIZE]
        # ID666 title at 0x2E, 32 bytes, when the tag says a title is present.
        self.title = raw[0x2E:0x2E + 32].split(b"\x00", 1)[0].decode("latin-1", "replace")
        self.dir_page = self.dsp[DIR_REG]
        self.dir_base = self.dir_page << 8
        self.echo_page = self.dsp[ESA_REG]
        self.echo_base = self.echo_page << 8
        self.extra_bytes = len(raw) - SPC_MIN_SIZE

    # ---- ARAM helpers -------------------------------------------------------------------------

    def u16(self, address: int) -> int:
        return self.aram[address] | (self.aram[address + 1] << 8)

    def dir_entry(self, slot: int) -> tuple[int, int]:
        at = self.dir_base + slot * 4
        if at + 4 > SPC_ARAM:
            raise SystemExit(f"FAIL: directory slot {slot} runs past ARAM (dir page {self.dir_page:#04x})")
        return self.u16(at), self.u16(at + 2)

    # ---- the one walk this whole file is about -------------------------------------------------

    def walk(self, start: int) -> dict | None:
        """Walk a BRR stream from `start` to its END block. None if it never ends inside ARAM.

        The shape is the hardware's: a 9-byte block whose header's bit 0 terminates the stream.
        The bound exists only so a directory slot pointing at zeros cannot spin: 0x2000 blocks is
        64 KiB, the whole of ARAM.
        """
        if start in (0, 0xFFFF):
            return None
        blocks = 0
        cursor = start
        last_header = 0
        while cursor + BRR_BLOCK <= SPC_ARAM:
            header = self.aram[cursor]
            cursor += BRR_BLOCK
            blocks += 1
            last_header = header
            if header & END_FLAG:
                break
            if blocks > 0x2000:
                return None
        else:
            return None
        if blocks == 0:
            return None
        length = blocks * BRR_BLOCK
        payload = self.aram[start:start + length]
        return {
            "start": start,
            "length": length,
            "blocks": blocks,
            "end_header": last_header,
            "has_end": bool(last_header & END_FLAG),
            "has_loop_flag": bool(last_header & LOOP_FLAG),
            "sha256": sha256(payload),
            "payload": payload,
        }

    def in_echo(self, start: int, length: int) -> bool:
        """The app's own echo-buffer filter: a slot that walks into the echo ring is not a sample.

        `snes_brr_bank.cpp` measures why it is needed (210 of 256 slots "walked" on FF5 without it).
        Kept here so the comparison is against the set the application would also accept.
        """
        if self.echo_base < 0x0200 or self.echo_base >= SPC_ARAM:
            return False
        return start + length > self.echo_base and start < SPC_ARAM

    def slots(self) -> list[dict]:
        """Every directory slot the hardware would read, walked; echo-ring slots are marked."""
        out: list[dict] = []
        for slot in range(256):
            start, loop = self.dir_entry(slot)
            walked = self.walk(start)
            if walked is None:
                continue
            walked["slot"] = slot
            walked["loop"] = loop
            walked["echo"] = self.in_echo(start, walked["length"])
            out.append(walked)
        return out

    def bank_hashes(self) -> dict[str, dict]:
        """Distinct payload sha256 -> a representative slot, echo-ring slots excluded.

        Distinct hashes rather than distinct starts: the directory legitimately names one sample
        twice (a second loop view), and two names for the same bytes is one payload.
        """
        found: dict[str, dict] = {}
        for slot in self.slots():
            if slot["echo"]:
                continue
            found.setdefault(slot["sha256"], {"slot": slot["slot"], "start": slot["start"],
                                              "length": slot["length"]})
        return found


# --------------------------------------------------------------------------------------------------
# The application's supplied export bases, parsed from the generated C++ headers.
# --------------------------------------------------------------------------------------------------

def load_generated_base(driver: str) -> Spc | None:
    header = REPO / "core" / "include" / "akseq" / "codec" / "snes" / f"{driver}_export_base_generated.h"
    if not header.exists():
        return None
    text = header.read_text(encoding="utf-8", errors="replace")
    match = re.search(rf"kFf\w+ExportBase\s*=\s*\{{\s*(.*?)\}}\s*;", text, re.S)
    if not match:
        return None
    values = re.findall(r"0x([0-9A-Fa-f]{2})", match.group(1))
    raw = bytes(int(v, 16) for v in values)
    if len(raw) != SPC_MIN_SIZE:
        raise SystemExit(f"FAIL: {header.name} decoded to {len(raw)} bytes, not 0x{SPC_MIN_SIZE:X}")
    # A temp-free construction: borrow the parser through a tiny in-memory file is not possible
    # with Path, so set the fields directly. Same layout, same fields as Spc.__init__.
    spc = Spc.__new__(Spc)
    spc.path = header
    spc.raw = raw
    spc.header = raw[:SPC_HEADER]
    spc.aram = raw[SPC_HEADER:SPC_HEADER + SPC_ARAM]
    spc.dsp = raw[SPC_HEADER + SPC_ARAM:SPC_MIN_SIZE]
    spc.title = raw[0x2E:0x2E + 32].split(b"\x00", 1)[0].decode("latin-1", "replace")
    spc.dir_page = spc.dsp[DIR_REG]
    spc.dir_base = spc.dir_page << 8
    spc.echo_page = spc.dsp[ESA_REG]
    spc.echo_base = spc.echo_page << 8
    spc.extra_bytes = 0
    return spc


# --------------------------------------------------------------------------------------------------
# The cartridge route -- a port of extractSnesBrrBankFromRom (core/src/codec/snes/snes_brr_bank.cpp).
# The rules are copied deliberately, because "the source bank" has to mean the same set the
# application imported, and snes_brr_bank.h documents why each rule is measured rather than chosen.
# --------------------------------------------------------------------------------------------------

MIN_RUN_RECORDS = 3
REGION_GAP_BYTES = 0x4000
MIN_SAMPLES = 4
MAX_RECORD_BLOCKS = 4096


def read_u16(image: bytes, at: int) -> int:
    return image[at] | (image[at + 1] << 8)


def record_length_at(image: bytes, at: int) -> int | None:
    if at + 2 > len(image):
        return None
    length = read_u16(image, at)
    if length < 18 or length % 9 != 0:
        return None
    if at + 2 + length > len(image):
        return None
    payload = at + 2
    blocks = length // 9
    if blocks > MAX_RECORD_BLOCKS:
        return None
    if (image[payload + (blocks - 1) * 9] & END_FLAG) == 0:
        return None
    for b in range(blocks):
        end = (image[payload + b * 9] & END_FLAG) != 0
        if b + 1 == blocks:
            if not end:
                return None
        elif end:
            return None
    return length


def records_in_region(records: dict[int, int], start: int, end: int) -> list[tuple[int, int]]:
    out: list[tuple[int, int]] = []
    last_end = 0
    for offset in sorted(records):
        if offset < start:
            continue
        if offset >= end:
            break
        if offset < last_end:
            continue  # an inner match is not a second sample
        out.append((offset, records[offset]))
        last_end = offset + 2 + records[offset]
    return out


def rom_bank(path: Path) -> dict:
    image = path.read_bytes()
    records: dict[int, int] = {}
    covered_until = 0
    for at in range(0, len(image) - 2):
        if at < covered_until:
            continue
        length = record_length_at(image, at)
        if length is not None:
            records[at] = length
            covered_until = at + 2 + length
    if not records:
        raise SystemExit(f"FAIL: {path}: no BRR records found")
    ends_into = sorted(offset + 2 + length for offset, length in records.items())
    ends_into_set = set(ends_into)
    runs: list[tuple[int, int]] = []
    for offset, length in records.items():
        if offset in ends_into_set:
            continue
        count = 0
        cursor = offset
        while cursor in records:
            count += 1
            cursor = cursor + 2 + records[cursor]
            if count > 4096:
                break
        if count >= MIN_RUN_RECORDS:
            runs.append((offset, cursor))
    if not runs:
        raise SystemExit(f"FAIL: {path}: no multi-record runs found")
    runs.sort()
    regions: list[list[int]] = []  # [start, end, runCount]
    for run_start, run_end in runs:
        if regions and run_start <= regions[-1][1] + REGION_GAP_BYTES:
            regions[-1][1] = max(regions[-1][1], run_end)
            regions[-1][2] += 1
        else:
            regions.append([run_start, run_end, 1])
    chosen = None
    chosen_bytes = -1
    for region in regions:
        inside = records_in_region(records, region[0], region[1])
        payload = sum(length for _offset, length in inside)
        if payload > chosen_bytes:
            chosen, chosen_bytes = (region, inside), payload
    (region, inside) = chosen
    if len(inside) < MIN_SAMPLES:
        raise SystemExit(f"FAIL: {path}: chosen region holds only {len(inside)} sample(s)")
    samples = []
    for offset, length in inside:
        payload_offset = offset + 2
        payload = image[payload_offset:payload_offset + length]
        last_header = image[payload_offset + length - 9]
        samples.append({
            "record_offset": offset,
            "payload_offset": payload_offset,
            "length": length,
            "sha256": sha256(payload),
            "has_loop_flag": bool(last_header & LOOP_FLAG),
            "first16": payload[:16].hex(),
        })
    return {
        "rom": str(path),
        "region": {"start": region[0], "end": region[1], "run_count": region[2]},
        "chosen_region": {"start": region[0], "end": region[1], "run_count": region[2],
                          "payload_bytes": sum(s["length"] for s in samples)},
        "regions": [{"start": r[0], "end": r[1], "run_count": r[2]} for r in regions],
        "count": len(samples),
        "total_payload_bytes": sum(s["length"] for s in samples),
        "samples": samples,
    }


# --------------------------------------------------------------------------------------------------
# FF4 AKAO V1 SEQUENCE CENSUS -- a static command reader for an exported/source .spc's song bytes.
#
# WHY IT IS HERE. "Did the export write $DD GainRelease / $DC level programs derived from the model's
# ADSR, or $DB ProgramChange operands >= 0x40?" cannot be answered by the application: it refuses to
# IMPORT an FF4 .spc (a snapshot has no ROM song table), and psfinfo reads .spc only for --ff4-echo.
# This reads the driver's own layout instead, from the facts the project has already established:
#   * the song header is eight little-endian track pointers at ARAM $2000 (akao_snes_v1.h
#     kFf4SongHeaderAddress, kFf4TrackCount);
#   * opcodes below $D2 are Note/Tie/Rest and take no operand (kFf4FirstCommand, kFf4NoteMaxOpcode);
#   * opcode $D2+n takes the operand width in the driver's documented command-width table
#     (kCommandLengthsDocumented, 46 entries);
#   * opcodes $F1 and $F7..$FF are End (kCommandNames).
# It is a STATIC census: it parses each track's byte stream once and stops at End, so a loop written
# with $E0/$F0 does not repeat the commands it encloses. That is deliberate -- the question "what
# commands are IN the file" is the one a writer's report is about.
# It is calibrated in REPORT.md against the writer's own counts on files where both exist (227
# ProgramChange operands on the baseline FF4 re-export, 15 on the baseline FF6->FF4 export).
# --------------------------------------------------------------------------------------------------

FF4_FIRST_COMMAND = 0xD2
FF4_COMMAND_WIDTHS = [
    3, 3, 1, 2, 3, 3, 3, 3,              # D2..D9
    1, 1, 1, 1, 1, 1, 1,                 # DA..E0
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,   # E1..F1
    3, 3, 2, 3,                          # F2..F5
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0,        # F6..FF
]
FF4_COMMAND_NAMES = [
    "TempoFade", "NOP1", "EchoVolume", "EchoFeedbackFIR", "PitchSlideOn", "TremoloOn", "VibratoOn",
    "PanLfoOnWithDelay", "Octave", "ProgramChange", "VolumeEnvelope", "GainRelease", "DurationRate",
    "NoiseFreq", "LoopStart", "OctaveUp", "OctaveDown", "NOP", "NOP", "NOP", "PitchSlideOff",
    "TremoloOff", "VibratoOff", "PanLfoOff", "EchoOn", "EchoOff", "NoiseOn", "NoiseOff",
    "PitchModOn", "PitchModOff", "LoopEnd", "End", "VolumeFade", "PanFade", "Goto", "LoopBreak",
    "Unknown0", "End", "End", "End", "End", "End", "End", "End", "End", "End",
]
FF4_SONG_HEADER = 0x2000
FF4_TRACK_COUNT = 8
FF4_NOTE_INDEX_COUNT = 15
FF4_REST_INDEX = 12
FF4_TIE_INDEX = 13


def ff4_command_name(opcode: int) -> str:
    if opcode < FF4_FIRST_COMMAND:
        index = opcode // FF4_NOTE_INDEX_COUNT
        if index == FF4_REST_INDEX:
            return "Rest"
        if index == FF4_TIE_INDEX:
            return "Tie"
        return "Note"
    index = opcode - FF4_FIRST_COMMAND
    return FF4_COMMAND_NAMES[index] if index < len(FF4_COMMAND_NAMES) else "Unknown"


def ff4_census(spc: Spc, only_track: int = -1) -> dict:
    pointers = [spc.u16(FF4_SONG_HEADER + index * 2) for index in range(FF4_TRACK_COUNT)]
    tracks: list[dict] = []
    total: dict[str, int] = {}
    program_operands: list[int] = []
    gain_operands: list[int] = []
    for track_index, start in enumerate(pointers):
        if start == 0:
            continue
        if only_track >= 0 and track_index != only_track:
            continue
        cursor = start
        steps = 0
        counts: dict[str, int] = {}
        operands: list[tuple[int, int, int]] = []  # (opcode, operand, aram offset)
        while 0 <= cursor < SPC_ARAM and steps < 400000:
            steps += 1
            opcode = spc.aram[cursor]
            name = ff4_command_name(opcode)
            counts[name] = counts.get(name, 0) + 1
            total[name] = total.get(name, 0) + 1
            if opcode < FF4_FIRST_COMMAND:
                cursor += 1
                continue
            index = opcode - FF4_FIRST_COMMAND
            width = FF4_COMMAND_WIDTHS[index] if index < len(FF4_COMMAND_WIDTHS) else 0
            operand = spc.aram[cursor + 1] if width >= 1 and cursor + 1 < SPC_ARAM else -1
            if width > 0:
                operands.append((opcode, operand, cursor))
            if name == "ProgramChange" and operand >= 0:
                program_operands.append(operand)
            if name == "GainRelease" and operand >= 0:
                gain_operands.append(operand)
            cursor += 1 + width
            if name == "End":
                break
        tracks.append({"track": track_index, "start": start, "steps": steps, "counts": counts,
                       "operands": operands})
    below = [value for value in program_operands if value < 0x40]
    return {
        "spc": str(spc.path),
        "header": f"ARAM 0x{FF4_SONG_HEADER:04X}",
        "track_pointers": [f"0x{pointer:04X}" for pointer in pointers],
        "tracks": tracks,
        "totals": total,
        "program_change_count": len(program_operands),
        "program_operands": program_operands,
        "program_operands_below_0x40": len(below),
        "gain_release_count": len(gain_operands),
        "gain_release_operands": gain_operands,
        "volume_envelope_count": total.get("VolumeEnvelope", 0),
    }


# --------------------------------------------------------------------------------------------------
# Comparisons
# --------------------------------------------------------------------------------------------------

def compare_spc_bank_to_rom(spc: Spc, bank: dict) -> dict:
    rom_by_hash: dict[str, dict] = {}
    for index, sample in enumerate(bank["samples"]):
        rom_by_hash.setdefault(sample["sha256"], {**sample, "rom_index": index})
    slots = spc.slots()
    accepted = [s for s in slots if not s["echo"]]
    matched: list[dict] = []
    unmatched: list[dict] = []
    for slot in accepted:
        hit = rom_by_hash.get(slot["sha256"])
        if hit is None:
            unmatched.append({"slot": slot["slot"], "start": slot["start"],
                              "length": slot["length"], "sha256": slot["sha256"]})
        else:
            matched.append({"slot": slot["slot"], "start": slot["start"], "length": slot["length"],
                            "sha256": slot["sha256"], "rom_payload_offset": hit["payload_offset"],
                            "rom_index": hit["rom_index"]})
    return {
        "spc": str(spc.path),
        "rom": bank["rom"],
        "dir_page": spc.dir_page,
        "echo_page": spc.echo_page,
        "slots_walked": len(slots),
        "slots_accepted": len(accepted),
        "slots_echo_ring": len(slots) - len(accepted),
        "matched_slots": len(matched),
        "unmatched_slots": len(unmatched),
        "matched": matched,
        "unmatched": unmatched,
    }


def compare_banks(a: Spc, b: Spc) -> dict:
    ha = a.bank_hashes()
    hb = b.bank_hashes()
    common = sorted(set(ha) & set(hb))
    return {
        "a": str(a.path),
        "b": str(b.path),
        "a_distinct_payloads": len(ha),
        "b_distinct_payloads": len(hb),
        "common_payloads": len(common),
        "only_a": [{"sha256": h, **ha[h]} for h in sorted(set(ha) - set(hb))],
        "only_b": [{"sha256": h, **hb[h]} for h in sorted(set(hb) - set(ha))],
    }


def bank_digest(spc: Spc) -> dict:
    hashes = sorted(spc.bank_hashes())
    joined = b"".join(bytes.fromhex(h) for h in hashes)
    return {"spc": str(spc.path), "distinct_payloads": len(hashes),
            "dir_page": spc.dir_page, "bank_sha256": sha256(joined)}


# --------------------------------------------------------------------------------------------------
# CLI
# --------------------------------------------------------------------------------------------------

def print_slots(spc: Spc) -> None:
    slots = spc.slots()
    print(f"spc: {spc.path}")
    print(f"  size={len(spc.raw)} bytes (snapshot 0x{SPC_MIN_SIZE:X}); id666 title={spc.title!r}")
    print(f"  DIR=0x{spc.dir_page:02X} (dir base ARAM 0x{spc.dir_base:04X}); "
          f"ESA=0x{spc.echo_page:02X} (echo base ARAM 0x{spc.echo_base:04X})")
    print(f"  slots walked to END: {len(slots)}; distinct payloads: {len(spc.bank_hashes())}")
    print("  slot start loop blocks bytes sha256[0:16] echo end loopflag")
    for s in slots:
        print(f"  {s['slot']:4d} 0x{s['start']:04X} 0x{s['loop']:04X} "
              f"{s['blocks']:6d} {s['length']:6d} {s['sha256'][:16]} "
              f"{'echo' if s['echo'] else '    '} {int(s['has_end'])} {int(s['has_loop_flag'])}")


def main() -> int:
    parser = argparse.ArgumentParser(description="Independent SPC/BRR sample-bank evidence.")
    parser.add_argument("--json", action="store_true", help="emit the raw record as JSON")
    sub = parser.add_subparsers(dest="mode", required=True)

    p = sub.add_parser("spc-info", help="every directory slot, walked to END")
    p.add_argument("spc", type=Path)

    p = sub.add_parser("spc-slot", help="one directory slot in detail")
    p.add_argument("spc", type=Path)
    p.add_argument("slot", type=int)

    p = sub.add_parser("spc-vs-base", help="compare a snapshot against the supplied export base")
    p.add_argument("spc", type=Path)
    p.add_argument("--driver", default="ff4", choices=["ff4", "ff5", "ff6"])
    p.add_argument("--sample-start", default="",
                   help="the base's first sample ARAM address (e.g. 0x3000); reports whether the "
                        "SAMPLE AREA is byte-identical to the base, i.e. no source sample was "
                        "transplanted into it")

    p = sub.add_parser("spc-vs-rom", help="compare a snapshot's samples against a cartridge bank")
    p.add_argument("spc", type=Path)
    p.add_argument("rom", type=Path)
    p.add_argument("--game", default="ff4", choices=["ff4", "ff6"])

    p = sub.add_parser("spc-vs-spc", help="sample payloads present in both snapshots")
    p.add_argument("a", type=Path)
    p.add_argument("b", type=Path)

    p = sub.add_parser("rom-bank", help="the cartridge's extracted BRR bank")
    p.add_argument("rom", type=Path)

    p = sub.add_parser("aram", help="raw ARAM range sha256")
    p.add_argument("spc", type=Path)
    p.add_argument("start")
    p.add_argument("length")

    p = sub.add_parser("ff4-census", help="static FF4 AKAO V1 command census of a snapshot's song bytes")
    p.add_argument("spc", type=Path)
    p.add_argument("--track", type=int, default=-1, help="only this track (0-based)")

    p = sub.add_parser("digest", help="one digest over the walked bank")
    p.add_argument("spc", type=Path)

    args = parser.parse_args()

    if args.mode == "spc-info":
        spc = Spc(args.spc)
        if args.json:
            slots = [{k: v for k, v in s.items() if k != "payload"} for s in spc.slots()]
            print(json.dumps({"spc": str(args.spc), "dir_page": spc.dir_page,
                              "echo_page": spc.echo_page,
                              "title": spc.title, "slots": slots}, indent=2))
        else:
            print_slots(spc)
        return 0

    if args.mode == "spc-slot":
        spc = Spc(args.spc)
        start, loop = spc.dir_entry(args.slot)
        walked = spc.walk(start)
        record = {"spc": str(args.spc), "slot": args.slot, "start": start, "loop": loop,
                  "echo": spc.in_echo(start, walked["length"]) if walked else None}
        if walked is not None:
            record.update({k: v for k, v in walked.items() if k != "payload"})
            record["payload_first32"] = walked["payload"][:32].hex()
        print(json.dumps(record, indent=2))
        return 0

    if args.mode == "spc-vs-base":
        spc = Spc(args.spc)
        base = load_generated_base(args.driver)
        if base is None:
            print(f"FAIL: no supplied base header for driver {args.driver}", file=sys.stderr)
            return 2
        result = compare_banks(spc, base)
        result["base"] = f"core/include/akseq/codec/snes/{args.driver}_export_base_generated.h"
        if args.sample_start:
            sample_start = int(args.sample_start, 0)
            differing = [address for address in range(sample_start, SPC_ARAM)
                         if spc.aram[address] != base.aram[address]]
            result["sample_start"] = sample_start
            result["sample_area_differing_bytes"] = len(differing)
            result["sample_area_identical"] = not differing
        if args.json:
            print(json.dumps(result, indent=2))
        else:
            print(f"snapshot {result['a']}: {result['a_distinct_payloads']} distinct payload(s)")
            print(f"supplied {args.driver} base ({result['base']}): "
                  f"{result['b_distinct_payloads']} distinct payload(s)")
            print(f"payloads in BOTH: {result['common_payloads']}")
            print(f"payloads only in snapshot: {len(result['only_a'])}")
            for row in result["only_a"][:32]:
                print(f"  only-spc slot={row['slot']} start=0x{row['start']:04X} "
                      f"len={row['length']} sha={row['sha256'][:16]}")
            print(f"payloads only in the {args.driver} base: {len(result['only_b'])}")
            if args.sample_start:
                print(f"SAMPLE AREA (ARAM >= 0x{result['sample_start']:04X}): "
                      f"{result['sample_area_differing_bytes']} differing byte(s) -- "
                      f"{'IDENTICAL to the base (no source sample transplanted)' if result['sample_area_identical'] else 'source samples present/changed'}")
        return 0

    if args.mode == "spc-vs-rom":
        spc = Spc(args.spc)
        bank = rom_bank(args.rom)
        result = compare_spc_bank_to_rom(spc, bank)
        result["game"] = args.game
        if args.json:
            print(json.dumps(result, indent=2))
        else:
            print(f"snapshot {result['spc']} (DIR=0x{result['dir_page']:02X})")
            print(f"cartridge bank {result['rom']}: {bank['count']} samples, "
                  f"{bank['total_payload_bytes']} payload bytes")
            print(f"slots walked={result['slots_walked']} accepted={result['slots_accepted']} "
                  f"echo_ring_skipped={result['slots_echo_ring']}")
            print(f"MATCHED {result['matched_slots']} slot(s) against cartridge payloads; "
                  f"UNMATCHED {result['unmatched_slots']}")
            for row in result["matched"][:32]:
                print(f"  match slot={row['slot']:3d} start=0x{row['start']:04X} "
                      f"len={row['length']:5d} rom_payload=0x{row['rom_payload_offset']:06X} "
                      f"sha={row['sha256'][:16]}")
            for row in result["unmatched"][:32]:
                print(f"  other slot={row['slot']:3d} start=0x{row['start']:04X} "
                      f"len={row['length']:5d} sha={row['sha256'][:16]}")
        return 0

    if args.mode == "spc-vs-spc":
        result = compare_banks(Spc(args.a), Spc(args.b))
        if args.json:
            print(json.dumps(result, indent=2))
        else:
            print(f"a={result['a']} payloads={result['a_distinct_payloads']}")
            print(f"b={result['b']} payloads={result['b_distinct_payloads']}")
            print(f"common payloads: {result['common_payloads']}")
            print(f"only in a: {len(result['only_a'])}; only in b: {len(result['only_b'])}")
            for row in result["only_a"][:16]:
                print(f"  only-a slot={row['slot']} start=0x{row['start']:04X} sha={row['sha256'][:16]}")
            for row in result["only_b"][:16]:
                print(f"  only-b slot={row['slot']} start=0x{row['start']:04X} sha={row['sha256'][:16]}")
        return 0

    if args.mode == "rom-bank":
        bank = rom_bank(args.rom)
        if args.json:
            print(json.dumps(bank, indent=2))
        else:
            print(f"rom: {bank['rom']} ({Path(bank['rom']).stat().st_size} bytes)")
            print(f"chosen region ARAM-relative 0x{bank['chosen_region']['start']:06X}.."
                  f"0x{bank['chosen_region']['end']:06X}, {bank['chosen_region']['run_count']} run(s)")
            print(f"records: {bank['count']}; payload bytes: {bank['total_payload_bytes']}")
            for index, sample in enumerate(bank["samples"]):
                print(f"  [{index:2d}] payload=0x{sample['payload_offset']:06X} "
                      f"len={sample['length']:5d} loopflag={int(sample['has_loop_flag'])} "
                      f"sha={sample['sha256'][:16]}")
        return 0

    if args.mode == "ff4-census":
        spc = Spc(args.spc)
        result = ff4_census(spc, args.track)
        if args.json:
            print(json.dumps(result, indent=2))
        else:
            print(f"spc: {result['spc']}   FF4 V1 song header at {result['header']}")
            print(f"track pointers: {' '.join(result['track_pointers'])}")
            for track in result["tracks"]:
                census = ", ".join(f"{name}={count}" for name, count in sorted(track["counts"].items()))
                print(f"  track {track['track']}: start=0x{track['start']:04X} steps={track['steps']} "
                      f"({census})")
            print("totals: " + ", ".join(f"{name}={count}" for name, count in sorted(result["totals"].items())))
            print(f"ProgramChange commands: {result['program_change_count']}; "
                  f"operands below 0x40: {result['program_operands_below_0x40']}")
            if result["program_operands"]:
                print("  operands: " + " ".join(f"0x{value:02X}" for value in result["program_operands"][:80])
                      + (" …" if len(result["program_operands"]) > 80 else ""))
            print(f"$DD GainRelease commands: {result['gain_release_count']}; "
                  f"$DC VolumeEnvelope commands: {result['volume_envelope_count']}")
            if result["gain_release_operands"]:
                print("  GainRelease operands: " +
                      " ".join(str(value) for value in result["gain_release_operands"][:60]))
        return 0

    if args.mode == "aram":
        spc = Spc(args.spc)
        start = int(args.start, 0)
        length = int(args.length, 0)
        payload = spc.aram[start:start + length]
        print(json.dumps({"spc": str(args.spc), "aram_start": start, "length": len(payload),
                          "sha256": sha256(payload), "first32": payload[:32].hex()}, indent=2))
        return 0

    if args.mode == "digest":
        result = bank_digest(Spc(args.spc))
        print(json.dumps(result, indent=2))
        return 0

    return 2


if __name__ == "__main__":
    sys.exit(main())
