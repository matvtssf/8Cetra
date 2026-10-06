#!/usr/bin/env python3
"""Play a folder of audition WAVs and name each one.

Built for the FF7 sample bank, which is ONE shared bank of 93 articulations, but it works on any
directory of WAVs. Pair it with:

    psfinfo --audition <a song.minipsf> <outdir>      # writes NNN.wav + manifest.tsv

Names are saved to names.json in the same directory after EVERY name, so closing the window or a
crash cannot lose work already done.

Controls
    click a row      play it (if Auto-play is on)
    Space            replay the current sample
    Ctrl+Space       play the current sample on a loop, so a sustained instrument can be judged
    Enter            save the name and move to the next unnamed one
    Esc              stop playback
    F2               jump to the name box
    left / right     previous / next sample

Usage
    python sample_namer.py [folder]         (default: scratch/audition)
"""

from __future__ import annotations

import json
import os
import sys
import tkinter as tk
from tkinter import filedialog, messagebox, ttk

try:
    import winsound
except ImportError:  # pragma: no cover - the project is Windows-first
    winsound = None

DEFAULT_FOLDER = os.path.join("scratch", "audition")


class Sampler:
    """Owns the list of samples and the names, and knows nothing about the UI."""

    def __init__(self, folder: str) -> None:
        self.folder = folder
        self.wavs: list[str] = []
        self.rows: dict[int, dict[str, str]] = {}
        self.names: dict[str, str] = {}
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
        names_path = os.path.join(self.folder, "names.json")
        if os.path.exists(names_path):
            with open(names_path, "r", encoding="utf-8") as handle:
                self.names = json.load(handle)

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
        path = os.path.join(self.folder, "names.json")
        with open(path, "w", encoding="utf-8") as handle:
            json.dump(self.names, handle, indent=1, sort_keys=True, ensure_ascii=False)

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
    def __init__(self, root: tk.Tk, folder: str) -> None:
        self.root = root
        self.sampler = Sampler(folder)
        self.position = 0
        self.looping = False
        self.play_all = False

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
        body.pack(fill="both", expand=True)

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

        self.info = ttk.Label(right, text="", justify="left", font=("Consolas", 9),
                              foreground="#444")
        self.info.pack(anchor="w", pady=(12, 0))

        self.autoplay = tk.BooleanVar(value=True)
        self.repeat_all = tk.BooleanVar(value=False)
        options = ttk.Frame(right)
        options.pack(anchor="w", pady=(16, 0))
        ttk.Checkbutton(options, text="Auto-play on select", variable=self.autoplay).pack(anchor="w")
        ttk.Checkbutton(options, text="Repeat whole list", variable=self.repeat_all).pack(anchor="w")
        ttk.Button(options, text="Play all from here", command=self.play_all_from_here).pack(
            anchor="w", pady=(8, 0))

        status = ttk.Frame(self.root, padding=(10, 6))
        status.pack(fill="x", side="bottom")
        self.status = ttk.Label(status, text="", foreground="#333")
        self.status.pack(side="left")
        ttk.Button(status, text="Open folder…", command=self.open_folder).pack(side="right")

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
            self.status.config(text="Every sample named. names.json is written next to the WAVs.")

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

    def open_folder(self) -> None:
        folder = filedialog.askdirectory(initialdir=self.sampler.folder or ".")
        if not folder:
            return
        self.stop()
        self.sampler = Sampler(folder)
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
    folder = argv[1] if len(argv) > 1 else DEFAULT_FOLDER
    if not os.path.isdir(folder):
        print(f"error: no such folder: {folder}", file=sys.stderr)
        print("Render some first:  psfinfo --audition <song.minipsf> <folder>", file=sys.stderr)
        return 1
    root = tk.Tk()
    app = App(root, folder)
    if "--selftest" in argv:
        # Construct everything, then leave: proves the UI builds without needing a human.
        root.update_idletasks()
        print(f"selftest OK: {len(app.sampler.wavs)} sample(s), "
              f"{app.sampler.named_count} named, folder {folder}")
        root.destroy()
        return 0
    root.mainloop()
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv))
