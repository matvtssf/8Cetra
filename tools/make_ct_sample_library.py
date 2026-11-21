#!/usr/bin/env python3
"""Generate the Chrono Trigger sample library: every distinct sample the game uses, with a fillable
manifest whose `name`/`tags` fields are left EMPTY for you.

WHY THIS SCRIPT EXISTS. The user asked (2026-10-19), after CT's modified AKAO SNES V4 driver was made to
open: *"ok copy the instrument py script from FF6 so I can input all the sample names please"*. This is
the CT copy of `tools/make_ff6_sample_library.py`: it writes the manifest that `tools/name_ct_samples.py`
names, using the same window and the same per-row fields as the FF6 one.

WHAT THE SAMPLE SET IS, AND WHY IT IS THE UNION OF TWO SOURCES. Measured on the fixtures in this tree:

  * THE CARTRIDGE'S PACKED RECORD BANK. `CTSNES/Chrono Trigger (USA).sfc` holds the game's sample bank as
    length-prefixed BRR records, the same structure every AKAO-era cartridge uses: a 62-record chain at
    0x7730D..0xA8ACC (202,563 payload bytes), found by structure and not by a hard-coded offset. This is
    the ROM copy and it is the authority for a sample's cartridge address.
  * THE SNAPSHOTS' OWN DIRECTORIES. Each of the 92 `CTSNES/*.spc` rips holds the S-DSP's live directory
    (the page register $5D names), whose `(start, loop)` entries point at the samples that song loaded.
    They are byte copies of the ROM records for the 62 songs' melodic samples, AND they contain 25
    distinct RESIDENT samples (the short SFX slots 0..8 and friends) that are NOT in the packed chain --
    they are loaded by the game from elsewhere, so a library built from the ROM alone would leave them
    unnamed. The union is therefore 87 distinct samples. The overlap is checked on CONTENT (sha1 of the
    BRR payload) and reported, never assumed.

  So the library's rows are one per DISTINCT BRR stream: first the 62 cartridge-chain records in ROM
  address order, then the 25 snapshot-only samples in content-hash order. A row's identity is its
  `sha256` (the app matches a loaded sample to a row by that hash), and its stable `key` is
  `ct_sample_NN` over that order.

WHAT A ROW CARRIES. `name`, `tags` and the four metadata columns (`gm_patch`, `gm_bank`, `is_drum`,
`drum_note`) are yours: empty / neutral when this script writes them, and CARRIED OVER from the previous
manifest when this script is re-run, matched on `sha256` -- so regenerating never wipes a naming pass.
The rest are facts this script measured: the source (ROM record or snapshot), the address, the BRR length
and loop facts, the decoded PCM statistics, and where the sample was seen (slots by song).

OUTPUT (committed): tools/make_ct_sample_library.py, library/banks/ct.sample_library.json.
OUTPUT (not committed, D9): the raw .brr and audition .wav per sample under scratch/ct/samples/.

USAGE
    python tools/make_ct_sample_library.py            # (re)generate the manifest + auditions, keep names
    python tools/make_ct_sample_library.py --report   # print what would be found; write nothing
    python tools/make_ct_sample_library.py --check    # verify the committed manifest matches the fixtures

The audition WAVs are 32 kHz mono 16-bit, the S-DSP's own rate, so what you hear is the sample's raw
decoded pitch; the driver's per-slot tuning word is the game's business and is in the app's bank already.
"""
from __future__ import annotations

import glob
import hashlib
import json
import os
import struct
import wave
from pathlib import Path

ROOT = str(Path(__file__).resolve().parent.parent)
FIXTURES = os.path.join(ROOT, "CTSNES")
ROM_NAME = "Chrono Trigger (USA).sfc"
ROM_PATH = os.path.join(FIXTURES, ROM_NAME)
MANIFEST = os.path.join(ROOT, "library", "banks", "ct.sample_library.json")
OUTDIR = os.path.join(ROOT, "scratch", "ct", "samples")
BRRDIR = os.path.join(OUTDIR, "brr")
WAVDIR = os.path.join(OUTDIR, "wav")

SPC_HEADER_BYTES = 0x100
SPC_ARAM_BYTES = 0x10000
SPC_DSP_OFFSET = 0x100 + SPC_ARAM_BYTES
SPC_DSP_BYTES = 0x80
SPC_MIN_SIZE = SPC_DSP_OFFSET + SPC_DSP_BYTES

