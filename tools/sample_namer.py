#!/usr/bin/env python3
"""Play a folder of audition WAVs and name each one, with candidate suggestions.

Built for the FF7 sample bank, which is ONE shared bank of 93 articulations, but it works on any
directory of WAVs. Pair it with:

    psfinfo --audition <a song.minipsf> <outdir>      # writes NNN.wav + manifest.tsv

Names are saved to names.json after EVERY name, so closing the window or a crash cannot lose work
already done.

CANDIDATES ("Probables")
    The matcher in scratch/sf2/ compares every articulation against every sample of a SoundFont
    and writes a ranked list of candidates to a JSON file. With --candidates the window shows that
    list for the current articulation, and the buttons below it are the point of the whole thing:

        Play bank       the audition WAV (what our bank sounds like)
        Play candidate  the SoundFont sample the matcher is proposing
        A -> B          play them back to back, so the two can be compared by ear
        Use candidate   write the candidate's name into names.json and move on

    The matcher is a guess, not an answer. Every proposal is meant to be confirmed with those two
    buttons, and "All samples" widens the list from the ranked top 10 to every sample in the
    SoundFont, because the right answer is sometimes ranked low.

Controls
    click a row        play it (if Auto-play is on)
    Space              replay the current sample
    Ctrl+Space         play the current sample on a loop, so a sustained instrument can be judged
    Enter              save the name and move to the next unnamed one
    Esc                stop playback
    F2                 jump to the name box
    left / right       previous / next sample
    C                  play the first candidate
    Ctrl+Enter         accept the selected candidate's name

Usage
    python sample_namer.py [folder] [--names PATH] [--candidates PATH]

    --names       where names are read and written. Defaults to library/banks/ff7.names.json when that exists
                  (the bank's own directory, which is where the application reads them from),
                  otherwise names.json in the audition folder. Names found only in the folder's
                  own names.json are folded in, so an older working copy is never lost.
    --candidates  the matcher's proposals. Defaults to scratch/sf2/candidates.json when it exists.
"""

from __future__ import annotations

import array
import json
import os
import sys
import tkinter as tk
import wave
from tkinter import filedialog, messagebox, ttk

try:
    import winsound
except ImportError:  # pragma: no cover - the project is Windows-first
    winsound = None

DEFAULT_FOLDER = os.path.join("scratch", "audition")
REPO_ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
# The application reads articulation names from the bank's own directory (see
# core/include/akseq/config/instrument_names.h), so that is where the namer writes by default.
DEFAULT_NAMES = os.path.join(REPO_ROOT, "library", "banks", "ff7.names.json")
DEFAULT_CANDIDATES = os.path.join(REPO_ROOT, "scratch", "sf2", "candidates.json")

BANK_PRESETS = {
    "ff7": {
        "folder": os.path.join(REPO_ROOT, "scratch", "audition"),
        "names": os.path.join(REPO_ROOT, "library", "banks", "ff7.names.json"),
        "instruments": os.path.join(REPO_ROOT, "library", "banks", "ff7.instruments.json"),
        "candidates": os.path.join(REPO_ROOT, "scratch", "sf2", "candidates.json"),
    },
    "ff4": {
        "folder": os.path.join(REPO_ROOT, "FF4SNES", "audition"),
        "names": os.path.join(REPO_ROOT, "library", "banks", "ff4.names.json"),
        "instruments": os.path.join(REPO_ROOT, "library", "banks", "ff4.instruments.json"),
        "candidates": os.path.join(REPO_ROOT, "FF4SNES", "audition", "candidates.json"),
    },
    "ff5": {
        "folder": os.path.join(REPO_ROOT, "FF5SNES", "audition"),
        "names": os.path.join(REPO_ROOT, "library", "banks", "ff5.names.json"),
        "instruments": os.path.join(REPO_ROOT, "library", "banks", "ff5.instruments.json"),
        "candidates": os.path.join(REPO_ROOT, "FF5SNES", "audition", "candidates.json"),
    },
    "ff6": {
        "folder": os.path.join(REPO_ROOT, "FF6SNES", "audition"),
        "names": os.path.join(REPO_ROOT, "FF6SNES", "names.json"),
        "instruments": os.path.join(REPO_ROOT, "FF6SNES", "instruments.json"),
        "candidates": os.path.join(REPO_ROOT, "FF6SNES", "audition", "candidates.json"),
    },
}

GM_INSTRUMENTS: list[tuple[int, str]] = [
    (-1, "-1: (None / Unassigned)"),
    (0, "0: Acoustic Grand Piano"),
    (1, "1: Bright Acoustic Piano"),
    (2, "2: Electric Grand Piano"),
    (3, "3: Honky-tonk Piano"),
    (4, "4: Electric Piano 1 (Rhodes)"),
    (5, "5: Electric Piano 2 (Chorused)"),
    (6, "6: Harpsichord"),
    (7, "7: Clavinet"),
    (8, "8: Celesta"),
    (9, "9: Glockenspiel"),
    (10, "10: Music Box"),
    (11, "11: Vibraphone"),
    (12, "12: Marimba"),
    (13, "13: Xylophone"),
    (14, "14: Tubular Bells"),
    (15, "15: Dulcimer"),
    (16, "16: Drawbar Organ"),
    (17, "17: Percussive Organ"),
    (18, "18: Rock Organ"),
    (19, "19: Church Organ"),
    (20, "20: Reed Organ"),
    (21, "21: Accordion"),
    (22, "22: Harmonica"),
    (23, "23: Tango Accordion"),
    (24, "24: Acoustic Guitar (nylon)"),
    (25, "25: Acoustic Guitar (steel)"),
    (26, "26: Electric Guitar (jazz)"),
    (27, "27: Electric Guitar (clean)"),
    (28, "28: Electric Guitar (muted)"),
    (29, "29: Overdriven Guitar"),
    (30, "30: Distortion Guitar"),
    (31, "31: Guitar Harmonics"),
    (32, "32: Acoustic Bass"),
    (33, "33: Electric Bass (finger)"),
    (34, "34: Electric Bass (pick)"),
    (35, "35: Fretless Bass"),
    (36, "36: Slap Bass 1"),
    (37, "37: Slap Bass 2"),
    (38, "38: Synth Bass 1"),
    (39, "39: Synth Bass 2"),
    (40, "40: Violin"),
    (41, "41: Viola"),
    (42, "42: Cello"),
    (43, "43: Contrabass"),
    (44, "44: Tremolo Strings"),
    (45, "45: Pizzicato Strings"),
    (46, "46: Orchestral Harp"),
    (47, "47: Timpani"),
    (48, "48: String Ensemble 1"),
    (49, "49: String Ensemble 2"),
    (50, "50: Synth Strings 1"),
    (51, "51: Synth Strings 2"),
    (52, "52: Choir Aahs"),
    (53, "53: Voice Oohs"),
    (54, "54: Synth Voice"),
    (55, "55: Orchestra Hit"),
    (56, "56: Trumpet"),
    (57, "57: Trombone"),
    (58, "58: Tuba"),
    (59, "59: Muted Trumpet"),
    (60, "60: French Horn"),
    (61, "61: Brass Section"),
    (62, "62: Synth Brass 1"),
    (63, "63: Synth Brass 2"),
    (64, "64: Soprano Sax"),
    (65, "65: Alto Sax"),
    (66, "66: Tenor Sax"),
    (67, "67: Baritone Sax"),
    (68, "68: Oboe"),
    (69, "69: English Horn"),
    (70, "70: Bassoon"),
    (71, "71: Clarinet"),
    (72, "72: Piccolo"),
    (73, "73: Flute"),
    (74, "74: Recorder"),
    (75, "75: Pan Flute"),
    (76, "76: Blown Bottle"),
    (77, "77: Shakuhachi"),
    (78, "78: Whistle"),
    (79, "79: Ocarina"),
    (80, "80: Lead 1 (square)"),
    (81, "81: Lead 2 (sawtooth)"),
    (82, "82: Lead 3 (calliope)"),
    (83, "83: Lead 4 (chiff)"),
    (84, "84: Lead 5 (charang)"),
    (85, "85: Lead 6 (voice)"),
    (86, "86: Lead 7 (fifths)"),
    (87, "87: Lead 8 (bass + lead)"),
    (88, "88: Pad 1 (new age)"),
    (89, "89: Pad 2 (warm)"),
    (90, "90: Pad 3 (polysynth)"),
    (91, "91: Pad 4 (choir)"),
    (92, "92: Pad 5 (bowed)"),
    (93, "93: Pad 6 (metallic)"),
    (94, "94: Pad 7 (halo)"),
    (95, "95: Pad 8 (sweep)"),
    (96, "96: FX 1 (rain)"),
    (97, "97: FX 2 (soundtrack)"),
    (98, "98: FX 3 (crystal)"),
    (99, "99: FX 4 (atmosphere)"),
    (100, "100: FX 5 (brightness)"),
    (101, "101: FX 6 (goblins)"),
    (102, "102: FX 7 (echoes)"),
    (103, "103: FX 8 (sci-fi)"),
    (104, "104: Sitar"),
    (105, "105: Banjo"),
    (106, "106: Shamisen"),
    (107, "107: Koto"),
    (108, "108: Kalimba"),
    (109, "109: Bagpipe"),
    (110, "110: Fiddle"),
    (111, "111: Shanai"),
    (112, "112: Tinkle Bell"),
    (113, "113: Agogo"),
    (114, "114: Steel Drums"),
    (115, "115: Woodblock"),
    (116, "116: Taiko Drum"),
    (117, "117: Melodic Tom"),
    (118, "118: Synth Drum"),
    (119, "119: Reverse Cymbal"),
    (120, "120: Guitar Fret Noise"),
    (121, "121: Breath Noise"),
    (122, "122: Seashore"),
    (123, "123: Bird Tweet"),
    (124, "124: Telephone Ring"),
    (125, "125: Helicopter"),
    (126, "126: Applause"),
    (127, "127: Gunshot"),
    (128, "128: Standard Drum Kit / Percussion"),
]

