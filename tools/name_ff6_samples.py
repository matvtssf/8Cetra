#!/usr/bin/env python3
"""Name FF6's 71 ROM samples. Every name lands in FF6SNES/sample_library.json.

WHICH SCRIPT THIS IS ADAPTED FROM, AND WHY. Not `tools/fill_ff5_gm.py` / `tools/fill_ff7_gm.py`:
those are batch metadata fillers. They classify from a HARDCODED table (`NAMED_GM`, `FF7_DRUM_NOTES`),
have no audition loop, no resume, and their `--write` rewrites the whole file from that table -- which is
exactly the opposite of what this job needs. `tools/sample_namer.py` is the right model: it plays a folder
of audition WAVs one at a time, keeps the user in the loop, and saves after EVERY name. So this tool keeps
sample_namer's window, playback and persistence behaviour and swaps only its storage:

    tools/sample_namer.py                        tools/name_ff6_samples.py
    names keyed by the WAV file stem ("42")      names keyed by the row's stable `key`
    writes <bank>/names.json                     writes FF6SNES/sample_library.json, `name` ONLY
    also derives instruments.json with           writes NO gm_patch, NO gm_bank, NO drum note,
    gm_patch / gm_bank / is_drum                 and leaves `tags` exactly as it found it

WHY THE KEY AND NOT THE SLOT. An FF6 row's identity is `key` (`snes_srcn_NN`) -- the slot map and the
sample bank both hang off it -- while a slot number is per song and an index is per game. The join to
another game's names is therefore done on CONTENT (sha1 / the recorded contentHash), never on a slot or an
index: see `--report` and `--prefill` below.

USAGE
    python tools/name_ff6_samples.py                 # the namer window (this is the one you run)
    python tools/name_ff6_samples.py --report        # naming state + the cross-game join evidence
    python tools/name_ff6_samples.py --prefill       # write the byte-identical FF5 names, then stop
    python tools/name_ff6_samples.py --selftest      # build the UI and check the store, no window

    Names persist after every entry: every keystroke that commits a name rewrites the manifest
    atomically (temp file + os.replace), so a crash cannot lose a name or corrupt the JSON.
    A re-run RESUMES: the window opens on the first still-unnamed sample and shows "N / 71 named".

WHAT IT REFUSES TO DO
    * It never invents a name. A sample with no cross-game content match keeps an EMPTY `name`, which is
      the correct state for your own pass, not a gap.
    * It never writes a GM number, a bank number or a drum number, and it hides the GM/drum widgets so
      there is nothing on screen that looks like it would.
    * It never renames `key`. Before writing anything it checks that `key == "snes_srcn_%02d" % index`
      and that every row's `wav` is the file that row points at; a manifest that fails those checks is
      left alone and reported.
    * It refuses to write if any field OTHER than `name` differs from what was loaded (fingerprint check),
      so a bug here cannot quietly rewrite romAddress/loop facts.
"""

from __future__ import annotations

import copy
import hashlib
import importlib.util
import json
import os
import sys

TOOLS_DIR = os.path.dirname(os.path.abspath(__file__))
REPO_ROOT = os.path.dirname(TOOLS_DIR)

MANIFEST = os.path.join(REPO_ROOT, "FF6SNES", "sample_library.json")
WAV_DIR = os.path.join(REPO_ROOT, "scratch", "ff6", "samples", "wav")
BRR_DIR = os.path.join(REPO_ROOT, "scratch", "ff6", "samples", "brr")
FF5_INSTRUMENTS = os.path.join(REPO_ROOT, "FF5SNES", "instruments.json")
FF5_NAMES = os.path.join(REPO_ROOT, "FF5SNES", "names.json")
FF5_LIBRARY = os.path.join(REPO_ROOT, "FF5SNES", "sample_library.json")
FF5_ROM = os.path.join(REPO_ROOT, "FF5SNES", "Final Fantasy V (Japan).sfc")
FF7_INSTRUMENTS = os.path.join(REPO_ROOT, "FF7PSF", "instruments.json")
FF7_NAMES = os.path.join(REPO_ROOT, "FF7PSF", "names.json")
FF7_AUDITION = os.path.join(REPO_ROOT, "scratch", "ff6", "samples", "ff7")

