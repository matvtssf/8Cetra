#!/usr/bin/env python3
"""gc_jaudio_probe.py - census a GameCube JAudio/JAS audio tree (research probe, not product code).

WHAT IT MEASURES (drivers/README.md §185.5 step 1, research.md R3). Given an extracted GameCube
JAudio tree (or a JaiSeq/JAudio sequence archive), it:
  * unpacks the container (Yaz0 -> RARC, or plain RARC, or a directory of .bms),
  * decodes every BMS sequence with the measured JAudio v2 bytecode table, following track opens
    (0xC1), calls (0xC3/0xC5), jumps (0xC7) and conditional jumps (0xC8/0xC4),
  * reports per-document pass/fail with the offset of the first failure, a corpus opcode histogram,
    per-document note counts, track counts, loop labels, and the resolved tempo/timebase registers.

USAGE
  python tools/gc_jaudio_probe.py census <path> [<path> ...]
      <path> may be: a .arc/.aaf sequence archive (Yaz0 or RARC), a directory containing *.bms,
      or a GameCube disc directory that contains Audiores/Seqs.
  python tools/gc_jaudio_probe.py opcodes <dir-or-arc>
      prints the full opcode table the decoder accepts, with operand widths, so the document can cite it.

EVIDENCE NOTES
  * None of these facts come from an emulator oracle: the GameCube/Wii JAudio engines have no headless
    oracle in this workspace (docs/193). The command widths are [V] measured against the corpus: every
    document that decodes to a FIN with this table is evidence for the widths; a document that fails
    names the offset and the byte, and is listed as [?] until resolved.
  * 0xFD is a comment/label command: one NUL-terminated ASCII operand (corpus: "A_LOOP_START", ...).
    0xF9 cmdSyncCPU takes 2 operands. These two were the corpus's unobserved-command failures.
"""
from __future__ import annotations

import collections
import os
import struct
import sys

# Operand widths after the opcode byte, for the commands that take fixed-size operands.
# Measured against the corpus (docs/194); the widths/names were cross-checked against libJAudio's merged
# JA1/JA2 interpreter (https://github.com/XAYRGA/libJAudio, `[C]` until the corpus agrees):
#   0xDC = 11-byte command (libJAudio `skip(11)`); 0xDB/0xDF/0xA9/0xAA = 4 bytes;
#   0xD9/0xDA/0xDD/0xED/0xEE = 3 bytes; 0xD5/0xD6/0xDE/0xF1/0xF4/0xBC = 1 byte;
#   0xBE/0xD0/0xD2/0xE6/0xEF/0xF9 = 2 bytes. 0xB1..0xB7 take a flags byte then 0/2/4 more
#   (0x40 -> 2, 0x80 -> 4) and are handled specially in decode_document.
FIXED_ARGS = {
    0x80: 1,    # wait8: ticks
    0x88: 2,    # wait16: ticks
    0x91: 4, 0x94: 2, 0x96: 3, 0x97: 4, 0x98: 2, 0x9A: 3, 0x9B: 4, 0x9C: 3,
    0x9E: 4, 0x9F: 5, 0xA0: 2, 0xA1: 2, 0xA2: 2, 0xA3: 2, 0xA4: 2, 0xA5: 2,
    0xA6: 2, 0xA7: 2, 0xA9: 4, 0xAA: 4, 0xAB: 2, 0xAC: 3, 0xAD: 3, 0xAE: 3,
    0xAF: 3, 0xB8: 2, 0xB9: 3, 0xBA: 4, 0xBC: 0, 0xBE: 2, 0xC2: 1, 0xC3: 3,
    0xC5: 0, 0xC6: 1, 0xC7: 3, 0xC9: 0, 0xCA: 0, 0xCB: 2, 0xCC: 2, 0xCD: 1,
    0xCE: 1, 0xCF: 1, 0xD0: 2, 0xD1: 2, 0xD2: 2, 0xD3: 1, 0xD4: 2, 0xD5: 1,
    0xD6: 1, 0xD7: 2, 0xD8: 3, 0xD9: 3, 0xDA: 3, 0xDB: 4, 0xDC: 11, 0xDD: 3,
    0xDE: 1, 0xDF: 4, 0xE0: 2, 0xE1: 1, 0xE2: 1, 0xE3: 1, 0xE4: 1, 0xE5: 0,
    0xE6: 2, 0xE7: 2, 0xE9: 13, 0xEA: 3, 0xEB: 2, 0xEC: 1, 0xED: 3, 0xEE: 3,
    0xEF: 2, 0xF1: 1, 0xF3: 3, 0xF4: 1, 0xF6: 0, 0xF9: 2,
}