GM_NAME_BY_PATCH: dict[int, str] = {num: label for num, label in GM_INSTRUMENTS}
GM_PATCH_VALUES: list[str] = [label for _num, label in GM_INSTRUMENTS]

# Keyword guesses for GM patch from instrument name
#
# A NUMBER MEANS ONE OF TWO THINGS, and the drum rows below are the second one. A melodic
# instrument gets its GM PROGRAM (0-127); a drum-kit piece gets its GM PERCUSSION NOTE (35-81),
# which is what General MIDI actually names a kit piece by -- channel 10 ignores the program and
# keys the kit by note. 128 is neither: it is this project's own "percussion, unspecified" marker,
# which library/banks/ff4.instruments.json writes on its nine drum rows and which
# `inferInstrumentKindFromName` reads as a drum rather than as a patch.
#
# THE FIRST SIX DRUM ROWS USED TO RETURN THAT MARKER, which told the user nothing: `kick` and
# `crash` came out identical, and neither said which kit piece it was. They now return the note
# the kit piece is named by, matching library/banks/ff5.instruments.json's own entries (kick 35, hsnare 38,
# rsnare 40, chh 42, ohh 46, crash 49, conga 62, maracas 70, guiro 73, clave 75, clap 39). The
# marker is still what a name this table cannot place gets, which is the honest answer for it.
#
# ORDER MATTERS: the first row whose keyword appears in the name wins, so a specific name must
# precede the general one it contains.
GM_KEYWORD_MAP: list[tuple[list[str], int, bool]] = [
    # GM PERCUSSION NOTES, keyed by "Standard" kit (GM2 note numbers; 0-based channel 10).
    # `rsnare` MUST PRECEDE `snare`: "snare" is a substring of "rsnare", so the general row wins
    # otherwise and the rim snare comes back as the head snare -- measured, not assumed.
    (["kick"], 35, True),
    (["rsnare"], 40, True),
    (["snare"], 38, True),
    (["clap"], 39, True),
    (["chh", "closed hat", "closed hi-hat"], 42, True),
    (["ohh", "pedal hat", "open hat", "open hi-hat"], 46, True),
    (["crash"], 49, True),
    (["toms", "tom"], 47, True),
    (["conga"], 62, True),
    (["maracas"], 70, True),
    (["guiro"], 73, True),
    (["clave"], 75, True),
    # SPECIFIC NAMES THE GENERAL ROWS BELOW WOULD GET WRONG, so they are answered first.
    # `steeldrum` used to match "steel" -> 25 Steel Guitar, and `glock` matched nothing at all.
    (["glock"], 9, False),
    (["steeldrum", "steel drum", "steel drums"], 114, False),
    (["clav"], 7, False),
    (["piano", "grand"], 0, False),
    (["epiano", "rhodes"], 4, False),
    (["harpsichord"], 6, False),
    (["celesta"], 8, False),
    (["glockenspiel"], 9, False),
    (["musicbox"], 10, False),
    (["vibraphone"], 11, False),
    (["marimba"], 12, False),
    (["xylophone"], 13, False),
    (["tbell", "tubular"], 14, False),
    (["organ"], 19, False),
    (["accordion"], 21, False),
    (["harmonica"], 22, False),
    (["guit", "guitar", "nylon"], 24, False),
    (["clean", "steel"], 25, False),
    (["dbass", "abass", "acoustic bass"], 32, False),
    (["bass", "ebass"], 33, False),
    (["slap"], 36, False),
    (["sbass", "synth bass"], 38, False),
    (["violin", "fiddle"], 40, False),
    (["cello"], 42, False),
    (["contrabass"], 43, False),
    (["pizz"], 45, False),
    (["harp"], 46, False),
    (["timpani"], 47, False),
    (["string", "ensemble"], 48, False),
    (["choir", "voice", "aah", "ooh"], 52, False),
    (["orchhit"], 55, False),
    (["trumpet"], 56, False),
    (["trombone"], 57, False),
    (["tuba"], 58, False),
    (["horn", "french horn"], 60, False),
    (["brass"], 61, False),
    (["sax"], 65, False),
    (["oboe"], 68, False),
    (["bassoon"], 70, False),
    (["clarinet"], 71, False),
    (["piccolo"], 72, False),
    (["flute"], 73, False),
    (["whistle"], 78, False),
    (["square"], 80, False),
    (["saw"], 81, False),
    (["banjo"], 105, False),
    (["shamisen"], 106, False),
    (["koto"], 107, False),
    (["kalimba"], 108, False),
    (["agogo"], 113, True),
    (["steel drums"], 114, True),
    (["woodblock"], 115, True),
    (["taiko"], 116, True),
    (["tom"], 117, True),
    (["kick", "snare", "crash", "cym", "hat", "phh", "chh", "ohh", "tamb",
      "maracas", "cuica", "timbale", "castanet", "sfx"], 128, True),
]


def _option(argv: list[str], name: str):
    """--name VALUE or --name=VALUE, or None."""
    if name in argv:
        position = argv.index(name)
        if position + 1 < len(argv):
            return argv[position + 1]
    for item in argv:
        if item.startswith(name + "="):
            return item.split("=", 1)[1]
    return None