# The same calibration the C++ extractor uses (`codec::snes::extractSnesBrrBankFromRom`).
MIN_RECORD_BLOCKS = 2
MIN_RUN_RECORDS = 3
REGION_GAP_BYTES = 0x4000
MIN_SAMPLES = 4

# The snapshot directory route's own bounds (`extractSnesBrrBankFromSpc`).
CHAIN_GAP_BYTES = 64
SILENT_BLOCKS = (b"\x02" + b"\x00" * 8, b"\x00" * 9)

# The four metadata fields, in FF5/FF6's order, on the manifest row. Neutral = not filled in.
METADATA_FIELDS = ("gm_patch", "gm_bank", "is_drum", "drum_note")
METADATA_DEFAULTS = (-1, 0, False, -1)

report_lines = []


def say(msg=""):
    print(msg)
    report_lines.append(msg)


# ------------------------------------------------------------------------------------------------
# BRR
# ------------------------------------------------------------------------------------------------
def decode_brr(data):
    """Decode BRR blocks to 16-bit PCM, the S-DSP's documented filters with arithmetic shifts."""
    pcm = []
    p1 = p2 = 0
    for off in range(0, len(data) - 8, 9):
        header = data[off]
        shift = header >> 4
        filt = (header >> 2) & 3
        for b in data[off + 1:off + 9]:
            for nyb in ((b >> 4) & 0x0F, b & 0x0F):
                s = nyb - 16 if nyb >= 8 else nyb
                s = (s << shift) if shift <= 12 else ((s >> 1) << 12)
                if filt == 0:
                    v = s
                elif filt == 1:
                    v = s + p1 + ((-p1) >> 4)
                elif filt == 2:
                    v = s + 2 * p1 - p2 + ((-3 * p1) >> 5) + (p2 >> 4)
                else:
                    v = s + 2 * p1 - p2 + ((-13 * p1) >> 6) + ((3 * p2) >> 4)
                v = max(-32768, min(32767, v))
                pcm.append(v)
                p2, p1 = p1, v
    return pcm


def block_header(data, block):
    return data[block * 9]


def leading_silent_blocks(data):
    count = 0
    while (count + 1) * 9 <= len(data) and data[count * 9:(count + 1) * 9] in SILENT_BLOCKS:
        count += 1
    return count


def pcm_stats(pcm):
    peak = 0
    clipped = 0
    for value in pcm:
        magnitude = abs(value)
        if magnitude > peak:
            peak = magnitude
        if magnitude >= 32767:
            clipped += 1
    return peak, clipped


def brr_identity(data):
    """The row identity: sha1 for the FF6-style logs, sha256 for the app's content-hash join."""
    return hashlib.sha1(data).hexdigest(), hashlib.sha256(data).hexdigest()


def loop_kind(has_loop, loop_offset, length):
    if not has_loop:
        return "equalsStart" if loop_offset == 0 else "parkedAtEnd"
    return "inside"


# ------------------------------------------------------------------------------------------------
# The cartridge bank: length-prefixed BRR records, found by structure
# ------------------------------------------------------------------------------------------------
def valid_record(rom, offset):
    if offset + 2 > len(rom):
        return 0
    length = rom[offset] | (rom[offset + 1] << 8)
    if length < 18 or length % 9:
        return 0
    if offset + 2 + length > len(rom):
        return 0
    blocks = length // 9
    for block in range(blocks):
        header = rom[offset + 2 + block * 9]
        if block < blocks - 1 and (header & 1):
            return 0  # an END flag before the last block: not one sample
    if not (rom[offset + 2 + (blocks - 1) * 9] & 1):
        return 0
    return length


