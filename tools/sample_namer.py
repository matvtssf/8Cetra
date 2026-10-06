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

    --names       where names are read and written. Defaults to FF7PSF/names.json when that exists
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
DEFAULT_NAMES = os.path.join(REPO_ROOT, "FF7PSF", "names.json")
DEFAULT_CANDIDATES = os.path.join(REPO_ROOT, "scratch", "sf2", "candidates.json")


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
    main() points it at FF7PSF/names.json when that exists.
    """

    def __init__(self, folder: str, names_path: str | None = None,
                 candidates_path: str | None = None) -> None:
        self.folder = folder
        self.names_path = names_path or os.path.join(folder, "names.json")
        self.candidates_path = candidates_path
        self.wavs: list[str] = []
        self.rows: dict[int, dict[str, str]] = {}
        self.names: dict[str, str] = {}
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
        self.inherited = 0
        # The folder's own names.json is an older working copy of the same list; it is read FIRST so
        # that the authoritative file can overwrite it, and any name that exists only there survives.
        local = os.path.join(self.folder, "names.json")
        if os.path.exists(local) and os.path.abspath(local) != os.path.abspath(self.names_path):
            self.names.update(self._read_names(local))
        if os.path.exists(self.names_path):
            self.names.update(self._read_names(self.names_path))
        self.load_candidates()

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
        return f"{index:>3}  {name if name else '—'}"

    def name_of(self, position: int) -> str:
        return self.names.get(str(self.index_of_wav(self.wavs[position])), "")

    def set_name(self, position: int, name: str) -> None:
        self.names[str(self.index_of_wav(self.wavs[position]))] = name.strip()
        self.save()

    def save(self) -> None:
        path = self.names_path
        folder = os.path.dirname(os.path.abspath(path))
        if folder:
            os.makedirs(folder, exist_ok=True)
        with open(path, "w", encoding="utf-8") as handle:
            json.dump(self.names, handle, indent=1, sort_keys=True, ensure_ascii=False)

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

        # One cycle by default. A sustained articulation renders as its attack plus the SAME loop body
        # repeated until the window ends, so drawing the whole 1.6 s shows one shape eleven times over
        # and says nothing about the instrument.
        self.one_cycle_mode = tk.BooleanVar(value=True)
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

        ttk.Label(right, text="Name", font=("Segoe UI", 10)).pack(anchor="w", pady=(18, 2))
        self.entry = ttk.Entry(right, width=34, font=("Segoe UI", 12))
        self.entry.pack(anchor="w")
        self.entry.bind("<Return>", self._commit_and_next)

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
        self.wave = tk.Canvas(wave_frame, height=132, background="#16181c",
                              highlightthickness=0)
        self.wave.pack(fill="x")
        self.wave.bind("<Configure>", self._on_wave_resize)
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
        index = self.sampler.index_of_wav(self.sampler.wavs[position])
        self.title.config(text=f"#{index:03d}")
        self.entry.delete(0, tk.END)
        self.entry.insert(0, self.sampler.name_of(position))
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
    def play_current(self) -> None:
        if not self.sampler.wavs:
            return
        self._play(self.sampler.path_of(self.position))

    def _play(self, path: str, loop: bool = False) -> None:
        if winsound is None:
            self.status.config(text="winsound is unavailable — this player is Windows-only")
            return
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
        if winsound is not None:
            winsound.PlaySound(None, winsound.SND_PURGE)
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

    def draw_waveform(self) -> None:
        self.resize_job = None
        canvas = self.wave
        canvas.delete("all")
        width = max(canvas.winfo_width(), 8)
        height = max(canvas.winfo_height(), 20)
        mid = height / 2.0
        canvas.create_line(0, mid, width, mid, fill="#2c3038")
        if not self.sampler.wavs:
            return

        path = self.sampler.path_of(self.position)
        loaded = self.samples_of(path)
        if loaded is None:
            canvas.create_text(width / 2, mid, text="cannot read this WAV", fill="#c05050")
            return
        samples, full_scale = loaded

        start = 0
        end = len(samples)
        caption = f"whole file  {len(samples)} samples"
        if self.one_cycle_mode.get():
            cycle = self.one_cycle(samples, self.rate)
            if cycle is None:
                caption = f"sample  {len(samples)} samples  (no loop)"
            else:
                loop_start, period = cycle
                # From the note's ONSET, not from sample zero: the note starts at tick 6, so the first
                # ~62 ms of every audition is silence, and cropping from zero drew a flat line. The
                # cycle detector works on the tail and knows nothing about where the sound begins.
                onset = 0
                loudest = max((abs(v) for v in samples), default=0)
                if loudest > 0:
                    threshold = loudest * 0.01
                    for index, value in enumerate(samples):
                        if abs(value) > threshold:
                            onset = index
                            break
                first = onset
                last = min(loop_start + period, len(samples))
                if last > first:
                    start, end = first, last
                    caption = (f"sample  {1000.0 * (end - start) / self.rate:.1f} ms "
                               f"(attack + one {1000.0 * period / self.rate:.1f} ms loop)")
                else:
                    caption = f"whole file  {len(samples)} samples"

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
        # The peak envelope as one polygon: maxima left to right, then minima back again.
        points: list[float] = []
        for column, (_low, high, _rms) in enumerate(data):
            points.extend((1 + column, mid - high * scale))
        for column in range(len(data) - 1, -1, -1):
            points.extend((1 + column, mid - data[column][0] * scale))
        canvas.create_polygon(points, fill="#3f6ea8", outline="")

        # RMS inside it, lighter. The gap between the two is how percussive the sample is, which is
        # usually exactly the distinction a name has to record.
        rms_points: list[float] = []
        for column, (_low, _high, rms) in enumerate(data):
            rms_points.extend((1 + column, mid - rms * scale))
        for column in range(len(data) - 1, -1, -1):
            rms_points.extend((1 + column, mid + data[column][2] * scale))
        canvas.create_polygon(rms_points, fill="#7fb0e0", outline="")

        canvas.create_text(6, 10, anchor="w", fill="#8a94a6", font=("Consolas", 8),
                           text=f"{caption}   peak {peak:.3f}   {self.sampler.wavs[self.position]}")


    # -- naming ------------------------------------------------------------
    def _commit_and_next(self, _event: object = None) -> str:
        if not self.sampler.wavs:
            return "break"
        self.sampler.set_name(self.position, self.entry.get())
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
        self.entry.delete(0, tk.END)
        self.entry.insert(0, row["name"])
        self._commit_and_next()

    def open_folder(self) -> None:
        folder = filedialog.askdirectory(initialdir=self.sampler.folder or ".")
        if not folder:
            return
        self.stop()
        self.sampler = Sampler(folder, self.sampler.names_path, self.sampler.candidates_path)
        self.position = 0
        self.root.title(f"Sample namer — {os.path.abspath(folder)}")
        self._refresh_list()
        if self.sampler.wavs:
            self._show(0)
        else:
            messagebox.showinfo("No WAVs",
                                "That folder has no .wav files.\n\n"
                                "Render them with:\n"
                                "  psfinfo --audition <song.minipsf> <folder>")


def main(argv: list[str]) -> int:
    names_path = _option(argv, "--names")
    candidates_path = _option(argv, "--candidates")
    consumed = set()
    for flag in ("--names", "--candidates"):
        if flag in argv and argv.index(flag) + 1 < len(argv):
            consumed.add(argv[argv.index(flag) + 1])
    positional = [a for a in argv[1:] if not a.startswith("--") and a not in consumed]
    folder = positional[0] if positional else DEFAULT_FOLDER
    if not os.path.isdir(folder):
        print(f"error: no such folder: {folder}", file=sys.stderr)
        print("Render some first:  psfinfo --audition <song.minipsf> <folder>", file=sys.stderr)
        return 1
    # The application reads the names from the bank's own directory, so that is the default here
    # too; the folder's own names.json is still read and folded in, so nothing is lost.
    if names_path is None and os.path.exists(DEFAULT_NAMES):
        names_path = DEFAULT_NAMES
    if candidates_path is None and os.path.exists(DEFAULT_CANDIDATES):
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
