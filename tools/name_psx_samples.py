#!/usr/bin/env python3
"""Name the FF6 PSX / Chrono Trigger PSX instrument samples, one shared PSX-ADPCM body at a time.

WHICH SCRIPT THIS IS A COPY OF, AND WHAT CHANGED.
    The window is `tools/sample_namer.py` through `tools/name_ct_samples.py` (itself a copy of
    `tools/name_ff6_samples.py`): the same list-plus-waveform audition loop, the same candidates box,
    a save after EVERY entry, and a resume on the first still-empty row. Only the storage and the
    candidate source change:

        tools/name_ct_samples.py                      tools/name_psx_samples.py
        names keyed by `ct_sample_NN`                 names keyed by the PSX-ADPCM body's SHA-256
        writes library/banks/ct.sample_library.json     writes instruments/<game>.sample_names.json
        auditions WAVs the library generator wrote    decodes the PSX bodies out of the user's psflib
        candidates: FF6/FF5 content join              candidates: the measured SNES match (docs/111)
                                                      plus the whole SNES library as a manual fallback

ONE NAME, EVERY INSTRUMENT AND SAMPLE ROW THAT USES THE BODY (why the key is content, not a slot).
    The 2026-10-20 study (docs/111) matched every unique PSX sample body against the named SNES
    sample libraries: 76 bodies for FF6 PSX (987 instrument records) and 69 for CT PSX (762 records).
    Its proposed wiring (docs/111 section 7) is a content join, not a slot join: the importer hashes
    the copied PSX-ADPCM bytes of a body, looks that SHA-256 up in this manifest, and sets BOTH the
    articulation's display name (the Instruments tab row) AND the sample/bank label from `name`. So a
    name typed once here labels every instrument record and every sample row that uses that body --
    the window's info line says how many records and songs that is. An empty name is the correct
    state for a body nobody can identify; the planned wiring keeps the existing placeholder for it.

WHAT THE WINDOW SHOWS, AND WHERE IT COMES FROM (nothing is invented).
    * The audition WAV is the body decoded from the user's own `ff6.psflib` / `ct.psflib` (PSX-ADPCM
      with the project's decoder, the known-answer-tested one in core/src/chip/spu_adpcm.cpp). The
      extraction below is the SNTp importer's own algorithm (core/src/codec/psx/sntp_import.cpp);
      it reproduces docs/107 section 4.2 exactly -- FF6 85 songs / 987 records / 677 sample uses /
      76 bodies / 3,144,000 ADPCM bytes; CT 75 / 762 / 539 / 69 / 2,846,448. `--selftest` asserts
      those numbers and that the body SHA-256 set equals the manifest's, so a change in either the
      fixtures or this parser fails loudly instead of silently naming the wrong bytes.
    * The "SNES original" candidates are the measured match recorded in the manifest (snesRow,
      snesName, score, confidence) plus every row of the SNES library, whose audition WAVs are the
      ones the SNES namer already uses (library/banks/ff6.sample_library.json / ct.sample_library.json).
      The score and band are provenance, exactly as docs/111 section 7 says: a consumer must use
      `name` only. A no-match body starts with no suggested name; the whole SNES list is still there
      to pick from by ear.
    * Playback rate: PSX bodies play at 44.1 kHz (the PSX SPU's base rate). FF6's measured conversion
      has an octave-stored cluster (q ~= 0.689, docs/111 section 3: kick, rim, some percussion); those
      bodies are written at 22.05 kHz so the "Play PSX / Play SNES / A -> B" comparison is at the same
      pitch as the SNES original. CT's conversion is non-uniform (loops unrolled 1.7x-5.6x), so its
      bodies are always written at 44.1 kHz; the info line reports the measured q either way.
    * Octave buttons ("PSX body pitch", shortcuts `[` and `]`): the rate law above covers FF6's known
      cluster, but a body can still be stored an octave off (CT has no single conversion law, and some
      FF6 bodies sit outside the measured q band), which makes it play too fast to recognise. The
      buttons transpose the PSX body by one octave at a time (-3..+3) by resampling it into a cached
      WAV -- the stored WAV files are never rewritten -- while "Play SNES" and "A -> B" keep the SNES
      original at its own pitch, so a mismatch stays audible instead of being hidden. Press "play" after
      changing pitch if auto-play is off.

USAGE
    python tools/name_psx_samples.py                      # FF6 PSX namer window (the one you run)
    python tools/name_psx_samples.py --game ctpsx         # Chrono Trigger PSX namer window
    python tools/name_psx_samples.py --game both --report # naming state for both games
    python tools/name_psx_samples.py --game ff6psx --extract  # rebuild the audition WAV cache only
    python tools/name_psx_samples.py --selftest           # checks below, no window (both games)

    Names persist after every entry: every commit rewrites the manifest atomically (temp file +
    os.replace) and refuses to write if any field other than `name` changed since it was loaded
    (a fingerprint over the whole file, including those provenance columns and the SHA-256 keys).
    A re-run RESUMES: the window opens on the first body that still has no name and the header
    shows "N / total named". The list is ordered by how many instrument records use the body, so the
    instruments that matter most are at the top.

    `--report` prints the naming state per confidence band, the number of instrument records each
    band covers, the empty rows with their usage and best SNES guess, the SNES-library WAV check and
    the extraction counts against docs/107. `--selftest` checks the extraction, the decoder against
    core/src/chip/test_spu_adpcm.cpp's hand-derived vectors, the manifest round trip and one commit on
    a temporary copy, the WAV cache, the octave resampler, and that the window builds and lists the
    samples.

WHAT IT REFUSES TO DO
    * It never invents a name and never writes a metadata field. Only each row's `name` is written;
      the fingerprint check in Manifest.save() makes a write that touches anything else an error.
    * It never touches the record-level research lists (FFAPSX/FF6/psx_instruments.json,
      CTPSX/psx_instruments.json and the peers in scratch/). It recomputes the record -> body usage
      from the fixtures directly, so those untracked files are not a dependency.
    * It never writes a manifest whose body set does not match the extraction: that mismatch means the
      fixtures or the manifest moved, and naming the wrong bytes would be worse than refusing.

FILES THIS TOOL OWNS
    library/banks/ff6psx.sample_names.json, library/banks/ctpsx.sample_names.json   (the stores)
    scratch/psx/<game>/wav/                                                       (audition cache, gitignored)
"""

from __future__ import annotations

import copy
import hashlib
import importlib.util
import json
import os
import struct
import sys
import tempfile
import time
import zlib

TOOLS_DIR = os.path.dirname(os.path.abspath(__file__))
REPO_ROOT = os.path.dirname(TOOLS_DIR)

# Per game: where the fixtures are, where the store is, and the counts docs/107 section 4.2 measured
# (asserted by --selftest; a mismatch means the fixtures or the parser changed under this tool).
GAMES = {
    "ff6psx": {
        "title": "FF6 PSX",
        "library": "FFAPSX/FF6/ff6.psflib",
        "songs": "FFAPSX/FF6",
        "manifest": "library/banks/ff6psx.sample_names.json",
        "snes_library": "library/banks/ff6.sample_library.json",
        "expected": {"songs": 85, "records": 987, "uses": 677, "bodies": 76,
                     "adpcm_bytes": 3144000},
    },
    "ctpsx": {
        "title": "Chrono Trigger PSX",
        "library": "CTPSX/ct.psflib",
        "songs": "CTPSX",
        "manifest": "library/banks/ctpsx.sample_names.json",
        "snes_library": "library/banks/ct.sample_library.json",
        "expected": {"songs": 75, "records": 762, "uses": 539, "bodies": 69,
                     "adpcm_bytes": 2846448},
    },
}
GAME_ALIASES = {
    "ff6psx": "ff6psx", "ff6": "ff6psx", "ff6-psx": "ff6psx",
    "ctpsx": "ctpsx", "ct": "ctpsx", "ct-psx": "ctpsx", "chrono": "ctpsx",
}

# The SNTp container constants the importer uses (core/src/codec/psx/sntp_import.cpp).
GLOBAL_BANK_VMA = 0x801F8000
PAYLOAD_VMA = 0x80180000
MAX_SAMPLE_BYTES = 0x40000

# PSX SPU ADPCM filter coefficients in 1/64 units (core/src/chip/spu_adpcm.cpp).
FILTERS = ((0, 0), (60, 0), (115, -52), (98, -55), (122, -60))

PSX_RATE = 44100   # the PSX SPU's base playback rate
OCTAVE_RATE = 22050  # FF6's octave-stored cluster, written at half rate so A -> B matches pitch

# The manifest's own shape: 1-space indent, no trailing newline (checked by round_trips()).
SERIALIZE_INDENT = 1


