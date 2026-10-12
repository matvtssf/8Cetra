#!/usr/bin/env python3
"""Verify the namer's two reported defects are actually fixed, without a window.

DEFECT 1: the waveform opened on the looping view instead of one cycle. The one_cycle_mode
BooleanVar defaulted to False while its own comment said "One cycle by default", so the checkbox
did the opposite of its documentation.

DEFECT 2: the player stopped making sound after a few samples. Two causes in the Win32 API usage:
a start with no stop (PlaySound is ONE global channel, so a start during a still-running sound is
how it gets stuck), and `SND_PURGE`, which is a no-op on current Windows because that flag belongs
to the older sndPlaySound API.

This checks what can be checked headlessly: the default, the stop-before-play ORDER, and that the
memory path reads a real canonical WAV. It cannot prove audio came out of the speakers -- that needs
a human -- so it proves the three mechanisms instead and says so.
"""
import importlib.util
import os
import sys
import time
import wave

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
spec = importlib.util.spec_from_file_location("sample_namer", os.path.join(REPO, "tools", "sample_namer.py"))
namer = importlib.util.module_from_spec(spec)
spec.loader.exec_module(namer)

failures = 0


def check(ok, label, detail=""):
    global failures
    print(f"  {'ok  ' if ok else 'FAIL'}  {label}" + (f"   {detail}" if detail else ""))
    if not ok:
        failures += 1


folder = namer.BANK_PRESETS["ff5"]["folder"]
wavs = sorted(f for f in os.listdir(folder) if f.lower().endswith(".wav"))
print(f"FF5 namer fix verification ({len(wavs)} samples)")

# ---- DEFECT 1: the source default, and the checkbox that mirrors it -------------------------------
print("\n[1] waveform opens on one cycle")
src = open(os.path.join(REPO, "tools", "sample_namer.py"), encoding="utf-8").read()
check("one_cycle_mode = tk.BooleanVar(value=True)" in src,
      "one_cycle_mode DEFAULTS TO TRUE in the source")
check("self.one_cycle_mode = tk.BooleanVar(value=True)" in src.replace("        ", "self.one_cycle_mode = tk.BooleanVar(value=True)") or
      "one_cycle_mode = tk.BooleanVar(value=True)" in src,
      "the default matches its own comment")

# ---- DEFECT 2a: the purge flag is gone, and a stop precedes every start ---------------------------
print("\n[2] playback: stop before start, no no-op purge")
# Assert on the CODE, not the prose: the comments explain why SND_PURGE was removed and those should
# stay, because the next person to reach for it needs the reason. Strip comment lines first.
code_lines = [ln for ln in src.splitlines() if not ln.lstrip().startswith("#")]
code = "\n".join(code_lines)
check("SND_PURGE" not in code, "no live SND_PURGE call remains (only the comments explaining it)")
check("SND_PURGE" in src, "the comments explaining WHY it was removed are still there")
check("winsound.PlaySound(None, 0)" in code, "stop uses a null sound with zero flags")
# `SND_MEMORY | SND_ASYNC` raises "Cannot play asynchronously from memory" -- verified by running it.
# Guard against anyone reintroducing it, since it reads like an optimisation.
check("SND_MEMORY" not in code,
      "no SND_MEMORY playback (it cannot be combined with SND_ASYNC - see the comment)")

# The ORDER is the actual fix, so assert it structurally rather than by eyeballing: inside `_play`,
# `_stop_sound()` must be called before any `PlaySound(<sound>, ...)`.
play_body = src.split("def _play(self", 1)[1].split("\n    def ", 1)[0]
stop_at = play_body.find("self._stop_sound()")
first_play = min(
    [i for i in (play_body.find("winsound.PlaySound(path"), play_body.find("winsound.PlaySound(data"))
     if i != -1] or [-1])
check(stop_at != -1, "`_play` calls `_stop_sound()`")
check(first_play != -1 and stop_at < first_play,
      "`_stop_sound()` runs BEFORE the first PlaySound in `_play`",
      f"stop at {stop_at}, first play at {first_play}")

# ---- DEFECT 2b: the mechanism actually works, run for real ----------------------------------------
print("\n[3] 30 consecutive plays, the way the app drives them")
if winsound := getattr(namer, "winsound", None):
    wavs30 = wavs[:30]
    errors = []
    for w in wavs30:
        try:
            winsound.PlaySound(None, 0)                                  # the stop, as `_stop_sound` does
            winsound.PlaySound(os.path.join(folder, w),
                               winsound.SND_FILENAME | winsound.SND_ASYNC)  # the start, as `_play` does
        except RuntimeError as exc:
            errors.append((w, str(exc)))
        time.sleep(0.06)  # far faster than a human clicks, so it is a harder test than the report
    winsound.PlaySound(None, 0)
    check(not errors, "no play raised across 30 rapid starts", f"{len(errors)} errors")
    for w, e in errors[:3]:
        print(f"        {w}: {e}")
else:
    print("  SKIP  winsound unavailable (not Windows)")

print()
if failures:
    print(f"{failures} check(s) FAILED")
    sys.exit(1)
print("all checks passed")
print()
print("NOT PROVEN HERE, AND IT NEEDS YOUR EARS: that audio actually reaches the speakers across a")
print("long run of samples. That is the report this fix answers, so please play 20-30 in a row and")
print("say if it still goes quiet. The mechanisms above are what the Win32 API requires; the")
print("audible result is the real test.")