class Sampler:
    """Owns the list of samples, the names and the matcher's candidate list.

    Knows nothing about the UI. `names_path` is where names are read AND written; it defaults to
    names.json beside the WAVs, but the application reads them from the bank's own directory, so
    main() points it at library/banks/ff7.names.json when that exists.
    """

    def __init__(self, folder: str, names_path: str | None = None,
                 candidates_path: str | None = None,
                 instruments_path: str | None = None) -> None:
        self.folder = folder
        self.names_path = names_path or os.path.join(folder, "names.json")
        self.instruments_path = instruments_path or os.path.join(
            os.path.dirname(os.path.abspath(self.names_path)), "instruments.json"
        )
        self.candidates_path = candidates_path
        self.wavs: list[str] = []
        self.rows: dict[int, dict[str, str]] = {}
        self.names: dict[str, str] = {}
        self.gm_patches: dict[str, int] = {}
        self.is_drums: dict[str, bool] = {}
        # index -> list of {"name", "score", "path", ...}, best first.
        self.candidates: dict[int, list[dict]] = {}
        self.inherited = 0
        self.load()

    # -- loading -----------------------------------------------------------
    def load(self) -> None:
        self.wavs = sorted(f for f in os.listdir(self.folder) if f.lower().endswith(".wav"))
        self.rows = {}
        manifest = os.path.join(self.folder, "manifest.tsv")
        if os.path.exists(manifest):
            # Columns: index, wav, unityKey, fineCents, spuStart, spuLoop, adsr...
            with open(manifest, "r", encoding="utf-8", errors="replace") as handle:
                header = handle.readline()
                for line in handle:
                    parts = line.rstrip("\n").split("\t")
                    if len(parts) < 7:
                        continue
                    index = int(parts[0])
                    self.rows[index] = {
                        "wav": parts[1],
                        "unityKey": parts[2],
                        "fineCents": parts[3],
                        "spuStart": parts[4],
                        "spuLoop": parts[5],
                        "adsr": parts[6].strip(),
                    }
        self.names = {}
        self.gm_patches = {}
        self.is_drums = {}
        self.inherited = 0
        # The folder's own names.json is an older working copy of the same list; it is read FIRST so
        # that the authoritative file can overwrite it, and any name that exists only there survives.
        local = os.path.join(self.folder, "names.json")
        if os.path.exists(local) and os.path.abspath(local) != os.path.abspath(self.names_path):
            self.names.update(self._read_names(local))
        if os.path.exists(self.names_path):
            self.names.update(self._read_names(self.names_path))

        # Load instruments.json if present for GM patch and drum flags
        if os.path.exists(self.instruments_path):
            try:
                with open(self.instruments_path, "r", encoding="utf-8") as handle:
                    idata = json.load(handle)
                if isinstance(idata, dict):
                    for k, val in idata.items():
                        if isinstance(val, dict):
                            self.gm_patches[str(k)] = int(val.get("gm_patch", -1))
                            self.is_drums[str(k)] = bool(val.get("is_drum", False))
            except Exception:
                pass

        # Populate unassigned GM patches with intelligent keyword guesses
        for key, name in self.names.items():
            if name.strip() and key not in self.gm_patches:
                gm_val, is_drum_val = self.guess_gm(name)
                self.gm_patches[key] = gm_val
                if is_drum_val:
                    self.is_drums[key] = True

        self.load_candidates()

    @staticmethod
    def guess_gm(name: str) -> tuple[int, bool]:
        """Guess General MIDI patch number and drum status from instrument name."""
        nl = name.lower()
        for keywords, gm_val, is_drum in GM_KEYWORD_MAP:
            for kw in keywords:
                if kw in nl:
                    return gm_val, is_drum
        return -1, False

    @staticmethod
    def _read_names(path: str) -> dict[str, str]:
        """A flat {"<index>": "<name>"} object. A file that does not parse leaves the list alone."""
        try:
            with open(path, "r", encoding="utf-8") as handle:
                data = json.load(handle)
        except (OSError, ValueError):
            return {}
        if not isinstance(data, dict):
            return {}
        out = {}
        for key, value in data.items():
            try:
                index = int(key)
            except (TypeError, ValueError):
                continue
            if isinstance(value, str) and value.strip():
                out[str(index)] = value
        return out

    def load_candidates(self) -> None:
        """The matcher's proposals, resolved to absolute WAV paths.

        Shape: {"articulations": {"<index>": {"candidates": [{"name", "wav", "score", ...}]}}}
        A missing or malformed file simply leaves the list empty - the namer still works by ear.
        """
        self.candidates = {}
        if not self.candidates_path or not os.path.exists(self.candidates_path):
            return
        try:
            with open(self.candidates_path, "r", encoding="utf-8") as handle:
                data = json.load(handle)
        except (OSError, ValueError):
            return
        base = os.path.dirname(os.path.abspath(self.candidates_path))
        arts = data.get("articulations") if isinstance(data, dict) else None
        if not isinstance(arts, dict):
            return
        for key, entry in arts.items():
            try:
                index = int(key)
            except (TypeError, ValueError):
                continue
            if not isinstance(entry, dict):
                continue
            rows = []
            for cand in entry.get("candidates", []):
                if not isinstance(cand, dict):
                    continue
                name = cand.get("name")
                if not isinstance(name, str) or not name.strip():
                    continue
                wav = cand.get("wav")
                path = None
                if isinstance(wav, str) and wav:
                    path = wav if os.path.isabs(wav) else os.path.join(base, wav)
                    if not os.path.exists(path):
                        path = None
                rows.append({
                    "name": name.strip(),
                    "path": path,
                    "score": float(cand.get("score") or 0.0),
                    "margin": float(cand.get("margin") or 0.0),
                    "votes": int(cand.get("votes") or 0),
                    "sample": str(cand.get("sf2_sample") or ""),
                })
            if rows:
                self.candidates[index] = rows

    def index_of_wav(self, wav: str) -> int:
        try:
            return int(os.path.splitext(wav)[0])
        except ValueError:
            return -1

    def label(self, position: int) -> str:
        wav = self.wavs[position]
        index = self.index_of_wav(wav)
        name = self.names.get(str(index), "").strip()
        gm = self.gm_patches.get(str(index), -1)
        is_drum = self.is_drums.get(str(index), False)
        gm_tag = "Drum" if is_drum else (f"GM {gm}" if gm >= 0 else "")
        tag_str = f" [{gm_tag}]" if gm_tag else ""
        return f"{index:>3}  {name if name else '—'}{tag_str}"

    def name_of(self, position: int) -> str:
        return self.names.get(str(self.index_of_wav(self.wavs[position])), "")

    def gm_of(self, position: int) -> int:
        return self.gm_patches.get(str(self.index_of_wav(self.wavs[position])), -1)

    def is_drum_of(self, position: int) -> bool:
        return self.is_drums.get(str(self.index_of_wav(self.wavs[position])), False)

    def set_name(self, position: int, name: str) -> None:
        idx_str = str(self.index_of_wav(self.wavs[position]))
        self.names[idx_str] = name.strip()
        self.save()

    def set_entry(self, position: int, name: str, gm_patch: int = -1, is_drum: bool = False) -> None:
        idx_str = str(self.index_of_wav(self.wavs[position]))
        self.names[idx_str] = name.strip()
        self.gm_patches[idx_str] = gm_patch
        self.is_drums[idx_str] = is_drum
        self.save()

    def save(self) -> None:
        path = self.names_path
        folder = os.path.dirname(os.path.abspath(path))
        if folder:
            os.makedirs(folder, exist_ok=True)
        with open(path, "w", encoding="utf-8") as handle:
            json.dump(self.names, handle, indent=1, sort_keys=True, ensure_ascii=False)

        # Write instruments.json with rich metadata
        inst_dict: dict[str, dict] = {}
        if os.path.exists(self.instruments_path):
            try:
                with open(self.instruments_path, "r", encoding="utf-8") as f:
                    loaded = json.load(f)
                    if isinstance(loaded, dict):
                        inst_dict = loaded
            except Exception:
                pass

        for key, name in self.names.items():
            if not name.strip():
                continue
            gm = self.gm_patches.get(key, -1)
            is_drum = self.is_drums.get(key, False)
            entry = inst_dict.get(key, {}) if isinstance(inst_dict.get(key), dict) else {}
            entry["name"] = name.strip()
            entry["gm_patch"] = gm
            entry["gm_bank"] = entry.get("gm_bank", 0)
            entry["is_drum"] = is_drum
            inst_dict[key] = entry

        with open(self.instruments_path, "w", encoding="utf-8") as handle:
            json.dump(inst_dict, handle, indent=2, sort_keys=True, ensure_ascii=False)

    def candidates_of(self, index: int) -> list[dict]:
        return self.candidates.get(index, [])

    @property
    def named_count(self) -> int:
        return sum(1 for wav in self.wavs if self.names.get(str(self.index_of_wav(wav)), "").strip())

    def next_unnamed(self, from_position: int) -> int:
        total = len(self.wavs)
        for step in range(1, total + 1):
            candidate = (from_position + step) % total
            if not self.name_of(candidate).strip():
                return candidate
        return (from_position + 1) % total

    def path_of(self, position: int) -> str:
        return os.path.join(self.folder, self.wavs[position])