COMMAND_NAMES = {
    0x80: "wait8", 0x81: "noteOff", 0x88: "wait16", 0xC1: "openTrack", 0xC2: "closeTrack",
    0xC3: "call", 0xC4: "callCond", 0xC5: "return", 0xC6: "retCond", 0xC7: "jump",
    0xC8: "jumpCond", 0xC9: "loops", 0xCA: "loope", 0xCB: "readPort", 0xCC: "writePort",
    0xCE: "checkPortExport", 0xD0: "readPort2", 0xD1: "writeParent", 0xD2: "writeChild",
    0xD8: "loadReg", 0xE0: "tempo", 0xE2: "bank", 0xE3: "program", 0xE5: "finish?",
    0xF0: "waitVar", 0xF1: "syncCPU?", 0xF3: "jumpTable", 0xF6: "unk", 0xF9: "syncCPU",
    0xFD: "comment", 0xFF: "finish",
}


def be32(b, o=0):
    return struct.unpack_from(">I", b, o)[0]


def yaz0_decompress(data):
    if data[:4] != b"Yaz0":
        return None
    size = be32(data, 4)
    out = bytearray()
    i = 16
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


def rarc_files(data):
    if data[:4] != b"RARC":
        return None
    file_size = be32(data, 4)
    data_size = be32(data, 0x10)
    n_dirs = be32(data, 0x20)
    dir_off = be32(data, 0x24) + 0x20
    n_files = be32(data, 0x28)
    file_off = be32(data, 0x2C) + 0x20
    str_size = be32(data, 0x30)
    str_off = be32(data, 0x34) + 0x20
    data_start = file_size - data_size
    strings = data[str_off:str_off + str_size]

    def name_at(off):
        e = strings.find(b"\x00", off)
        return strings[off:e].decode("ascii", "replace") if e >= 0 else ""

    dirs = [{"name": name_at(be32(data, dir_off + i * 0x10 + 4)),
             "n": struct.unpack_from(">H", data, dir_off + i * 0x10 + 10)[0],
             "first": be32(data, dir_off + i * 0x10 + 12)} for i in range(n_dirs)]
    nodes = []
    for i in range(n_files):
        o = file_off + i * 0x14
        flags = struct.unpack_from(">H", data, o + 4)[0]
        nodes.append({"dir": (flags & 0x0200) != 0, "name": name_at(struct.unpack_from(">H", data, o + 6)[0]),
                      "off": be32(data, o + 8), "size": be32(data, o + 12)})
    out = []

    def walk(idx, prefix):
        d = dirs[idx]
        for k in range(d["n"]):
            child = nodes[d["first"] + k]
            if child["name"] in (".", ".."):
                continue
            path = prefix + "/" + child["name"] if prefix else child["name"]
            if child["dir"]:
                walk(child["off"], path)
            else:
                out.append((path, data[data_start + child["off"]:data_start + child["off"] + child["size"]]))
    walk(0, "")
    return out


def vlq(b, p):
    v = 0
    while True:
        if p >= len(b):
            raise IndexError("VLQ overrun")
        x = b[p]
        p += 1
        v = (v << 7) | (x & 0x7F)
        if not (x & 0x80):
            return v, p


def read_comment(b, p):
    end = b.find(b"\x00", p)
    if end < 0:
        raise IndexError("unterminated comment")
    text = bytes(b[p:end]).decode("ascii", "replace")
    return text, end + 1