# A BRR "silent block": 02 00*8 (shift 2, filter 0, no END, zero data) or 00 00*8. FF6's manifest records
# how many of these each record starts with in `leadingSilentBlocks`; FF5's delimiter-excluded shape does
# not carry them. The two conventions have to be reconciled before two hashes can be compared.
SILENT_BLOCKS = (b"\x02" + b"\x00" * 8, b"\x00" * 9)
KEY_FORMAT = "snes_srcn_%02d"


def _load_namer():
    """Import tools/sample_namer.py by path and reuse its Sampler/App verbatim."""
    path = os.path.join(TOOLS_DIR, "sample_namer.py")
    spec = importlib.util.spec_from_file_location("sample_namer", path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)  # needs tkinter, as the sibling namer does
    return module


try:
    namer = _load_namer()
except Exception as exc:  # pragma: no cover - environment problem, not a code path
    print("error: cannot import tools/sample_namer.py: %s" % exc, file=sys.stderr)
    raise SystemExit(1)


# --------------------------------------------------------------------------------------------------
# The manifest. This is the store: it is read once, written atomically, and only `name` may change.
# --------------------------------------------------------------------------------------------------
class ManifestError(RuntimeError):
    pass


class Manifest:
    def __init__(self, path: str) -> None:
        self.path = path
        if not os.path.exists(path):
            raise ManifestError("no such manifest: %s\n"
                                "  regenerate it with: python tools/make_ff6_sample_library.py" % path)
        with open(path, "r", encoding="utf-8") as fh:
            self.text = fh.read()
        try:
            self.data = json.loads(self.text)
        except ValueError as exc:
            raise ManifestError("%s is not valid JSON: %s" % (path, exc))
        rows = self.data.get("samples") if isinstance(self.data, dict) else None
        if not isinstance(rows, list) or not rows:
            raise ManifestError("%s has no `samples` list" % path)
        self.rows_by_index: dict[int, dict] = {}
        for row in rows:
            if not isinstance(row, dict):
                raise ManifestError("a sample row is not an object")
            try:
                index = int(row["index"])
            except (KeyError, TypeError, ValueError):
                raise ManifestError("a sample row has no usable `index`")
            key = row.get("key")
            if key != KEY_FORMAT % index:
                raise ManifestError("row %d has key %r, expected %r -- `key` is the stable identity "
                                    "and is never rewritten" % (index, key, KEY_FORMAT % index))
            if index in self.rows_by_index:
                raise ManifestError("duplicate index %d in %s" % (index, path))
            if not isinstance(row.get("name", ""), str):
                raise ManifestError("row %d has a non-string `name`" % index)
            if not isinstance(row.get("tags", []), list):
                raise ManifestError("row %d has a non-list `tags`" % index)
            wav = str(row.get("wav", ""))
            if os.path.splitext(os.path.basename(wav))[0] != "%03d" % index:
                raise ManifestError("row %d points at %r, which is not %03d.wav" % (index, wav, index))
            self.rows_by_index[index] = row
        self.fingerprint = self._fingerprint()

    # Everything except `name`/`tags`: if a write ever changes another field, this catches it.
    def _fingerprint(self) -> str:
        clone = copy.deepcopy(self.data)
        for row in clone.get("samples", []):
            row["name"] = ""
            row["tags"] = []
        return hashlib.sha1(json.dumps(clone, sort_keys=True, ensure_ascii=False).encode("utf-8")).hexdigest()

    def names(self) -> dict[int, str]:
        return {i: r.get("name", "").strip() for i, r in self.rows_by_index.items()}

    def set_name(self, index: int, name: str) -> None:
        self.rows_by_index[index]["name"] = name.strip()

    def serialize(self) -> str:
        """The manifest's own shape: 1-space indent, key order as loaded, one trailing newline."""
        return json.dumps(self.data, indent=1) + "\n"

    def round_trips(self) -> bool:
        return self.serialize() == self.text

    def save(self) -> None:
        if self._fingerprint() != self.fingerprint:
            raise ManifestError("refusing to write %s: a field other than `name`/`tags` changed" % self.path)
        tmp = self.path + ".tmp"
        with open(tmp, "w", encoding="utf-8", newline="\n") as fh:
            fh.write(self.serialize())
        os.replace(tmp, self.path)          # atomic: a crash leaves the old manifest intact


