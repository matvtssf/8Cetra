"""Lead: verify an FF5 song opens end to end, cleanly. Runs the SAME openSpc a user's clicks call,
via the --spc flag, and asserts the loaded document has plausible content.

THE APP MUST BE RUN THROUGH tools/devshell.ps1, and that is not incidental: `akseq-qt.exe` is a Qt
binary and needs the Qt `bin` directory on PATH or it fails to start at all -- silently, as a Windows
GUI process with no console. That is why this drives PowerShell rather than calling the exe directly:
running it from a bare Python subprocess produces NO output, which reads exactly like a broken --spc
flag and is really a missing DLL.
"""
import os
import re
import subprocess
import sys

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
EXE = os.path.join(REPO, "build-ui", "ui", "akseq-qt.exe")

songs = ["218 The Silent Beyond.spc", "101 Ahead on our Way.spc", "127 Musica Machina.spc",
         "109 Requiem.spc", "ff6FierceBattle_ff5.spc"]
failures = 0


def check(ok, label, detail=""):
    global failures
    print("  %s  %s%s" % ("ok  " if ok else "FAIL", label, ("   " + detail) if detail else ""))
    if not ok:
        failures += 1


def run_spc(path):
    """--spc with the Qt DLL directory on PATH, returning (exit_code, combined_output).

    WHY NOT `tools/devshell.ps1`: that script needs `Enter-VsDevShell` and Windows PowerShell refuses
    to run it at all under the default execution policy ("running scripts is disabled on this
    system"). The app needs only ONE thing from that environment -- the Qt `bin` directory, which
    `akseq-qt.exe` loads its DLLs from -- so this puts that on PATH directly and touches no policy.
    Without it the process starts and dies with no output, which is indistinguishable from a broken
    --spc flag; that ambiguity is why this comment exists.
    """
    qt_candidates = []
    if os.environ.get('QTDIR'):
        qt_candidates.append(os.path.join(os.environ['QTDIR'], 'bin'))
    qt_candidates += [r'C:\Qt\6.12.0\win64_msvc2022_64\bin', r'C:\Qt\6.12.0\msvc2022_64\bin']
    qt_bin = next((p for p in qt_candidates if os.path.isdir(p)), qt_candidates[0])
    ps = (
        "$env:PATH = '%s;' + $env:PATH; & '%s' --spc '%s' --exit-after 1500 2>&1 | Out-String"
        % (qt_bin, EXE, path)
    )
    p = subprocess.run(["powershell", "-NoProfile", "-Command", ps],
                       capture_output=True, timeout=180)
    # WINDOWS POWERSHELL WRITES UTF-16LE, so decoding as UTF-8 yields NUL-interleaved text and the
    # regexes match nothing. Take the bytes and decode explicitly.
    raw = (p.stdout or b"") + (p.stderr or b"")
    for enc in ("utf-16-le", "utf-8", "cp1252"):
        try:
            text = raw.decode(enc)
            if text.count("\x00") == 0 and text.strip():
                return p.returncode, text
        except UnicodeDecodeError:
            continue
    return p.returncode, raw.decode("utf-8", errors="replace")


for name in songs:
    path = os.path.join(REPO, "FF5SNES", name)
    print("=== %s ===" % name)
    if not os.path.exists(path):
        print("  SKIP (fixture absent)")
        continue
    code, out = run_spc(path)
    # THE NON-FF5 FILE IS EXPECTED TO BE REFUSED, and the message must say why rather than the run
    # producing nothing, which would be indistinguishable from a crash.
    if name.startswith("ff6"):
        check("--spc:" in out, "the non-FF5 snapshot is refused with a sentence",
              next((ln.strip() for ln in out.splitlines() if ln.startswith("--spc:")), "")[:80])
        print()
        continue
    tracks = re.search(r"spc-tracks: (\d+)", out)
    check(bool(tracks), "spc-tracks is reported",
          tracks.group(0) if tracks else "NO OUTPUT AT ALL (check Qt PATH / devshell)")
    if not tracks:
        print()
        continue
    check(int(tracks.group(1)) >= 2, "the document has tracks", tracks.group(0))
    counts = re.findall(r"spc-track (\d+): notes=(\d+) ties=(\d+) rests=(\d+)", out)
    notes = sum(int(c[1]) for c in counts)
    ties = sum(int(c[2]) for c in counts)
    check(notes > 0, "the document has notes", "notes=%d ties=%d" % (notes, ties))
    # The tie class is the mechanism the whole FF5 round was asked about, so its survival through the
    # conversion is asserted rather than assumed from the note count.
    check(ties > 0, "ties survived the conversion (the $B4-$C2 class)", "ties=%d" % ties)
    label = re.search(r"spc-label: (.+)", out)
    check(bool(label), "the song is labelled", label.group(1).strip() if label else "")
    diags = re.findall(r"spc-diag: (.+)", out)
    check(len(diags) > 0, "the converter's diagnostics are carried through", "%d line(s)" % len(diags))
    print()

print(("%d check(s) failed" % failures) if failures else "all checks passed")
sys.exit(1 if failures else 0)