def cart_bank(rom):
    """The same algorithm as `extractSnesBrrBankFromRom`: records -> runs -> regions -> largest region.

    Returns (records, region) where records are dicts with 'recordOffset', 'payloadOffset',
    'lengthBytes'. `region` is (start, end) of the chosen packed bank.
    """
    valid = {}
    offset = 0
    while offset < len(rom) - 2:
        length = valid_record(rom, offset)
        if length:
            valid[offset] = length
            offset += 2 + length
        else:
            offset += 1
    # runs: maximal chains of adjacent records
    ends_into = {p + 2 + valid[p] for p in valid}
    runs = []
    for start in sorted(valid):
        if start in ends_into:
            continue
        current = start
        members = []
        while current in valid:
            members.append(current)
            current += 2 + valid[current]
        if len(members) >= MIN_RUN_RECORDS:
            runs.append((start, valid[members[-1]] + members[-1] + 2))
    if not runs:
        return [], (0, 0)
    regions = []
    for start, end in sorted(runs):
        if regions and start <= regions[-1][1] + REGION_GAP_BYTES:
            regions[-1][1] = max(regions[-1][1], end)
            continue
        regions.append([start, end])
    chosen = None
    for region in regions:
        inside = [(p, n) for p, n in valid.items() if region[0] <= p < region[1]]
        payload = sum(n for _, n in inside)
        if len(inside) < MIN_SAMPLES:
            continue
        if chosen is None or payload > chosen[0]:
            chosen = (payload, region, inside)
    if chosen is None:
        return [], (0, 0)
    _, region, inside = chosen
    records = []
    for p, n in sorted(inside):
        records.append({"recordOffset": p, "payloadOffset": p + 2, "lengthBytes": n})
    return records, (region[0], region[1])


# ------------------------------------------------------------------------------------------------
# The snapshots: each rip's live directory -> its packed chain
# ------------------------------------------------------------------------------------------------
def spc_title(data):
    raw = data[0x2E:0x2E + 32].split(b"\x00")[0]
    return raw.decode("latin-1", "replace").strip()


def spc_samples(data):
    """Every sample in one rip's loaded packed chain: dicts with start/length/loop/endHeader.

    Mirrors `extractSnesBrrBankFromSpc`: walk DIR at the DSP's DIR page, reject entries that run into
    the echo ring, dedupe by start, take the longest packed chain (gap <= 64), require >= 3 records.
    """
    if len(data) < SPC_MIN_SIZE:
        return []
    aram = data[SPC_HEADER_BYTES:SPC_HEADER_BYTES + SPC_ARAM_BYTES]
    dsp = data[SPC_DSP_OFFSET:SPC_DSP_OFFSET + SPC_DSP_BYTES]
    dir_page = dsp[0x5D] << 8
    echo_page = dsp[0x6D] << 8
    if dir_page + 0x400 > SPC_ARAM_BYTES:
        return []
    walked = []
    for entry in range(256):
        entry_at = dir_page + entry * 4
        start = aram[entry_at] | (aram[entry_at + 1] << 8)
        loop = aram[entry_at + 2] | (aram[entry_at + 3] << 8)
        if start in (0, 0xFFFF):
            continue
        cursor = start
        blocks = 0
        last_header = 0
        ended = False
        while cursor + 9 <= SPC_ARAM_BYTES:
            header = aram[cursor]
            cursor += 9
            blocks += 1
            last_header = header
            if header & 1:
                ended = True
                break
            if blocks > 0x2000:
                break
        if not ended or blocks == 0:
            continue
        length = blocks * 9
        if echo_page >= 0x200 and start + length > echo_page and echo_page < SPC_ARAM_BYTES:
            continue
        walked.append({"start": start, "length": length, "loop": loop, "endHeader": last_header})
    if not walked:
        return []
    walked.sort(key=lambda w: w["start"])
    deduped = []
    for w in walked:
        if not deduped or deduped[-1]["start"] != w["start"]:
            deduped.append(w)
    walked = deduped
    best = []
    for i in range(len(walked)):
        chain = [i]
        end = walked[i]["start"] + walked[i]["length"]
        for j in range(i + 1, len(walked)):
            if walked[j]["start"] < end:
                continue
            if walked[j]["start"] - end > CHAIN_GAP_BYTES:
                break
            chain.append(j)
            end = walked[j]["start"] + walked[j]["length"]
        if len(chain) > len(best):
            best = chain
    if len(best) < MIN_RUN_RECORDS:
        return []
    return [walked[i] for i in best]