def decode_document(data, max_steps=4_000_000):
    """STATIC REACHABILITY decode of a JAS/JAudio v2 BMS document.

    The engine executes each track from its start address and follows jumps; evaluating those conditions
    needs the engine's registers, which a census does not simulate. So the walker decodes every reachable
    linear *segment* instead:

      * 0xC1 openTrack: record it and enqueue the target as a new segment;
      * 0xC7 jump: enqueue the target and END the segment (bytes after it are not reachable by fallthrough);
      * 0xC4/0xC8 conditional jump, 0xC3 call: enqueue the target, keep decoding fallthrough;
      * 0xC5/0xC6 return, 0xFF FIN: END the segment.

    Loop-safe by construction, reaches every track the document opens, and yields the note/track/loop
    census. The limitation (conditions are not evaluated) is stated in docs/194 s194.9; it cannot
    mis-decode an aligned command, and an unknown opcode still fails by name.
    """
    state = {
        "notes": 0,
        "tracks": 0,
        "opens": [],
        "jumps": 0,
        "calls": 0,
        "loops": 0,
        "hist": collections.Counter(),
        "comments": [],
        "tempo": [],
        "regs": {},
        "errors": [],
    }
    worklist = [0]
    visited = set()
    steps = 0
    while worklist:
        start = worklist.pop()
        if start in visited or start >= len(data):
            continue
        visited.add(start)
        state["tracks"] += 1
        pc = start
        while True:
            if steps > max_steps:
                state["errors"].append("step cap at %#x" % pc)
                return state
            steps += 1
            if pc >= len(data):
                state["errors"].append("pc past end (%#x)" % pc)
                return state
            at = pc
            op = data[pc]
            state["hist"][op] += 1
            pc += 1
            try:
                if op < 0x80:  # note: [note][flags][velocity], VLQ gate when flags & 7 == 0
                    if pc + 2 > len(data):
                        raise IndexError("note operand")
                    flags = data[pc]
                    pc += 2
                    if flags & 7 == 0:
                        _, pc = vlq(data, pc)
                    state["notes"] += 1
                elif 0x81 <= op <= 0x87:
                    pass
                elif op == 0xFD:
                    text, pc = read_comment(data, pc)
                    state["comments"].append(text)
                elif op == 0xF9:
                    pc += 2
                elif op == 0xC1:
                    track = data[pc]
                    addr = (data[pc + 1] << 16) | (data[pc + 2] << 8) | data[pc + 3]
                    pc += 4
                    state["opens"].append((track, addr))
                    worklist.append(addr)
                elif op in (0xC4, 0xC8):
                    # JUMP_CONDITIONAL / CALL_CONDITIONAL: one flags byte + a 24-bit address
                    # (flags & 15 = condition). Static model: the target is its own segment, the
                    # fallthrough continues.
                    flags = data[pc]
                    pc += 1
                    addr = (data[pc] << 16) | (data[pc + 1] << 8) | data[pc + 2]
                    pc += 3
                    state["loops"] += 1
                    if addr >= len(data):
                        state["errors"].append("jump target past file: %#x at %#x" % (addr, at))
                        return state
                    worklist.append(addr)
                elif op == 0xC3:
                    addr = (data[pc] << 16) | (data[pc + 1] << 8) | data[pc + 2]
                    pc += 3
                    state["calls"] += 1
                    worklist.append(addr)
                elif op == 0xC7:
                    addr = (data[pc] << 16) | (data[pc + 1] << 8) | data[pc + 2]
                    state["jumps"] += 1
                    if addr >= len(data):
                        state["errors"].append("jump target past file: %#x at %#x" % (addr, at))
                        return state
                    worklist.append(addr)
                    break
                elif op in (0xC5, 0xC6):
                    break
                elif op == 0xFF:
                    break
                elif op == 0xE0:
                    state["tempo"].append(struct.unpack_from(">h", data, pc)[0])
                    pc += 2
                elif op == 0xD8:
                    reg = data[pc]
                    val = struct.unpack_from(">h", data, pc + 1)[0]
                    state["regs"][reg] = val
                    pc += 3
                elif 0xB1 <= op <= 0xB7:
                    # flags byte, then 0/2/4 more bytes (libJAudio: 0x40 -> 2, 0x80 -> 4)
                    flag = data[pc]
                    pc += 1
                    if flag == 0x40:
                        pc += 2
                    elif flag == 0x80:
                        pc += 4
                elif op in FIXED_ARGS:
                    pc += FIXED_ARGS[op]
                elif op == 0xF0:
                    _, pc = vlq(data, pc)
                else:
                    state["errors"].append("unknown opcode %#04x at %#x" % (op, at))
                    return state
            except IndexError as err:
                state["errors"].append("%s at %#x" % (err, at))
                return state
    return state


