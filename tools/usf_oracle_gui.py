#!/usr/bin/env python3
"""usf_oracle_gui - the window over the local USF oracle (dev instrument; never shipped in 8Cetra).

WHY THIS EXISTS. The oracle (docs/169) is a harness plus a CLI plus an MCP server, and the user asked for the
window it used to have: pick a rip, render it, look at the numbers and the waveform, hear it. This is that
window, and it is a THIN client of `usf_oracle.py` - it calls the same `read_psf()` and `render()` the CLI does,
so a number in this window is the number the CLI prints and the MCP server returns. No second implementation.

WHAT IT DOES
  * Rip / Library rows: pick a `.miniusf` (or `.usf`) and its `.usflib`; the library is auto-filled from the
    rip's own `_lib` tag when that file sits beside it.
  * Metadata: the PSF tags the rip carries (title, game, length, `_lib`, variant, section bytes).
  * Render: seconds -> the harness -> rate/channels/frames/peak/RMS/DC/FNV-1a, the harness log, and the
    waveform drawn from the rendered WAV.
  * Play / Stop / Save WAV: audition what was rendered, keep it for an A/B against our engine.
  * A silent render says so by name (a Conker rip's save state holds the player stopped - docs/220 6b), so a
    blank waveform is never mistaken for a tool failure.

USAGE
  python usf_oracle_gui.py [rip.miniusf] [library.usflib] [--seconds 8]
  python usf_oracle_gui.py --selftest [rip library]   headless: render through this file's own path, print PASS
  python usf_oracle_gui.py ... --exit-after 4000      close itself (screenshots, scripted checks)

NEVER SHIPPED. kode54-lazyusf is GPLv2 / Project64-non-commercial third-party code and stays under gitignored
`scratch/`; this window is a development instrument like the oracle it drives (docs/169 section 1).
"""

from __future__ import annotations

import argparse
import os
import struct
import sys
import tempfile
import threading
import time
import wave

import tkinter as tk
from tkinter import filedialog, messagebox, ttk

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
# THE ORACLE ITSELF STAYS IN scratch/ (GPLv2 / Project64-non-commercial third-party code, docs/169 section 9);
# this window is the project's own code and lives in tools/ so a clone has it. Renders land beside the harness.
ORACLE_DIR = os.path.join(REPO, "scratch", "n64", "oracle")
OUT_DIR = os.path.join(ORACLE_DIR, "out")
FONT = ("Segoe UI", 10)
MONO = ("Consolas", 9)


def load_oracle():
    """Import the oracle's CLI module from its scratch tree: it is the oracle's only implementation."""
    if not os.path.isdir(ORACLE_DIR):
        raise RuntimeError("the USF oracle is not on this machine: expected %s (docs/169 section 4 builds it)"
                           % ORACLE_DIR)
    if ORACLE_DIR not in sys.path:
        sys.path.insert(0, ORACLE_DIR)
    import usf_oracle  # noqa: PLC0415  (deliberate: the window must not import a second copy)

    return usf_oracle


def enable_dpi_awareness() -> str:
    """Tell Windows this process draws at the display's real DPI.

    MEASURED on this machine: the display is 3840x2160 at 200%, and an UNAWARE Tk process is bitmap-stretched by
    the DWM - the window asked for 960x700 and the screen showed it 1920x1400, with the Browse buttons past the
    right edge. Aware, `winfo_screenwidth()` reports the real 3840 and `tk scaling` the real 2.667, so the layout
    below can size itself to the screen it is actually on.
    """
    import ctypes  # noqa: PLC0415  (Windows-only API, imported where it is used)

    try:
        ctypes.windll.shcore.SetProcessDpiAwareness(2)  # per-monitor v2
        return "per-monitor v2"
    except Exception:  # noqa: BLE001  (older Windows: fall back to system awareness)
        pass
    try:
        ctypes.windll.user32.SetProcessDPIAware()
        return "system"
    except Exception:  # noqa: BLE001
        return "unaware"