# --------------------------------------------------------------------------------------------------
# The namer's storage: sample_namer.Sampler, pointed at the manifest.
# --------------------------------------------------------------------------------------------------
class Ff6Sampler(namer.Sampler):
    """sample_namer's Sampler with the manifest as the store and no GM/bank/drum writes at all."""

    def __init__(self, folder, names_path=None, candidates_path=None, instruments_path=None):
        self.manifest = Manifest(names_path or MANIFEST)
        # instruments_path is pointed at a name that does not exist on purpose: even the inherited
        # save() could then never write an instruments.json beside the FF6 bank.
        super().__init__(folder, self.manifest.path, candidates_path,
                         os.path.join(folder, "_no_instruments.json"))

    def load(self) -> None:
        super().load()
        # sample_namer fills `rows` from a manifest.tsv, which the audition folder here does not have.
        # The row facts come from the manifest instead, so the waveform draws its LOOP marker where
        # the sample really loops (spuLoop is read as BRR bytes and converted to PCM frames by the UI).
        for index, row in self.manifest.rows_by_index.items():
            self.rows[index] = {
                "unityKey": "--",
                "fineCents": "--",
                "spuStart": str(row.get("romAddressHex", "")),
                "spuLoop": str(row.get("loopOffsetBytes", 0)) if row.get("hasLoop") else "",
                "adsr": "",
            }

    @staticmethod
    def _read_names(path: str) -> dict[str, str]:
        """A manifest ({"samples": [...]}) or, for an older folder-local names.json, the flat shape."""
        try:
            with open(path, "r", encoding="utf-8") as fh:
                data = json.load(fh)
        except (OSError, ValueError):
            return {}
        if isinstance(data, dict) and isinstance(data.get("samples"), list):
            out: dict[str, str] = {}
            for row in data["samples"]:
                if not isinstance(row, dict):
                    continue
                name = row.get("name")
                if isinstance(name, str) and name.strip():
                    out[str(int(row["index"]))] = name.strip()
            return out
        return namer.Sampler._read_names(path)

    @staticmethod
    def guess_gm(_name: str) -> tuple[int, bool]:
        """FF6 gets no GM guess: the manifest has no gm field and none may be written."""
        return -1, False

    def set_entry(self, position: int, name: str, gm_patch: int = -1, is_drum: bool = False) -> None:
        """The window's GM/drum widgets are ignored. A name is the only thing that can be saved."""
        self.set_name(position, name)

    def save(self) -> None:
        for key, name in self.names.items():
            try:
                index = int(key)
            except (TypeError, ValueError):
                continue
            if index in self.manifest.rows_by_index:
                self.manifest.set_name(index, name)
        self.manifest.save()

    def first_unnamed(self) -> int:
        """Where a re-run resumes: the first row with no name, else the top of the list."""
        for position in range(len(self.wavs)):
            if not self.name_of(position).strip():
                return position
        return 0

    def row_of(self, position: int) -> dict | None:
        return self.manifest.rows_by_index.get(self.index_of_wav(self.wavs[position])) if self.wavs else None


def _walk(widget):
    yield widget
    for child in widget.winfo_children():
        yield from _walk(child)


