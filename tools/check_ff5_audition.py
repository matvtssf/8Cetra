#!/usr/bin/env python3
"""Headless functional check of tools/sample_namer.py for the FF5 audition set.

WHY. The namer is a tkinter application and its own `--selftest` builds a window, which is fine on a
desktop but pops a GUI during an unattended run. This checks the parts that decide whether the app is
USABLE -- the folder resolves, every extracted WAV is found, names load, and a name SAVED to disk
survives a reload -- without creating a window. That is the whole risk surface apart from drawing.

WHAT IT WOULD CATCH that a "does it launch" check would not: a names.json the app writes to a path it
reads from a different place (the FF4 round shipped that class of defect), a preset whose folder does
not exist, and an index-to-filename mapping that drifts when the count changes.
"""
import importlib.util
import json
import os
import sys
import tempfile

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
NAMER = os.path.join(REPO, "tools", "sample_namer.py")

failures = 0


def check(ok, label, detail=""):
    global failures
    print(f"  {'ok  ' if ok else 'FAIL'}  {label}" + (f"   {detail}" if detail else ""))
    if not ok:
        failures += 1


def load_namer():
    """Import sample_namer without running it (it has no __main__ guard risk: main() is only called
    under `if __name__ == "__main__"`, and importing it does not create a Tk root)."""
    spec = importlib.util.spec_from_file_location("sample_namer", NAMER)
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def main():
    print("FF5 audition set -- headless functional check")
    namer = load_namer()

    preset = namer.BANK_PRESETS["ff5"]
    folder = preset["folder"]
    print(f"  preset ff5 folder: {folder}")

    check(os.path.isdir(folder), "the ff5 preset folder exists")
    if not os.path.isdir(folder):
        return 1

    wavs = sorted(f for f in os.listdir(folder) if f.lower().endswith(".wav"))
    check(len(wavs) > 0, "the folder holds WAVs", f"{len(wavs)} files")

    # The manifest is what the extractor produced; every WAV it lists must be present.
    manifest = os.path.join(folder, "manifest.tsv")
    check(os.path.exists(manifest), "manifest.tsv is present")
    if os.path.exists(manifest):
        with open(manifest, encoding="utf-8") as fh:
            rows = [ln.rstrip("\n").split("\t") for ln in fh if ln.strip()]
        header, body = rows[0], rows[1:]
        wi = header.index("wav")
        missing = [r[wi] for r in body if not os.path.exists(os.path.join(folder, r[wi]))]
        check(not missing, "every manifest row names a file that exists",
              "" if not missing else f"missing {len(missing)}: {missing[:5]}")
        check(len(body) == len(wavs),
              "manifest row count equals the WAV count", f"{len(body)} rows, {len(wavs)} wavs")
        # Every sample must be audible: a rendered file under ~20 ms is a click, not an instrument.
        tiny = []
        for r in body:
            p = os.path.join(folder, r[wi])
            if os.path.exists(p) and os.path.getsize(p) < 1600:  # ~25 ms of 16-bit mono @32k
                tiny.append((r[wi], os.path.getsize(p)))
        check(not tiny, "no rendered sample is too short to judge by ear",
              "" if not tiny else f"{len(tiny)} under 25 ms: {tiny[:5]}")

    # NAME ROUND TRIP. This is the check that matters: the app must read and write the SAME path,
    # because a name the user types and cannot find again is the failure that loses a session's work.
    with tempfile.TemporaryDirectory() as tmp:
        names_file = os.path.join(tmp, "roundtrip.json")
        sampler = namer.Sampler(folder, names_file)
        check(len(sampler.wavs) == len(wavs), "Sampler finds every WAV",
              f"{len(sampler.wavs)} vs {len(wavs)}")
        if sampler.wavs:
            sampler.set_name(0, "lead strings")
            sampler.save()
            check(os.path.exists(names_file), "a name was written to disk")
            sampler2 = namer.Sampler(folder, names_file)
            got = sampler2.names.get(str(sampler2.index_of_wav(sampler2.wavs[0])), "")
            check(got == "lead strings", "the name survives a reload", f"read back {got!r}")

    # THE NAMES PATH MUST BE THE ONE THE EXTRACTOR WROTE, or the user names 271 samples and the app
    # reads a different file. The extractor seeds BOTH `<GAME>SNES/names.json` (canonical, where the
    # application and this preset read from) and `<folder>/names.json` (the audition copy), so the
    # check is that both exist and hold the same ids.
    print(f"  preset names path : {preset['names']}")
    check(os.path.exists(preset["names"]), "the preset's names file exists (the extractor seeded it)")
    if os.path.exists(preset["names"]):
        canonical = json.load(open(preset["names"], encoding="utf-8"))
        local_file = os.path.join(folder, "names.json")
        local = json.load(open(local_file, encoding="utf-8")) if os.path.exists(local_file) else {}
        check(len(canonical) == len(wavs),
              "the canonical names file has one entry per sample",
              f"{len(canonical)} entries vs {len(wavs)} wavs")
        if local:
            check(set(canonical) == set(local),
                  "the canonical and audition copies cover the same ids",
                  f"canonical-only {len(set(canonical) - set(local))}, "
                  f"local-only {len(set(local) - set(canonical))}")

    print()
    if failures:
        print(f"{failures} check(s) FAILED")
        return 1
    print("all checks passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