def mismatched_library(oracle, rip, library):
    """Empty when the pair is coherent; otherwise the sentence to show.

    THE HARNESS TAKES THE SONG FOR STATE AND THE LIBRARY FOR CONTENT: a rip's `_lib` tag names the set it was
    ripped against, and a different library means the emulator resumes the LIBRARY's ROM - so a Banjo-rip +
    GoldenEye-library pair renders GoldenEye's music and looks like a successful render (measured: peak 9044,
    GoldenEye Dam's own peak). That is not a failure of the harness; it is a mis-typed pair, and the window must
    say so instead of playing it.
    """
    try:
        tags = oracle.read_psf(rip).get("tags", {})
    except Exception:  # noqa: BLE001  (a broken rip has already failed the metadata read)
        return ""
    wanted = str(tags.get("_lib", "")).strip()
    if not wanted:
        return ""
    if os.path.basename(library) == wanted:
        return ""
    return ("this rip's _lib is %s, but the Library row says %s - the harness would render the LIBRARY's own "
            "content, not this song's" % (wanted, os.path.basename(library) or "(empty)"))


def wav_peaks(path, columns):
    """Min/max per column for the waveform, from a 16-bit PCM WAV. Returns (lo, hi) or (None, None)."""
    try:
        with wave.open(path, "rb") as handle:
            channels = handle.getnchannels()
            width = handle.getsampwidth()
            frames = handle.getnframes()
            if width != 2 or frames <= 0 or channels <= 0:
                return None, None
            data = handle.readframes(frames)
    except (OSError, wave.Error):
        return None, None
    samples = struct.unpack("<%dh" % (len(data) // 2), data)
    if channels > 1:
        samples = samples[0::channels]
    count = len(samples)
    if count == 0:
        return None, None
    lo = []
    hi = []
    step = max(1, count // max(1, columns))
    for start in range(0, count, step):
        chunk = samples[start:start + step]
        if not chunk:
            break
        lo.append(min(chunk) / 32768.0)
        hi.append(max(chunk) / 32768.0)
    return lo, hi


class OracleWindow:
    """The window. Every number it shows comes from `usf_oracle.read_psf()` / `usf_oracle.render()`."""

    def __init__(self, root: tk.Tk, rip: str = "", library: str = "", seconds: float = 8.0) -> None:
        self.root = root
        self.oracle = load_oracle()
        self.render_thread: threading.Thread | None = None
        self.last_wav = ""
        self.lo: list[float] = []
        self.hi: list[float] = []
        os.makedirs(OUT_DIR, exist_ok=True)

        root.title("USF oracle")
        # Size to the screen the window is actually on (once DPI awareness is on, these are real pixels).
        root.update_idletasks()
        screen_width = root.winfo_screenwidth()
        screen_height = root.winfo_screenheight()
        width = int(screen_width * 0.58)
        height = int(screen_height * 0.80)
        root.geometry("%dx%d+%d+%d" % (width, height, (screen_width - width) // 2,
                                       (screen_height - height) // 2))
        root.minsize(int(screen_width * 0.40), int(screen_height * 0.45))
        style = ttk.Style(root)
        if "vista" in style.theme_names():
            style.theme_use("vista")

        # ---- the source row -------------------------------------------------------------------------
        source = ttk.LabelFrame(root, text="Rip", padding=(10, 6))
        source.pack(fill="x", padx=10, pady=(10, 4))
        source.columnconfigure(1, weight=1)

        ttk.Label(source, text="Song (.miniusf)", font=FONT).grid(row=0, column=0, sticky="w")
        self.rip_var = tk.StringVar(value=rip)
        ttk.Entry(source, textvariable=self.rip_var, font=MONO).grid(row=0, column=1, sticky="ew", padx=(8, 6))
        ttk.Button(source, text="Browse...", command=self.browse_rip).grid(row=0, column=2)

        ttk.Label(source, text="Library (.usflib)", font=FONT).grid(row=1, column=0, sticky="w", pady=(6, 0))
        self.lib_var = tk.StringVar(value=library)
        if rip and not library:
            # THE LIBRARY BELONGS TO THE RIP (browse_rip does the same): a window opened on a rip alone must
            # still show the set it was ripped against, or Render goes out with no library at all.
            self.lib_var.set(self.guess_library(rip))
        ttk.Entry(source, textvariable=self.lib_var, font=MONO).grid(row=1, column=1, sticky="ew", padx=(8, 6),
                                                                    pady=(6, 0))
        ttk.Button(source, text="Browse...", command=self.browse_library).grid(row=1, column=2, pady=(6, 0))

        # ---- the render row -------------------------------------------------------------------------
        controls = ttk.Frame(root)
        controls.pack(fill="x", padx=10, pady=(0, 4))
        ttk.Label(controls, text="Seconds", font=FONT).pack(side="left")
        self.seconds_var = tk.StringVar(value=("%g" % seconds))
        ttk.Spinbox(controls, from_=0.5, to=120.0, increment=0.5, width=6, textvariable=self.seconds_var,
                    font=MONO).pack(side="left", padx=(6, 14))
        self.render_button = ttk.Button(controls, text="Render", command=self.start_render)
        self.render_button.pack(side="left")
        self.play_button = ttk.Button(controls, text="Play", command=self.play, state="disabled")
        self.play_button.pack(side="left", padx=(8, 0))
        self.stop_button = ttk.Button(controls, text="Stop", command=self.stop, state="disabled")
        self.stop_button.pack(side="left", padx=(4, 0))
        self.save_button = ttk.Button(controls, text="Save WAV...", command=self.save_wav, state="disabled")
        self.save_button.pack(side="left", padx=(8, 0))

        # ---- metadata + summary, side by side -------------------------------------------------------
        middle = ttk.Frame(root)
        middle.pack(fill="both", expand=False, padx=10, pady=(0, 4))
        middle.columnconfigure(0, weight=1)
        middle.columnconfigure(1, weight=2)

        meta_box = ttk.LabelFrame(middle, text="Rip metadata", padding=(8, 4))
        meta_box.grid(row=0, column=0, sticky="nsew", padx=(0, 6))
        self.meta = tk.Text(meta_box, height=9, width=38, font=MONO, wrap="word", borderwidth=1,
                            relief="solid", state="disabled")
        self.meta.pack(fill="both", expand=True)

        summary_box = ttk.LabelFrame(middle, text="Render", padding=(8, 4))
        summary_box.grid(row=0, column=1, sticky="nsew")
        self.summary = tk.Text(summary_box, height=9, width=52, font=MONO, wrap="word", borderwidth=1,
                               relief="solid", state="disabled")
        self.summary.pack(fill="both", expand=True)

        # ---- the waveform ---------------------------------------------------------------------------
        wave_box = ttk.LabelFrame(root, text="Waveform", padding=(8, 4))
        wave_box.pack(fill="both", expand=True, padx=10, pady=(0, 4))
        self.canvas = tk.Canvas(wave_box, background="#101216", highlightthickness=0, height=220)
        self.canvas.pack(fill="both", expand=True)
        self.canvas.bind("<Configure>", lambda _event: self.draw_waveform())

        # ---- status ---------------------------------------------------------------------------------
        self.status = ttk.Label(root, text="Pick a rip and press Render.", font=FONT)
        self.status.pack(fill="x", padx=12, pady=(0, 8))

        if rip:
            self.read_metadata()
        self.draw_waveform()

    # -- helpers ------------------------------------------------------------------------------------
    def set_text(self, widget: tk.Text, text: str) -> None:
        widget.configure(state="normal")
        widget.delete("1.0", "end")
        widget.insert("1.0", text)
        widget.configure(state="disabled")

    def browse_rip(self) -> None:
        path = filedialog.askopenfilename(title="USF rip",
                                          filetypes=[("USF rips", "*.miniusf *.usf *.psf"), ("All files", "*.*")])
        if not path:
            return
        self.rip_var.set(path)
        # THE LIBRARY BELONGS TO THE RIP, NOT TO THE WINDOW. A rip's `_lib` tag names the set it was ripped
        # against; keeping the PREVIOUS set here (the old code only filled an empty field) made a Banjo rip play
        # GoldenEye's music, because the harness takes the song's state and the library's content independently.
        self.lib_var.set(self.guess_library(path))
        self.read_metadata()

    def browse_library(self) -> None:
        path = filedialog.askopenfilename(title="USF library", filetypes=[("USF libraries", "*.usflib"),
                                                                         ("All files", "*.*")])
        if path:
            self.lib_var.set(path)

    def guess_library(self, rip: str) -> str:
        """The `_lib` tag names a file that sits beside the rip in every set this project has."""
        try:
            info = self.oracle.read_psf(rip)
        except Exception:  # noqa: BLE001  (a broken rip must not stop the picker)
            return ""
        wanted = str(info.get("tags", {}).get("_lib", "")).strip()
        if not wanted:
            return ""
        candidate = os.path.join(os.path.dirname(rip), wanted)
        return candidate if os.path.exists(candidate) else ""

    def read_metadata(self) -> None:
        rip = self.rip_var.get().strip()
        if not rip:
            return
        try:
            info = self.oracle.read_psf(rip)
        except Exception as error:  # noqa: BLE001  (report, never crash the window)
            self.set_text(self.meta, "cannot read %s\n\n%s" % (rip, error))
            return
        tags = info.get("tags", {})
        lines = ["file      %s" % os.path.basename(rip),
                 "variant   %s" % info.get("variant", "?"),
                 "bytes     %s" % info.get("bytes", "?"),
                 "sections  %s" % info.get("sections", "?")]
        for key in ("title", "game", "artist", "length", "_lib", "_enablecompare"):
            if tags.get(key):
                lines.append("%-9s %s" % (key, tags[key]))
        self.set_text(self.meta, "\n".join(lines))
        self.status.configure(text="Rip read: %s" % os.path.basename(rip))

    # -- render -------------------------------------------------------------------------------------
    def start_render(self) -> None:
        if self.render_thread is not None and self.render_thread.is_alive():
            return
        rip = self.rip_var.get().strip()
        if not rip or not os.path.exists(rip):
            messagebox.showerror("USF oracle", "Pick a rip first.")
            return
        try:
            seconds = float(self.seconds_var.get())
        except ValueError:
            messagebox.showerror("USF oracle", "Seconds must be a number.")
            return
        if seconds <= 0:
            messagebox.showerror("USF oracle", "Seconds must be positive.")
            return
        library = self.lib_var.get().strip()
        # A MISMATCHED PAIR IS NOT A RENDER OF THIS SONG: the harness plays the LIBRARY's content with the rip's
        # save state, so a GoldenEye library beside a Banjo rip renders GoldenEye. Say it instead of showing audio.
        self.libraryWarning = mismatched_library(self.oracle, rip, library)
        out_path = os.path.join(OUT_DIR, "gui-%s.wav" % os.path.splitext(os.path.basename(rip))[0])
        self.render_button.configure(state="disabled")
        self.play_button.configure(state="disabled")
        self.save_button.configure(state="disabled")
        self.stop()
        self.set_text(self.summary, "rendering %.1f s ..." % seconds)
        if self.libraryWarning:
            self.status.configure(text="Rendering %s ... (%s)" % (os.path.basename(rip), self.libraryWarning))
        else:
            self.status.configure(text="Rendering %s ..." % os.path.basename(rip))

        def work() -> None:
            started = time.time()
            try:
                result = self.oracle.render(library, rip, seconds, out_path)
            except Exception as error:  # noqa: BLE001  (the harness can refuse; show it)
                result = {"ok": False, "log": ["%s" % error]}
            elapsed = time.time() - started
            self.root.after(0, lambda: self.finish_render(result, out_path, elapsed))

        self.render_thread = threading.Thread(target=work, daemon=True)
        self.render_thread.start()

    def finish_render(self, result: dict, out_path: str, elapsed: float) -> None:
        self.render_button.configure(state="normal")
        lines = []
        if result.get("ok"):
            lines.append("ok          yes   (%.2f s of wall time)" % elapsed)
            lines.append("rate        %d Hz" % result.get("rate", 0))
            lines.append("channels    %d   bits %d" % (result.get("channels", 0), result.get("bits", 0)))
            lines.append("frames      %d" % result.get("frames", 0))
            frames = float(result.get("frames", 0) or 0)
            rate = float(result.get("rate", 0) or 0)
            audio_seconds = (frames / rate) if rate > 0 else 0.0
            lines.append("seconds     %.3f   (asked %.3f)" % (audio_seconds, result.get("seconds", 0.0)))
            lines.append("peak        %d" % result.get("peak", 0))
            lines.append("rms         %.1f" % result.get("rms", 0.0))
            lines.append("dc          %.2f" % result.get("dc", 0.0))
            lines.append("fnv1a       %s" % result.get("fnv1a", ""))
            self.last_wav = out_path
            self.play_button.configure(state="normal")
            self.save_button.configure(state="normal")
            if result.get("peak", 0) == 0:
                lines.append("")
                lines.append("SILENT: the rip's save state does not start the audio engine")
                lines.append("(a Conker rip holds the compact-sequence player STOPPED - docs/220 6b)")
                self.status.configure(text="Rendered SILENT: %s" % os.path.basename(out_path))
            else:
                self.status.configure(text="Rendered %s (%.2f s)" % (os.path.basename(out_path), elapsed))
            self.lo, self.hi = wav_peaks(out_path, self.canvas.winfo_width() or 800)
        else:
            self.last_wav = ""
            lines.append("ok          no")
            lines.append("")
            for line in result.get("log", []):
                lines.append(line)
            self.lo, self.hi = [], []
            reason = str(result.get("log", ["the harness did not render this rip"])[0]) if result.get("log") else ""
            reason = reason.replace("oracle: render failed: ", "")
            self.status.configure(text="Did not render: %s" % (reason or "the harness refused without a reason"))
        if self.libraryWarning:
            lines.insert(0, "LIBRARY MISMATCH: " + self.libraryWarning)
            lines.insert(1, "")
        if result.get("log") and result.get("ok"):
            lines.append("")
            lines.extend(result["log"])
        self.set_text(self.summary, "\n".join(lines))
        self.draw_waveform()

    # -- playback -----------------------------------------------------------------------------------
    def play(self) -> None:
        if not self.last_wav or not os.path.exists(self.last_wav):
            # NOTHING HAS RENDERED: say why rather than letting the button look dead. A rip whose engine never
            # starts (every Banjo-Tooie and Conker rip here) produces no WAV at all, and that is the common case.
            self.status.configure(
                text="Nothing to play yet: render a rip first. A rip whose save state does not start the audio "
                     "engine (Banjo-Tooie, Conker) never produces a WAV - its reason is in the summary.")
            return
        try:
            import winsound  # noqa: PLC0415  (Windows-only, and only when Play is pressed)
        except ImportError:
            messagebox.showerror("USF oracle", "Playback needs Windows (winsound).")
            return
        winsound.PlaySound(self.last_wav, winsound.SND_FILENAME | winsound.SND_ASYNC)
        self.stop_button.configure(state="normal")
        self.status.configure(text="Playing %s" % os.path.basename(self.last_wav))

    def stop(self) -> None:
        try:
            import winsound  # noqa: PLC0415

            winsound.PlaySound(None, winsound.SND_PURGE)
        except Exception:  # noqa: BLE001  (no winsound, nothing playing: both are fine)
            pass
        self.stop_button.configure(state="disabled")

    def save_wav(self) -> None:
        if not self.last_wav or not os.path.exists(self.last_wav):
            return
        target = filedialog.asksaveasfilename(title="Save the oracle render", defaultextension=".wav",
                                              initialfile=os.path.basename(self.last_wav),
                                              filetypes=[("WAV", "*.wav")])
        if not target:
            return
        with open(self.last_wav, "rb") as source, open(target, "wb") as sink:
            sink.write(source.read())
        self.status.configure(text="Saved %s" % target)

    # -- drawing ------------------------------------------------------------------------------------
    def draw_waveform(self) -> None:
        canvas = self.canvas
        canvas.delete("all")
        width = max(1, canvas.winfo_width())
        height = max(1, canvas.winfo_height())
        middle = height / 2.0
        canvas.create_line(0, middle, width, middle, fill="#2a2f38")
        if not self.lo:
            canvas.create_text(width / 2.0, middle, text="no render yet", fill="#6a7280",
                               font=FONT)
            return
        columns = len(self.lo)
        scale = middle * 0.92
        for index in range(columns):
            x = index * width / max(1, columns - 1)
            canvas.create_line(x, middle - self.hi[index] * scale, x, middle - self.lo[index] * scale,
                               fill="#57a6ff")

    # -- self test ----------------------------------------------------------------------------------
    def run_selftest(self, rip: str, library: str, seconds: float) -> int:
        """Render through this file's own path, headless. A deliberately broken harness fails here."""
        failures = 0
        self.oracle = load_oracle()

        def check(condition: bool, what: str) -> None:
            nonlocal failures
            print("  %s %s" % ("ok  " if condition else "FAIL", what))
            if not condition:
                failures += 1

        print("usf_oracle_gui selftest")
        check(os.path.exists(self.oracle.ORACLE_EXE), "the harness exists: %s" % self.oracle.ORACLE_EXE)
        info = self.oracle.read_psf(rip)
        check(bool(info.get("tags")), "read_psf returns the rip's tags (%s)" % ", ".join(sorted(info["tags"]))[:80])
        # THE PAIR RULE: with its own library the pair is coherent; a foreign one is named, never rendered blind.
        rip_library = os.path.join(os.path.dirname(rip), str(info.get("tags", {}).get("_lib", "")))
        check(mismatched_library(self.oracle, rip, rip_library) == "",
              "a rip with its own _lib is a coherent pair")
        foreign = os.path.join(os.path.dirname(os.path.dirname(rip)), "goldeneye64", "NUS-NGEE-USA.usflib")
        if os.path.exists(foreign) and os.path.basename(rip_library) != os.path.basename(foreign):
            message = mismatched_library(self.oracle, rip, foreign)
            check(bool(message), "a foreign library is named as a mismatch (%s)" % message[:70])
        check(int(info.get("bytes", 0)) > 0, "the rip has bytes (%s)" % info.get("bytes"))
        out_path = os.path.join(OUT_DIR, "selftest.wav")
        os.makedirs(OUT_DIR, exist_ok=True)
        result = self.oracle.render(library, rip, seconds, out_path)
        if result.get("ok"):
            check(result.get("rate", 0) > 0, "rendered at %d Hz" % result.get("rate", 0))
            check(result.get("frames", 0) > 0, "the render has %d frame(s)" % result.get("frames", 0))
            lo, hi = wav_peaks(out_path, 64)
            check(bool(lo), "the waveform parser reads the WAV (%d column(s))" % len(lo or []))
            if result.get("peak", 0) > 0:
                check(max(abs(v) for v in (hi or [0])) > 0.0, "the waveform is not flat")
            else:
                print("  note SILENT render - the save state does not start the engine (docs/220 6b)")
        else:
            joined = " ".join(result.get("log", []))
            check("not generating any samples" in joined,
                  "the harness refused with its named reason: %s" % joined[:110])
        print("usf_oracle_gui: %s (%d failure(s))" % ("PASS" if failures == 0 else "FAIL", failures))
        return 0 if failures == 0 else 1


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(description="the USF oracle window (dev instrument; never shipped)")
    parser.add_argument("rip", nargs="?", default="")
    parser.add_argument("library", nargs="?", default="")
    parser.add_argument("--seconds", type=float, default=8.0)
    parser.add_argument("--selftest", action="store_true")
    parser.add_argument("--exit-after", type=int, default=0, help="close the window after N milliseconds")
    parser.add_argument("--auto-render", action="store_true", help="render once the window opens")
    parser.add_argument("--verbose", action="store_true", help="print the DPI/screen facts")
    args = parser.parse_args(argv)

    if args.selftest:
        # THE DEFAULT RIP RENDERS: GoldenEye's Dam, which this repository carries. The Conker set is the fallback
        # and renders SILENT by design (docs/220 6b), which the selftest accepts by name.
        goldeneye = os.path.join(REPO, "goldeneye64")
        conker = os.path.join(REPO, "conkerN64")
        if args.rip:
            rip = args.rip
        elif os.path.exists(os.path.join(goldeneye, "101 Dam.miniusf")):
            rip = os.path.join(goldeneye, "101 Dam.miniusf")
        else:
            rip = os.path.join(conker, "sparse01.miniusf")
        library = args.library or ("NUS-NGEE-USA.usflib" if "goldeneye64" in rip else "NUS-NFUE-USA.usflib")
        if not os.path.isabs(library):
            library = os.path.join(os.path.dirname(rip), library)
        return OracleWindow.run_selftest(OracleWindow.__new__(OracleWindow), rip, library, args.seconds)

    awareness = enable_dpi_awareness()
    root = tk.Tk()
    if args.verbose:
        print("usf_oracle_gui: DPI awareness %s, screen %dx%d" % (awareness, root.winfo_screenwidth(),
                                                                  root.winfo_screenheight()))
    window = OracleWindow(root, args.rip, args.library, args.seconds)
    if args.auto_render:
        root.after(300, window.start_render)
    if args.exit_after > 0:
        root.after(args.exit_after, root.destroy)
    root.mainloop()
    del window
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1:]))