class Ff6App(namer.App):
    """sample_namer's window, trimmed to what FF6 has: a name, a loop marker, and nothing to classify."""

    def __init__(self, root, folder, manifest_path, candidates_path=None):
        # App.__init__ and App.open_folder both build `Sampler` from the namer module's global, so the
        # manifest-backed one has to be installed before super().__init__ runs, in every entry point.
        namer.Sampler = Ff6Sampler
        super().__init__(root, folder, manifest_path, candidates_path)
        self.root.title("FF6 sample namer -- FF6SNES/sample_library.json")
        self._trim_ui()
        self._show(self.sampler.first_unnamed())     # resume at the first unnamed sample

    def _trim_ui(self) -> None:
        try:
            self.gm_combo.master.pack_forget()       # the whole "General MIDI Patch" column
        except Exception:
            pass
        for widget in _walk(self.root):
            try:
                text = str(widget.cget("text"))
            except Exception:
                continue
            low = text.lower()
            if "general midi patch" in low or "is drum" in low:
                widget.pack_forget()
            elif low.startswith("probables"):
                if self.sampler.candidates_path:
                    widget.config(text="FF7 guesses -- unverified, press A -> B")
                else:
                    widget.pack_forget()

    def _show(self, position: int) -> None:
        super()._show(position)
        row = self.sampler.row_of(position)
        if not row:
            return
        if row.get("hasLoop"):
            loop = "loop at byte %d of %d" % (row.get("loopOffsetBytes", 0), row.get("lengthBytes", 0))
        else:
            loop = "no loop"
        self.info.config(text="%s   ROM %s   %d bytes   %d PCM frames\n%s\n%s"
                              % (row.get("key"), row.get("romAddressHex"), row.get("lengthBytes", 0),
                                 row.get("pcmSamples", 0), loop, row.get("wav", "")))


# --------------------------------------------------------------------------------------------------
# Pre-naming: the samples that are byte-identical to one the user already named in FF5.
# The join is on CONTENT -- sha1 / contentHash -- never on a slot number or an index.
# --------------------------------------------------------------------------------------------------
def _sha1(data: bytes) -> str:
    return hashlib.sha1(data).hexdigest()


def _leading_silent_blocks(data: bytes) -> int:
    count = 0
    while (count + 1) * 9 <= len(data) and data[count * 9:count * 9 + 9] in SILENT_BLOCKS:
        count += 1
    return count


def _row_stream(manifest: Manifest, row: dict) -> bytes:
    """The row's BRR bytes, verified against the sha1 the manifest recorded for it."""
    brr = os.path.join(REPO_ROOT, str(row.get("brr", "")))
    if os.path.exists(brr):
        with open(brr, "rb") as fh:
            data = fh.read()
    else:
        rom_path = os.path.join(REPO_ROOT, "FF6SNES", str(manifest.data.get("rom", {}).get("file", "")))
        if not os.path.exists(rom_path):
            raise ManifestError("neither %s nor the ROM %s exists, so row %d cannot be hashed"
                                % (brr, rom_path, row["index"]))
        with open(rom_path, "rb") as fh:
            rom = fh.read()
        data = rom[row["romAddress"]:row["romAddress"] + row["lengthBytes"]]
    if _sha1(data) != row.get("sha1"):
        raise ManifestError("row %d: the bytes read back do not match the recorded sha1" % row["index"])
    if _leading_silent_blocks(data) != int(row.get("leadingSilentBlocks", 0)):
        raise ManifestError("row %d: leading silent blocks disagree with the manifest" % row["index"])
    return data


class Ff5Sample:
    """One of FF5's 40 named samples, as its own files assert it."""

    def __init__(self, id_: int, name: str, content_hash: str, length: int, payload_hash: str | None):
        self.id = id_
        self.name = name
        self.content_hash = content_hash      # sha1(full stream)[:8], verified for all 40
        self.length = length
        self.payload_hash = payload_hash      # sha1(stream minus its leading silent blocks)[:8]