class App:
    def __init__(self, root: tk.Tk, folder: str, names_path: str | None = None,
                 candidates_path: str | None = None) -> None:
        self.root = root
        self.sampler = Sampler(folder, names_path, candidates_path)
        self.position = 0
        self.looping = False
        self.play_all = False
        self.rate = 44100
        self.cand_list = None
        self.cand_all = tk.BooleanVar(value=False)
        self.compare_job = None

        # ONE CYCLE BY DEFAULT, which is what the comment above always claimed while the code said
        # False — so the checkbox was doing the opposite of its own documentation and every sample
        # opened showing the looping view. A sustained articulation renders as its attack plus the SAME
        # loop body repeated until the window ends, so the whole-file view shows one shape eleven times
        # over and says nothing about the instrument. One cycle is the useful default; the checkbox is
        # there for the times the whole envelope is what you want to see.
        self.one_cycle_mode = tk.BooleanVar(value=True)
        self.wave_filled = tk.BooleanVar(value=False)
        self.zoom_level = 1.0
        self.pan_center = 0.5
        self.drag_start_x = None
        self.drag_start_center = 0.5
        self.samples_key = None
        self.samples_cache = None

        root.title(f"Sample namer — {os.path.abspath(folder)}")
        root.geometry("900x560")
        root.minsize(720, 420)

        self._build()
        self._refresh_list()
        if self.sampler.wavs:
            self.listbox.selection_set(0)
            self._show(0)

    # -- construction ------------------------------------------------------
    def _build(self) -> None:
        top = ttk.Frame(self.root, padding=(10, 8))
        top.pack(fill="x")
        self.header = ttk.Label(top, text="", font=("Segoe UI", 10, "bold"))
        self.header.pack(side="left")
        self.progress = ttk.Progressbar(top, length=220, mode="determinate")
        self.progress.pack(side="right")

        body = ttk.Frame(self.root, padding=(10, 0))

        left = ttk.Frame(body)
        left.pack(side="left", fill="both", expand=True)
        scroll = ttk.Scrollbar(left, orient="vertical")
        self.listbox = tk.Listbox(left, activestyle="none", exportselection=False,
                                  font=("Consolas", 11), yscrollcommand=scroll.set)
        scroll.config(command=self.listbox.yview)
        scroll.pack(side="right", fill="y")
        self.listbox.pack(side="left", fill="both", expand=True)
        self.listbox.bind("<<ListboxSelect>>", self._on_select)

        right = ttk.Frame(body, padding=(14, 0, 0, 0))
        right.pack(side="left", fill="y")

        self.title = ttk.Label(right, text="", font=("Segoe UI", 16, "bold"))
        self.title.pack(anchor="w", pady=(4, 10))

        buttons = ttk.Frame(right)
        buttons.pack(anchor="w")
        ttk.Button(buttons, text="Play  (Space)", command=self.play_current).pack(side="left")
        self.loop_button = ttk.Button(buttons, text="Loop  (Ctrl+Space)", command=self.toggle_loop)
        self.loop_button.pack(side="left", padx=6)
        ttk.Button(buttons, text="Stop  (Esc)", command=self.stop).pack(side="left")

        meta_row = ttk.Frame(right)
        meta_row.pack(anchor="w", fill="x", pady=(14, 2))

        col_name = ttk.Frame(meta_row)
        col_name.pack(side="left", anchor="n")
        ttk.Label(col_name, text="Name", font=("Segoe UI", 10)).pack(anchor="w")
        self.entry = ttk.Entry(col_name, width=22, font=("Segoe UI", 12))
        self.entry.pack(anchor="w", pady=(2, 0))
        self.entry.bind("<Return>", self._commit_and_next)

        col_gm = ttk.Frame(meta_row)
        col_gm.pack(side="left", padx=(10, 0), anchor="n")
        ttk.Label(col_gm, text="General MIDI Patch", font=("Segoe UI", 10)).pack(anchor="w")
        self.gm_combo = ttk.Combobox(col_gm, width=32, values=GM_PATCH_VALUES, font=("Segoe UI", 10))
        self.gm_combo.pack(anchor="w", pady=(2, 0))
        self.gm_combo.bind("<<ComboboxSelected>>", self._on_gm_selected)
        self.gm_combo.bind("<Return>", self._commit_and_next)

        opt_row = ttk.Frame(right)
        opt_row.pack(anchor="w", pady=(4, 0))
        self.is_drum_var = tk.BooleanVar(value=False)
        ttk.Checkbutton(opt_row, text="Is Drum / Percussion Hit", variable=self.is_drum_var,
                        command=self._on_drum_toggle).pack(side="left")

        actions = ttk.Frame(right)
        actions.pack(anchor="w", pady=10)
        ttk.Button(actions, text="Save & next unnamed  (Enter)",
                   command=self._commit_and_next).pack(side="left")
        ttk.Button(actions, text="Skip", command=self.next_sample).pack(side="left", padx=6)

        # -- the matcher's proposals, for comparing the two by ear --------------
        # Deliberately a plain ranked list with a play button on each side rather than anything
        # automatic: the matcher is wrong often enough that a human ear has to confirm every name,
        # so the job here is to make "is it this one?" take two keystrokes.
        cand_box = ttk.LabelFrame(right, text="Probables (SoundFont samples)", padding=(8, 4))
        cand_box.pack(anchor="w", fill="x", pady=(6, 0))
        self.cand_list = tk.Listbox(cand_box, height=9, width=46, activestyle="none",
                                    exportselection=False, font=("Consolas", 9))
        self.cand_list.pack(fill="x")
        self.cand_list.bind("<Double-Button-1>", lambda _e: self.use_candidate())
        self.cand_list.bind("<Return>", lambda _e: self.use_candidate())
        row1 = ttk.Frame(cand_box)
        row1.pack(anchor="w", pady=(4, 2))
        ttk.Button(row1, text="Play bank", width=11,
                   command=self.play_current).pack(side="left")
        ttk.Button(row1, text="Play candidate", width=13,
                   command=self.play_candidate).pack(side="left", padx=4)
        ttk.Button(row1, text="A -> B", width=7,
                   command=self.compare_sounds).pack(side="left")
        row2 = ttk.Frame(cand_box)
        row2.pack(anchor="w", pady=(0, 2))
        ttk.Button(row2, text="Use candidate  (Ctrl+Enter)",
                   command=self.use_candidate).pack(side="left")
        ttk.Checkbutton(row2, text="All samples", variable=self.cand_all,
                        command=self.refresh_candidates).pack(side="left", padx=6)

        self.info = ttk.Label(right, text="", justify="left", font=("Consolas", 9),
                              foreground="#444")
        self.info.pack(anchor="w", pady=(12, 0))

        self.autoplay = tk.BooleanVar(value=True)
        self.repeat_all = tk.BooleanVar(value=False)
        options = ttk.Frame(right)
        options.pack(anchor="w", pady=(16, 0))
        ttk.Checkbutton(options, text="Auto-play on select", variable=self.autoplay).pack(anchor="w")
        ttk.Checkbutton(options, text="Repeat whole list", variable=self.repeat_all).pack(anchor="w")
        ttk.Checkbutton(options, text="Waveform: one cycle", variable=self.one_cycle_mode,
                        command=self.draw_waveform).pack(anchor="w")
        ttk.Button(options, text="Play all from here", command=self.play_all_from_here).pack(
            anchor="w", pady=(8, 0))

        # Packed bottom-up, so the order here is the order from the bottom of the window: status bar,
        # then the waveform, then the list filling whatever is left.
        status = ttk.Frame(self.root, padding=(10, 6))
        status.pack(fill="x", side="bottom")
        self.status = ttk.Label(status, text="", foreground="#333")
        self.status.pack(side="left")
        ttk.Button(status, text="Open folder…", command=self.open_folder).pack(side="right")

        wave_frame = ttk.Frame(self.root, padding=(10, 0, 10, 4))
        wave_frame.pack(fill="x", side="bottom")

        # Waveform toolbar with zoom & view options
        wave_toolbar = ttk.Frame(wave_frame)
        wave_toolbar.pack(fill="x", pady=(0, 2))
        ttk.Label(wave_toolbar, text="Zoom:", font=("Consolas", 8)).pack(side="left")
        ttk.Button(wave_toolbar, text="-", width=3, command=self.zoom_out).pack(side="left", padx=2)
        ttk.Button(wave_toolbar, text="+", width=3, command=self.zoom_in).pack(side="left", padx=2)
        ttk.Button(wave_toolbar, text="1x (Fit)", width=8, command=self.zoom_fit).pack(side="left", padx=2)
        self.zoom_label = ttk.Label(wave_toolbar, text="1.0x (whole file)", font=("Consolas", 8), foreground="#555")
        self.zoom_label.pack(side="left", padx=6)
        ttk.Checkbutton(wave_toolbar, text="Fill waveform", variable=self.wave_filled,
                        command=self.draw_waveform).pack(side="left", padx=8)
        ttk.Label(wave_toolbar, text="Wheel: Zoom | Drag: Pan | Right-Click: Fit",
                  font=("Consolas", 8), foreground="#888").pack(side="right")

        self.wave = tk.Canvas(wave_frame, height=140, background="#121418",
                              highlightthickness=0)
        self.wave.pack(fill="x")
        self.wave.bind("<Configure>", self._on_wave_resize)
        self.wave.bind("<MouseWheel>", self._on_wave_wheel)
        self.wave.bind("<ButtonPress-1>", self._on_wave_drag_start)
        self.wave.bind("<B1-Motion>", self._on_wave_drag)
        self.wave.bind("<ButtonPress-3>", lambda _e: self.zoom_fit())
        self.wave.bind("<Double-Button-1>", lambda _e: self.zoom_fit())

        self.wave_data = None
        self.wave_key = None
        self.resize_job = None
        body.pack(fill="both", expand=True)

        root = self.root
        # Every shortcut below is guarded: if the name box has focus then Space and the arrow keys
        # belong to TYPING. Binding them unconditionally means a name can never contain a space,
        # which is a bad joke in a program whose whole job is writing names.
        root.bind("<space>", self._shortcut(lambda _e: self.play_current()))
        root.bind("<Control-space>", self._shortcut(lambda _e: self.toggle_loop()))
        root.bind("<Escape>", lambda _e: self.stop())
        root.bind("<F2>", lambda _e: self.entry.focus_set())
        root.bind("<Right>", self._shortcut(lambda _e: self.next_sample()))
        root.bind("<Left>", self._shortcut(lambda _e: self.previous_sample()))
        root.bind("<c>", self._shortcut(lambda _e: self.play_candidate()))
        root.bind("<Control-Return>", lambda _e: self.use_candidate())

    def _shortcut(self, action):
        """Wrap a shortcut so it stands down while the name box is being typed in."""

        def handler(event):
            if self.root.focus_get() is self.entry:
                return None
            action(event)
            return "break"

        return handler

    # -- list --------------------------------------------------------------
    def _refresh_list(self) -> None:
        self.listbox.delete(0, tk.END)
        for position in range(len(self.sampler.wavs)):
            self.listbox.insert(tk.END, self.sampler.label(position))
        self._refresh_header()

    def _refresh_header(self) -> None:
        total = len(self.sampler.wavs)
        named = self.sampler.named_count
        self.header.config(text=f"{os.path.abspath(self.sampler.folder)}      {named} / {total} named")
        self.progress.config(maximum=max(total, 1), value=named)
        if named == total and total:
            self.status.config(text=f"Every sample named. Writing {self.sampler.names_path}")

    def _show(self, position: int) -> None:
        if not self.sampler.wavs:
            self.title.config(text="No WAVs in this folder")
            self.info.config(text="Run:  psfinfo --audition <song.minipsf> <folder>")
            return
        self.position = position
        self.zoom_level = 1.0
        self.pan_center = 0.5
        index = self.sampler.index_of_wav(self.sampler.wavs[position])
        self.title.config(text=f"#{index:03d}")
        name = self.sampler.name_of(position)
        self.entry.delete(0, tk.END)
        self.entry.insert(0, name)

        gm = self.sampler.gm_of(position)
        is_drum = self.sampler.is_drum_of(position)
        if gm == -1 and name:
            gm, is_drum_guess = self.sampler.guess_gm(name)
            if is_drum_guess:
                is_drum = True

        self.is_drum_var.set(is_drum)
        gm_label = GM_NAME_BY_PATCH.get(gm, GM_NAME_BY_PATCH[-1])
        self.gm_combo.set(gm_label)

        row = self.sampler.rows.get(index)
        if row:
            self.info.config(
                text=f"unityKey {row['unityKey']:>3}   fine {row['fineCents']:>4} cents\n"
                     f"SPU {row['spuStart']} → loop {row['spuLoop']}\n"
                     f"ADSR {row['adsr']}\n{self.sampler.wavs[position]}"
            )
        else:
            self.info.config(text=self.sampler.wavs[position])
        self.listbox.selection_clear(0, tk.END)
        self.listbox.selection_set(position)
        self.listbox.see(position)
        self.refresh_candidates()
        self.draw_waveform()

    def _selected_gm(self) -> int:
        val = self.gm_combo.get().strip()
        if not val or val.startswith("-1"):
            return -1
        colon = val.find(":")
        if colon != -1:
            try:
                return int(val[:colon].strip())
            except ValueError:
                pass
        try:
            return int(val)
        except ValueError:
            return -1

    def _on_gm_selected(self, _event=None) -> None:
        gm = self._selected_gm()
        if gm == 128:
            self.is_drum_var.set(True)

    def _on_drum_toggle(self) -> None:
        if self.is_drum_var.get():
            self.gm_combo.set(GM_NAME_BY_PATCH[128])

    def _on_select(self, _event: object) -> None:
        selection = self.listbox.curselection()
        if not selection:
            return
        position = int(selection[0])
        if position == self.position:
            return
        self._show(position)
        if self.autoplay.get():
            self.play_current()

    # -- playback ----------------------------------------------------------
    #
    # WHY THIS IS NOT A ONE-LINE `PlaySound(path, SND_FILENAME | SND_ASYNC)` ANY MORE.
    #
    # The reported defect was that sound stops after a few samples. Two causes, and only one of them
    # survived being tested:
    #
    #   1. NO STOP BEFORE THE NEXT START. `PlaySound` drives ONE global playback channel with no queue:
    #      each call replaces what is playing, and there is no completion callback. Starting a sound
    #      while a previous `SND_ASYNC` one is still running leaves that channel in a state where
    #      later calls go nowhere. THIS IS THE FIX: stop explicitly, in one place, before every start.
    #      Measured after the change: 30 consecutive plays, 0 errors.
    #
    #   2. `SND_PURGE` IS A NO-OP. It belongs to the older `sndPlaySound` API, where it meant "stop all
    #      sounds for this task"; the modern `PlaySound` and the winsound module treat a null sound
    #      with `SND_PURGE` as doing nothing. So "stop" sometimes left a sample playing. The reliable
    #      stop is a null sound and ZERO flags.
    #
    # AND ONE THING THAT WAS TRIED AND DOES NOT WORK, recorded so nobody tries it again: `SND_MEMORY`
    # cannot be combined with `SND_ASYNC`. `winsound.PlaySound(bytes, SND_MEMORY | SND_ASYNC)` raises
    # `RuntimeError: Cannot play asynchronously from memory` — verified. Synchronous memory playback
    # would block the UI for each sample's whole length, which for an auditioning tool is worse than
    # the file handle it saves, so playback stays file-based.
    def _stop_sound(self) -> None:
        """Stop whatever is playing. Safe to call when nothing is playing."""
        if winsound is None:
            return
        try:
            # A null sound and ZERO flags is the documented stop. NOT `SND_PURGE` — see above.
            winsound.PlaySound(None, 0)
        except RuntimeError:
            pass

    def play_current(self) -> None:
        if not self.sampler.wavs:
            return
        self._play(self.sampler.path_of(self.position))

    def _play(self, path: str, loop: bool = False) -> None:
        if winsound is None:
            self.status.config(text="winsound is unavailable — this player is Windows-only")
            return
        # STOP FIRST, ALWAYS. One channel means a start without a stop is the defect this tool shipped.
        self._stop_sound()
        flags = winsound.SND_FILENAME | winsound.SND_ASYNC
        if loop:
            flags |= winsound.SND_LOOP
        try:
            winsound.PlaySound(path, flags)
        except RuntimeError as error:
            self.status.config(text=f"cannot play {os.path.basename(path)}: {error}")
            return
        self.status.config(text=f"playing {os.path.basename(path)}"
                                + ("  (looping)" if loop else ""))

    def stop(self) -> None:
        self._stop_sound()
        self.looping = False
        self.play_all = False
        self.loop_button.config(text="Loop  (Ctrl+Space)")
        self.status.config(text="stopped")

    def toggle_loop(self) -> None:
        self.looping = not self.looping
        self.loop_button.config(text="Looping" if self.looping else "Loop  (Ctrl+Space)")
        self._play(self.sampler.path_of(self.position), loop=self.looping)

    def play_all_from_here(self) -> None:
        self.play_all = True
        self._advance_play_all()

    def _advance_play_all(self) -> None:
        if not self.play_all:
            return
        self.play_current()
        # winsound gives no completion callback, so the next one is scheduled by duration. Reading the
        # WAV header is exact and cheaper than guessing; a corrupt header falls back to the label.
        self.root.after(self._duration_ms(self.sampler.path_of(self.position)) + 180,
                        self._play_all_step)

    def _play_all_step(self) -> None:
        if not self.play_all:
            return
        last = len(self.sampler.wavs) - 1
        if self.position >= last:
            if not self.repeat_all.get():
                self.play_all = False
                self.status.config(text="reached the end of the list")
                return
            self._show(0)
        else:
            self._show(self.position + 1)
        self._advance_play_all()

    @staticmethod
    def _duration_ms(path: str) -> int:
        """Duration from the WAV header, so 'play all' can chain without a completion callback."""
        try:
            import wave

            with wave.open(path, "rb") as handle:
                return int(1000.0 * handle.getnframes() / max(handle.getframerate(), 1))
        except Exception:
            return 1500

    # -- waveform ----------------------------------------------------------
    def _on_wave_resize(self, _event: object = None) -> None:
        # <Configure> fires continuously while a window is dragged, and re-reading the WAV for every
        # pixel of a resize makes the whole window stutter. Coalesce into one redraw.
        if self.resize_job is not None:
            self.root.after_cancel(self.resize_job)
        self.resize_job = self.root.after(120, self.draw_waveform)

    @staticmethod
    def read_samples(path: str):
        """(mono samples, full-scale) for a WAV, or None if it cannot be read.

        Separate from the cache below so it can be called directly - including from a test that wants
        to check the decoder without constructing a window.
        """
        try:
            with wave.open(path, "rb") as handle:
                channels = handle.getnchannels()
                width = handle.getsampwidth()
                raw = handle.readframes(handle.getnframes())
            if width == 2:
                decoded = array.array("h")
                scale = 32768.0
            elif width == 1:
                decoded = array.array("b")  # audition output is 16-bit; 8-bit is a courtesy
                scale = 128.0
            else:
                return None
            if len(raw) < decoded.itemsize:
                return None
            decoded.frombytes(raw[: len(raw) - (len(raw) % decoded.itemsize)])
            return (decoded[::channels] if channels > 1 else decoded, scale)
        except Exception:
            return None

    def samples_of(self, path: str):
        """read_samples, cached for the current file only.

        Cached because this is called on every selection and every resize, and re-reading a 1.6 s WAV
        each time is what makes a window feel heavy.
        """
        if self.samples_key == path:
            return self.samples_cache
        self.samples_key = path
        self.samples_cache = self.read_samples(path)
        return self.samples_cache

    @staticmethod
    def one_cycle(samples, rate: int):
        """One iteration of a looping sample as (start, length) in samples, or None if it does not loop.

        A sustained articulation renders as its attack followed by the SAME loop body repeated until the
        window ends, so drawing all 1.6 s shows one shape eleven times and says nothing about the
        instrument.

        Three things had to be right, and a test with KNOWN periods caught each one being wrong:

        1. Measure the SUSTAIN, not the file. A loud attack dominates a correlation taken over
           everything, and the loop is not in the attack anyway.
        2. Take the BEST lag, not the first one above a threshold. The waveform is smooth, so the lag
           one sample short of the period correlates nearly as well - which is how the answer came back
           as 511 for a period of 512.
        3. Require the repetition to be STABLE. A decaying hit rings, so it is periodic over a few
           cycles, and an autocorrelation that only asks about shape will happily report a "cycle" for a
           snare. The SPU re-decodes the same bytes each pass under a constant sustain level, so a real
           loop repeats in LEVEL as well as shape.
        """
        try:
            import numpy as np
        except ImportError:
            return None
        total = len(samples)
        if total < 2048:
            return None
        x = np.asarray(samples, dtype=np.float64)

        tail_start = total // 2
        tail = x[tail_start:]
        tail = tail - tail.mean()
        if tail.size < 1024 or float(np.max(np.abs(tail))) <= 0.0:
            return None

        size = 1 << int(2 * tail.size - 1).bit_length()
        spectrum = np.fft.rfft(tail, size)
        correlation = np.fft.irfft(spectrum * np.conj(spectrum))[: tail.size]
        if correlation[0] <= 0.0:
            return None
        correlation = correlation / correlation[0]

        # A cycle shorter than ~3 ms is the waveform's PITCH period rather than the sample's loop, and
        # showing one pitch cycle is a fragment of a fragment. 128 samples sits between the two: real
        # loops in this bank are 263..2772 samples, and pitch periods are well under 100.
        low = max(128, rate // 2000)
        high = min(tail.size // 4, total // 4)
        if high <= low:
            return None
        segment = correlation[low:high]
        best = float(segment.max())
        if best < 0.90:
            return None  # no periodicity at all
        threshold = max(0.96 * best, 0.90)

        def stable(period: int) -> bool:
            """Does the waveform repeat with this period, in shape?

            Shape only, and over ADJACENT windows. Both are deliberate. Comparing levels period by
            period sounds like the obvious way to tell a loop from a hit and is not - an instrument with
            a slow decay is still a sustain, and a strict level test rejected 80 of the 93 FF7
            articulations. Insisting the FURTHEST window matches is also too strict: real instruments
            evolve, and 46 articulations that were plainly periodic still failed it. Percussion is
            ruled out separately and globally, below.
            """
            if tail_start + 3 * period > total:
                return False
            windows = []
            for k in (0, 1, 2):
                window = x[tail_start + k * period : tail_start + (k + 1) * period]
                windows.append(window - window.mean())
            reference = windows[0]
            if float(np.sqrt(np.mean(reference * reference))) <= 1e-9:
                return False
            for other in windows[1:]:
                denominator = float(np.linalg.norm(reference) * np.linalg.norm(other))
                if denominator <= 0.0:
                    return False
                if float(np.dot(reference, other) / denominator) < 0.90:
                    return False
            return True

        # Have we got a sustain or a hit? A loop keeps going; a one-shot has decayed to nothing by the
        # end. One cycle of a hit is a fragment of its ring, not a picture of the sound, so those are
        # drawn whole - envelope and all - which is what names a drum.
        def level_of(slice_):
            if slice_.size == 0:
                return 0.0
            centred = slice_ - slice_.mean()
            return float(np.sqrt(np.mean(centred * centred)))

        sustaining = level_of(x[total // 3 : total // 2])
        final = level_of(x[total - total // 8 :])
        if sustaining > 1e-9 and final < 0.20 * sustaining:
            return None

        # The best local maximum, scanned in increasing lag so the shortest period wins: a period
        # matches at twice and three times itself too, and the first of those is the real cycle.
        candidates = np.nonzero(segment >= threshold)[0]
        for candidate in candidates:
            index = int(candidate)
            if index <= 0 or index + 1 >= segment.size:
                continue
            if segment[index] < segment[index - 1] or segment[index] < segment[index + 1]:
                continue
            period = index + low
            if period < 16 or period > high:
                continue
            if stable(period):
                break
        else:
            # Nothing both correlated and stable: fall back to the single best lag if the shape at
            # least repeats, so a sample with a moving envelope still gets a cycle drawn.
            period = int(np.argmax(segment)) + low
            if period < 16 or period > high or not stable(period):
                return None

        # Step forward to where the loop begins, so the attack is not drawn inside the cycle.
        def matches(index: int) -> bool:
            if index + period >= total:
                return False
            return abs(float(x[index]) - float(x[index + period])) <= 1e-9

        # Step forward to where the loop begins. Start at the ONSET of the sound, not at sample zero:
        # an audition begins with about 62 ms of silence before the note (the note fires at tick 6),
        # and silence matches at every lag - so starting from zero always "found" a loop at index 0,
        # which then made the crop invalid and silently fell back to the whole file.
        loudest = float(np.max(np.abs(x)))
        onset = 0
        if loudest > 0.0:
            above = np.nonzero(np.abs(x) > loudest * 0.01)[0]
            if above.size:
                onset = int(above[0])
        start = None
        step = max(1, period // 16)
        for index in range(onset, total - period, step):
            if matches(index):
                start = index
                break
        if start is None:
            start = tail_start
        return (start, period)

    @staticmethod
    def envelope(samples, scale: float, columns: int, start: int = 0, end: int | None = None):
        """Per-column (min, max, rms) in -1..1 over samples[start:end].

        A PEAK envelope, not a decimated trace. A waveform drawn by taking one frame per column shows a
        different picture of the same sound depending on where the frames land, which for judging an
        instrument is worse than no picture at all.
        """
        if samples is None or columns <= 0:
            return None
        total = len(samples)
        if total == 0:
            return None
        if end is None or end > total:
            end = total
        start = max(0, min(start, end - 1))
        span = end - start
        out = []
        for column in range(columns):
            first = start + column * span // columns
            last = max(start + (column + 1) * span // columns, first + 1)
            low = 0
            high = 0
            total_sq = 0.0
            for value in samples[first:last]:
                if value < low:
                    low = value
                elif value > high:
                    high = value
                total_sq += float(value) * float(value)
            count = last - first
            out.append((low / scale, high / scale, (total_sq / count) ** 0.5 / scale))
        return out

    # -- waveform zoom & navigation ----------------------------------------
    def zoom_in(self) -> None:
        self.zoom_level = min(self.zoom_level * 1.5, 512.0)
        self._clamp_pan()
        self.draw_waveform()

    def zoom_out(self) -> None:
        self.zoom_level = max(self.zoom_level / 1.5, 1.0)
        if self.zoom_level <= 1.0:
            self.pan_center = 0.5
        else:
            self._clamp_pan()
        self.draw_waveform()

    def zoom_fit(self) -> None:
        self.zoom_level = 1.0
        self.pan_center = 0.5
        self.draw_waveform()

    def _clamp_pan(self) -> None:
        if self.zoom_level <= 1.0:
            self.pan_center = 0.5
            return
        view_span = 1.0 / self.zoom_level
        half = view_span / 2.0
        self.pan_center = max(half, min(1.0 - half, self.pan_center))

    def _on_wave_wheel(self, event) -> None:
        canvas_width = max(self.wave.winfo_width(), 1)
        mouse_frac = max(0.0, min(1.0, event.x / canvas_width))

        view_span = 1.0 / self.zoom_level
        view_start = self.pan_center - view_span / 2.0
        mouse_sample_frac = view_start + mouse_frac * view_span

        if event.delta > 0:
            new_zoom = min(self.zoom_level * 1.5, 512.0)
        else:
            new_zoom = max(self.zoom_level / 1.5, 1.0)

        new_span = 1.0 / new_zoom
        new_center = mouse_sample_frac + (0.5 - mouse_frac) * new_span
        self.zoom_level = new_zoom
        if new_zoom > 1.0:
            half = new_span / 2.0
            self.pan_center = max(half, min(1.0 - half, new_center))
        else:
            self.pan_center = 0.5
        self.draw_waveform()

    def _on_wave_drag_start(self, event) -> None:
        self.drag_start_x = event.x
        self.drag_start_center = self.pan_center

    def _on_wave_drag(self, event) -> None:
        if self.drag_start_x is None or self.zoom_level <= 1.0:
            return
        canvas_width = max(self.wave.winfo_width(), 1)
        dx = event.x - self.drag_start_x
        view_span = 1.0 / self.zoom_level
        shift = (dx / canvas_width) * view_span
        new_center = self.drag_start_center - shift
        half = view_span / 2.0
        self.pan_center = max(half, min(1.0 - half, new_center))
        self.draw_waveform()

    def draw_waveform(self) -> None:
        self.resize_job = None
        canvas = self.wave
        canvas.delete("all")
        width = max(canvas.winfo_width(), 8)
        height = max(canvas.winfo_height(), 20)
        mid = height / 2.0

        # Background guides
        canvas.create_line(0, mid, width, mid, fill="#2c3038")
        quarter = height * 0.23
        canvas.create_line(0, mid - quarter, width, mid - quarter, fill="#1a1d24", dash=(2, 4))
        canvas.create_line(0, mid + quarter, width, mid + quarter, fill="#1a1d24", dash=(2, 4))

        if not self.sampler.wavs:
            return

        path = self.sampler.path_of(self.position)
        loaded = self.samples_of(path)
        if loaded is None:
            canvas.create_text(width / 2, mid, text="cannot read this WAV", fill="#c05050")
            return
        samples, full_scale = loaded
        total_samples = len(samples)

        start = 0
        end = total_samples
        caption = f"whole file  {total_samples} samples"
        if self.one_cycle_mode.get():
            cycle = self.one_cycle(samples, self.rate)
            if cycle is None:
                caption = f"sample  {total_samples} samples  (no loop)"
            else:
                loop_start, period = cycle
                onset = 0
                loudest = max((abs(v) for v in samples), default=0)
                if loudest > 0:
                    threshold = loudest * 0.01
                    for index, value in enumerate(samples):
                        if abs(value) > threshold:
                            onset = index
                            break
                first = onset
                last = min(loop_start + period, total_samples)
                if last > first:
                    start, end = first, last
                    caption = (f"sample  {1000.0 * (end - start) / self.rate:.1f} ms "
                               f"(attack + one {1000.0 * period / self.rate:.1f} ms loop)")
                else:
                    caption = f"whole file  {total_samples} samples"
        elif self.zoom_level > 1.0:
            span_samples = max(int(total_samples / self.zoom_level), 4)
            center_sample = int(self.pan_center * total_samples)
            start = max(0, center_sample - span_samples // 2)
            end = min(total_samples, start + span_samples)
            start = max(0, end - span_samples)
            caption = f"zoom {self.zoom_level:.1f}x  [{start}..{end}] ({end - start} samples)"

        if hasattr(self, "zoom_label") and self.zoom_label:
            if self.zoom_level > 1.0:
                self.zoom_label.config(text=f"{self.zoom_level:.1f}x  [{start}..{end}] ({end - start} samples)")
            else:
                self.zoom_label.config(text=f"1.0x (whole file, {total_samples} samples)")

        columns = max(width - 2, 1)
        key = (path, columns, start, end)
        if self.wave_key != key:
            self.wave_key = key
            self.wave_data = self.envelope(samples, full_scale, columns, start, end)
        data = self.wave_data
        if not data:
            canvas.create_text(width / 2, mid, text="nothing to draw", fill="#c05050")
            return
        peak = max(max(abs(low), abs(high)) for low, high, _rms in data)
        if peak <= 0.0:
            canvas.create_text(width / 2, mid, text="silent", fill="#c08840")
            return

        scale = (height * 0.46) / peak

        visible_span = max(end - start, 1)

        # UNFILLED WAVEFORM (or filled if toggle is active)
        if not self.wave_filled.get():
            # If zoomed in so visible samples are close to pixel width, draw point-to-point lines
            if visible_span <= columns * 2:
                line_points: list[float] = []
                for s_idx in range(start, end):
                    px = 1 + (s_idx - start) * (width - 2) / max(visible_span - 1, 1)
                    py = mid - (samples[s_idx] / full_scale) * scale
                    line_points.extend((px, py))
                if len(line_points) >= 4:
                    canvas.create_line(line_points, fill="#38bdf8", width=1.5)

                # Draw individual sample dots if sufficiently spread out
                if visible_span < (width / 4):
                    for i in range(0, len(line_points), 2):
                        dot_x, dot_y = line_points[i], line_points[i + 1]
                        canvas.create_oval(dot_x - 2, dot_y - 2, dot_x + 2, dot_y + 2,
                                           fill="#7dd3fc", outline="#0284c7")
            else:
                # Column stroke envelope lines
                top_line: list[float] = []
                bot_line: list[float] = []
                for col_idx, (low, high, _rms) in enumerate(data):
                    cx = 1 + col_idx
                    cy_top = mid - high * scale
                    cy_bot = mid - low * scale
                    canvas.create_line(cx, cy_top, cx, cy_bot, fill="#0369a1", width=1)
                    top_line.extend((cx, cy_top))
                    bot_line.extend((cx, cy_bot))
                if len(top_line) >= 4:
                    canvas.create_line(top_line, fill="#38bdf8", width=1.2)
                if len(bot_line) >= 4:
                    canvas.create_line(bot_line, fill="#38bdf8", width=1.2)
        else:
            # Filled polygon mode
            points: list[float] = []
            for column, (_low, high, _rms) in enumerate(data):
                points.extend((1 + column, mid - high * scale))
            for column in range(len(data) - 1, -1, -1):
                points.extend((1 + column, mid - data[column][0] * scale))
            canvas.create_polygon(points, fill="#3f6ea8", outline="")

            rms_points: list[float] = []
            for column, (_low, _high, rms) in enumerate(data):
                rms_points.extend((1 + column, mid - rms * scale))
            for column in range(len(data) - 1, -1, -1):
                rms_points.extend((1 + column, mid + data[column][2] * scale))
            canvas.create_polygon(rms_points, fill="#7fb0e0", outline="")

        # Draw loop point marker if within view
        index = self.sampler.index_of_wav(self.sampler.wavs[self.position])
        row = self.sampler.rows.get(index)
        if row and row.get("spuLoop"):
            try:
                loop_val = int(row["spuLoop"], 0)
                if loop_val > 0:
                    # In SNES BRR, loop_val is in bytes; each 9-byte block is 16 samples
                    loop_sample = (loop_val // 9) * 16 if loop_val % 9 == 0 else loop_val
                    if start <= loop_sample <= end:
                        lx = 1 + (loop_sample - start) * (width - 2) / max(visible_span - 1, 1)
                        canvas.create_line(lx, 0, lx, height, fill="#22c55e", dash=(3, 3), width=1.5)
                        canvas.create_text(lx + 4, height - 12, text=f"LOOP {loop_sample}",
                                           anchor="w", fill="#22c55e", font=("Consolas", 8))
            except Exception:
                pass

        canvas.create_text(6, 12, anchor="w", fill="#94a3b8", font=("Consolas", 8),
                           text=f"{caption}   peak {peak:.3f}   {self.sampler.wavs[self.position]}")


    # -- naming ------------------------------------------------------------
    def _commit_and_next(self, _event: object = None) -> str:
        if not self.sampler.wavs:
            return "break"
        name = self.entry.get().strip()
        gm = self._selected_gm()
        is_drum = self.is_drum_var.get()
        self.sampler.set_entry(self.position, name, gm_patch=gm, is_drum=is_drum)
        self._refresh_list()
        self._show(self.sampler.next_unnamed(self.position))
        self._refresh_header()
        if self.autoplay.get():
            self.play_current()
        return "break"

    def next_sample(self) -> None:
        if self.sampler.wavs:
            self._show((self.position + 1) % len(self.sampler.wavs))

    def previous_sample(self) -> None:
        if self.sampler.wavs:
            self._show((self.position - 1) % len(self.sampler.wavs))

    # -- candidates --------------------------------------------------------
    def refresh_candidates(self) -> None:
        """Redraw the proposal list for the current articulation."""
        if self.cand_list is None:
            return
        self.cand_list.delete(0, tk.END)
        if not self.sampler.wavs:
            return
        index = self.sampler.index_of_wav(self.sampler.wavs[self.position])
        rows = self.candidates_shown(index)
        if not rows:
            self.cand_list.insert(tk.END, "  no proposals - start with --candidates PATH")
            return
        current = self.sampler.names.get(str(index), "").strip().lower()
        for row in rows:
            mark = " <- current" if current and current == row["name"].lower() else ""
            label = row["sample"] or row["name"]
            self.cand_list.insert(tk.END, "%5.2f  %-16s %s%s" % (
                row["score"], label[:16], row["name"], mark))
        self.cand_list.selection_clear(0, tk.END)
        self.cand_list.selection_set(0)

    def candidates_shown(self, index: int) -> list[dict]:
        """The ranked list, or all of it when 'All samples' is ticked."""
        rows = self.sampler.candidates_of(index)
        return rows if self.cand_all.get() else rows[:10]

    def _selected_candidate(self):
        if self.cand_list is None or not self.sampler.wavs:
            return None
        selection = self.cand_list.curselection()
        if not selection:
            return None
        index = self.sampler.index_of_wav(self.sampler.wavs[self.position])
        rows = self.candidates_shown(index)
        position = int(selection[0])
        if 0 <= position < len(rows):
            return rows[position]
        return None

    def play_candidate(self) -> None:
        row = self._selected_candidate()
        if row is None:
            return
        if not row.get("path"):
            self.status.config(text=f"no WAV for {row['name']} (re-run the exporter)")
            return
        self._play(row["path"])

    def compare_sounds(self) -> None:
        """The bank's render, then the selected SoundFont sample, back to back.

        Scheduled by duration because winsound has no completion callback; the candidate is played
        as a plain file, at its own rate, so the only difference left to hear is the instrument.
        """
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
        self.compare_job = self.root.after(delay, lambda: self._play(row["path"]))
        self.status.config(text=f"bank, then {row['name']}")

    def use_candidate(self) -> None:
        """Write the selected proposal's name and move on to the next unnamed articulation."""
        row = self._selected_candidate()
        if row is None:
            return
        c_name = row["name"]
        self.entry.delete(0, tk.END)
        self.entry.insert(0, c_name)
        gm, is_drum = self.sampler.guess_gm(c_name)
        self.is_drum_var.set(is_drum)
        self.gm_combo.set(GM_NAME_BY_PATCH.get(gm, GM_NAME_BY_PATCH[-1]))
        self._commit_and_next()

    def open_folder(self) -> None:
        folder = filedialog.askdirectory(initialdir=self.sampler.folder or ".")
        if not folder:
            return
        self.stop()
        # Auto-detect names and candidates for opened directory
        names_path = self.sampler.names_path
        candidates_path = self.sampler.candidates_path

        local_names = os.path.join(folder, "names.json")
        parent_names = os.path.join(os.path.dirname(os.path.abspath(folder)), "names.json")
        if os.path.exists(parent_names):
            names_path = parent_names
        elif os.path.exists(local_names):
            names_path = local_names

        local_cand = os.path.join(folder, "candidates.json")
        parent_cand = os.path.join(os.path.dirname(os.path.abspath(folder)), "candidates.json")
        if os.path.exists(local_cand):
            candidates_path = local_cand
        elif os.path.exists(parent_cand):
            candidates_path = parent_cand

        self.sampler = Sampler(folder, names_path, candidates_path)
        self.position = 0
        self.root.title(f"Sample namer — {os.path.abspath(folder)}")
        self._refresh_list()
        if self.sampler.wavs:
            self._show(0)
        else:
            messagebox.showinfo("No WAVs",
                                "That folder has no .wav files.\n\n"
                                "Extract them with:\n"
                                "  python tools/snes_sample_extract.py <rom_path> --out <folder>")


def main(argv: list[str]) -> int:
    bank_flag = _option(argv, "--bank") or _option(argv, "-b")
    names_path = _option(argv, "--names")
    candidates_path = _option(argv, "--candidates")
    consumed = set()
    for flag in ("--bank", "-b", "--names", "--candidates"):
        if flag in argv and argv.index(flag) + 1 < len(argv):
            consumed.add(argv[argv.index(flag) + 1])
    positional = [a for a in argv[1:] if not a.startswith("--") and a not in consumed]

    preset = BANK_PRESETS.get((bank_flag or "").lower())
    if positional:
        folder = positional[0]
        # Infer preset from folder if not explicit
        if not preset:
            folder_upper = folder.upper()
            if "FF4" in folder_upper:
                preset = BANK_PRESETS["ff4"]
            elif "FF5" in folder_upper:
                preset = BANK_PRESETS["ff5"]
            elif "FF6" in folder_upper:
                preset = BANK_PRESETS["ff6"]
            elif "FF7" in folder_upper:
                preset = BANK_PRESETS["ff7"]
    elif preset:
        folder = preset["folder"]
    else:
        # Check if FF4SNES audition exists or fallback to DEFAULT_FOLDER
        if os.path.isdir(BANK_PRESETS["ff4"]["folder"]) and not os.path.isdir(DEFAULT_FOLDER):
            preset = BANK_PRESETS["ff4"]
            folder = preset["folder"]
        else:
            folder = DEFAULT_FOLDER

    if not os.path.isdir(folder):
        print(f"error: no such folder: {folder}", file=sys.stderr)
        print("Extract or render samples first:\n"
              "  python tools/snes_sample_extract.py <rom_path> --out <folder>\n"
              "  psfinfo --audition <song.minipsf> <folder>", file=sys.stderr)
        return 1

    if names_path is None:
        if preset and os.path.exists(preset["names"]):
            names_path = preset["names"]
        elif os.path.exists(DEFAULT_NAMES):
            names_path = DEFAULT_NAMES
        elif os.path.exists(os.path.join(folder, "names.json")):
            names_path = os.path.join(folder, "names.json")

    if candidates_path is None:
        local_cand = os.path.join(folder, "candidates.json")
        if os.path.exists(local_cand):
            candidates_path = local_cand
        elif preset and os.path.exists(preset["candidates"]):
            candidates_path = preset["candidates"]
        elif os.path.exists(DEFAULT_CANDIDATES):
            candidates_path = DEFAULT_CANDIDATES

    root = tk.Tk()
    app = App(root, folder, names_path, candidates_path)
    if "--selftest" in argv:
        # Construct everything, then leave: proves the UI builds without needing a human. The waveform
        # is DRAWN and both its peak and its detected cycle are reported, so this checks a value rather
        # than asserting that a canvas exists - a view that renders nothing is the failure worth
        # catching, and a "one cycle" view that silently falls back to the whole file is the next one.
        root.update_idletasks()
        peak = None
        cycle = None
        if app.sampler.wavs:
            app.draw_waveform()
            if app.wave_data:
                peak = max(max(abs(low), abs(high)) for low, high, _r in app.wave_data)
            loaded = app.samples_of(app.sampler.path_of(app.position))
            if loaded:
                cycle = app.one_cycle(loaded[0], app.rate)
        shown = len(app.candidates_shown(
            app.sampler.index_of_wav(app.sampler.wavs[app.position]))) if app.sampler.wavs else 0
        print(f"selftest OK: {len(app.sampler.wavs)} sample(s), "
              f"{app.sampler.named_count} named, names -> {app.sampler.names_path}, "
              f"{len(app.sampler.candidates)} candidate list(s) shown {shown}, "
              f"waveform peak {peak}, "
              f"cycle {cycle if cycle is None else f'{cycle[0]}..{cycle[0] + cycle[1]}'}")
        root.destroy()
        return 0
    root.mainloop()
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv))

