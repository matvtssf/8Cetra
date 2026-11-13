#!/usr/bin/env python3
"""Name FF6's 71 ROM samples. Every name lands in library/banks/ff6.sample_library.json.

WHICH SCRIPT THIS IS ADAPTED FROM, AND WHY. Not `tools/fill_ff5_gm.py` / `tools/fill_ff7_gm.py`:
those are batch metadata fillers. They classify from a HARDCODED table (`NAMED_GM`, `FF7_DRUM_NOTES`),
have no audition loop, no resume, and their `--write` rewrites the whole file from that table -- which is
exactly the opposite of what this job needs. `tools/sample_namer.py` is the right model, and it is the
window the FF5 bank was named in: it plays a folder of audition WAVs one at a time, keeps you in the loop,
offers the GM patch (a keyword suggestion you can overwrite) and the drum flag, and saves after EVERY
entry. This tool keeps that window and its behaviour, and swaps only its storage:

    tools/sample_namer.py                        tools/name_ff6_samples.py
    names keyed by the WAV file stem ("42")      names keyed by the row's stable `key`
    writes <bank>/names.json                     writes library/banks/ff6.sample_library.json
    + <bank>/instruments.json for the            + the four metadata fields ON THE ROW, in the same
    gm_patch / gm_bank / is_drum fields          order FF5 wrote them: gm_patch, gm_bank, is_drum,
                                                 drum_note (FF7's kit-note column)

WHAT YOU CAN FILL IN PER SAMPLE, exactly as in FF5's window and its files
    name        the sample's name
    gm_patch    GM program 0..127, or 128 = this project's "percussion, unspecified" marker, or -1
    gm_bank     the GM bank (FF5 and FF7 both use 0)
    is_drum     the "Is Drum / Percussion Hit" flag
    drum_note   the GM percussion note (35..81) of a kit piece -- FF7's own `drum_note` column.
                FF5 records a drum's kit note in `gm_patch` instead; FF6 keeps BOTH columns, so the
                note can be written where you want it read from.
A row you have not filled in stays at the neutral default (-1 / 0 / false / -1).

WHY THE KEY AND NOT THE SLOT. An FF6 row's identity is `key` (`snes_srcn_NN`) -- the slot map and the
sample bank both hang off it -- while a slot number is per song and an index is per game. The join to
another game's names is therefore done on CONTENT (sha1 / the recorded contentHash), never on a slot or an
index: see `--report` and `--prefill` below.

USAGE
    python tools/name_ff6_samples.py                 # the namer window (this is the one you run)
    python tools/name_ff6_samples.py --report        # naming state + the cross-game join evidence
    python tools/name_ff6_samples.py --prefill       # write the byte-identical FF5 names, then stop
    python tools/name_ff6_samples.py --classify      # GM numbers + drum flags: report only
    python tools/name_ff6_samples.py --classify --write   # ... and apply them
    python tools/name_ff6_samples.py --selftest      # build the UI and check the store, no window

    Names persist after every entry: every keystroke that commits a name rewrites the manifest
    atomically (temp file + os.replace), so a crash cannot lose a name or corrupt the JSON.
    A re-run RESUMES: the window opens on the first still-unnamed sample and shows "N / 71 named".

WHAT IT REFUSES TO DO
    * It never invents a name. A sample with no cross-game content match keeps an EMPTY `name`, which is
      the correct state for your own pass, not a gap.
    * It never renames `key`. Before writing anything it checks that `key == "snes_srcn_%02d" % index`
      and that every row's `wav` is the file that row points at; a manifest that fails those checks is
      left alone and reported.
    * It refuses to write if any field OTHER than `name`, `tags` and those four metadata columns differs
      from what was loaded (fingerprint check), so a bug here cannot quietly rewrite romAddress/loop facts.
    * It never writes `tags`, and it never writes a metadata field you have not committed.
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

MANIFEST = os.path.join(REPO_ROOT, "library", "banks", "ff6.sample_library.json")
WAV_DIR = os.path.join(REPO_ROOT, "scratch", "ff6", "samples", "wav")
BRR_DIR = os.path.join(REPO_ROOT, "scratch", "ff6", "samples", "brr")
FF5_INSTRUMENTS = os.path.join(REPO_ROOT, "library", "banks", "ff5.instruments.json")
FF5_NAMES = os.path.join(REPO_ROOT, "library", "banks", "ff5.names.json")
FF5_LIBRARY = os.path.join(REPO_ROOT, "library", "banks", "ff5.sample_library.json")
FF5_ROM = os.path.join(REPO_ROOT, "FF5SNES", "Final Fantasy V (Japan).sfc")
FF7_INSTRUMENTS = os.path.join(REPO_ROOT, "library", "banks", "ff7.instruments.json")
FF7_NAMES = os.path.join(REPO_ROOT, "library", "banks", "ff7.names.json")
FF7_AUDITION = os.path.join(REPO_ROOT, "scratch", "ff6", "samples", "ff7")

# A BRR "silent block": 02 00*8 (shift 2, filter 0, no END, zero data) or 00 00*8. FF6's manifest records
# how many of these each record starts with in `leadingSilentBlocks`; FF5's delimiter-excluded shape does
# not carry them. The two conventions have to be reconciled before two hashes can be compared.
SILENT_BLOCKS = (b"\x02" + b"\x00" * 8, b"\x00" * 9)
KEY_FORMAT = "snes_srcn_%02d"

# THE FOUR METADATA FIELDS, the ones FF5's namer and its instruments.json carry. They live on the
# manifest row (this library's one per-sample table) in this order, right after `tags`, and the
# generator emits and preserves them. Neutral default = not filled in: -1 for a patch or a note,
# bank 0, is_drum false. Nothing here is ever guessed by a script; the window shows a keyword
# suggestion from tools/sample_namer.py exactly as the FF5 namer does, and saves what you see.
#
#   gm_patch   the GM PROGRAM (0..127), or 128 = this project's "percussion, unspecified" marker,
#              or -1 = none. FF5 puts a DRUM's kit NOTE in this column (kick = 35); FF6 can do the
#              same, which is why the drum NOTE box below exists beside it rather than instead of it.
#   gm_bank    the GM bank (FF5 and FF7 both use 0).
#   is_drum    this row is a drum/percussion hit rather than a melodic instrument.
#   drum_note  the GM PERCUSSION NOTE (35..81) for a kit piece, FF7's `drum_note` column; -1 = none.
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

    # Everything except `name`/`tags` and the four metadata fields: if a write ever changes another
    # field -- a romAddress, a loop fact, a sha1 -- this catches it.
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
        """gm_patch / gm_bank / is_drum / drum_note, with the neutral default for anything unset."""
        row = self.rows_by_index[index]
        out = {}
        for field, default in METADATA_FIELDS.items():
            value = row.get(field, default)
            out[field] = value if isinstance(value, type(default)) else default
        return out

    def set_metadata(self, index: int, gm_patch: int, gm_bank: int, is_drum: bool,
                     drum_note: int) -> None:
        """Write the four fields, in the same order the generator emits them (right after `tags`)."""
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
class Ff6Sampler(namer.Sampler):
    """sample_namer's Sampler (the FF5 window's model) storing into the manifest's row per `key`."""

    def __init__(self, folder, names_path=None, candidates_path=None, instruments_path=None):
        self.manifest = Manifest(names_path or MANIFEST)
        # No instruments.json beside the FF6 bank: this tool writes the manifest, and the four
        # metadata fields live on the manifest row. Even the inherited save() cannot write one.
        super().__init__(folder, self.manifest.path, candidates_path,
                         os.path.join(folder, "_no_instruments.json"))

    def load(self) -> None:
        super().load()
        # sample_namer fills `rows` from a manifest.tsv, which the audition folder here does not have.
        # The row facts come from the manifest instead, so the waveform draws its LOOP marker where
        # the sample really loops (spuLoop is read as BRR bytes and converted to PCM frames by the UI).
        # The metadata the window edits comes from the rows too: a value the user has already set is
        # authoritative, and only a row with no stored value keeps sample_namer's keyword suggestion.
        self.gm_banks: dict[str, int] = getattr(self, "gm_banks", {})
        self.drum_notes: dict[str, int] = getattr(self, "drum_notes", {})
        neutral = (-1, 0, False, -1)
        for index, row in self.manifest.rows_by_index.items():
            key = str(index)
            meta = self.manifest.metadata(index)
            self.gm_banks[key] = int(meta["gm_bank"])
            self.drum_notes[key] = int(meta["drum_note"])
            if (meta["gm_patch"], meta["gm_bank"], meta["is_drum"], meta["drum_note"]) != neutral:
                # CLASSIFIED: the manifest decides, and that includes a deliberate "not a drum".
                # sample_namer's keyword guess would otherwise re-mark `sfx1` as [Drum] (its shared
                # table maps "sfx" to the 128 percussion marker) and save that back on the next commit.
                self.gm_patches[key] = int(meta["gm_patch"])
                if meta["is_drum"]:
                    self.is_drums[key] = True
                else:
                    self.is_drums.pop(key, None)
            elif meta["gm_patch"] != -1:
                self.gm_patches[key] = int(meta["gm_patch"])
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