def _ff5_named() -> tuple[list[Ff5Sample], dict]:
    """FF5's named bank samples, each hash VERIFIED against the bytes in FF5's own ROM.

    WHICH FF5 FILE IS AUTHORITATIVE, AND WHY IT MATTERS. FF5SNES has two hash columns and they do NOT
    agree: `instruments.json`'s `contentHash` is sha1(ROM slice at its own romAddress, lengthBytes)[:8]
    for 40/40 of the named ids (measured here, every run), while `sample_library.json`'s `contentHash`
    agrees with that slice for only 15/40 -- it is not a hash of the bytes at the romAddress it records.
    So the JOIN uses instruments.json (self-consistent), the NAME comes from names.json (the FF5 namer's
    own file), and sample_library.json is used only as a cross-check on the columns it does agree on
    (name, romAddress, lengthBytes). Joining on the library's contentHash column would silently match the
    wrong samples.
    """
    with open(FF5_INSTRUMENTS, "r", encoding="utf-8") as fh:
        instruments = json.load(fh)
    with open(FF5_NAMES, "r", encoding="utf-8") as fh:
        names = json.load(fh)
    library = {}
    if os.path.exists(FF5_LIBRARY):
        with open(FF5_LIBRARY, "r", encoding="utf-8") as fh:
            for row in json.load(fh).get("samples", []):
                library[int(row["index"])] = row
    rom = None
    if os.path.exists(FF5_ROM):
        with open(FF5_ROM, "rb") as fh:
            rom = fh.read()
    out: list[Ff5Sample] = []
    stats = {"named": 0, "verified": 0, "library_hash_agrees": 0, "library_rows": 0}
    for key, entry in sorted(instruments.items(), key=lambda kv: int(kv[0])):
        if not isinstance(entry, dict) or not entry.get("contentHash"):
            continue
        index = int(key)
        name = str(names.get(key, entry.get("name", "")) or "").strip()
        if not name:
            continue
        lib = library.get(index)
        if lib is not None:
            stats["library_rows"] += 1
            if (lib.get("name") != name or int(lib.get("romAddress", -1)) != int(entry["romAddress"])
                    or int(lib.get("lengthBytes", -1)) != int(entry["lengthBytes"])):
                raise ManifestError("FF5 sources disagree on id %d: instruments.json/names.json say %r at "
                                    "%d/%d bytes, sample_library.json says %r at %s/%s"
                                    % (index, name, entry["romAddress"], entry["lengthBytes"],
                                       lib.get("name"), lib.get("romAddress"), lib.get("lengthBytes")))
        payload = None
        if rom is not None:
            off, length = int(entry["romAddress"]), int(entry["lengthBytes"])
            stream = rom[off:off + length]
            if _sha1(stream)[:8] != entry["contentHash"]:
                raise ManifestError("FF5 id %d: sha1 of the ROM slice at %d does not equal the recorded "
                                    "contentHash %s" % (index, off, entry["contentHash"]))
            stats["verified"] += 1
            payload = _sha1(stream[_leading_silent_blocks(stream) * 9:])[:8]
            if lib is not None and lib.get("contentHash") == _sha1(stream)[:8]:
                stats["library_hash_agrees"] += 1
        out.append(Ff5Sample(index, name, entry["contentHash"], int(entry["lengthBytes"]), payload))
    stats["named"] = len(out)
    return out, stats


def ff5_prenames(manifest: Manifest) -> tuple[list[dict], list[dict], dict]:
    """([match...], [ambiguous...], source stats) -- joined on sha1/contentHash, in BOTH conventions.

    Case A: identical streams (same sha1, same length) -- the records agree byte for byte.
    Case B: the FF6 record carries N extra leading SILENT blocks and the rest is the FF5 stream
            byte for byte (sha1 of the payload equals FF5's full contentHash).
    Case C: the reverse -- FF5's record carries the extra silent block. Needs the FF5 ROM to strip it,
            and is reported as unchecked when that ROM is not present.
    """
    by_full = {}
    by_payload = {}
    ff5_samples, stats = _ff5_named()
    for sample in ff5_samples:
        by_full.setdefault(sample.content_hash, []).append(sample)
        if sample.payload_hash:
            by_payload.setdefault(sample.payload_hash, []).append(sample)

    matches: list[dict] = []
    ambiguous: list[dict] = []
    for index in sorted(manifest.rows_by_index):
        row = manifest.rows_by_index[index]
        stream = _row_stream(manifest, row)
        lead = int(row.get("leadingSilentBlocks", 0))
        payload = stream[lead * 9:]
        found: list[tuple[str, Ff5Sample, str]] = []
        for sample in by_full.get(row["sha1"][:8], []):
            if sample.length == row["lengthBytes"]:
                found.append(("identical", sample, "sha1 %s == FF5 contentHash, %d bytes both"
                              % (row["sha1"][:16], sample.length)))
        if lead:
            for sample in by_full.get(_sha1(payload)[:8], []):
                if sample.length == len(payload):
                    found.append(("payload", sample,
                                  "sha1(payload) %s == FF5 contentHash, %d bytes both; the FF6 record "
                                  "carries %d extra leading silent block(s)"
                                  % (_sha1(payload)[:16], sample.length, lead)))
        for sample in by_payload.get(row["sha1"][:8], []):
            if sample.length == row["lengthBytes"]:
                found.append(("payload-ff5", sample,
                              "sha1 %s == FF5 contentHash of the FF5 payload; the FF5 record carries "
                              "the extra leading silent block(s)" % row["sha1"][:16]))
        names = {f[1].name for f in found}
        if len(names) > 1:
            ambiguous.append({"index": index, "key": row["key"], "sha1": row["sha1"],
                              "names": sorted(names)})
            continue
        if found:
            tier, sample, detail = found[0]
            matches.append({"index": index, "key": row["key"], "name": sample.name,
                            "ff5_id": sample.id, "sha1": row["sha1"], "tier": tier, "detail": detail,
                            "row_name": row.get("name", "").strip()})
    return matches, ambiguous, stats