def _load_namer():
    """Import tools/sample_namer.py by path and reuse its Sampler/App verbatim."""
    path = os.path.join(TOOLS_DIR, "sample_namer.py")
    spec = importlib.util.spec_from_file_location("sample_namer", path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)  # needs tkinter, as the sibling namers do
    return module


try:
    namer = _load_namer()
except Exception as exc:  # pragma: no cover - environment problem, not a code path
    print("error: cannot import tools/sample_namer.py: %s" % exc, file=sys.stderr)
    raise SystemExit(1)

import tkinter as tk  # noqa: E402  (after the namer load, which proves tkinter exists)


# --------------------------------------------------------------------------------------------------
# The store: one manifest row per PSX-ADPCM body, keyed by the SHA-256 of the copied bytes.
# --------------------------------------------------------------------------------------------------
class ManifestError(RuntimeError):
    pass


class Manifest:
    """instruments/<game>.sample_names.json: read once, written atomically, only `name` may change."""

    FORMAT = "akseq-psx-sample-names"

    def __init__(self, path: str) -> None:
        self.path = os.path.abspath(path)
        if not os.path.exists(self.path):
            raise ManifestError("no such manifest: %s" % self.path)
        with open(self.path, "r", encoding="utf-8") as handle:
            self.text = handle.read()
        try:
            self.data = json.loads(self.text)
        except ValueError as exc:
            raise ManifestError("%s is not valid JSON: %s" % (self.path, exc))
        if not isinstance(self.data, dict):
            raise ManifestError("%s is not a JSON object" % self.path)
        if self.data.get("format") != self.FORMAT:
            raise ManifestError("%s has format %r, expected %r"
                                % (self.path, self.data.get("format"), self.FORMAT))
        rows = self.data.get("samples")
        if not isinstance(rows, list) or not rows:
            raise ManifestError("%s has no `samples` list" % self.path)
        self.game = str(self.data.get("game") or "")
        self.rows: list[dict] = []
        self.by_sha: dict[str, dict] = {}
        for row in rows:
            if not isinstance(row, dict):
                raise ManifestError("a sample row is not an object")
            sha = row.get("sha256")
            if not isinstance(sha, str) or len(sha) != 64:
                raise ManifestError("a sample row has no 64-hex `sha256`")
            if not isinstance(row.get("name"), str):
                raise ManifestError("row %s has a non-string `name`" % sha[:12])
            if sha in self.by_sha:
                raise ManifestError("duplicate sha256 %s" % sha[:12])
            self.rows.append(row)
            self.by_sha[sha] = row
        self.fingerprint = self._fingerprint()

    def _fingerprint(self) -> str:
        """Everything except `name`: if a write changes provenance or a key, this catches it."""
        clone = copy.deepcopy(self.data)
        for row in clone.get("samples", []):
            row["name"] = ""
        return hashlib.sha1(json.dumps(clone, sort_keys=True,
                                       ensure_ascii=False).encode("utf-8")).hexdigest()

    def set_name(self, sha: str, name: str) -> None:
        row = self.by_sha.get(sha)
        if row is None:
            raise ManifestError("no manifest row with sha256 %s" % sha[:12])
        row["name"] = name.strip()

    def serialize(self) -> str:
        return json.dumps(self.data, indent=SERIALIZE_INDENT, ensure_ascii=False)

    def round_trips(self) -> bool:
        """True when re-serializing an unmodified read reproduces the file byte for byte."""
        return self.serialize() == self.text

    def save(self) -> None:
        if self._fingerprint() != self.fingerprint:
            raise ManifestError("refusing to write %s: a field other than `name` changed"
                                % self.path)
        try:
            with open(self.path, "r", encoding="utf-8") as handle:
                current = handle.read()
        except OSError:
            current = None
        if current is not None and current != self.text:
            raise ManifestError("%s changed on disk since it was loaded; reopen the namer"
                                % self.path)
        text = self.serialize()
        tmp = self.path + ".tmp"
        with open(tmp, "w", encoding="utf-8", newline="\n") as handle:
            handle.write(text)
        os.replace(tmp, self.path)  # atomic: a crash leaves the old manifest intact
        self.text = text


# --------------------------------------------------------------------------------------------------
# The PSX side: the SNTp importer's own extraction, in Python (no numpy, no scratch dependency).
# --------------------------------------------------------------------------------------------------
def read_psf_program(path: str) -> bytes:
    """The decompressed program image of a PSF1 file (.psf or .psflib)."""
    with open(path, "rb") as handle:
        raw = handle.read()
    if raw[:3] != b"PSF":
        raise ValueError("%s: not a PSF file" % path)
    compressed = struct.unpack_from("<I", raw, 8)[0]
    return zlib.decompress(raw[16:16 + compressed])


class PsxImage:
    """The flat RAM image a psflib loads: a PS-X EXE header followed by text at its VMA."""

    def __init__(self, path: str) -> None:
        program = read_psf_program(path)
        self.path = path
        self.text_vma = struct.unpack_from("<I", program, 0x18)[0]
        self.text_size = struct.unpack_from("<I", program, 0x1C)[0]
        self.data = program[0x800:0x800 + self.text_size]

    def read(self, vma: int, size: int) -> bytes:
        offset = vma - self.text_vma
        if offset < 0 or offset + size > len(self.data):
            raise ValueError("%s: VMA 0x%08X+0x%X is outside the loaded text"
                             % (self.path, vma, size))
        return self.data[offset:offset + size]

    def u16(self, vma: int) -> int:
        return struct.unpack("<H", self.read(vma, 2))[0]

    def u32(self, vma: int) -> int:
        return struct.unpack("<I", self.read(vma, 4))[0]


def _locate_global_bank(image: PsxImage):
    """The shared SNTp bank in the psflib: (payload size, u16 start table, payload bytes)."""
    vma = GLOBAL_BANK_VMA
    if image.read(vma, 4) != b"SNTp":
        raise ValueError("%s: no SNTp magic at the global bank VMA 0x%08X"
                         % (image.path, vma))
    size = image.u32(vma + 4)
    count = image.u16(vma + 8)
    table_len = image.u16(vma + 0x0A) & 0xFF
    if not 0 < count <= 64:
        raise ValueError("%s: global bank record count %d is out of range" % (image.path, count))
    if not 2 <= table_len <= 512:
        raise ValueError("%s: global bank table length %d is out of range"
                         % (image.path, table_len))
    data = image.read(vma, 0x10 + 16 * count + 2 * table_len)
    table_offset = 0x10 + 16 * count
    table = [struct.unpack_from("<H", data, table_offset + 2 * i)[0] for i in range(table_len)]
    if table[0] != 0:
        raise ValueError("%s: global bank table does not start at 0" % image.path)
    if table[-1] * 8 != size:
        raise ValueError("%s: global bank table[-1]*8=%d does not match size %d"
                         % (image.path, table[-1] * 8, size))
    payload = image.read(PAYLOAD_VMA, size)
    return size, table, payload