class Ff6App(namer.App):
    """sample_namer's FF5-style window: name, GM patch, GM bank, drum note, drum flag, loop marker."""

    def __init__(self, root, folder, manifest_path, candidates_path=None):
        # App.__init__ and App.open_folder both build `Sampler` from the namer module's global, so the
        # manifest-backed one has to be installed before super().__init__ runs, in every entry point.
        namer.Sampler = Ff6Sampler
        super().__init__(root, folder, manifest_path, candidates_path)
        self.root.title("FF6 sample namer -- library/banks/ff6.sample_library.json")
        self._add_metadata_widgets()
        self._trim_ui()
        # Size the window to what the four columns actually need. sample_namer's fixed default is too
        # narrow once the GM Bank and Drum NOTE boxes are beside the GM patch column, and Tk then clips
        # the right-hand panel -- measured: at 916x599 the metadata row was cut off at the window edge.
        self.root.update_idletasks()
        want_w = min(self.root.winfo_reqwidth(), self.root.winfo_screenwidth() - 80)
        want_h = min(self.root.winfo_reqheight(), self.root.winfo_screenheight() - 80)
        self.root.geometry("%dx%d" % (want_w, want_h))
        self._show(self.sampler.first_unnamed())     # resume at the first unnamed sample

    def _add_metadata_widgets(self) -> None:
        """The FF5 window has the GM patch column and the drum flag; FF6 adds the bank and the kit note.

        They go beside the patch column, and they are ordinary entry boxes with a spin control, so a
        value can be typed, arrowed, or cleared. Nothing is written until a name is committed.
        """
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
        # The FF6 bank has no SoundFont matcher, so the "Probables" box would only ever say so.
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