# --------------------------------------------------------------------------------------------------
# Modes
# --------------------------------------------------------------------------------------------------
def prefill(manifest: Manifest) -> int:
    """Write the byte-identical FF5 names. Idempotent, and a name you typed is never overwritten."""
    matches, ambiguous, stats = ff5_prenames(manifest)
    written, kept, already = [], [], []
    for match in matches:
        row = manifest.rows_by_index[match["index"]]
        current = row.get("name", "").strip()
        if current == match["name"]:
            already.append(match)
        elif current:
            kept.append(match)                     # your name wins; FF5 is only a suggestion
        else:
            manifest.set_name(match["index"], match["name"])
            written.append(match)
    manifest.save()
    for match in written:
        print("  %-14s <- %-10s  %s" % (match["key"], match["name"], match["detail"]))
    for match in already:
        print("  %-14s    already %r" % (match["key"], match["name"]))
    for match in kept:
        print("  %-14s    kept yours %r (FF5 says %r)" % (match["key"], match["row_name"], match["name"]))
    for item in ambiguous:
        print("  %-14s    AMBIGUOUS, left empty: %s (sha1 %s)"
              % (item["key"], " / ".join(item["names"]), item["sha1"][:16]))
    empty = sum(1 for r in manifest.rows_by_index.values() if not r.get("name", "").strip())
    print()
    print("%d written, %d already matched, %d kept from your own pass, %d ambiguous, %d of %d left to name"
          % (len(written), len(already), len(kept), len(ambiguous), empty, len(manifest.rows_by_index)))
    return 0