# ------------------------------------------------------------------------------------------------
# The union, and the manifest
# ------------------------------------------------------------------------------------------------
def collect(rom):
    rom_records, region = cart_bank(rom)
    say("cartridge: %d packed record(s) at 0x%X..0x%X, %d payload byte(s)"
        % (len(rom_records), region[0], region[1], sum(r["lengthBytes"] for r in rom_records)))

    # content identity -> the facts every source agrees on, plus where it was seen
    by_sha1 = {}

    def touch(sha1, sha256, payload, source):
        entry = by_sha1.get(sha1)
        if entry is None:
            entry = {
                "sha1": sha1,
                "sha256": sha256,
                "lengthBytes": len(payload),
                "leadingSilentBlocks": leading_silent_blocks(payload),
                "brrEndLoop": bool(block_header(payload, (len(payload) // 9) - 1) & 2),
                "endBlockHeader": block_header(payload, (len(payload) // 9) - 1),
                "directoryLoops": set(),
                "directorySlots": set(),
                "slotsBySong": {},
                "usedBySnapshots": 0,
                "source": source,
                "romRecords": [],
                "spcOrigins": [],
            }
            by_sha1[sha1] = entry
        return entry

    rom_entries = {}
    for record in rom_records:
        payload = rom[record["payloadOffset"]:record["payloadOffset"] + record["lengthBytes"]]
        sha1, sha256 = brr_identity(payload)
        entry = touch(sha1, sha256, payload, "rom")
        entry["romRecords"].append(record)
        rom_entries[sha1] = entry

    spc_files = sorted(glob.glob(os.path.join(FIXTURES, "*.spc")))
    for path in spc_files:
        with open(path, "rb") as fh:
            data = fh.read()
        title = spc_title(data) or os.path.basename(path)[:-4]
        song_key = os.path.basename(path)
        for sample in spc_samples(data):
            payload_offset = SPC_HEADER_BYTES + sample["start"]
            payload = data[payload_offset:payload_offset + sample["length"]]
            sha1, sha256 = brr_identity(payload)
            entry = touch(sha1, sha256, payload, "spc" if sha1 not in rom_entries else "rom")
            entry["usedBySnapshots"] += 1
            entry["directorySlots"].add(sample["start"])
            if sample["loop"] > sample["start"] and sample["loop"] < sample["start"] + sample["length"]:
                entry["directoryLoops"].add(sample["loop"] - sample["start"])
            entry["slotsBySong"].setdefault(song_key, set())
            entry["spcOrigins"].append({"file": os.path.basename(path), "title": title,
                                        "aram": sample["start"], "loop": sample["loop"]})
    say("snapshots: %d file(s), %d distinct sample(s) loaded"
        % (len(spc_files), len(by_sha1)))

    # The DIRECTORY SLOT each sample occupied: one directory read per snapshot, then a start->slot map.
    # (The chain's samples are all named by that directory; a slot is the program operand the sequence
    # would use, so it is worth recording per song.)
    for path in spc_files:
        with open(path, "rb") as fh:
            data = fh.read()
        if len(data) < SPC_MIN_SIZE:
            continue
        aram = data[SPC_HEADER_BYTES:SPC_HEADER_BYTES + SPC_ARAM_BYTES]
        dsp = data[SPC_DSP_OFFSET:SPC_DSP_OFFSET + SPC_DSP_BYTES]
        dir_page = dsp[0x5D] << 8
        if dir_page + 0x400 > SPC_ARAM_BYTES:
            continue
        slot_by_start = {}
        for entry_index in range(256):
            at = dir_page + entry_index * 4
            start = aram[at] | (aram[at + 1] << 8)
            if start in (0, 0xFFFF):
                continue
            slot_by_start.setdefault(start, entry_index)
        song_key = os.path.basename(path)
        for sample in spc_samples(data):
            slot = slot_by_start.get(sample["start"])
            if slot is None:
                continue
            offset = SPC_HEADER_BYTES + sample["start"]
            payload = data[offset:offset + sample["length"]]
            sha1 = hashlib.sha1(payload).hexdigest()
            entry = by_sha1.get(sha1)
            if entry is not None:
                entry["slotsBySong"].setdefault(song_key, set()).add(slot)

    rom_rows = [e for e in by_sha1.values() if e["romRecords"]]
    spc_only_rows = [e for e in by_sha1.values() if not e["romRecords"]]
    rom_rows.sort(key=lambda e: e["romRecords"][0]["payloadOffset"])
    spc_only_rows.sort(key=lambda e: e["sha1"])
    say("union: %d sample(s) = %d cartridge record(s) + %d snapshot-only sample(s)"
        % (len(rom_rows) + len(spc_only_rows), len(rom_rows), len(spc_only_rows)))

    previous = load_previous()
    rows = []
    index = 0
    for entry in rom_rows + spc_only_rows:
        index += 1
        row = build_row(index, entry, rom)
        carry_previous(row, previous)
        rows.append(row)
    return rows, {"spcFiles": len(spc_files), "romRecords": len(rom_rows),
                  "snapshotOnly": len(spc_only_rows),
                  "romTotal": len(rom_rows) + len(spc_only_rows)}, rom_records, region


def build_row(index, entry, rom):
    payload = None
    if entry["romRecords"]:
        record = entry["romRecords"][0]
        payload = rom[record["payloadOffset"]:record["payloadOffset"] + record["lengthBytes"]]
    else:
        origin = entry["spcOrigins"][0]
        with open(os.path.join(FIXTURES, origin["file"]), "rb") as fh:
            data = fh.read()
        payload = data[SPC_HEADER_BYTES + origin["aram"]:
                       SPC_HEADER_BYTES + origin["aram"] + entry["lengthBytes"]]
    pcm = decode_brr(payload)
    peak, clipped = pcm_stats(pcm)
    loops = sorted(entry["directoryLoops"])
    has_loop = bool(entry["brrEndLoop"] and loops)
    loop_offset = loops[0] if loops else 0
    slots_by_song = {song: sorted(slots) for song, slots in sorted(entry["slotsBySong"].items())}
    directory_slots = sorted({slot for slots in slots_by_song.values() for slot in slots})
    row = {
        "index": index,
        "key": "ct_sample_%02d" % index,
        "name": "",
        "tags": [],
        "gm_patch": -1,
        "gm_bank": 0,
        "is_drum": False,
        "drum_note": -1,
        "extraction": "rom" if entry["romRecords"] else "spc",
        "lengthBytes": entry["lengthBytes"],
        "blocks": entry["lengthBytes"] // 9,
        "pcmSamples": len(pcm),
        "pcmPeak": peak,
        "pcmClippedFrames": clipped,
        "leadingSilentBlocks": entry["leadingSilentBlocks"],
        "hasLoop": has_loop,
        "loopOffsetBytes": loop_offset,
        "loopPointKind": loop_kind(has_loop, loop_offset, entry["lengthBytes"]),
        "endBlockHeader": "0x%02X" % entry["endBlockHeader"],
        "brrEndLoop": bool(entry["brrEndLoop"]),
        "directoryLoopOffsets": loops,
        "contentHash": entry["sha1"][:8],
        "sha1": entry["sha1"],
        "sha256": entry["sha256"],
        "usedBySnapshots": entry["usedBySnapshots"],
        "usedBySongs": len(slots_by_song),
        "slotsBySong": slots_by_song,
        "directorySlotsSeen": directory_slots,
        "brr": "scratch/ct/samples/brr/%03d.brr" % index,
        "wav": "scratch/ct/samples/wav/%03d.wav" % index,
    }
    if entry["romRecords"]:
        record = entry["romRecords"][0]
        row["romAddress"] = record["payloadOffset"]
        row["romAddressHex"] = "0x%06X" % record["payloadOffset"]
        row["romLengthPrefixMatches"] = True
    else:
        origin = entry["spcOrigins"][0]
        row["spcOrigin"] = {
            "file": origin["file"],
            "title": origin["title"],
            "aram": "0x%04X" % origin["aram"],
            "loop": "0x%04X" % origin["loop"],
        }
    return row


def load_previous():
    """The existing manifest's user fields, keyed by sha1, so a re-run never wipes a naming pass."""
    if not os.path.exists(MANIFEST):
        return {}
    try:
        with open(MANIFEST, "r", encoding="utf-8") as fh:
            data = json.load(fh)
    except (OSError, ValueError):
        return {}
    previous = {}
    if isinstance(data, dict) and isinstance(data.get("samples"), list):
        for row in data["samples"]:
            if not isinstance(row, dict):
                continue
            sha1 = row.get("sha1")
            if not isinstance(sha1, str) or not sha1:
                continue
            previous[sha1] = row
    return previous


def carry_previous(row, previous):
    old = previous.get(row["sha1"])
    if not old:
        return
    for field in ("name", "tags", "source") + METADATA_FIELDS:
        if field in old:
            row[field] = old[field]


def write_auditions(rows):
    os.makedirs(BRRDIR, exist_ok=True)
    os.makedirs(WAVDIR, exist_ok=True)
    for row in rows:
        if row["extraction"] == "rom":
            offset = row["romAddress"]
            with open(ROM_PATH, "rb") as fh:
                data = fh.read()
            payload = data[offset:offset + row["lengthBytes"]]
        else:
            origin = row["spcOrigin"]
            with open(os.path.join(FIXTURES, origin["file"]), "rb") as fh:
                data = fh.read()
            start = int(origin["aram"], 16)
            payload = data[SPC_HEADER_BYTES + start:SPC_HEADER_BYTES + start + row["lengthBytes"]]
        brr_path = os.path.join(ROOT, row["brr"])
        with open(brr_path, "wb") as fh:
            fh.write(payload)
        pcm = decode_brr(payload)
        wav_path = os.path.join(ROOT, row["wav"])
        with wave.open(wav_path, "wb") as wav:
            wav.setnchannels(1)
            wav.setsampwidth(2)
            wav.setframerate(32000)
            wav.writeframes(struct.pack("<%dh" % len(pcm), *pcm))


def build_manifest(rows, counts, rom_records, region):
    rom_sha256 = hashlib.sha256(open(ROM_PATH, "rb").read()).hexdigest()
    rom_size = os.path.getsize(ROM_PATH)
    return {
        "_note": ("Generated by tools/make_ct_sample_library.py. One entry per DISTINCT sample the game "
                  "uses, from the cartridge's packed BRR record bank and the snapshots' live DSP "
                  "directories (union by content). `name`, `tags`, `source` and the four metadata "
                  "columns (gm_patch, gm_bank, is_drum, drum_note) START empty/neutral -- YOU fill them "
                  "in -- and anything you have written there is CARRIED OVER from the previous manifest "
                  "(matched on `sha256`) when this generator is re-run, so regenerating never wipes a "
                  "naming or sourcing pass. `extraction` is NOT user data: it is the measured extraction "
                  "origin, `rom` or `spc`. The app names a loaded sample by matching its BRR bytes to a "
                  "row's sha256."),
        "game": "ct",
        "format": "AKAO SNES V4 (Chrono Trigger, V4-CT)",
        "rom": {
            "file": ROM_NAME,
            "size": rom_size,
            "sha256": rom_sha256,
        },
        "howToFillThisIn": {
            "step1": ("Listen to scratch/ct/samples/wav/<NNN>.wav (32 kHz mono 16-bit) for each row "
                      "below."),
            "step2": ("Write your name into \"name\", any tags into \"tags\", the VGM Sound Sources "
                      "attribution into \"source\", and the GM patch / bank / drum note into "
                      "\"gm_patch\" / \"gm_bank\" / \"drum_note\" (set \"is_drum\" for a percussion hit). "
                      "Nothing else needs editing. tools/name_ct_samples.py writes all of these for you, "
                      "saving after every entry."),
            "step3": ("Rows 1..%d are the cartridge bank in ROM address order; the rest are samples that "
                      "only the snapshots load (resident SFX), in content-hash order." % counts["romRecords"]),
            "note": "\"key\" and \"index\" are neutral placeholders, not names.",
        },
        "method": {
            "cartridgeBank": ("Scanned by the same structural rules the app's C++ extractor uses: a record "
                              "is u16 length (multiple of 9, >= 2 blocks) followed by that many BRR "
                              "bytes whose LAST block has the END flag and no earlier block does; runs "
                              "of >= 3 adjacent records group into regions 0x4000 apart; the largest "
                              "region is the bank. Found: %d record(s) at 0x%X..0x%X, %d payload bytes."
                              % (len(rom_records), region[0], region[1],
                                 sum(r["lengthBytes"] for r in rom_records))),
            "snapshotDirectory": ("Each CTSNES/*.spc's DSP register $5D names the directory page; its "
                                  "(start, loop) entries were walked 9 bytes per BRR block to the END "
                                  "block, entries running into the echo ring ($6D) rejected, the longest "
                                  "packed chain (gap <= 64 bytes, >= 3 records) taken. This route is "
                                  "where the 25 resident SFX samples come from: they are NOT in the "
                                  "cartridge's packed chain, so a ROM-only library would leave them "
                                  "unnamed."),
            "identity": ("A sample is its whole BRR stream, exactly as the directory points at it "
                         "(including any leading silent block). `sha1` is the human log; `sha256` is the "
                         "join the app uses."),
            "loopConvention": ("The END-flagged block's LOOP bit (brrEndLoop) says WHETHER the hardware "
                               "repeats; the snapshots' directories say WHERE (a loop strictly inside the "
                               "stream). hasLoop = both. `loopOffsetBytes` is the first such offset the "
                               "snapshots recorded; a row never looped by any snapshot has no offset and "
                               "keeps hasLoop false."),
        },
        "counts": {
            "snapshotsRead": counts["spcFiles"],
            "cartridgeRecords": counts["romRecords"],
            "snapshotOnly": counts["snapshotOnly"],
            "samples": len(rows),
        },
        "songKeyRule": ("`slotsBySong` is keyed by the snapshot FILE NAME (e.g. \"102 Chrono Trigger.spc\"), "
                        "because this fixture set has several rips of the same song title."),
        "samples": rows,
    }


def check_manifest(rows, counts):
    if not os.path.exists(MANIFEST):
        say("check: no committed manifest at library/banks/ct.sample_library.json")
        return 1
    with open(MANIFEST, "r", encoding="utf-8") as fh:
        data = json.load(fh)
    committed = data.get("samples") if isinstance(data, dict) else None
    if not isinstance(committed, list):
        say("check: the manifest has no `samples` list")
        return 1
    failures = 0
    if len(committed) != len(rows):
        say("check: manifest has %d row(s), the fixtures yield %d -- regenerate it"
            % (len(committed), len(rows)))
        failures += 1
    by_sha = {r.get("sha256"): r for r in committed if isinstance(r, dict)}
    named = 0
    for row in rows:
        old = by_sha.get(row["sha256"])
        if old is None:
            say("check: %s (%s) is missing from the manifest" % (row["key"], row["contentHash"]))
            failures += 1
            continue
        if old.get("key") != row["key"]:
            say("check: %s has key %r in the manifest" % (row["contentHash"], old.get("key")))
            failures += 1
        if str(old.get("name", "")).strip():
            named += 1
    say("check: %d row(s), %d named, %d failure(s)" % (len(committed), named, failures))
    return 1 if failures else 0


def main(argv):
    if not os.path.exists(ROM_PATH):
        print("error: %s is missing (the CT cartridge is a fixture, never committed)" % ROM_PATH,
              file=__import__("sys").stderr)
        return 1
    with open(ROM_PATH, "rb") as fh:
        rom = fh.read()
    rows, counts, rom_records, region = collect(rom)
    if "--report" in argv:
        by_extraction = {}
        for row in rows:
            by_extraction[row["extraction"]] = by_extraction.get(row["extraction"], 0) + 1
        say("report: %d sample(s): %s" % (len(rows), ", ".join("%s=%d" % kv for kv in sorted(by_extraction.items()))))
        named = sum(1 for row in rows if row["name"].strip())
        say("report: %d named, %d unnamed" % (named, len(rows) - named))
        return 0
    if "--check" in argv:
        return check_manifest(rows, counts)
    write_auditions(rows)
    manifest = build_manifest(rows, counts, rom_records, region)
    tmp = MANIFEST + ".tmp"
    with open(tmp, "w", encoding="utf-8", newline="\n") as fh:
        json.dump(manifest, fh, indent=1)
        fh.write("\n")
    os.replace(tmp, MANIFEST)
    say("wrote library/banks/ct.sample_library.json: %d row(s) (%d cartridge, %d snapshot-only)"
        % (len(rows), counts["romRecords"], counts["snapshotOnly"]))
    say("wrote auditions under scratch/ct/samples/{brr,wav}/")
    say("next: python tools/name_ct_samples.py    (the naming window)")
    return 0


if __name__ == "__main__":
    import sys
    raise SystemExit(main(sys.argv[1:]))