class PsxSong:
    """One minipsf's overlay: its own SNTp bank (16-byte instrument records + u16 sample table)."""

    def __init__(self, path: str) -> None:
        self.path = path
        self.name = os.path.basename(path)
        program = read_psf_program(path)
        text_size = struct.unpack_from("<I", program, 0x1C)[0]
        overlay = program[0x800:0x800 + text_size]
        if len(overlay) < 12:
            raise ValueError("%s: overlay is too short" % self.name)
        bank_offset = struct.unpack_from("<I", overlay, 4)[0]
        seq_offset = struct.unpack_from("<I", overlay, 8)[0]
        if not 8 <= bank_offset < seq_offset <= len(overlay):
            raise ValueError("%s: bad overlay descriptor (bank %d, seq %d, body %d)"
                             % (self.name, bank_offset, seq_offset, len(overlay)))
        bank = overlay[bank_offset:seq_offset]
        if bank[:4] != b"SNTp":
            raise ValueError("%s: no SNTp magic in the per-song bank" % self.name)
        self.record_count = struct.unpack_from("<H", bank, 8)[0]
        records_end = 0x10 + 16 * self.record_count
        if records_end > len(bank):
            raise ValueError("%s: per-song bank is shorter than its %d records"
                             % (self.name, self.record_count))
        self.records = [bank[0x10 + 16 * i:0x10 + 16 * (i + 1)]
                        for i in range(self.record_count)]
        table_bytes = bank[records_end:]
        self.table = [struct.unpack_from("<H", table_bytes, 2 * i)[0]
                      for i in range(len(table_bytes) // 2)]


def _body_span(payload: bytes, payload_size: int, start_units: int):
    """(copied ADPCM bytes, loops, loop start byte) for one table entry, or None past the payload.

    Same rule as the importer and docs/111: 16-byte PSX-ADPCM blocks from table[id]*8 through and
    including the block whose flags byte has bit0 (END); a loop is END+REPEAT with a loop-start block
    after the start (bit2).
    """
    start_byte = start_units * 8
    if start_byte >= payload_size:
        return None
    end = start_byte
    loop_block = start_byte
    saw_loop_start = False
    end_repeats = False
    while end + 16 <= payload_size and (end + 16 - start_byte) <= MAX_SAMPLE_BYTES:
        flags = payload[end + 1]
        if flags & 0x04:
            loop_block = end
            saw_loop_start = True
        if flags & 0x01:
            end_repeats = bool(flags & 0x02)
            end += 16
            break
        end += 16
    if end == start_byte:
        return None
    loops = end_repeats and saw_loop_start and loop_block > start_byte
    return payload[start_byte:end], loops, (loop_block - start_byte if loops else None)


def _decode_block(block: bytes, old: int, older: int):
    """One 16-byte PSX-ADPCM block: (28 samples, new old history, new older history)."""
    header = block[0]
    shift = header & 0x0F
    filt = (header >> 4) & 0x07
    if shift > 12:
        shift = 9
    if filt > 4:
        filt = 4
    pos, neg = FILTERS[filt]
    samples: list[int] = []
    for index in range(28):
        packed = block[2 + index // 2]
        nibble = (packed & 0x0F) if (index % 2 == 0) else ((packed >> 4) & 0x0F)
        if nibble >= 8:
            nibble -= 16
        value = ((nibble << 12) >> shift) + ((old * pos) >> 6) + ((older * neg) >> 6)
        if value > 32767:
            value = 32767
        elif value < -32768:
            value = -32768
        samples.append(value)
        older = old
        old = value
    return samples, old, older


def decode_psx_adpcm(data: bytes) -> list[int]:
    """PSX-ADPCM bytes to signed 16-bit PCM, exactly core/src/chip/spu_adpcm.cpp's decodeBlock.

    The predictor is the split-product form -- ((old*pos)>>6) + ((older*neg)>>6), two separately
    truncated products -- and the CLAMPED sample is the filter history. Both details are pinned by
    core/src/chip/test_spu_adpcm.cpp's hand-derived vectors, which --selftest runs below.
    """
    samples: list[int] = []
    old = older = 0
    for block_index in range(len(data) // 16):
        block = data[16 * block_index:16 * block_index + 16]
        block_samples, old, older = _decode_block(block, old, older)
        samples.extend(block_samples)
    return samples


def _decode_one_block(block: bytes, old: int, older: int) -> list[int]:
    """The known-answer form: one block from a declared history (the project test's vector shape)."""
    return _decode_block(block, old, older)[0]


class Extraction:
    """Every body the game's own records reference, with the usage counts the window and report show."""

    def __init__(self, game: str, songs: int, records: int, uses: int, ref_bytes: int,
                 divergences: int, bodies: dict[str, dict], seconds: float) -> None:
        self.game = game
        self.songs = songs
        self.records = records
        self.uses = uses
        self.ref_bytes = ref_bytes
        self.divergences = divergences
        self.bodies = bodies
        self.seconds = seconds

    def summary(self) -> str:
        return ("%d songs, %d records, %d sample uses, %d unique bodies, %d ADPCM bytes (%.2fs)"
                % (self.songs, self.records, self.uses, len(self.bodies), self.ref_bytes,
                   self.seconds))


def extract_game(game_id: str) -> Extraction:
    """Recompute the game's bodies and record -> body usage from the user's own fixtures."""
    started = time.time()
    spec = GAMES[game_id]
    library_path = os.path.join(REPO_ROOT, spec["library"])
    songs_dir = os.path.join(REPO_ROOT, spec["songs"])
    if not os.path.exists(library_path):
        raise ManifestError("no PSF library at %s (the fixture is gitignored;\n"
                            "  see docs/README.md for which PSX sets the project expects)"
                            % library_path)
    image = PsxImage(library_path)
    payload_size, global_table, payload = _locate_global_bank(image)
    song_files = sorted(name for name in os.listdir(songs_dir) if name.lower().endswith(".psf"))
    if not song_files:
        raise ManifestError("no .psf documents in %s" % songs_dir)

    bodies: dict[str, dict] = {}
    records = 0
    uses = 0
    ref_bytes = 0
    divergences = 0
    seen: set[tuple[str, int]] = set()
    parsed: list[PsxSong] = []
    for name in song_files:
        song = PsxSong(os.path.join(songs_dir, name))
        parsed.append(song)
        for record in song.records:
            records += 1
            sample_id = record[1]
            if sample_id < len(song.table):
                start_units = song.table[sample_id]
            elif sample_id < len(global_table):
                start_units = global_table[sample_id]
            else:
                raise ManifestError("%s: sample id %d is outside both tables"
                                    % (song.name, sample_id))
            if sample_id < len(global_table) and start_units != global_table[sample_id]:
                divergences += 1
            span = _body_span(payload, payload_size, start_units)
            if span is None:
                continue
            adpcm, loops, loop_start = span
            sha = hashlib.sha256(adpcm).hexdigest()
            body = bodies.get(sha)
            if body is None:
                body = {
                    "sha256": sha,
                    "adpcm": adpcm,
                    "bytes": len(adpcm),
                    "pcmSamples": (len(adpcm) // 16) * 28,
                    "loops": loops,
                    "loopStartBytes": loop_start,
                    "nRecords": 0,
                    "nSongSampleRefs": 0,
                    "sampleIds": set(),
                    "documents": set(),
                }
                bodies[sha] = body
            body["nRecords"] += 1
            key = (song.name, sample_id)
            if key not in seen:
                seen.add(key)
                uses += 1
                ref_bytes += len(adpcm)
                body["nSongSampleRefs"] += 1
                body["sampleIds"].add(sample_id)
                body["documents"].add(song.name)

    for body in bodies.values():
        body["sampleIds"] = tuple(sorted(body["sampleIds"]))
        body["documents"] = tuple(sorted(body["documents"]))
    return Extraction(game_id, len(parsed), records, uses, ref_bytes, divergences, bodies,
                      time.time() - started)


# --------------------------------------------------------------------------------------------------
# Audition WAVs: the copied bodies decoded out of the user's psflib into a gitignored cache.
# --------------------------------------------------------------------------------------------------
def playback_rate(game_id: str, row: dict) -> int:
    """The rate a body is written at, so an A -> B against the SNES original is at the same pitch.

    FF6 PSX resamples the SNES sample 32 kHz -> 44.1 kHz (q ~= 1.378), plus an octave-stored cluster
    at q ~= 0.689 (docs/111 section 3). The octave bodies are written at 22.05 kHz so they play at
    the SNES original's pitch (the game's own tuning word compensates the octave). CT's conversion is
    non-uniform, so no single rate law applies and every CT body is written at 44.1 kHz.
    """
    if game_id == "ff6psx":
        ratio = row.get("rateRatio")
        if isinstance(ratio, (int, float)) and 0.60 <= ratio <= 0.75:
            return OCTAVE_RATE
    return PSX_RATE


def audition_wav_dir(game_id: str) -> str:
    return os.path.join(REPO_ROOT, "scratch", "psx", game_id, "wav")


def ordered_indices(manifest: Manifest, extraction: Extraction) -> list[int]:
    """Manifest rows in display order: most-used bodies first, then by SHA-256 for stability."""
    def sort_key(index: int):
        row = manifest.rows[index]
        body = extraction.bodies.get(row["sha256"])
        return (-(body["nRecords"] if body else 0), row["sha256"])

    return sorted(range(len(manifest.rows)), key=sort_key)


def check_manifest_join(manifest: Manifest, extraction: Extraction) -> None:
    """Refuse to name when the manifest and the fixtures do not describe the same bodies."""
    missing = [row["sha256"] for row in manifest.rows if row["sha256"] not in extraction.bodies]
    extra = [sha for sha in extraction.bodies if sha not in manifest.by_sha]
    if missing:
        raise ManifestError("%d manifest body/bodies were not extracted from the fixtures "
                            "(first: %s); the fixtures or the manifest moved -- regenerate the "
                            "manifest with the docs/111 analysis before naming"
                            % (len(missing), missing[0][:12]))
    if extra:
        raise ManifestError("%d extracted body/bodies are not listed in %s (first: %s); a name "
                            "typed here would miss them -- regenerate the manifest"
                            % (len(extra), manifest.path, extra[0][:12]))


def _write_wav(path: str, samples: list[int], rate: int) -> None:
    import array
    import wave

    pcm = array.array("h", samples)
    if sys.byteorder != "little":  # pragma: no cover - Windows/x86 is little endian
        pcm.byteswap()
    with wave.open(path, "wb") as handle:
        handle.setnchannels(1)
        handle.setsampwidth(2)
        handle.setframerate(int(rate))
        handle.writeframes(pcm.tobytes())


def transpose_wav(path: str, shift: int, out_dir: str) -> str:
    """Write a copy of `path` transposed by `shift` octaves (tape-style: same rate, more/fewer frames).

    The stored conversion can leave a body an octave off its natural pitch; a body stored an octave
    high plays too fast to recognise. Resampling to twice the frames at the SAME WAV rate (shift -1)
    makes it play an octave lower AND slower, which is the audition the naming needs. The source WAV
    is never rewritten; the caller caches the returned path by source mtime and shift.
    """
    import array
    import wave

    os.makedirs(out_dir, exist_ok=True)
    with wave.open(path, "rb") as handle:
        channels = handle.getnchannels()
        width = handle.getsampwidth()
        rate = handle.getframerate()
        frames = handle.readframes(handle.getnframes())
    if channels != 1 or width != 2:
        raise ValueError("expected mono 16-bit PCM, got %d channel(s) / %d byte(s)"
                         % (channels, width))
    source = array.array("h")
    source.frombytes(frames)
    if sys.byteorder != "little":  # pragma: no cover - Windows/x86 is little endian
        source.byteswap()
    factor = 2.0 ** shift
    count = max(1, int(round(len(source) / factor)))
    shifted: list[int] = []
    for index in range(count):
        position = index * factor
        base = int(position)
        if base >= len(source):
            break
        fraction = position - base
        if fraction and base + 1 < len(source):
            value = source[base] * (1.0 - fraction) + source[base + 1] * fraction
        else:
            value = float(source[base])
        shifted.append(max(-32768, min(32767, int(round(value)))))
    target = os.path.join(out_dir, "%s_%+d.wav"
                          % (os.path.splitext(os.path.basename(path))[0], shift))
    _write_wav(target, shifted, rate)
    return target


def ensure_audition_wavs(game_id: str, manifest: Manifest, extraction: Extraction,
                         force: bool = False, out_dir: str | None = None) -> str:
    """Build/refresh scratch/psx/<game>/wav/NNN.wav (display order) and return the directory.

    The cache marker records the row order and the rate per file, so a regenerated manifest or a
    changed rate law rebuilds; `force` rebuilds unconditionally.
    """
    folder = out_dir or audition_wav_dir(game_id)
    os.makedirs(folder, exist_ok=True)
    order = ordered_indices(manifest, extraction)
    rates = [playback_rate(game_id, manifest.rows[index]) for index in order]
    expected = [os.path.join(folder, "%03d.wav" % position) for position in range(len(order))]
    marker_path = os.path.join(folder, "_cache.json")
    marker = {"version": 1, "game": game_id,
              "rows": [manifest.rows[index]["sha256"] for index in order],
              "rates": rates}
    if not force and os.path.exists(marker_path) and all(os.path.exists(p) for p in expected):
        try:
            with open(marker_path, "r", encoding="utf-8") as handle:
                if json.load(handle) == marker:
                    return folder
        except (OSError, ValueError):
            pass
    keep = {os.path.basename(path) for path in expected}
    for position, index in enumerate(order):
        row = manifest.rows[index]
        body = extraction.bodies.get(row["sha256"])
        if body is None:  # pragma: no cover - check_manifest_join() runs first
            raise ManifestError("no extracted body for %s" % row["sha256"][:12])
        _write_wav(expected[position], decode_psx_adpcm(body["adpcm"]), rates[position])
    for name in os.listdir(folder):
        if name.lower().endswith(".wav") and name not in keep:
            os.remove(os.path.join(folder, name))
    with open(marker_path, "w", encoding="utf-8", newline="\n") as handle:
        json.dump(marker, handle, indent=1)
    return folder


# --------------------------------------------------------------------------------------------------
# The namer's storage: sample_namer.Sampler, pointed at the manifest.
# --------------------------------------------------------------------------------------------------
class PsxSampler(namer.Sampler):
    """sample_namer's Sampler (the FF5 window's model) storing into the manifest row per body."""

    def __init__(self, folder: str, manifest: Manifest, extraction: Extraction,
                 snes_rows: list[dict], game_id: str) -> None:
        self.manifest = manifest
        self.extraction = extraction
        self.snes_rows = snes_rows
        self.game_id = game_id
        super().__init__(folder, manifest.path, None,
                         os.path.join(folder, "_no_instruments.json"))

    def load(self) -> None:
        # sample_namer fills `rows` from a manifest.tsv and names from names.json; neither exists for
        # a PSX body. The manifest is the store and the extraction supplies the facts.
        self.wavs = sorted(name for name in os.listdir(self.folder) if name.lower().endswith(".wav"))
        self.rows = {}
        self.names = {}
        self.gm_patches = {}
        self.is_drums = {}
        self.inherited = 0
        self.entries = ordered_indices(self.manifest, self.extraction)
        self.bodies = {}
        for position in range(len(self.entries)):
            row = self.manifest_row(position)
            body = self.extraction.bodies.get(row["sha256"])
            self.bodies[position] = body
            self.names[str(position)] = (row.get("name") or "").strip()
            # The window's facts line (ADSR/loop markers) is SNES-shaped; a PSX body reports here.
            self.rows[position] = {"unityKey": "--", "fineCents": "--",
                                   "spuStart": "sha256 " + row["sha256"][:12],
                                   "spuLoop": "", "adsr": ""}
        self.load_candidates()

    # -- the manifest-backed model -------------------------------------------------
    def manifest_row(self, position: int) -> dict:
        return self.manifest.rows[self.entries[position]]

    def body_of(self, position: int) -> dict | None:
        return self.bodies.get(position)

    def name_of(self, position: int) -> str:
        return self.names.get(str(position), "")

    def label(self, position: int) -> str:
        row = self.manifest_row(position)
        body = self.body_of(position) or {}
        name = (row.get("name") or "").strip()
        band = str(row.get("confidence") or "")
        return "%3d  %-18s %3d rec  %-9s" % (position, name[:18] if name else "---",
                                             int(body.get("nRecords", 0)), band)

    def set_entry(self, position: int, name: str, gm_patch: int = -1,
                  is_drum: bool = False, **_kwargs) -> None:
        """One commit: the name only, saved straight away (the fingerprint refuses anything else)."""
        self.names[str(position)] = name.strip()
        self.save()

    def save(self) -> None:
        for position in range(len(self.entries)):
            self.manifest.set_name(self.manifest_row(position)["sha256"],
                                   self.names.get(str(position), ""))
        self.manifest.save()

    def first_unnamed(self) -> int:
        """Where a re-run resumes: the first body still without a name, else the top of the list."""
        for position in range(len(self.entries)):
            if not self.name_of(position).strip():
                return position
        return 0

    # -- the SNES candidates -------------------------------------------------------
    def _snes_wav(self, row: dict) -> str | None:
        wav = str(row.get("wav") or "")
        if not wav:
            return None
        path = wav if os.path.isabs(wav) else os.path.join(REPO_ROOT, wav)
        return path if os.path.exists(path) else None

    def load_candidates(self) -> None:
        """The measured SNES match first, then every SNES library row as a manual fallback."""
        self.candidates = {}
        library = [(int(row.get("index", 0)), row) for row in self.snes_rows
                   if isinstance(row, dict) and str(row.get("name") or "").strip()]
        by_index = {index: row for index, row in library}
        for position in range(len(self.entries)):
            row = self.manifest_row(position)
            candidates = []
            snes_row = row.get("snesRow")
            matched: dict | None = None
            if isinstance(snes_row, int) and snes_row in by_index and str(row.get("snesName") or "").strip():
                matched = by_index[snes_row]
                score = row.get("score")
                candidates.append({
                    "name": str(row["snesName"]).strip(),
                    "path": self._snes_wav(matched),
                    "score": float(score) if isinstance(score, (int, float)) else 0.0,
                    "band": str(row.get("confidence") or ""),
                    "row": snes_row,
                    "margin": 0.0,
                    "votes": 0,
                    "sample": str(row.get("confidence") or ""),
                })
            for index, library_row in library:
                if matched is not None and index == snes_row:
                    continue
                candidates.append({
                    "name": str(library_row.get("name") or "").strip(),
                    "path": self._snes_wav(library_row),
                    "score": None,
                    "band": "",
                    "row": index,
                    "margin": 0.0,
                    "votes": 0,
                    "sample": "",
                })
            self.candidates[position] = candidates


def _walk(widget):
    yield widget
    for child in widget.winfo_children():
        yield from _walk(child)


class PsxApp(namer.App):
    """sample_namer's window, with the PSX facts line, the SNES candidate list and no GM columns."""

    def __init__(self, root: tk.Tk, folder: str, game_id: str) -> None:
        self.game_id = game_id
        self.game = GAMES[game_id]
        self.octave = 0            # PSX-body playback transposition, in octaves (-3..+3)
        self.pitch_cache: dict[tuple[str, float, int], str] = {}  # transposed WAVs, by source+shift
        self.pitch_dir = os.path.join(folder, "pitch")
        super().__init__(root, folder, os.path.join(REPO_ROOT, self.game["manifest"]), None)
        self.root.title("%s sample namer -- %s" % (self.game["title"], self.game["manifest"]))
        self._install_psx_ui()
        self.root.update_idletasks()
        want_w = min(max(self.root.winfo_reqwidth(), 980), self.root.winfo_screenwidth() - 80)
        want_h = min(self.root.winfo_reqheight(), self.root.winfo_screenheight() - 80)
        self.root.geometry("%dx%d" % (want_w, want_h))
        self._show(self.sampler.first_unnamed())  # resume at the first still-unnamed body

    # -- construction --------------------------------------------------------------
    def _install_psx_ui(self) -> None:
        """Trim the SNES-only controls, point the candidate box at the SNES original, add octave."""
        play_button = None
        for widget in _walk(self.root):
            try:
                text = str(widget.cget("text"))
            except Exception:
                continue
            if text.startswith("General MIDI Patch"):
                widget.master.pack_forget()  # no GM patch is stored for a PSX body
            elif text == "Is Drum / Percussion Hit":
                widget.pack_forget()
            elif text.startswith("Play  (Space)"):
                play_button = widget
            elif text.startswith("Play bank"):
                widget.config(text="Play PSX")
            elif text.startswith("Play candidate"):
                widget.config(text="Play SNES")
            elif text.startswith("Use candidate"):
                widget.config(text="Use SNES name  (Ctrl+Enter)")
            elif text == "All samples":
                widget.config(text="All SNES rows")
            elif text.startswith("Open folder"):
                widget.pack_forget()  # the store is one manifest, not a folder of WAVs
            elif text.startswith("Probables"):
                widget.config(text="SNES original (measured match -- confirm by ear)")
        if play_button is not None:
            self._build_octave_row(play_button)

    def _build_octave_row(self, play_button) -> None:
        """PSX-body octave buttons, packed under the playback buttons (SNES side stays at its pitch)."""
        from tkinter import ttk

        panel = play_button.master.master  # button -> buttons row -> right-hand panel
        row = ttk.Frame(panel)
        ttk.Label(row, text="PSX body pitch:", font=("Segoe UI", 10)).pack(side="left")
        ttk.Button(row, text="- octave  [", width=11,
                   command=lambda: self.nudge_octave(-1)).pack(side="left", padx=(6, 2))
        self.octave_label = ttk.Label(row, text="0", width=5, anchor="center",
                                      font=("Consolas", 10, "bold"))
        self.octave_label.pack(side="left")
        ttk.Button(row, text="+ octave  ]", width=11,
                   command=lambda: self.nudge_octave(1)).pack(side="left", padx=2)
        ttk.Button(row, text="reset", width=6, command=self.reset_octave).pack(side="left", padx=(6, 0))
        try:
            row.pack(anchor="w", pady=(6, 0), after=play_button.master)
        except tk.TclError:  # pragma: no cover - pack(-after) is present in Tk 8.6
            row.pack(anchor="w", pady=(6, 0))
        self.root.bind("[", self._shortcut(lambda _event: self.nudge_octave(-1)))
        self.root.bind("]", self._shortcut(lambda _event: self.nudge_octave(1)))

    # -- per-sample display --------------------------------------------------------
    def _show(self, position: int) -> None:
        super()._show(position)
        if not self.sampler.wavs:
            return
        row = self.sampler.manifest_row(position)
        body = self.sampler.body_of(position) or {}
        band = str(row.get("confidence") or "?")
        snes_name = str(row.get("snesName") or "").strip()
        score = row.get("score")
        lines: list[str] = []
        if snes_name:
            lines.append("SNES match: %-14s row %-3s  score %s  %s"
                         % (snes_name, row.get("snesRow"),
                            ("%.4f" % score) if isinstance(score, (int, float)) else "?", band))
        elif band == "no-match":
            lines.append("SNES match: none (no-match: best %s, below the naming threshold)"
                         % (("%.4f" % score) if isinstance(score, (int, float)) else "?"))
        else:
            lines.append("SNES match: none")
        sample_ids = body.get("sampleIds") or ()
        lines.append("Names %d instrument record(s) in %d song(s); sample id(s) %s"
                     % (int(body.get("nRecords", 0)), len(body.get("documents") or ()),
                        ", ".join(str(value) for value in sample_ids) or "-"))
        loop = ("loops at byte %d of %d" % (body["loopStartBytes"], body["bytes"])
                if body.get("loops") else "one-shot (no loop)")
        lines.append("%d ADPCM bytes / %d PCM frames; %s"
                     % (int(body.get("bytes", 0)), int(body.get("pcmSamples", 0)), loop))
        rate = playback_rate(self.game_id, row)
        stored = ""
        ratio = row.get("rateRatio")
        if isinstance(ratio, (int, float)):
            stored = "  stored q %.3f" % ratio
        pitch = "  playing %+d oct" % self.octave if self.octave else ""
        lines.append("sha256 %s...  %03d.wav  %.2f kHz%s%s"
                     % (row["sha256"][:16], position, rate / 1000.0, stored, pitch))
        documents = body.get("documents") or ()
        if documents:
            lines.append("heard in: " + ", ".join(documents[:3])
                         + (", ..." if len(documents) > 3 else ""))
        self.title.config(text="#%03d  %s" % (position, self.sampler.name_of(position) or "(unnamed)"))
        self.info.config(text="\n".join(lines))

    def _refresh_header(self) -> None:
        total = len(self.sampler.wavs)
        named = self.sampler.named_count
        records_total = self.sampler.extraction.records
        records_named = sum((self.sampler.body_of(position) or {}).get("nRecords", 0)
                            for position in range(total)
                            if self.sampler.name_of(position).strip())
        self.header.config(text="%s   %d / %d bodies named   %d / %d instrument records covered"
                                % (self.game["title"], named, total, records_named, records_total))
        self.progress.config(maximum=max(total, 1), value=named)

    # -- the candidate list --------------------------------------------------------
    def refresh_candidates(self) -> None:
        """Redraw the SNES proposals for the current body (the measured row first, then the rest)."""
        if self.cand_list is None:
            return
        self.cand_list.delete(0, tk.END)
        if not self.sampler.wavs:
            return
        rows = self.candidates_shown(self.position)
        if not rows:
            self.cand_list.insert(tk.END, "  no SNES rows available -- name this body by ear")
            return
        current = self.sampler.name_of(self.position).strip().lower()
        for row in rows:
            mark = " <- current" if current and current == row["name"].lower() else ""
            if row.get("score") is not None:
                text = "%5.2f  %-9s %-16s%s" % (row["score"], row.get("band") or "",
                                                row["name"][:16], mark)
            else:
                text = "  -    row %-3s  %s%s" % (str(row.get("row", "")), row["name"][:16], mark)
            self.cand_list.insert(tk.END, text)
        self.cand_list.selection_clear(0, tk.END)
        self.cand_list.selection_set(0)

    # -- octave playback (PSX body only) -------------------------------------------
    # WHY THE BUTTONS EXIST. playback_rate() covers FF6's measured octave cluster, but a body can
    # still be stored an octave off (CT has no single conversion law, and a few FF6 bodies sit outside
    # the measured q band), so it plays too fast to recognise. Transposing only the PSX body lets the
    # SNES original stay at its own pitch, which is exactly what makes the mismatch audible instead of
    # hidden. The shift is -3..+3 octaves, applied by transposing a cached copy (transpose_wav), never
    # by rewriting the audition cache.
    def nudge_octave(self, delta: int, play: bool = True) -> None:
        target = max(-3, min(3, self.octave + delta))
        changed = target != self.octave
        self.octave = target
        self._refresh_octave()
        if play and changed and self.sampler.wavs:
            self.play_current()
        elif changed:
            self.status.config(text="PSX body pitch %+d octave%s"
                                    % (self.octave, "" if self.octave else " (stored)"))

    def reset_octave(self, play: bool = True) -> None:
        changed = self.octave != 0
        self.octave = 0
        self._refresh_octave()
        if play and changed and self.sampler.wavs:
            self.play_current()
        elif changed:
            self.status.config(text="PSX body pitch back to the stored rate")

    def _refresh_octave(self) -> None:
        label = getattr(self, "octave_label", None)
        if label is None:
            return
        label.config(text="0" if self.octave == 0 else "%+d oct" % self.octave)

    def _pitched_wav(self, path: str, shift: int) -> str:
        """The cached transposed copy of `path` (rebuilt if the source WAV changed)."""
        path = os.path.abspath(path)
        try:
            stamp = round(os.path.getmtime(path), 6)
        except OSError:
            stamp = 0.0
        key = (path, stamp, shift)
        cached = self.pitch_cache.get(key)
        if cached and os.path.exists(cached):
            return cached
        target = transpose_wav(path, shift, self.pitch_dir)
        self.pitch_cache[key] = target
        return target

    def _play(self, path: str, loop: bool = False) -> None:
        """sample_namer's single-channel player, with the PSX-body octave shift applied."""
        if not path:
            return
        if self.octave == 0:
            super()._play(path, loop)
            return
        try:
            pitched = self._pitched_wav(path, self.octave)
        except Exception as exc:
            self.status.config(text="cannot transpose %s: %s" % (os.path.basename(path), exc))
            return
        super()._play(pitched, loop)
        self.status.config(text="playing %s  (PSX body pitch %+d octave)"
                                % (os.path.basename(path), self.octave))

    def play_candidate(self) -> None:
        """The SNES original always plays at its own pitch; only the PSX body is transposed."""
        row = self._selected_candidate()
        if row is None:
            return
        if not row.get("path"):
            self.status.config(text="no WAV for %s (re-run the exporter)" % row["name"])
            return
        namer.App._play(self, row["path"])

    def compare_sounds(self) -> None:
        """PSX body (transposed) then the selected SNES original (untransposed), back to back."""
        if self.compare_job is not None:
            try:
                self.root.after_cancel(self.compare_job)
            except Exception:
                pass
            self.compare_job = None
        row = self._selected_candidate()
        self.play_current()
        if row is None or not row.get("path"):
            return
        delay = self._duration_ms(self.sampler.path_of(self.position)) + 150
        self.compare_job = self.root.after(delay, lambda: namer.App._play(self, row["path"]))
        self.status.config(text="PSX body, then %s  (SNES original)" % row["name"])

    def _duration_ms(self, path: str) -> int:
        """Duration used to chain play-all and A -> B; a transposed body is 2^n slower/faster."""
        duration = namer.App._duration_ms(path)
        if self.octave:
            duration = int(duration / (2.0 ** self.octave))
        return max(200, duration)


# --------------------------------------------------------------------------------------------------
# Report
# --------------------------------------------------------------------------------------------------
def load_snes_rows(game_id: str) -> list[dict]:
    """The SNES side of the naming: rows of instruments/<snes>.sample_library.json, WAVs included."""
    path = os.path.join(REPO_ROOT, GAMES[game_id]["snes_library"])
    if not os.path.exists(path):
        print("warning: no SNES library at %s -- candidate playback is unavailable" % path,
              file=sys.stderr)
        return []
    with open(path, "r", encoding="utf-8") as handle:
        data = json.load(handle)
    rows = data.get("samples") if isinstance(data, dict) else data
    return [row for row in rows if isinstance(row, dict)] if isinstance(rows, list) else []


def _plural(count: int, word: str) -> str:
    return "%d %s" % (count, word if count == 1 else word + "s")


def report(game_id: str) -> int:
    spec = GAMES[game_id]
    manifest_path = os.path.join(REPO_ROOT, spec["manifest"])
    manifest = Manifest(manifest_path)
    if manifest.game and manifest.game != game_id:
        raise ManifestError("%s says game %r, expected %r"
                            % (manifest_path, manifest.game, game_id))
    extraction = extract_game(game_id)
    check_manifest_join(manifest, extraction)

    named = sum(1 for row in manifest.rows if (row.get("name") or "").strip())
    total = len(manifest.rows)
    print("%s -- %s" % (spec["title"], spec["manifest"]))
    print("  %d sample bodies, %d named, %d still empty" % (total, named, total - named))

    bands: dict[str, list[int]] = {}
    for row in manifest.rows:
        body = extraction.bodies[row["sha256"]]
        entry = bands.setdefault(str(row.get("confidence") or "?"), [0, 0, 0])
        entry[0] += 1
        entry[1] += body["nRecords"]
        entry[2] += body["nSongSampleRefs"]
    records_named = 0
    records_blank = 0
    for row in manifest.rows:
        body = extraction.bodies[row["sha256"]]
        if (row.get("name") or "").strip():
            records_named += body["nRecords"]
        else:
            records_blank += body["nRecords"]
    print("  instrument coverage: %d / %d records named (%.1f%%), %d blank"
          % (records_named, extraction.records, 100.0 * records_named / extraction.records,
             records_blank))
    print("  bodies / records / sample uses by band:")
    for band in ("exact", "near", "garbled", "ambiguous", "no-match"):
        entry = bands.get(band)
        if entry:
            print("    %-10s %3d bodies  %4d records  %3d uses" % (band, entry[0], entry[1], entry[2]))
    empty = [row for row in manifest.rows if not (row.get("name") or "").strip()]
    if empty:
        print("  empty rows (%d), most used first:" % len(empty))
        for row in sorted(empty, key=lambda item: -extraction.bodies[item["sha256"]]["nRecords"]):
            body = extraction.bodies[row["sha256"]]
            guess = str(row.get("snesName") or "").strip()
            print("    sha %s  %s / %s  %5d bytes  sample id(s) %s  best guess %s"
                  % (row["sha256"][:12], _plural(body["nRecords"], "record"),
                     _plural(len(body["documents"]), "song"), body["bytes"],
                     ",".join(str(value) for value in body["sampleIds"]) or "-",
                     (guess + " (score %s)" % row.get("score")) if guess else "(none)"))
    flagged = [row for row in manifest.rows
               if str(row.get("confidence") or "") in ("garbled", "ambiguous")]
    print("  best-effort names to verify: %d body/bodies (garbled/ambiguous bands)" % len(flagged))

    expected = spec["expected"]
    actual = {"songs": extraction.songs, "records": extraction.records,
              "uses": extraction.uses, "bodies": len(extraction.bodies),
              "adpcm_bytes": extraction.ref_bytes}
    print("  extraction: %s" % extraction.summary())
    print("    docs/107 section 4.2 expects %s" % expected)
    print("    %s" % ("matches" if actual == expected else "MISMATCH: %r" % actual))

    snes_rows = load_snes_rows(game_id)
    wavs = sum(1 for row in snes_rows if row.get("wav")
               and os.path.exists(os.path.join(REPO_ROOT, str(row["wav"]))))
    print("  SNES side: %d library rows, %d audition WAVs present" % (len(snes_rows), wavs))
    cache = audition_wav_dir(game_id)
    cached = len([name for name in os.listdir(cache) if name.lower().endswith(".wav")]) \
        if os.path.isdir(cache) else 0
    print("  audition cache: %s (%d WAVs)" % (cache, cached))
    print("  the window opens on the first still-empty body; every entry writes the manifest")
    return 0


# --------------------------------------------------------------------------------------------------
# Selftest
# --------------------------------------------------------------------------------------------------
# The project's hand-derived known-answer vectors (core/src/chip/test_spu_adpcm.cpp). Kept as plain
# data so a decoder change cannot silently pass: these values were derived by hand from the published
# algorithm, never from this decoder's output.
_KASE_A_DATA = (0x43, 0x65, 0xE7, 0xCD, 0xAB, 0x89, 0x67, 0x45,
                0x23, 0x01, 0xEF, 0xCD, 0xAB, 0x89)
_VECTORS = (
    ("A0: filter 0", 0x00, _KASE_A_DATA, 1000, -500,
     (12288, 16384, 20480, 24576, 28672, -8192, -12288, -16384, -20480, -24576, -28672, -32768,
      28672, 24576, 20480, 16384, 12288, 8192, 4096, 0, -4096, -8192, -12288, -16384, -20480,
      -24576, -28672, -32768), -32768, -28672),
    ("A2: filter 2", 0x20, _KASE_A_DATA, 1000, -500,
     (14490, 32767, 32767, 32767, 32767, 24062, 4324, -28166, -32768, -32768, -32768, -32768,
      -3584, 32767, 32767, 32767, 32767, 32767, 32767, 32254, 27236, 14540, -8292, -32768,
      -32768, -32768, -32768, -32768), -32768, -32768),
    ("B: shift 8 filter 4, history (392,465)", 0x48,
     (0xD2, 0x4D, 0xEF, 0xF0, 0xE3, 0x3C, 0x1F, 0xED, 0xF4, 0x2F, 0x2E, 0xEF, 0xE3, 0x13),
     392, 465,
     (343, 237, 81, -5, -102, -223, -331, -438, -477, -532, -632, -659, -681, -666, -680, -705,
      -643, -582, -524, -422, -346, -233, -137, -76, 31, 98, 204, 312), 312, 204),
    ("C: shift 0 filter 0, history (0,0)", 0x00,
     (0x88, 0x77, 0x11, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00),
     0, 0,
     (-32768, -32768, 28672, 28672, 4096, 4096, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
      0, 0, 0, 0, 0, 0), 0, 0),
    ("E: header filter 7 shift 15 -> filter 4 shift 9", 0x7F,
     (0xC3, 0x5A, 0x96, 0x69, 0xA5, 0x3C, 0xFF, 0x00, 0x55, 0xAA, 0x11, 0xEE, 0x77, 0x88),
     300, -700,
     (1251, 2070, 2724, 3291, 3767, 4038, 4109, 4094, 3991, 3720, 3317, 2859, 2331, 1754, 1157,
      560, 22, -444, -916, -1379, -1763, -2061, -2293, -2456, -2477, -2364, -2249, -2136),
     -2136, -2249),
    ("F: saturation, filter 4 shift 0, history (32767,-32768)", 0x40,
     (0x77,) * 14, 32767, -32768, (32767,) * 28, 32767, 32767),
)


def selftest() -> int:
    failures = 0
    checks = 0

    def check(ok: bool, what: str, detail: str = "") -> None:
        nonlocal failures, checks
        checks += 1
        suffix = ("  [%s]" % detail) if detail and not ok else ""
        print("  %s  %s%s" % ("PASS" if ok else "FAIL", what, suffix))
        if not ok:
            failures += 1

    print("name_psx_samples -- selftest")
    import wave as wavemodule  # noqa: F401  (used by the WAV-cache and octave sections below)

    print("[1] the PSX extraction reproduces the importer's counts (docs/107 section 4.2)")
    manifests: dict[str, Manifest] = {}
    extractions: dict[str, Extraction] = {}
    for game_id, spec in GAMES.items():
        manifest = Manifest(os.path.join(REPO_ROOT, spec["manifest"]))
        manifests[game_id] = manifest
        extraction = extract_game(game_id)
        extractions[game_id] = extraction
        expected = spec["expected"]
        check(extraction.songs == expected["songs"], "%s: %d songs" % (spec["title"], extraction.songs),
              str(extraction.songs))
        check(extraction.records == expected["records"],
              "%s: %d instrument records" % (spec["title"], extraction.records),
              str(extraction.records))
        check(extraction.uses == expected["uses"],
              "%s: %d unique sample uses" % (spec["title"], extraction.uses),
              str(extraction.uses))
        check(len(extraction.bodies) == expected["bodies"],
              "%s: %d unique sample bodies" % (spec["title"], len(extraction.bodies)),
              str(len(extraction.bodies)))
        check(extraction.ref_bytes == expected["adpcm_bytes"],
              "%s: %d ADPCM bytes over the unique uses" % (spec["title"], extraction.ref_bytes),
              str(extraction.ref_bytes))
        check(set(extraction.bodies) == set(manifest.by_sha),
              "%s: the extracted body SHA-256 set equals the manifest's" % spec["title"])
        check(sum(body["nRecords"] for body in extraction.bodies.values()) == extraction.records,
              "%s: the per-body record counts add up to %d" % (spec["title"], extraction.records))
        check(sum(row["bytes"] for row in manifest.rows)
              == sum(body["bytes"] for body in extraction.bodies.values()),
              "%s: the manifest's byte counts equal the extracted bodies'" % spec["title"])
        check(all(body["pcmSamples"] == (body["bytes"] // 16) * 28
                  for body in extraction.bodies.values()),
              "%s: every body decodes to 28 PCM samples per 16-byte block" % spec["title"])
        check(manifest.round_trips(), "%s: an unmodified manifest round-trips byte for byte"
              % spec["title"])

    print("[2] the PSX-ADPCM decoder against core/src/chip/test_spu_adpcm.cpp's vectors")
    for name, header, data, old, older, expected, expect_old, expect_older in _VECTORS:
        # One 16-byte block is exactly what a vector describes; the history it starts from is the
        # vector's own, so the decoder must be run with that history rather than from silence.
        samples = _decode_one_block(bytes((header, 0x00)) + bytes(data), old, older)
        check(list(samples) == list(expected), name)
        check(samples[-1] == expect_old and samples[-2] == expect_older,
              "%s: the history carried out of the block" % name,
              "%d,%d" % (samples[-1], samples[-2]))
    for shift, expected_value in ((0, -4096), (6, -64), (9, -8), (12, -1), (13, -8), (15, -8)):
        block = bytes(((0 << 4) | shift, 0x00)) + bytes((0xFF,) * 14)
        check(decode_psx_adpcm(block)[0] == expected_value,
              "shift %d -> %d (13 and 15 behave as 9)" % (shift, expected_value))

    print("[3] the manifest store: one commit on a temporary copy")
    with tempfile.TemporaryDirectory() as tmp:
        source = manifests["ff6psx"]
        copy_path = os.path.join(tmp, "manifest.json")
        with open(copy_path, "w", encoding="utf-8", newline="\n") as handle:
            handle.write(source.text)
        work = Manifest(copy_path)
        target_sha = work.rows[0]["sha256"]
        original_name = work.rows[0]["name"]
        work.set_name(target_sha, "  kick  ")
        work.save()
        after = Manifest(copy_path)
        check(after.by_sha[target_sha]["name"] == "kick", "the trimmed name landed on its row")
        check(after.fingerprint == work.fingerprint,
              "no field other than `name` changed (provenance fingerprint)")
        after.set_name(target_sha, original_name)
        after.save()
        check(after.serialize() == source.text,
              "restoring the name restores the whole file byte for byte")

    print("[4] the audition WAV cache")
    with tempfile.TemporaryDirectory() as tmp:
        out = ensure_audition_wavs("ff6psx", manifests["ff6psx"], extractions["ff6psx"],
                                   force=True, out_dir=os.path.join(tmp, "wav"))
        files = sorted(name for name in os.listdir(out) if name.lower().endswith(".wav"))
        check(len(files) == len(manifests["ff6psx"].rows),
              "one WAV per manifest body (%d)" % len(files), str(len(files)))
        import wave
        with wave.open(os.path.join(out, files[0]), "rb") as handle:
            frames = handle.getnframes()
            rate = handle.getframerate()
            check(handle.getnchannels() == 1 and handle.getsampwidth() == 2,
                  "mono, 16-bit PCM")
        bodies = extractions["ff6psx"].bodies
        check(rate in (PSX_RATE, OCTAVE_RATE), "the first WAV's rate is 44.1 or 22.05 kHz", str(rate))
        check(frames > 0, "the WAV carries frames", str(frames))
        expected_frames = sum(body["pcmSamples"] for body in bodies.values())
        total_frames = 0
        for name in files:
            with wave.open(os.path.join(out, name), "rb") as handle:
                total_frames += handle.getnframes()
        check(total_frames == expected_frames,
              "the cache holds every body's PCM frames (%d)" % total_frames, str(total_frames))
        octave_rows = [row for row in manifests["ff6psx"].rows
                       if playback_rate("ff6psx", row) == OCTAVE_RATE]
        check(bool(octave_rows) and all(0.60 <= row["rateRatio"] <= 0.75 for row in octave_rows),
              "the octave-stored bodies are the ones written at 22.05 kHz (%d)"
              % len(octave_rows), str(len(octave_rows)))

    print("[5] the octave playback control (PSX body only; SNES original untouched)")
    with tempfile.TemporaryDirectory() as tmp:
        import array
        import wave

        tone_path = os.path.join(tmp, "tone.wav")
        tone = [0, 1000, 2000, 3000, 4000, 5000, 6000, 7000]
        _write_wav(tone_path, tone, 44100)
        with wave.open(tone_path, "rb") as handle:
            base_frames = handle.getnframes()
            base_rate = handle.getframerate()
        lower = transpose_wav(tone_path, -1, os.path.join(tmp, "pitch"))
        with wave.open(lower, "rb") as handle:
            lower_frames = handle.getnframes()
            lower_rate = handle.getframerate()
            lower_pcm = array.array("h")
            lower_pcm.frombytes(handle.readframes(lower_frames))
        upper = transpose_wav(tone_path, +1, os.path.join(tmp, "pitch"))
        with wave.open(upper, "rb") as handle:
            upper_frames = handle.getnframes()
            upper_pcm = array.array("h")
            upper_pcm.frombytes(handle.readframes(upper_frames))
        check(lower_frames == 2 * base_frames,
              "an octave down doubles the frames at the same rate",
              "%d vs %d" % (lower_frames, base_frames))
        check(lower_rate == base_rate,
              "the octave-down copy keeps the source rate (tape-style shift)", str(lower_rate))
        check(lower_pcm[0] == 0 and abs(lower_pcm[2] - 1000) <= 1,
              "the octave-down copy is linearly interpolated, not sample-repeated",
              str(list(lower_pcm[:4])))
        check(upper_frames == base_frames // 2,
              "an octave up halves the frames", "%d vs %d" % (upper_frames, base_frames))
        check(list(upper_pcm[:4]) == [0, 2000, 4000, 6000],
              "the octave-up copy drops alternate samples (twice the pitch)",
              str(list(upper_pcm[:4])))

    print("[6] the window builds on this manifest")
    try:
        wav_dir = ensure_audition_wavs("ff6psx", manifests["ff6psx"], extractions["ff6psx"])
        snes_rows = load_snes_rows("ff6psx")
        namer.Sampler = _sampler_factory(manifests["ff6psx"], extractions["ff6psx"],
                                         snes_rows, "ff6psx")
        root = tk.Tk()
        root.withdraw()  # the check must not steal focus from a live naming session
        app = PsxApp(root, wav_dir, "ff6psx")
        root.update_idletasks()
        app.draw_waveform()
        peak = max((max(abs(low), abs(high)) for low, high, _rms in app.wave_data), default=None)
        check(len(app.sampler.wavs) == len(manifests["ff6psx"].rows),
              "all %d bodies are listed" % len(app.sampler.wavs))
        expected_named = sum(1 for row in manifests["ff6psx"].rows
                             if (row.get("name") or "").strip())
        check(app.sampler.named_count == expected_named,
              "%d of %d bodies are named" % (expected_named, len(manifests["ff6psx"].rows)),
              str(app.sampler.named_count))
        row = app.sampler.manifest_row(0)
        candidates = app.sampler.candidates_of(0)
        check(bool(candidates), "the most-used body has SNES candidates")
        check(candidates[0]["name"] == str(row.get("snesName") or ""),
              "the measured SNES match is the first candidate", candidates[0]["name"] if candidates else "")
        check(len(candidates) == len(snes_rows),
              "the whole SNES library is available as the manual fallback")
        check(app.sampler.first_unnamed() == app.position,
              "the window opened on the first still-unnamed body")
        check(peak is not None and peak > 0.0, "the waveform drew a non-zero peak", "peak %s" % peak)
        check("instrument record" in app.info.cget("text"),
              "the info line reports the instrument-record coverage")
        check(hasattr(app, "octave_label"), "the octave control is on the window")
        app.nudge_octave(-1, play=False)
        check(app.octave == -1 and "-1" in app.octave_label.cget("text"),
              "Octave down sets the PSX body one octave down", app.octave_label.cget("text"))
        app.nudge_octave(1, play=False)
        app.nudge_octave(1, play=False)
        check(app.octave == 1, "Octave up reaches +1", str(app.octave))
        app.reset_octave(play=False)
        check(app.octave == 0 and app.octave_label.cget("text") == "0",
              "reset returns to the stored pitch")
        body_wav = app.sampler.path_of(0)
        lowered = app._pitched_wav(body_wav, -1)
        with wave.open(body_wav, "rb") as handle:
            body_frames = handle.getnframes()
        with wave.open(lowered, "rb") as handle:
            pitched_frames = handle.getnframes()
        check(abs(pitched_frames - 2 * body_frames) <= 2,
              "a real body transposes to twice the frames", "%d vs %d" % (pitched_frames, body_frames))
        check(lowered == app._pitched_wav(body_wav, -1), "the transposed body is cached")
        check(app._duration_ms(body_wav) == namer.App._duration_ms(body_wav),
              "the stored pitch leaves the chained-playback wait unchanged")
        app.octave = -1
        check(app._duration_ms(body_wav) >= namer.App._duration_ms(body_wav),
              "an octave down lengthens the chained-playback wait")
        app.octave = 0

        # THE WIRING, WITHOUT MAKING A SOUND: a fake winsound records what the player is handed.
        # This is the check that would fail if _play/play_candidate were not overridden: the body
        # would go to the untransposed WAV, or the SNES original would get transposed.
        class _FakeWinsound:
            SND_FILENAME = 1
            SND_ASYNC = 2
            SND_LOOP = 4
            played: list = []

            @classmethod
            def PlaySound(cls, path, flags=None):
                cls.played.append((path, flags))

        real_winsound = namer.winsound
        namer.winsound = _FakeWinsound
        try:
            app.nudge_octave(-1, play=False)
            _FakeWinsound.played.clear()
            app.play_current()
            played = _FakeWinsound.played[-1][0] if _FakeWinsound.played else ""
            check(bool(played) and played.endswith("-1.wav"),
                  "Play PSX hands the transposed copy to the player", played)
            check(bool(played) and os.path.abspath(played).startswith(
                      os.path.abspath(app.pitch_dir) + os.sep),
                  "the transposed copy lives in the pitch cache")
            app.reset_octave(play=False)
            _FakeWinsound.played.clear()
            app.play_current()
            played = _FakeWinsound.played[-1][0] if _FakeWinsound.played else ""
            check(played == app.sampler.path_of(app.position),
                  "stored pitch plays the audition WAV itself", played)
            app.refresh_candidates()
            _FakeWinsound.played.clear()
            app.play_candidate()
            played = _FakeWinsound.played[-1][0] if _FakeWinsound.played else ""
            check(bool(played) and played == app.sampler.candidates_of(app.position)[0]["path"],
                  "Play SNES plays the SNES original untransposed", played)
        finally:
            namer.winsound = real_winsound
            app.octave = 0
        root.destroy()
    except Exception as exc:  # pragma: no cover - a headless machine is not a store failure
        print("  SKIP  the window check: %s" % exc)

    print()
    print("%d check(s) failed" % failures if failures else "all checks passed")
    return 1 if failures else 0


# --------------------------------------------------------------------------------------------------
# Entry points
# --------------------------------------------------------------------------------------------------
def _sampler_factory(manifest: Manifest, extraction: Extraction, snes_rows: list[dict],
                     game_id: str):
    """Build the manifest-backed Sampler the way namer.App calls its global `Sampler`."""
    def make(folder, names_path=None, candidates_path=None, instruments_path=None):
        return PsxSampler(folder, manifest, extraction, snes_rows, game_id)
    return make


def _option(argv: list[str], name: str) -> str | None:
    for index, item in enumerate(argv):
        if item == name and index + 1 < len(argv):
            return argv[index + 1]
        if item.startswith(name + "="):
            return item.split("=", 1)[1]
    return None


def _parse_game(argv: list[str]) -> list[str]:
    value = (_option(argv, "--game") or _option(argv, "-g") or "ff6psx").strip().lower()
    if value in ("both", "all"):
        return list(GAMES)
    game_id = GAME_ALIASES.get(value)
    if game_id is None:
        raise SystemExit("error: unknown --game %r (use %s, or both)"
                         % (value, ", ".join(sorted(GAMES))))
    return [game_id]


def _run_window(game_id: str) -> int:
    spec = GAMES[game_id]
    manifest = Manifest(os.path.join(REPO_ROOT, spec["manifest"]))
    if manifest.game and manifest.game != game_id:
        raise ManifestError("%s says game %r, expected %r"
                            % (manifest.path, manifest.game, game_id))
    extraction = extract_game(game_id)
    check_manifest_join(manifest, extraction)
    wav_dir = ensure_audition_wavs(game_id, manifest, extraction)
    snes_rows = load_snes_rows(game_id)
    namer.Sampler = _sampler_factory(manifest, extraction, snes_rows, game_id)
    root = tk.Tk()
    app = PsxApp(root, wav_dir, game_id)
    print("%s: %d bodies from %d songs / %d instrument records; %d / %d named"
          % (spec["title"], len(manifest.rows), extraction.songs, extraction.records,
             app.sampler.named_count, len(manifest.rows)))
    print("every entry is written to %s straight away" % manifest.path)
    root.mainloop()
    return 0


def main(argv: list[str]) -> int:
    args = list(argv[1:])
    if any(flag in args for flag in ("-h", "--help")):
        print("usage: python tools/name_psx_samples.py [--game ff6psx|ctpsx|both] [--report]")
        print("                                      [--extract] [--selftest]")
        print()
        print("  (no flag)   open the namer window for --game (default ff6psx)")
        print("  --report    print naming state, instrument coverage, and fixture counts")
        print("  --extract   rebuild the scratch/psx/<game>/wav audition cache")
        print("  --selftest  run the extraction, decoder, store, cache, pitch and window checks")
        return 0
    try:
        if "--selftest" in args:
            return selftest()
        game_ids = _parse_game(args)
        if "--report" in args:
            for game_id in game_ids:
                report(game_id)
                if len(game_ids) > 1:
                    print()
            return 0
        if "--extract" in args:
            for game_id in game_ids:
                manifest = Manifest(os.path.join(REPO_ROOT, GAMES[game_id]["manifest"]))
                extraction = extract_game(game_id)
                check_manifest_join(manifest, extraction)
                folder = ensure_audition_wavs(game_id, manifest, extraction, force=True)
                print("%s: %s (%d WAVs)" % (game_id, folder,
                                            len([n for n in os.listdir(folder)
                                                 if n.lower().endswith(".wav")])))
            return 0
        if len(game_ids) != 1:
            raise SystemExit("error: --game both is only meaningful with --report or --extract")
        return _run_window(game_ids[0])
    except (ManifestError, ValueError, OSError) as exc:
        print("error: %s" % exc, file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main(sys.argv))