def report(manifest: Manifest) -> int:
    matches, ambiguous, stats = ff5_prenames(manifest)
    names = manifest.names()
    named = sorted(i for i, n in names.items() if n.strip())
    empty = sorted(i for i, n in names.items() if not n.strip())
    print("FF6SNES/sample_library.json -- %d rows, %d named, %d still empty"
          % (len(names), len(named), len(empty)))
    print("  manifest shape round-trips byte for byte: %s" % ("yes" if manifest.round_trips() else "NO"))
    print("  FF5 join sources: %d named ids, each contentHash re-verified against the FF5 ROM: %d/%d"
          % (stats["named"], stats["verified"], stats["named"]))
    print("  CAUTION, measured: FF5SNES/sample_library.json's own contentHash column is NOT a hash of the")
    print("  bytes at the romAddress it records -- it agrees for %d of its %d named rows -- so the join"
          % (stats["library_hash_agrees"], stats["library_rows"]))
    print("  uses FF5SNES/instruments.json (agrees 40/40) and cross-checks the library on name, romAddress")
    print("  and lengthBytes, which do agree. (FF6SNES/sample_library.json's own two 'identical to an FF5")
    print("  entry' claims hold: both hashes agree there for FF5 ids 13 and 7.)")
    print()
    print("BYTE-IDENTICAL TO A NAME YOU ALREADY SET IN FF5 -- joined on sha1/contentHash, never on a slot")
    from_bytes = [m for m in matches if m["tier"] == "identical"]
    from_payload = [m for m in matches if m["tier"] != "identical"]
    print("  identical streams, %d:" % len(from_bytes))
    for match in from_bytes:
        print("    %-14s <- FF5 id %-3d %-10s  %s" % (match["key"], match["ff5_id"], match["name"], match["detail"]))
    print("  same payload, the record's leading silent block differs, %d:" % len(from_payload))
    for match in from_payload:
        print("    %-14s <- FF5 id %-3d %-10s  %s" % (match["key"], match["ff5_id"], match["name"], match["detail"]))
    if ambiguous:
        print("  AMBIGUOUS -- two FF5 names share the content, left empty on purpose:")
        for item in ambiguous:
            print("    %-14s %s (sha1 %s)" % (item["key"], " / ".join(item["names"]), item["sha1"]))
    print()
    print("FF7 -- no content join exists: FF7PSF/instruments.json carries no hash at all (name, gm_patch,")
    print("  gm_bank, is_drum only), and FF7 stores PlayStation SPU ADPCM while FF6 stores SNES BRR, so no")
    print("  two byte streams can be identical. The recorded acoustic check (scratch/ff6/samples/")
    print("  match_acoustic.txt, match_waveform.txt) recovered the matching FF7 name for only 1 of the 10")
    print("  FF6 rows whose identity is PROVEN by sha1 against FF5 (FF6 055 maracas -> FF7 'maracas'), and")
    print("  its scores cannot separate identity from similarity: best 0.969 for FF6 032 -> 'Abass', while")
    print("  same-codec proven pairs score ~1.000 and unrelated pairs also score 0.5-0.95. Not evidence, so")
    print("  nothing is pre-named from FF7. The pair worth auditioning first is snes_srcn_32 against FF7")
    print("  'Abass' (first in BOTH probes: scratch/ff6/samples/wav/032.wav vs scratch/ff6/samples/ff7/056.wav).")
    print()
    print("STILL TO NAME (%d): %s" % (len(empty), ", ".join(manifest.rows_by_index[i]["key"] for i in empty)))
    return 0