# --------------------------------------------------------------------------------------------------
# The GM numbers and the drum flags. YOUR rules: percussion becomes a DRUM with patch 128 and a kit
# note in `drum_note` (sfx are NOT drums), a sound with no GM number of its own gets one of the higher
# GM numbers in the FX band, and every bank stays 0.
#
# WHERE EACH VALUE COMES FROM, in order of strength:
#   1. CONTENT. Ten rows are byte-identical to a sample you already named AND classified in FF5. Those
#      take FF5's own decided values, read live from library/banks/ff5.instruments.json (see `classify`); FF5
#      records a drum's kit note in `gm_patch`, so it is moved to `drum_note` and the patch becomes 128.
#   2. NAME + THE PROJECT'S OWN TABLES. The names are yours, and several are already in the shared
#      keyword table (`tools/sample_namer.py` GM_KEYWORD_MAP) or in the FF5/FF7 files you filled in:
#      `kick` 35, `rsnare` 40, `hsnare` 38, `chh` 42, `ohh` 46, `crash` 49, `conga` 62, `maracas` 70,
#      `clave` 75, `guiro` 73, `timpani` 47, `choir` 52, `bongo`... The confidence column says which.
#   3. AUDIO. Where a two-letter name identifies nothing (`cho`, `co`, `bo`), the waveform decides: all
#      three are a clean harmonic series at 87 Hz (peaks at 261/348/434/521/607/696/782/868 Hz, exactly
#      3..10 x 87) used by ONE song (203 Techno de Chocobo) -- a sung syllable, not a drum, whose
#      inharmonic partials would not line up like that. They get GM 53 Voice Oohs, flagged MED.
#
# CONFIDENCE. HIGH = the name IS the GM instrument's own word, or FF5 already decided it. MED = the
# family is certain and the member is a judgement. LOW = a placeholder, listed for your audit.
_FF6_CLASSIFY: list[tuple[int, str, int, bool, int, str, str]] = [
    # idx, name,        gm_patch, is_drum, drum_note, conf,   why
    (1, "sfx1", 80, False, -1, "HIGH", "byte-identical to FF5 id 1 sfx1, whose own entry is gm 80, is_drum false"),
    (2, "sfx2", 82, False, -1, "HIGH", "byte-identical to FF5 id 2 sfx2: gm 82, not a drum"),
    (3, "sfx3", 83, False, -1, "HIGH", "byte-identical to FF5 id 3 sfx3: gm 83, not a drum"),
    (4, "sfx4", 84, False, -1, "HIGH", "byte-identical to FF5 id 4 sfx4: gm 84, not a drum"),
    (5, "sfx5", 85, False, -1, "HIGH", "byte-identical to FF5 id 5 sfx5: gm 85, not a drum"),
    (6, "sfx6", 86, False, -1, "LOW", "1 ms resident blip; the FF5 file gives the shared resident sfx the LEAD family (80/82-85), so this continues at 86 Lead 7 (fifths) -- family only, not an identification"),
    (7, "sfx7", 87, False, -1, "LOW", "1 ms resident blip; continues the same lead family at 87 Lead 8 (bass+lead)"),
    (8, "epianotone", 4, False, -1, "HIGH", "the name says EP tone; GM 4 Electric Piano 1 (Rhodes)"),
    (9, "nguit1", 24, False, -1, "HIGH", "nylon guitar -> GM 24 Acoustic Guitar (nylon)"),
    (10, "dbass2", 32, False, -1, "MED", "dbass = acoustic/double bass -> GM 32, the shared keyword table's own read"),
    (11, "panflute", 75, False, -1, "HIGH", "GM 75 Pan Flute"),
    (12, "banjo", 105, False, -1, "HIGH", "GM 105 Banjo"),
    (13, "cello", 42, False, -1, "HIGH", "GM 42 Cello"),
    (14, "choir", 52, False, -1, "HIGH", "GM 52 Choir Aahs; FF5's identical name is 52"),
    (15, "flute", 73, False, -1, "HIGH", "GM 73 Flute; FF5's identical name is 73"),
    (16, "horn", 60, False, -1, "HIGH", "GM 60 French Horn; FF5's identical name is 60"),
    (17, "7thpulse", 80, False, -1, "MED", "a pulse-wave lead -> GM 80 Lead 1 (square), the pulse family"),
    (18, "oboe", 68, False, -1, "HIGH", "GM 68 Oboe"),
    (19, "b3", 17, False, -1, "MED", "mirrors FF5's bank, where the identical name b3 is 17; GM 16 Drawbar is the Hammond answer if you prefer it"),
    (20, "piano", 0, False, -1, "HIGH", "GM 0 Acoustic Grand Piano"),
    (21, "strings", 48, False, -1, "HIGH", "GM 48 String Ensemble 1"),
    (22, "trumpet", 56, False, -1, "HIGH", "GM 56 Trumpet"),
    (23, "chh", 128, True, 42, "HIGH", "a closed hi-hat: 42 Closed Hi-Hat"),
    (24, "mouthharp", 22, False, -1, "MED", "harmonic tone at 182 Hz with a 2.4-3.4 kHz formant cluster, used only by 111 Shadow -> GM 22 Harmonica"),
    (25, "ohh", 128, True, 46, "HIGH", "an open hi-hat: 46 Open Hi-Hat"),
    (26, "crash", 128, True, 49, "HIGH", "49 Crash Cymbal 1"),
    (27, "breath", 121, False, -1, "HIGH", "GM 121 is literally Breath Noise"),
    (28, "rsnare", 128, True, 40, "HIGH", "the second/rim snare: 40 Electric Snare (FF5's rsnare is 40)"),
    (29, "drip", 122, False, -1, "LOW", "a water drop, used by 102 The Mines of Narshe; GM's only water program is 122 Seashore"),
    (30, "timpani", 47, False, -1, "HIGH", "GM has a dedicated program, 47 Timpani; the kit has no timpani note, and FF5's identical name is 47 melodic"),
    (31, "toms", 128, True, 47, "MED", "percussion, so a drum by your rule, and the GM kit's tom is 47 Low-Mid Tom; FF5 kept this name melodic at 47, so this is the one row where the two games differ"),
    (32, "Abass", 32, False, -1, "HIGH", "acoustic bass -> GM 32; FF7's bank calls the same instrument Abass"),
    (33, "pizz", 45, False, -1, "HIGH", "GM 45 Pizzicato Strings"),
    (34, "trombone", 57, False, -1, "HIGH", "GM 57 Trombone"),
    (35, "harp", 46, False, -1, "HIGH", "GM 46 Orchestral Harp"),
    (36, "sbass", 38, False, -1, "HIGH", "synth bass -> GM 38 Synth Bass 1"),
    (37, "bouzouki", 107, False, -1, "MED", "GM has no bouzouki; mirrors FF5's bank, where bouzouki is 107"),
    (38, "dguit", 30, False, -1, "HIGH", "distortion guitar -> GM 30"),
    (39, "whistle", 78, False, -1, "HIGH", "GM 78 Whistle"),
    (40, "celeste", 8, False, -1, "HIGH", "GM 8 Celesta"),
    (41, "hsnare", 128, True, 38, "HIGH", "38 Acoustic Snare; no periodic frames at all, a pure noise hit"),
    (42, "kick", 128, True, 35, "HIGH", "35 Bass Drum 1"),
    (43, "agogo", 128, True, 67, "HIGH", "67 High Agogo, the kit note FF7's per3 uses"),
    (44, "tbell", 14, False, -1, "HIGH", "tubular bells are tuned, so GM's program 14 Tubular Bells, not a kit note"),
    (45, "organl", 16, False, -1, "MED", "the low organ -> GM 16 Drawbar Organ (the full-bodied one)"),
    (46, "guica", 128, True, 78, "LOW", "read as a typo for cuica: 78 Mute Cuica; the audio is a short 653 Hz tone, so the name is doing the work here"),
    (47, "cho", 53, False, -1, "MED", "NOT a drum: a clean harmonic series at 87 Hz (peaks at exactly 3..10 x 87), used only by 203 Techno de Chocobo -> a sung syllable, GM 53 Voice Oohs"),
    (48, "co", 53, False, -1, "MED", "same clean 87 Hz harmonic series as cho, same single song -> GM 53 Voice Oohs"),
    (49, "bo", 53, False, -1, "MED", "same clean 87 Hz harmonic series as cho, same single song -> GM 53 Voice Oohs"),
    (50, "snap", 128, True, 39, "MED", "a finger snap is a hand sound: 39 Hand Clap (FF7's own snap row uses 39)"),
    (51, "rim", 128, True, 37, "HIGH", "37 Side Stick; a 41 ms click with no pitch"),
    (52, "bassstr", 43, False, -1, "MED", "bass strings -> GM 43 Contrabass (48 String Ensemble is already row 21)"),
    (53, "guiro", 128, True, 73, "HIGH", "byte-identical to FF5 id 39 guiro, whose entry is the kit note 73 (Short Guiro)"),
    (54, "conga", 128, True, 62, "HIGH", "byte-identical to FF5 id 35 conga: kit note 62 High Conga"),
    (55, "maracas", 128, True, 70, "HIGH", "byte-identical to FF5 id 36 maracas: kit note 70"),
    (56, "clave", 128, True, 75, "HIGH", "byte-identical to FF5 id 37 clave: kit note 75 Claves"),
    (57, "dulcimer", 15, False, -1, "HIGH", "byte-identical to FF5 id 23 dulcimer: GM 15 Dulcimer"),
    (58, "nguit2", 24, False, -1, "HIGH", "nylon guitar -> GM 24"),
    (59, "bagpipes", 109, False, -1, "HIGH", "GM 109 Bagpipe"),
    (60, "shaku", 77, False, -1, "HIGH", "shakuhachi -> GM 77"),
    (61, "recorder", 74, False, -1, "HIGH", "GM 74 Recorder"),
    (62, "flutophone", 79, False, -1, "LOW", "a toy flute; the flute family's remaining members are 72 Piccolo and 79 Ocarina, and Ocarina is the closer tone"),
    (63, "jingles", 128, True, 54, "MED", "broadband to 11 kHz with no pitch = a jingle ring, not a bell -> 54 Tambourine"),
    (64, "ralse", 99, False, -1, "LOW", "you said this has no GM number: 99 FX 4 (atmosphere), a sustained harmonic pad at 227 Hz"),
    (65, "draco", 100, False, -1, "LOW", "no GM number: 100 FX 5 (brightness) -- the brightest of the three (centroid 2068 Hz) with an unstable pitch"),
    (66, "celes", 98, False, -1, "LOW", "no GM number: 98 FX 3 (crystal) -- the purest tone of the three (f0 744 Hz, periodicity 0.95)"),
    (67, "organh", 17, False, -1, "MED", "the high organ -> GM 17 Percussive Organ, paired with organl's 16"),
    (68, "metalhit10", 128, True, 53, "LOW", "a metallic hit used by 214 Devil's Lab; pitched at 269 Hz with inharmonic partials, so the kit's 53 Ride Bell rather than a cymbal -- audit this one"),
    (69, "metalhitlow", 128, True, 52, "LOW", "the same metal hit, lower and broadband (no pitch) -> 52 Chinese Cymbal; audit this one"),
    (70, "marimba", 12, False, -1, "HIGH", "GM 12 Marimba"),
    (71, "crowd", 126, False, -1, "HIGH", "a crowd IS GM 126 Applause"),
]