def collect_documents(paths):
    """Yield (label, bytes) for every .bms in the given paths (archives or directories)."""
    for path in paths:
        if os.path.isdir(path):
            for root, _dirs, files in os.walk(path):
                for name in sorted(files):
                    if name.endswith(".bms"):
                        full = os.path.join(root, name)
                        with open(full, "rb") as f:
                            yield os.path.relpath(full, path), f.read()
            continue
        with open(path, "rb") as f:
            raw = f.read()
        payload = yaz0_decompress(raw) or raw
        if payload[:4] == b"RARC":
            for name, data in rarc_files(payload):
                yield (os.path.basename(path) + ":" + name), data
        else:
            yield (os.path.basename(path), payload)


def measure(paths, ops):
    """Infer the operand width of unobserved opcodes by corpus alignment.

    For each opcode, try every width 0..7 and count how many documents then decode to FIN. The width that
    makes whole tracks line up wins; a width that "matches" by luck does not survive the rest of the file.
    """
    docs = [(label, data) for label, data in collect_documents(paths) if data]
    print("measuring %d opcodes over %d documents" % (len(ops), len(docs)))
    for op in ops:
        results = []
        for width in range(0, 8):
            FIXED_ARGS[op] = width
            clean = 0
            notes = 0
            for _label, data in docs:
                state = decode_document(data)
                if not state["errors"]:
                    clean += 1
                    notes += state["notes"]
            results.append((clean, width, notes))
        del FIXED_ARGS[op]
        results.sort(reverse=True)
        print("  opcode %#04x: %s" % (op, "  ".join("w%d -> %d clean/%d notes" % (w, c, n)
                                                    for c, w, n in results[:4])))


def census(paths):
    total = 0
    clean = 0
    histogram = collections.Counter()
    total_notes = 0
    failures = []
    for label, data in collect_documents(paths):
        if not data:
            continue
        total += 1
        state = decode_document(data)
        histogram.update(state["hist"])
        total_notes += state["notes"]
        if state["errors"]:
            failures.append((label, state["errors"][0], state["notes"]))
        else:
            clean += 1
    print("documents: %d; decoded clean: %d; notes: %d" % (total, clean, total_notes))
    print("opcode histogram:", " ".join("%02x:%d" % (k, v) for k, v in sorted(histogram.items())))
    for label, why, notes in failures:
        print("  FAIL %-36s %s (notes before failure %d)" % (label, why, notes))


def print_opcodes():
    print("fixed-width commands (opcode: name, operand bytes):")
    for op, n in sorted(FIXED_ARGS.items()):
        print("  %02x %-14s %d" % (op, COMMAND_NAMES.get(op, ""), n))
    print("variable commands: 0xFD comment (NUL-terminated ASCII), 0xF0 waitVar (VLQ)")
    print("note-on: opcode < 0x80 = [pitch][flags][velocity][gate VLQ if flags&7==0]")
    print("note-off: 0x81..0x87")


def main(argv):
    if len(argv) < 2:
        print(__doc__)
        return 2
    command = argv[1]
    if command == "census":
        census(argv[2:])
        return 0
    if command == "opcodes":
        print_opcodes()
        return 0
    if command == "measure":
        ops = [int(x, 16) for x in argv[3:]]
        measure(argv[2:3], ops)
        return 0
    print(__doc__)
    return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv))
