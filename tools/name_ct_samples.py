#!/usr/bin/env python3
"""Name Chrono Trigger's 87 samples. Every name lands in library/banks/ct.sample_library.json.

WHICH SCRIPT THIS IS A COPY OF, AND WHAT CHANGED. It is `tools/name_ff6_samples.py` (the window the FF6
bank was named in), copied for CT after the V4-CT driver work: the same `tools/sample_namer.py` window --
one audition WAV at a time, the GM patch column, the drum flag, the GM Bank and Drum NOTE boxes, a save
after EVERY entry, and a resume on the first still-unnamed row -- with only the storage and the source
lookups changed:

    tools/name_ff6_samples.py                     tools/name_ct_samples.py
    names keyed by `snes_srcn_NN`                 names keyed by `ct_sample_NN`
    writes library/banks/ff6.sample_library.json            writes library/banks/ct.sample_library.json
    prefills byte-identical FF5 names             prefills byte-identical FF6 names (content join)
    classify: FF6's own keyword table             no classify (the CT palette is unknown; you name it)

THE MANIFEST COMES FROM `tools/make_ct_sample_library.py`: 62 samples from the CT cartridge's packed BRR
record bank plus 25 samples only the snapshots load (resident SFX), one row per distinct BRR stream, with
audition WAVs in `scratch/ct/samples/wav/`. A row's identity is its `sha256`, which is also how the app
finds the row for a sample it has loaded -- so a name typed here shows up on the CT `.spc` bank rows.

WHAT YOU CAN FILL IN PER SAMPLE (same columns as FF6; FF5 and FF7 use the same vocabulary)
    name        the sample's name
    gm_patch    GM program 0..127, or 128 = this project's "percussion, unspecified" marker, or -1
    gm_bank     the GM bank (FF5, FF6 and FF7 all use 0)
    is_drum     the "Is Drum / Percussion Hit" flag
    drum_note   the GM percussion note (35..81) of a kit piece -- FF7's own `drum_note` column
A row you have not filled in stays at the neutral default (-1 / 0 / false / -1).

USAGE
    python tools/name_ct_samples.py                  # the namer window (this is the one you run)
    python tools/name_ct_samples.py --report         # naming state + the FF6 content-match evidence
    python tools/name_ct_samples.py --prefill        # write byte-identical FF6 names, then stop
    python tools/name_ct_samples.py --selftest       # check the store and the window, no live session

    Names persist after every entry: every commit rewrites the manifest atomically (temp file +
    os.replace), so a crash cannot lose a name or corrupt the JSON. A re-run RESUMES: the window opens on
    the first still-unnamed sample and shows "N / 87 named".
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

MANIFEST = os.path.join(REPO_ROOT, "library", "banks", "ct.sample_library.json")
WAV_DIR = os.path.join(REPO_ROOT, "scratch", "ct", "samples", "wav")
BRR_DIR = os.path.join(REPO_ROOT, "scratch", "ct", "samples", "brr")
FF6_MANIFEST = os.path.join(REPO_ROOT, "library", "banks", "ff6.sample_library.json")
FF5_LIBRARY = os.path.join(REPO_ROOT, "library", "banks", "ff5.sample_library.json")
KEY_FORMAT = "ct_sample_%02d"

# A BRR "silent block": 02 00*8 (shift 2, filter 0, no END, zero data) or 00 00*8. The CT manifest records
# how many of these each record starts with, because the FF6/FF5 content join compares whole streams.
SILENT_BLOCKS = (b"\x02" + b"\x00" * 8, b"\x00" * 9)

# The four metadata fields, on the manifest row in this order right after `tags`. Neutral default = not
# filled in: -1 for a patch or a note, bank 0, is_drum false.
METADATA_FIELDS = {"gm_patch": -1, "gm_bank": 0, "is_drum": False, "drum_note": -1}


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
# The manifest. This is the store: it is read once, written atomically, and only the user fields change.
# --------------------------------------------------------------------------------------------------
class ManifestError(RuntimeError):
    pass


class Manifest:
    def __init__(self, path: str) -> None:
        self.path = path
        if not os.path.exists(path):
            raise ManifestError("no such manifest: %s\n"
                                "  regenerate it with: python tools/make_ct_sample_library.py" % path)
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

    # Everything except `name`/`tags` and the four metadata fields: if a write ever changes another
    # field -- an address, a loop fact, a sha256 -- this catches it.
    def _fingerprint(self) -> str:
        clone = copy.deepcopy(self.data)
        for row in clone.get("samples", []):
            row["name"] = ""
            row["tags"] = []
            for field, default in METADATA_FIELDS.items():
                row[field] = default
        return hashlib.sha1(json.dumps(clone, sort_keys=True, ensure_ascii=False).encode("utf-8")).hexdigest()

    def names(self) -> dict[int, str]:
        return {i: r.get("name", "").strip() for i, r in self.rows_by_index.items()}

    def set_name(self, index: int, name: str) -> None:
        self.rows_by_index[index]["name"] = name.strip()

    def metadata(self, index: int) -> dict:
        row = self.rows_by_index[index]
        out = {}
        for field, default in METADATA_FIELDS.items():
            value = row.get(field, default)
            out[field] = value if isinstance(value, type(default)) else default
        return out

    def set_metadata(self, index: int, gm_patch: int, gm_bank: int, is_drum: bool,
                     drum_note: int) -> None:
        row = self.rows_by_index[index]
        values = {"gm_patch": int(gm_patch), "gm_bank": int(gm_bank),
                  "is_drum": bool(is_drum), "drum_note": int(drum_note)}
        if not all(field in row for field in METADATA_FIELDS):
            rebuilt = {}
            for field, value in row.items():
                rebuilt[field] = value
                if field == "tags":                      # keep the file's shape stable
                    rebuilt.update(values)
            row.clear()
            row.update(rebuilt)
        else:
            row.update(values)

    def serialize(self) -> str:
        """The manifest's own shape: 1-space indent, key order as loaded, one trailing newline."""
        return json.dumps(self.data, indent=1) + "\n"

    def round_trips(self) -> bool:
        return self.serialize() == self.text

    def save(self) -> None:
        if self._fingerprint() != self.fingerprint:
            raise ManifestError("refusing to write %s: a field other than `name`/`tags` and the four "
                                "metadata fields changed" % self.path)
        tmp = self.path + ".tmp"
        with open(tmp, "w", encoding="utf-8", newline="\n") as fh:
            fh.write(self.serialize())
        os.replace(tmp, self.path)          # atomic: a crash leaves the old manifest intact