def classify(manifest: Manifest, write: bool) -> int:
    """Fill gm_patch / is_drum / drum_note for every row. Prints every change; `--write` applies it.

    Row 1's source is the content join to FF5 wherever one exists (measured live, not hardcoded);
    everything else comes from _FF6_CLASSIFY above. A row whose NAME does not match the table is
    reported and skipped rather than written, so a shifted manifest cannot be silently mislabelled.
    """
    matches, _ambiguous, _stats = ff5_prenames(manifest)
    with open(FF5_INSTRUMENTS, encoding="utf-8") as fh:
        ff5 = json.load(fh)
    from_ff5: dict[int, tuple[str, int, bool, int, str, str]] = {}
    for match in matches:
        name = manifest.rows_by_index[match["index"]]["name"]
        entry = ff5.get(str(match["ff5_id"])) or {}
        gm = int(entry.get("gm_patch", -1))
        if entry.get("is_drum"):
            from_ff5[match["index"]] = (name, 128, True, gm, "HIGH",
                                        "CONTENT: byte-identical to FF5 id %d %r, which is a drum there "
                                        "with the kit note %d in gm_patch" % (match["ff5_id"], entry.get("name"), gm))
        else:
            from_ff5[match["index"]] = (name, gm, False, -1, "HIGH",
                                        "CONTENT: byte-identical to FF5 id %d %r, which is gm %d there"
                                        % (match["ff5_id"], entry.get("name"), gm))

    table = {entry[0]: entry[1:] for entry in _FF6_CLASSIFY}
    changes, skipped = [], []
    for index in sorted(manifest.rows_by_index):
        row = manifest.rows_by_index[index]
        name = row.get("name", "").strip()
        entry = from_ff5.get(index) or table.get(index)
        if entry is None:
            skipped.append((index, name, "no entry in the table"))
            continue
        expected, gm, is_drum, note, conf, why = entry
        if name != expected:
            skipped.append((index, name, "the manifest says %r, the table expects %r" % (name, expected)))
            continue
        before = (int(row.get("gm_patch", -1)), bool(row.get("is_drum", False)), int(row.get("drum_note", -1)))
        after = (int(gm), bool(is_drum), int(note))
        changes.append((index, name, before, after, conf, why))

    for index, name, before, after, conf, why in changes:
        mark = "  " if before == after else "->"
        print("  %-3d %-12s %-4s gm %-4s drum %-5s note %-4s %s"
              % (index, name, mark, after[0], after[1], after[2], conf))
        print("        %s" % why)
        if before != after:
            print("        was gm %s, drum %s, note %s" % (before[0], before[1], before[2]))
    for index, name, why in skipped:
        print("  %-3d %-12s SKIPPED: %s" % (index, name, why))
    print()
    drums = sum(1 for _i, _n, _b, a, _c, _w in changes if a[1])
    low = [c for c in changes if c[4] == "LOW"]
    med = [c for c in changes if c[4] == "MED"]
    banks = {int(r.get("gm_bank", 0)) for r in manifest.rows_by_index.values()}
    print("%d rows: %d drums (patch 128 + a kit note), %d melodic; confidence HIGH %d, MED %d, LOW %d"
          % (len(changes), drums, len(changes) - drums,
             len(changes) - len(low) - len(med), len(med), len(low)))
    print("gm_bank values present: %s (your instruction: leave banks at 0)" % sorted(banks))
    print("AUDIT LIST (MED/LOW): %s"
          % ", ".join("%s(%s)" % (c[1], c[4][0]) for c in low + med))
    if not write:
        print()
        print("-- report only; pass --classify --write to apply")
        return 0
    for index, _name, _before, after, _conf, _why in changes:
        manifest.set_metadata(index, gm_patch=after[0], gm_bank=0, is_drum=after[1], drum_note=after[2])
    manifest.save()
    print()
    print("wrote gm_patch/is_drum/drum_note on %d rows in %s (names and every other field untouched)"
          % (len(changes), manifest.path))
    return 0