def selftest() -> int:
    """Build the window and prove the store behaves -- without touching the real manifest."""
    import tempfile
    import tkinter as tk

    failures = 0

    def check(ok, label, detail=""):
        nonlocal failures
        print("  %s  %s%s" % ("ok  " if ok else "FAIL", label, "   " + detail if detail else ""))
        if not ok:
            failures += 1

    print("FF6 namer selftest")
    manifest = Manifest(MANIFEST)
    print("\n[1] the manifest as the store")
    check(manifest.round_trips(), "serialising it unchanged reproduces the file byte for byte")
    check(len(manifest.rows_by_index) == 71, "71 rows", "found %d" % len(manifest.rows_by_index))
    check(all(r["key"] == KEY_FORMAT % i for i, r in manifest.rows_by_index.items()),
          "every row's key is snes_srcn_NN for its index")
    check(all(i == int(os.path.splitext(os.path.basename(r["wav"]))[0])
              for i, r in manifest.rows_by_index.items()), "every row's wav is <index>.wav")

    print("\n[2] a name survives every entry, and a re-run resumes")
    # The expectations below must not depend on how many names the user has already typed, so the
    # persistence test runs on a copy whose names are blanked, and the resume test runs on the real
    # state (whatever it is) and only asserts the documented rule.
    blanked = copy.deepcopy(manifest.data)
    for row in blanked["samples"]:
        row["name"] = ""
    with tempfile.TemporaryDirectory() as tmp:
        copy_path = os.path.join(tmp, "sample_library.json")
        with open(copy_path, "w", encoding="utf-8", newline="\n") as fh:
            fh.write(json.dumps(blanked, indent=1) + "\n")
        sampler = Ff6Sampler(WAV_DIR, copy_path)
        check(len(sampler.wavs) == 71, "the window would list 71 samples", "found %d" % len(sampler.wavs))
        first = sampler.first_unnamed()
        check(first == 0, "a manifest with no names resumes at position 0", "position %d" % first)
        sampler.set_name(0, "first-name")                       # saves immediately
        on_disk = Manifest(copy_path)
        check(on_disk.rows_by_index[1]["name"] == "first-name",
              "name 1 is on disk right after one entry")
        sampler.set_name(1, "second-name")
        on_disk = Manifest(copy_path)
        check(on_disk.rows_by_index[1]["name"] == "first-name"
              and on_disk.rows_by_index[2]["name"] == "second-name",
              "the second entry did not lose the first")
        again = Ff6Sampler(WAV_DIR, copy_path)
        check(again.name_of(0) == "first-name" and again.name_of(1) == "second-name",
              "a re-run reads them back")
        check(again.first_unnamed() == 2, "a re-run resumes at the first unnamed sample",
              "position %d" % again.first_unnamed())
        check(Manifest(copy_path).fingerprint == manifest.fingerprint,
              "nothing but `name` changed")
        check(not any("gm_patch" in r or "gm_bank" in r or "drum_note" in r
                      for r in Manifest(copy_path).rows_by_index.values()),
              "no gm/bank/drum field was added to any row")
        check(all(r.get("tags") == [] for r in Manifest(copy_path).rows_by_index.values()),
              "every row's tags is still empty")
        check(not os.path.exists(os.path.join(WAV_DIR, "_no_instruments.json")),
              "no instruments.json was written beside the WAVs")

        # ... and on the manifest as it actually is right now, typed names and all.
        real_path = os.path.join(tmp, "real.json")
        with open(real_path, "w", encoding="utf-8", newline="\n") as fh:
            fh.write(manifest.text)
        expected = next((i for i, r in enumerate(manifest.rows_by_index.values())
                         if not r.get("name", "").strip()), 0)
        real_sampler = Ff6Sampler(WAV_DIR, real_path)
        check(real_sampler.first_unnamed() == expected,
              "the real manifest resumes at its first unnamed row",
              "position %d of 71, %d named" % (real_sampler.first_unnamed(), real_sampler.named_count))

    print("\n[3] the window builds on this manifest")
    root = tk.Tk()
    app = Ff6App(root, WAV_DIR, MANIFEST)
    root.update_idletasks()
    app.draw_waveform()
    peak = max((max(abs(low), abs(high)) for low, high, _r in app.wave_data), default=None)
    check(len(app.sampler.wavs) == 71, "71 samples listed")
    check(app.sampler.manifest.path == MANIFEST, "the store is the manifest", app.sampler.manifest.path)
    check(app.position == app.sampler.first_unnamed(),
          "the window opened on the first unnamed sample", "position %d" % app.position)
    check(peak is not None and peak > 0.0, "the waveform drew a non-zero peak", "peak %s" % peak)
    check(app.sampler.guess_gm("kick") == (-1, False), "no GM guess is made for a name")
    check(app.sampler.candidates_path is None or os.path.exists(app.sampler.candidates_path),
          "any candidate list it points at exists")
    print("        %d/%d named, store %s" % (app.sampler.named_count, len(app.sampler.wavs),
                                             app.sampler.manifest.path))
    root.destroy()

    print()
    print("%d check(s) failed" % failures if failures else "all checks passed")
    return 1 if failures else 0


def main(argv: list[str]) -> int:
    args = [a for a in argv[1:]]
    if "--selftest" in args:
        return selftest()
    if "--report" in args:
        return report(Manifest(MANIFEST))
    if "--prefill" in args:
        print("pre-naming the samples that are byte-identical to FF5 names (join on sha1/contentHash)")
        return prefill(Manifest(MANIFEST))

    if not os.path.isdir(WAV_DIR):
        print("error: no audition WAVs in %s\n"
              "  regenerate them with: python tools/make_ff6_sample_library.py" % WAV_DIR, file=sys.stderr)
        return 1
    namer.Sampler = Ff6Sampler                      # so "Open folder" builds the manifest-backed one too
    candidates = os.path.join(REPO_ROOT, "scratch", "ff6", "samples", "ff7_candidates.json")
    import tkinter as tk
    root = tk.Tk()
    app = Ff6App(root, WAV_DIR, MANIFEST, candidates if os.path.exists(candidates) else None)
    print("%d / %d named -- every entry is written to %s straight away"
          % (app.sampler.named_count, len(app.sampler.wavs), MANIFEST))
    root.mainloop()
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv))