# --------------------------------------------------------------------------------------------------
# The namer's storage: sample_namer.Sampler, pointed at the manifest.
# --------------------------------------------------------------------------------------------------
class CtSampler(namer.Sampler):
    """sample_namer's Sampler (the FF5 window's model) storing into the manifest's row per `key`."""

    def __init__(self, folder, names_path=None, candidates_path=None, instruments_path=None):
        self.manifest = Manifest(names_path or MANIFEST)
        super().__init__(folder, self.manifest.path, candidates_path,
                         os.path.join(folder, "_no_instruments.json"))

    def load(self) -> None:
        super().load()
        # sample_namer fills `rows` from a manifest.tsv, which the audition folder here does not have.
        # The row facts come from the manifest instead, so the waveform draws its LOOP marker where the
        # sample really loops and the metadata boxes show what is stored.
        self.gm_banks: dict[str, int] = getattr(self, "gm_banks", {})
        self.drum_notes: dict[str, int] = getattr(self, "drum_notes", {})
        neutral = (-1, 0, False, -1)
        for index, row in self.manifest.rows_by_index.items():
            key = str(index)
            meta = self.manifest.metadata(index)
            self.gm_banks[key] = int(meta["gm_bank"])
            self.drum_notes[key] = int(meta["drum_note"])
            if (meta["gm_patch"], meta["gm_bank"], meta["is_drum"], meta["drum_note"]) != neutral:
                self.gm_patches[key] = int(meta["gm_patch"])
                if meta["is_drum"]:
                    self.is_drums[key] = True
                else:
                    self.is_drums.pop(key, None)
            self.rows[index] = {
                "unityKey": "--",
                "fineCents": "--",
                "spuStart": str(row.get("romAddressHex") or row.get("spcOrigin", {}).get("aram", "")),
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

    def metadata_of(self, position: int) -> dict:
        return self.manifest.metadata(self.index_of_wav(self.wavs[position]))

    def set_entry(self, position: int, name: str, gm_patch: int = -1, gm_bank: int = 0,
                  is_drum: bool = False, drum_note: int = -1) -> None:
        """One commit: the name AND the four metadata fields, saved straight away."""
        index = self.index_of_wav(self.wavs[position])
        key = str(index)
        self.names[key] = name.strip()
        self.gm_patches[key] = int(gm_patch)
        self.gm_banks[key] = int(gm_bank)
        self.is_drums[key] = bool(is_drum)
        self.drum_notes[key] = int(drum_note)
        self.save()

    def save(self) -> None:
        for key, name in self.names.items():
            try:
                index = int(key)
            except (TypeError, ValueError):
                continue
            if index not in self.manifest.rows_by_index:
                continue
            self.manifest.set_name(index, name)
            self.manifest.set_metadata(index,
                                       gm_patch=self.gm_patches.get(key, -1),
                                       gm_bank=self.gm_banks.get(key, 0),
                                       is_drum=self.is_drums.get(key, False),
                                       drum_note=self.drum_notes.get(key, -1))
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


class CtApp(namer.App):
    """sample_namer's FF5-style window: name, GM patch, GM bank, drum note, drum flag, loop marker."""

    def __init__(self, root, folder, manifest_path, candidates_path=None):
        # App.__init__ and App.open_folder both build `Sampler` from the namer module's global, so the
        # manifest-backed one has to be installed before super().__init__ runs, in every entry point.
        namer.Sampler = CtSampler
        super().__init__(root, folder, manifest_path, candidates_path)
        self.root.title("Chrono Trigger sample namer -- library/banks/ct.sample_library.json")
        self._add_metadata_widgets()
        self._trim_ui()
        self.root.update_idletasks()
        want_w = min(self.root.winfo_reqwidth(), self.root.winfo_screenwidth() - 80)
        want_h = min(self.root.winfo_reqheight(), self.root.winfo_screenheight() - 80)
        self.root.geometry("%dx%d" % (want_w, want_h))
        self._show(self.sampler.first_unnamed())     # resume at the first unnamed sample

    def _add_metadata_widgets(self) -> None:
        """The FF5 window has the GM patch column and the drum flag; CT adds the bank and the kit note."""
        import tkinter as tk
        from tkinter import ttk
        col = ttk.Frame(self.gm_combo.master.master)          # the row that holds the Name + GM columns
        col.pack(side="left", padx=(10, 0), anchor="n")
        ttk.Label(col, text="GM Bank", font=("Segoe UI", 10)).pack(anchor="w")
        self.bank_spin = tk.Spinbox(col, from_=-1, to=127, width=6, font=("Segoe UI", 10))
        self.bank_spin.pack(anchor="w", pady=(2, 0))
        self.bank_spin.bind("<Return>", self._commit_and_next)
        col2 = ttk.Frame(self.gm_combo.master.master)
        col2.pack(side="left", padx=(10, 0), anchor="n")
        ttk.Label(col2, text="Drum NOTE (kit piece)", font=("Segoe UI", 10)).pack(anchor="w")
        self.drum_note_spin = tk.Spinbox(col2, from_=-1, to=127, width=6, font=("Segoe UI", 10))
        self.drum_note_spin.pack(anchor="w", pady=(2, 0))
        self.drum_note_spin.bind("<Return>", self._commit_and_next)

    def _trim_ui(self) -> None:
        # CT has no SoundFont matcher, so the "Probables" box would only ever say so.
        for widget in _walk(self.root):
            try:
                text = str(widget.cget("text"))
            except Exception:
                continue
            if text.lower().startswith("probables"):
                if self.sampler.candidates_path:
                    widget.config(text="FF7 guesses -- unverified, press A -> B")
                else:
                    widget.pack_forget()

    def _selected_bank(self) -> int:
        try:
            return int(self.bank_spin.get())
        except (TypeError, ValueError):
            return 0

    def _selected_drum_note(self) -> int:
        try:
            return int(self.drum_note_spin.get())
        except (TypeError, ValueError):
            return -1

    def _commit_and_next(self, _event: object = None) -> str:
        """sample_namer's commit, extended with the bank and the kit note. Saves, then jumps on."""
        if not self.sampler.wavs:
            return "break"
        self.sampler.set_entry(self.position, self.entry.get().strip(),
                               gm_patch=self._selected_gm(),
                               gm_bank=self._selected_bank(),
                               is_drum=self.is_drum_var.get(),
                               drum_note=self._selected_drum_note())
        self._refresh_list()
        self._show(self.sampler.next_unnamed(self.position))
        self._refresh_header()
        if self.autoplay.get():
            self.play_current()
        return "break"

    def _show(self, position: int) -> None:
        super()._show(position)
        meta = self.sampler.metadata_of(position)
        # App.__init__ calls _show(0) before this subclass has built the two extra boxes, so they are
        # optional here and synced on the next _show, which __init__ issues after building them.
        bank_spin = getattr(self, "bank_spin", None)
        note_spin = getattr(self, "drum_note_spin", None)
        if bank_spin is not None:
            bank_spin.delete(0, "end")
            bank_spin.insert(0, str(meta["gm_bank"]))
        if note_spin is not None:
            note_spin.delete(0, "end")
            note_spin.insert(0, str(meta["drum_note"]))
            note_spin.config(state="normal" if meta["is_drum"] else "readonly")
        row = self.sampler.row_of(position)
        if not row:
            return
        if row.get("hasLoop"):
            loop = "loop at byte %d of %d" % (row.get("loopOffsetBytes", 0), row.get("lengthBytes", 0))
        else:
            loop = "no loop"
        where = row.get("romAddressHex")
        if not where:
            origin = row.get("spcOrigin") or {}
            where = "snapshot %s @ %s" % (origin.get("file", "?"), origin.get("aram", "?"))
        self.info.config(text="%s   %s   %d bytes   %d PCM frames\n%s\n%s"
                              % (row.get("key"), where, row.get("lengthBytes", 0),
                                 row.get("pcmSamples", 0), loop, row.get("wav", "")))


# --------------------------------------------------------------------------------------------------
# Pre-naming: the samples that are byte-identical to one the user already named in FF6 (then FF5).
# The join is on CONTENT -- sha1 -- never on a slot number or an index.
# --------------------------------------------------------------------------------------------------
def _row_stream(manifest: Manifest, row: dict) -> bytes:
    """The row's BRR bytes, verified against the sha1 the manifest recorded for it."""
    brr = os.path.join(REPO_ROOT, str(row.get("brr", "")))
    if os.path.exists(brr):
        with open(brr, "rb") as fh:
            data = fh.read()
    else:
        return b""
    if hashlib.sha1(data).hexdigest() != row.get("sha1"):
        return b""
    return data


def _named_by_content(path: str) -> dict[str, dict]:
    """sha1 -> {name, metadata} from another game's manifest."""
    try:
        with open(path, "r", encoding="utf-8") as fh:
            data = json.load(fh)
    except (OSError, ValueError):
        return {}
    out = {}
    if not isinstance(data, dict) or not isinstance(data.get("samples"), list):
        return out
    for row in data["samples"]:
        if not isinstance(row, dict):
            continue
        sha1 = row.get("sha1")
        name = row.get("name")
        if not isinstance(sha1, str) or not sha1:
            continue
        if not isinstance(name, str) or not name.strip():
            continue
        meta = {field: row.get(field, default) for field, default in METADATA_FIELDS.items()}
        out[sha1] = {"name": name.strip(), "metadata": meta}
    return out


def prefill_candidates(manifest: Manifest) -> tuple[list[dict], dict]:
    """The rows whose content is byte-identical to a named FF6 (or FF5) sample."""
    ff6 = _named_by_content(FF6_MANIFEST)
    ff5 = _named_by_content(FF5_LIBRARY)
    candidates = []
    seen = set()
    for index, row in sorted(manifest.rows_by_index.items()):
        sha1 = row.get("sha1")
        if not sha1 or sha1 in seen:
            continue
        match = ff6.get(sha1) or ff5.get(sha1)
        if match is None:
            continue
        seen.add(sha1)
        candidates.append({"index": index, "key": row.get("key"), "name": match["name"],
                           "metadata": match["metadata"],
                           "source": "FF6" if sha1 in ff6 else "FF5"})
    evidence = {"ff6Named": len(ff6), "ff5Named": len(ff5), "matches": len(candidates)}
    return candidates, evidence


def prefill(manifest: Manifest) -> int:
    candidates, evidence = prefill_candidates(manifest)
    print("pre-naming the CT samples that are byte-identical to a named FF6/FF5 sample (content join)")
    print("  sources: %d named FF6 sample(s), %d named FF5 sample(s)"
          % (evidence["ff6Named"], evidence["ff5Named"]))
    for candidate in candidates:
        manifest.set_name(candidate["index"], candidate["name"])
        meta = candidate["metadata"]
        manifest.set_metadata(candidate["index"], meta["gm_patch"], meta["gm_bank"],
                              meta["is_drum"], meta["drum_note"])
    if candidates:
        manifest.save()
    print("  %d CT row(s) pre-named and saved" % len(candidates))
    for candidate in candidates[:20]:
        print("    %s <- %s %r" % (candidate["key"], candidate["source"], candidate["name"]))
    if len(candidates) > 20:
        print("    ... and %d more" % (len(candidates) - 20))
    return 0


# --------------------------------------------------------------------------------------------------
# Report
# --------------------------------------------------------------------------------------------------
def report(manifest: Manifest) -> int:
    named = sum(1 for row in manifest.rows_by_index.values() if str(row.get("name", "")).strip())
    total = len(manifest.rows_by_index)
    print("library/banks/ct.sample_library.json -- %d rows, %d named, %d still empty"
          % (total, named, total - named))
    data = manifest.data
    print("  format: %s" % data.get("format", "?"))
    print("  sources: %s" % data.get("counts", {}))
    candidates, evidence = prefill_candidates(manifest)
    print("  content join: %d named FF6 sample(s), %d named FF5 sample(s); %d CT row(s) match -- "
          "`--prefill` writes those names" % (evidence["ff6Named"], evidence["ff5Named"],
                                              evidence["matches"]))
    by_source = {}
    for row in manifest.rows_by_index.values():
        by_source[row.get("extraction", "?")] = by_source.get(row.get("extraction", "?"), 0) + 1
    print("  row sources: %s" % ", ".join("%s=%d" % kv for kv in sorted(by_source.items())))
    unnamed = [row["key"] for row in manifest.rows_by_index.values()
               if not str(row.get("name", "")).strip()]
    if unnamed:
        print("  first unnamed: %s" % ", ".join(unnamed[:8]))
    print("  every entry is written to %s straight away by the window" % manifest.path)
    return 0


# --------------------------------------------------------------------------------------------------
# Selftest
# --------------------------------------------------------------------------------------------------
def selftest() -> int:
    import tempfile
    failures = 0
    checks = 0

    def check(ok, what, detail=""):
        nonlocal failures, checks
        checks += 1
        suffix = ("  [%s]" % detail) if detail and not ok else ""
        print("  %s  %s%s" % ("PASS" if ok else "FAIL", what, suffix))
        if not ok:
            failures += 1

    print("name_ct_samples -- selftest")
    print("[1] the manifest")
    manifest = Manifest(MANIFEST)
    total = len(manifest.rows_by_index)
    check(total == 87, "87 sample rows", str(total))
    check(all(r.get("key") == KEY_FORMAT % r.get("index", 0)
              for r in manifest.rows_by_index.values()),
          "every row's key is ct_sample_NN for its index")
    rom_rows = [r for r in manifest.rows_by_index.values() if r.get("extraction") == "rom"]
    spc_rows = [r for r in manifest.rows_by_index.values() if r.get("extraction") == "spc"]
    check(len(rom_rows) == 62 and len(spc_rows) == 25,
          "62 cartridge rows + 25 snapshot-only rows", "%d + %d" % (len(rom_rows), len(spc_rows)))
    check(all(str(r.get("sha256", "")).strip() for r in manifest.rows_by_index.values()),
          "every row carries a sha256 (the app's content join)")
    check(all(os.path.exists(os.path.join(REPO_ROOT, str(r.get("wav", ""))))
              for r in manifest.rows_by_index.values()),
          "every row's audition WAV exists")
    stream = _row_stream(manifest, manifest.rows_by_index[1])
    check(bool(stream) and hashlib.sha1(stream).hexdigest() == manifest.rows_by_index[1]["sha1"],
          "row 1's BRR bytes match its recorded sha1")

    print("[2] a commit on a temporary copy")
    with tempfile.TemporaryDirectory() as tmp:
        copy_path = os.path.join(tmp, "manifest.json")
        with open(copy_path, "w", encoding="utf-8", newline="\n") as fh:
            fh.write(manifest.text)
        work = Manifest(copy_path)
        work.set_name(2, "  kick  ")
        work.set_metadata(2, gm_patch=35, gm_bank=0, is_drum=True, drum_note=35)
        work.save()
        after = Manifest(copy_path)
        check(after.rows_by_index[2]["name"] == "kick", "the trimmed name landed on row 2")
        check(after.metadata(2) == {"gm_patch": 35, "gm_bank": 0, "is_drum": True,
                                    "drum_note": 35},
              "the four metadata columns landed", str(after.metadata(2)))
        check(after.fingerprint == work.fingerprint,
              "no field other than the user's five changed")
        reopened = CtSampler(WAV_DIR, copy_path)
        check(reopened.metadata_of(1) == {"gm_patch": 35, "gm_bank": 0, "is_drum": True,
                                          "drum_note": 35},
              "a re-run reads the metadata back")

    print("[3] the window builds on this manifest")
    try:
        import tkinter as tk
        root = tk.Tk()
        root.withdraw()          # the check must not steal focus from a live naming session
        app = CtApp(root, WAV_DIR, MANIFEST)
        root.update_idletasks()
        app.draw_waveform()
        peak = max((max(abs(low), abs(high)) for low, high, _r in app.wave_data), default=None)
        check(len(app.sampler.wavs) == total, "all %d samples listed" % total)
        check(app.sampler.manifest.path == MANIFEST, "the store is the manifest")
        check(peak is not None and peak > 0.0, "the waveform drew a non-zero peak", "peak %s" % peak)
        check(hasattr(app, "bank_spin") and hasattr(app, "drum_note_spin"),
              "the GM Bank and Drum NOTE boxes are on the window")
        check(len(app.gm_combo.cget("values")) > 100,
              "the GM patch column is on the window, as in the FF5/FF6 namers")
        check(app.sampler.first_unnamed() == app.position,
              "the window opened on the first unnamed sample")
        root.destroy()
    except Exception as exc:  # pragma: no cover - a headless machine is not a failure of the store
        print("  SKIP  the window check: %s" % exc)

    print()
    print("%d check(s) failed" % failures if failures else "all checks passed")
    return 1 if failures else 0


def main(argv: list[str]) -> int:
    args = list(argv[1:])
    if "--selftest" in args:
        return selftest()
    if "--report" in args:
        return report(Manifest(MANIFEST))
    if "--prefill" in args:
        return prefill(Manifest(MANIFEST))

    if not os.path.isdir(WAV_DIR):
        print("error: no audition WAVs in %s\n"
              "  regenerate them with: python tools/make_ct_sample_library.py" % WAV_DIR,
              file=sys.stderr)
        return 1
    namer.Sampler = CtSampler                      # so "Open folder" builds the manifest-backed one too
    import tkinter as tk
    root = tk.Tk()
    app = CtApp(root, WAV_DIR, MANIFEST)
    print("%d / %d named -- every entry is written to %s straight away"
          % (app.sampler.named_count, len(app.sampler.wavs), MANIFEST))
    root.mainloop()
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv))