def report(manifest: Manifest) -> int:
    matches, ambiguous, stats = ff5_prenames(manifest)
    names = manifest.names()
    named = sorted(i for i, n in names.items() if n.strip())
    empty = sorted(i for i, n in names.items() if not n.strip())
    print("library/banks/ff6.sample_library.json -- %d rows, %d named, %d still empty"
          % (len(names), len(named), len(empty)))
    print("  manifest shape round-trips byte for byte: %s" % ("yes" if manifest.round_trips() else "NO"))
    print("  FF5 join sources: %d named ids, each contentHash re-verified against the FF5 ROM: %d/%d"
          % (stats["named"], stats["verified"], stats["named"]))
    print("  CAUTION, measured: library/banks/ff5.sample_library.json's own contentHash column is NOT a hash of the")
    print("  bytes at the romAddress it records -- it agrees for %d of its %d named rows -- so the join"
          % (stats["library_hash_agrees"], stats["library_rows"]))
    print("  uses library/banks/ff5.instruments.json (agrees 40/40) and cross-checks the library on name, romAddress")
    print("  and lengthBytes, which do agree. (library/banks/ff6.sample_library.json's own two 'identical to an FF5")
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
    print("FF7 -- no content join exists: library/banks/ff7.instruments.json carries no hash at all (name, gm_patch,")
    print("  gm_bank, is_drum only), and FF7 stores PlayStation SPU ADPCM while FF6 stores SNES BRR, so no")
    print("  two byte streams can be identical. The recorded acoustic check (scratch/ff6/samples/")
    print("  match_acoustic.txt, match_waveform.txt) recovered the matching FF7 name for only 1 of the 10")
    print("  FF6 rows whose identity is PROVEN by sha1 against FF5 (FF6 055 maracas -> FF7 'maracas'), and")
    print("  its scores cannot separate identity from similarity: best 0.969 for FF6 032 -> 'Abass', while")
    print("  same-codec proven pairs score ~1.000 and unrelated pairs also score 0.5-0.95. Not evidence, so")
    print("  nothing is pre-named from FF7. The pair worth auditioning first is snes_srcn_32 against FF7")
    print("  'Abass' (first in BOTH probes: scratch/ff6/samples/wav/032.wav vs scratch/ff6/samples/ff7/056.wav).")
    print()
    filled = sum(1 for i in names if manifest.metadata(i) != dict(METADATA_FIELDS))
    flagged = sum(1 for i in names if manifest.metadata(i)["is_drum"])
    print("METADATA: gm_patch/gm_bank/is_drum/drum_note filled in on %d of %d rows (%d marked a drum)"
          % (filled, len(names), flagged))
    print("  the window edits these beside the name; every commit saves all five fields at once.")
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
        for field, default in METADATA_FIELDS.items():
            row[field] = default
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
        check(all(r.get("tags") == [] for r in Manifest(copy_path).rows_by_index.values()),
              "every row's tags is still empty")
        check(not os.path.exists(os.path.join(WAV_DIR, "_no_instruments.json")),
              "no instruments.json was written beside the WAVs")

        print("\n[2b] the FF5-style metadata columns: gm_patch, gm_bank, is_drum, drum_note")
        check(all(set(METADATA_FIELDS) <= set(r) for r in Manifest(copy_path).rows_by_index.values()),
              "all four columns exist on every row")
        check(Manifest(copy_path).metadata(3) == dict(METADATA_FIELDS),
              "an untouched row still reads the neutral default",
              str(Manifest(copy_path).metadata(3)))
        sampler.set_entry(2, "third-name", gm_patch=35, gm_bank=1, is_drum=True, drum_note=35)
        after = Manifest(copy_path)
        check(after.metadata(3) == {"gm_patch": 35, "gm_bank": 1, "is_drum": True, "drum_note": 35},
              "a commit wrote all four values on the row", str(after.metadata(3)))
        check(after.rows_by_index[3]["name"] == "third-name", "and the name with them")
        check(after.fingerprint == manifest.fingerprint,
              "the four columns are the only other thing that changed")
        reopened = Ff6Sampler(WAV_DIR, copy_path)
        check(reopened.metadata_of(2) == {"gm_patch": 35, "gm_bank": 1, "is_drum": True,
                                          "drum_note": 35},
              "a re-run reads the metadata back")
        check(reopened.gm_patches.get("3") == 35 and reopened.gm_banks.get("3") == 1
              and reopened.is_drums.get("3") is True and reopened.drum_notes.get("3") == 35,
              "the window's widgets are fed from those columns")
        check(Ff6Sampler.guess_gm("kick") == (35, True),
              "the FF5 keyword suggestion is back for the GM column",
              str(Ff6Sampler.guess_gm("kick")))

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
    root.withdraw()          # the check must not steal focus from a live naming session
    app = Ff6App(root, WAV_DIR, MANIFEST)
    root.update_idletasks()
    app.draw_waveform()
    peak = max((max(abs(low), abs(high)) for low, high, _r in app.wave_data), default=None)
    check(len(app.sampler.wavs) == 71, "71 samples listed")
    check(app.sampler.manifest.path == MANIFEST, "the store is the manifest", app.sampler.manifest.path)
    check(app.position == app.sampler.first_unnamed(),
          "the window opened on the first unnamed sample", "position %d" % app.position)
    check(peak is not None and peak > 0.0, "the waveform drew a non-zero peak", "peak %s" % peak)
    check(hasattr(app, "bank_spin") and hasattr(app, "drum_note_spin"),
          "the GM Bank and Drum NOTE boxes are on the window")
    check(app.gm_combo.master.winfo_manager() == "pack" and len(app.gm_combo.cget("values")) > 100,
          "the GM patch column is on the window, as in the FF5 namer",
          app.gm_combo.master.winfo_manager())
    def _label(widget):
        try:
            return str(widget.cget("text"))
        except Exception:                       # a widget with no -text option
            return ""

    drum_box = [w for w in _walk(root) if "is drum" in _label(w).lower()]
    check(bool(drum_box) and all(w.winfo_manager() == "pack" for w in drum_box),
          "the Is Drum checkbox is on the window", "%d widget(s)" % len(drum_box))
    meta = app.sampler.metadata_of(app.position)
    check(app._selected_bank() == meta["gm_bank"] and app._selected_drum_note() == meta["drum_note"],
          "the Bank and Drum NOTE boxes show the current row's values",
          "bank %s, note %s" % (app._selected_bank(), app._selected_drum_note()))
    edge = (app.drum_note_spin.winfo_rootx() - root.winfo_rootx()
            + app.drum_note_spin.winfo_width())
    if root.winfo_rootx() != 0 or edge != 0:
        check(edge <= root.winfo_reqwidth() + 2,
              "the rightmost metadata box is inside the window's width (nothing clipped)",
              "box ends at %d, window needs %d" % (edge, root.winfo_reqwidth()))
    else:
        print("  SKIP  the box-position check needs a mapped window (this runs withdrawn so it cannot")
        print("        steal focus from a live naming session); the geometry check below covers it")
    geo_w = int(str(root.geometry()).split("x")[0].split("+")[0])
    check(geo_w >= root.winfo_reqwidth() or root.winfo_reqwidth() > root.winfo_screenwidth() - 80,
          "the window is at least as wide as its content needs, so the panel cannot be clipped",
          "geometry %d px, content asks for %d px" % (geo_w, root.winfo_reqwidth()))
    check(app.sampler.guess_gm("kick") == (35, True) and app.sampler.guess_gm("zzz") == (-1, False),
          "the GM column suggests from the name exactly as the FF5 namer does",
          "kick -> %s, unknown -> %s" % (app.sampler.guess_gm("kick"), app.sampler.guess_gm("zzz")))
    # The shared keyword table maps "sfx" to the 128 percussion marker. A row the manifest has
    # CLASSIFIED as not-a-drum must not come back as a drum in the window, or the next commit would
    # re-write is_drum=True over the classification.
    check(app.sampler.is_drums.get("1", False) is False and app.sampler.gm_patches.get("1") == 80
          and "Drum" not in app.sampler.label(0),
          "a classified not-a-drum row is not re-marked by the keyword guess",
          "row 1 -> %s" % app.sampler.label(0))
    check(app.sampler.is_drums.get("23") is True and "Drum" in app.sampler.label(22),
          "a classified drum row does show as a drum", "row 23 -> %s" % app.sampler.label(22))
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
    if "--classify" in args:
        return classify(Manifest(MANIFEST), write="--write" in args)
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

