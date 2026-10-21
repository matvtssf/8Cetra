#!/usr/bin/env python3
"""The Chrono Trigger corpus census: every effect class the converter reports, over all 92 captures.

WHY THIS TOOL EXISTS. The converter already prints its own census -- `--report` emits one `spc-diag:` line
per converted/dropped/approximated effect class with a site count, an `spc-bank:` line with the bank's row
totals, and the sentence that says whether the ADSR envelope is still the family default. Until this tool
there was only a per-song log (the six named songs in `scratch/ct/diag_*.log`); the corpus-wide table the
handoff asks for (§0 "audited", §10 "the app's own report is an audit tool", §12 step 1) did not exist.
This tool batch-runs the app's own report over `CTSNES/*.spc` and turns the printed diagnostics into one
machine-readable census (JSON) plus a human-readable table (markdown), and its `--summary` mode ranks every
dropped/approximated class by corpus-wide site count so the audit names the rest of the defect set beyond
the six reported songs.

WHAT IT MEASURES, exactly (nothing is re-derived here -- the numbers are the app's own sentences):
  * per capture: route (the V4-CT reader vs a fallback import), track count, song length, loop end ticks,
    per-track note/tie/rest counts, the converter's diagnostic lines verbatim, the site counts parsed out
    of the tally lines (`N x <class>`), the echo ask/disagree sentence, and the slot-bank totals
    (articulations, tuned rows, rows without a tuning entry, PWM row, drum rows, ADSR-default sentence).
  * corpus-wide: every distinct tally class, aggregated across songs -- sites and the song list -- ranked
    with the dropped classes first. That ranking is the audit's defect-class table.

HOW IT RUNS THE APP (never builds it, never touches a GUI session):
  `akseq-qt.exe --spc "CTSNES\\<file>" --report --exit-after 9000`
  The report is printed before the window closes; `--exit-after` is the project's mandatory hang guard
  (AGENTS.md §7). Runs are bounded by a per-process timeout and may go `--jobs` at a time; the process is
  started directly from Python (never through a .cmd launcher, AGENTS.md §7) and no fixture is written.

USAGE
    python tools/ct_corpus_census.py                      # run all 92, write JSON + markdown
    python tools/ct_corpus_census.py --summary            # print the ranked corpus class table
    python tools/ct_corpus_census.py --reuse              # re-render the markdown/table from the JSON
    python tools/ct_corpus_census.py --only 105 --reuse   # filter the table (substring, any position)
    python tools/ct_corpus_census.py --jobs 4 --json PATH --markdown PATH --binary PATH

EXIT STATUS: 0 when every capture produced a report (an import that routes to a NON-CT reader, or an error,
is recorded in the JSON as a status and still exits 0 -- the census is the deliverable, and a "skip" is a
measured fact); 1 when the app or a fixture is missing, or when the JSON cannot be written.
"""
from __future__ import annotations

import argparse
import concurrent.futures
import datetime as _dt
import hashlib
import json
import os
import re
import subprocess
import sys

TOOLS_DIR = os.path.dirname(os.path.abspath(__file__))
REPO_ROOT = os.path.dirname(TOOLS_DIR)
DEFAULT_SPC_DIR = os.path.join(REPO_ROOT, "CTSNES")
DEFAULT_BINARY = os.path.join("build-ctdrv", "ui", "akseq-qt.exe")
DEFAULT_JSON = os.path.join(REPO_ROOT, "scratch", "ct", "census", "ct_corpus_census.json")
DEFAULT_MARKDOWN = os.path.join(REPO_ROOT, "scratch", "ct", "census", "CT_CORPUS_CENSUS.md")
EXPECTED_SPC_FILES = 92
EXIT_AFTER_MS = "9000"
DEFAULT_TIMEOUT_S = 90.0
FORMAT = "ct-corpus-census/1"

# THE EFFECT CLASSES THE TASK NAMES, IN THE ORDER THE HANDOFF USES THEM. The per-song `effectCounts` map
# always carries all of them (0 when the class does not occur), so a consumer can diff two runs without
# wondering whether a missing key means zero or unknown.
NAMED_EFFECTS = ("$C9", "$CB", "$CD", "$CE", "$D2", "$D3", "$DD", "$DE", "$DF", "$E0", "$E1",
                 "$F7", "$F8", "$FB", "$FC", "$D4", "$D5", "$DB")

# A TALLY LINE: `spc-diag: 6 x $CD pan slide dropped: ...`. The count is the site count for that class in
# that song. Lines without a leading `N x ` are free-form (vibrato tick logs, loop notes, the source
# driver sentence) and are kept verbatim but not tallied.
TALLY_RE = re.compile(r"^(\d+)\s+x\s+(.+)$")

# Disposition keywords, most severe first. A class whose sentence says "dropped" is a LOSS; the audit ranks
# those above everything else. The order here is also the sort order used by `--summary`.
DISPOSITIONS = (
    ("dropped", ("dropped", "drop ")),
    ("approximated", ("approximated", "cannot be represented exactly", "would be a guess",
                      "is a guess", "rectangle", "forced")),
    ("represented", ("represented as", "represented in", "marked on", "re-keyed", "folded")),
    ("converted", ("emitted as", "emitted with", "emitted through", "emitted in", "converted")),
    ("carried", ("kept", "carried across", "read", "used as")),
    ("other", ()),
)
DISPOSITION_RANK = {name: index for index, (name, _words) in enumerate(DISPOSITIONS)}

ECHO_RE = re.compile(r"echo:\s+(\d+)\s+track\(s\)\s+ask for echo and\s+(\d+)\s+do not")
ECHO_ROUTING_RE = re.compile(r"echo routing DISAGREES")
BANK_ARTS_RE = re.compile(r"(\d+)\s+articulation\(s\)")
BANK_SLOTS_RE = re.compile(r"for SRCN slot\(s\)\s+(\d+)\.\.(\d+)")
BANK_TUNED_RE = re.compile(r"per-slot tuning\s+(\d+)\s+row\(s\)")
BANK_UNTUNED_RE = re.compile(r"(\d+)\s+row\(s\)\s+left at the bank's default")
BANK_PWM_RE = re.compile(r"(\d+)\s+PWM row\(s\)")
BANK_DRUM_RE = re.compile(r"(\d+)\s+drum row\(s\)\s+\+\s+(\d+)\s+silent row")
BANK_HOLES_RE = re.compile(r"(\d+)\s+hole index/indices")
BANK_NAMED_RE = re.compile(r"(\d+)\s+row\(s\)\s+use the user's CT sample names")
BANK_FAULT_RE = re.compile(r"could not be tied to a DSP directory slot|NOTE: the slot-keyed map")
ADSR_DEFAULT = "the ADSR envelope is still the AKAO family default"

TRACK_RE = re.compile(r"^spc-track\s+(\d+):\s+notes=(\d+)\s+ties=(\d+)\s+rests=(\d+)\s+endTick=(\d+)")
TRACK_COUNT_RE = re.compile(r"^spc-tracks:\s+(\d+)")
LENGTH_TICKS_RE = re.compile(r"^spc-length-ticks:\s+(\d+)")
TRACK_BITS_RE = re.compile(r"^spc-track-bits:\s+(\d+)")
LABEL_RE = re.compile(r"^spc-label:\s+(.*)$")
SPC_RE = re.compile(r"^spc:\s+(.*)$")
MAPPING_RE = re.compile(r"^spc-mapping:\s+(.*)$")
BANK_RE = re.compile(r"^spc-bank:\s+(.*)$")
DIAG_RE = re.compile(r"^spc-diag:\s+(.*)$")
# The V4-CT reader's own opening sentence. Its presence is what says the file went through the CT import;
# its absence means the file was decoded by some other route (measured: 999 Ozzie Laugh goes to FF4).
CT_READER_MARK = "decoded from a Chrono Trigger .spc snapshot's ARAM"
CT_DRIVER_MARK = "source driver: Chrono Trigger's modified AKAO SNES V4"


def _utc_now() -> str:
    return _dt.datetime.now(_dt.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")


def sha256_file(path: str) -> str:
    digest = hashlib.sha256()
    with open(path, "rb") as handle:
        for chunk in iter(lambda: handle.read(1 << 20), b""):
            digest.update(chunk)
    return digest.hexdigest()


def git_head() -> str:
    try:
        out = subprocess.run(["git", "rev-parse", "HEAD"], cwd=REPO_ROOT, capture_output=True,
                             text=True, timeout=30, check=False)
        return out.stdout.strip() if out.returncode == 0 else ""
    except (OSError, subprocess.SubprocessError):
        return ""


# ---------------------------------------------------------------------------------------------------
# One capture: run the app's own report and parse it
# ---------------------------------------------------------------------------------------------------
def run_report(binary: str, spc_rel: str, timeout_s: float) -> dict:
    """Run the app once and return its stdout/stderr/exit status; never raises for a slow or failing run."""
    command = [os.path.abspath(binary), "--spc", spc_rel, "--report", "--exit-after", EXIT_AFTER_MS]
    try:
        completed = subprocess.run(command, cwd=REPO_ROOT, capture_output=True, timeout=timeout_s,
                                   check=False)
    except subprocess.TimeoutExpired:
        return {"status": "timeout", "exitCode": None, "stdout": "", "stderr":
                "the report did not finish within %.0f s (the app's own exit guard is %s ms)"
                % (timeout_s, EXIT_AFTER_MS)}
    except OSError as exc:
        return {"status": "error", "exitCode": None, "stdout": "", "stderr": "cannot start the app: %s" % exc}
    stdout = completed.stdout.decode("utf-8", "replace")
    stderr = completed.stderr.decode("utf-8", "replace")
    status = "ok" if completed.returncode == 0 else "error"
    return {"status": status, "exitCode": completed.returncode, "stdout": stdout, "stderr": stderr}


def classify_disposition(text: str) -> str:
    lowered = text.lower()
    for name, words in DISPOSITIONS:
        if not words:
            continue
        if any(word in lowered for word in words):
            return name
    return "other"


def first_command(text: str) -> str:
    match = re.search(r"\$[0-9A-Fa-f]{2}", text)
    return match.group(0).upper() if match else ""


def class_key(count: int, text: str) -> str:
    """The stable identity of one tally class: command + disposition + the sentence with the count removed.

    The sentence is the app's own template, so two songs with the same class produce the same key. A few
    templates vary (they interpolate a tick or a count) -- those are rare and are kept verbatim rather
    than normalised, because a wrong normalisation would merge two different classes.
    """
    command = first_command(text)
    return "%s|%s|%s" % (command or "-", classify_disposition(text), text)


def parse_report(text: str) -> dict:
    """Every fact the report prints about one capture; absent facts stay None/0 rather than raising."""
    facts = {
        "title": "", "tracks": None, "lengthTicks": None, "trackBits": None,
        "trackStats": [], "diagnostics": [], "tallies": [], "mapping": "",
        "echo": {"ask": None, "doNot": None, "disagrees": False, "raw": ""},
        "bank": {"raw": "", "articulations": None, "slotLow": None, "slotHigh": None,
                 "tunedRows": None, "untunedRows": None, "pwmRows": None, "drumRows": None,
                 "silentRows": None, "holeIndices": None, "namedRows": None,
                 "programEqualsSlot": False, "slotKeyed": True, "adsrDefaultSentence": False},
        "route": "unknown",
    }
    ct_reader = False
    ct_driver = False
    other_markers = []
    for raw_line in text.splitlines():
        line = raw_line.strip()
        if not line:
            continue
        match = SPC_RE.match(line)
        if match:
            facts["spc"] = match.group(1).strip()
            continue
        match = LABEL_RE.match(line)
        if match:
            facts["title"] = match.group(1).strip()
            continue
        match = TRACK_COUNT_RE.match(line)
        if match:
            facts["tracks"] = int(match.group(1))
            continue
        match = LENGTH_TICKS_RE.match(line)
        if match:
            facts["lengthTicks"] = int(match.group(1))
            continue
        match = TRACK_BITS_RE.match(line)
        if match:
            facts["trackBits"] = int(match.group(1))
            continue
        match = TRACK_RE.match(line)
        if match:
            facts["trackStats"].append({
                "track": int(match.group(1)), "notes": int(match.group(2)),
                "ties": int(match.group(3)), "rests": int(match.group(4)),
                "endTick": int(match.group(5)),
            })
            continue
        match = MAPPING_RE.match(line)
        if match:
            facts["mapping"] = match.group(1).strip()
            continue
        match = BANK_RE.match(line)
        if match:
            facts["bank"]["raw"] = match.group(1).strip()
            continue
        match = DIAG_RE.match(line)
        if match:
            diag = match.group(1).strip()
            facts["diagnostics"].append(diag)
            if CT_READER_MARK in diag:
                ct_reader = True
            if CT_DRIVER_MARK in diag:
                ct_driver = True
            if "FF5" in diag or "FF4 " in diag or "FF4 " in diag:
                other_markers.append("ff-family")
            echo = ECHO_RE.search(diag)
            if echo:
                facts["echo"]["ask"] = int(echo.group(1))
                facts["echo"]["doNot"] = int(echo.group(2))
                facts["echo"]["raw"] = diag
            if ECHO_ROUTING_RE.search(diag):
                facts["echo"]["disagrees"] = True
            tally = TALLY_RE.match(diag)
            if tally:
                facts["tallies"].append({
                    "count": int(tally.group(1)), "text": tally.group(2).strip(),
                    "command": first_command(tally.group(2)),
                    "disposition": classify_disposition(tally.group(2)),
                })
            continue
    # The bank line's totals: numbers, never a judgment.
    bank = facts["bank"]
    raw = bank["raw"]
    if raw:
        match = BANK_ARTS_RE.search(raw)
        if match:
            bank["articulations"] = int(match.group(1))
        match = BANK_SLOTS_RE.search(raw)
        if match:
            bank["slotLow"] = int(match.group(1))
            bank["slotHigh"] = int(match.group(2))
        match = BANK_TUNED_RE.search(raw)
        if match:
            bank["tunedRows"] = int(match.group(1))
        match = BANK_UNTUNED_RE.search(raw)
        if match:
            bank["untunedRows"] = int(match.group(1))
        match = BANK_PWM_RE.search(raw)
        if match:
            bank["pwmRows"] = int(match.group(1))
        match = BANK_DRUM_RE.search(raw)
        if match:
            bank["drumRows"] = int(match.group(1))
            bank["silentRows"] = int(match.group(2))
        match = BANK_HOLES_RE.search(raw)
        if match:
            bank["holeIndices"] = int(match.group(1))
        match = BANK_NAMED_RE.search(raw)
        if match:
            bank["namedRows"] = int(match.group(1))
        bank["programEqualsSlot"] = "PROGRAM == SLOT" in raw
        bank["slotKeyed"] = not bool(BANK_FAULT_RE.search(raw))
        bank["adsrDefaultSentence"] = ADSR_DEFAULT in raw
    if ct_reader:
        facts["route"] = "ct_v4"
    elif ct_driver:
        facts["route"] = "ct_v4_unwalked"
    elif facts["bank"]["raw"].startswith("FF4"):
        facts["route"] = "ff4"
    elif facts["bank"]["raw"].startswith("FF5"):
        facts["route"] = "ff5"
    else:
        facts["route"] = "other" if facts["trackStats"] or facts["diagnostics"] else "unknown"

    # Per-class site counts for the named commands, plus the dropped-site total. A tally's count is the
    # number of SITES in that song; the effect classes the task names are the ones the handoff tracks.
    effect_counts = {command: 0 for command in NAMED_EFFECTS}
    dropped_sites = 0
    other_class_sites = 0
    for tally in facts["tallies"]:
        if tally["disposition"] == "dropped":
            dropped_sites += tally["count"]
        else:
            other_class_sites += tally["count"]
        for command in NAMED_EFFECTS:
            if command in tally["text"] or ("$-" == command):
                effect_counts[command] += tally["count"]
    facts["effectCounts"] = effect_counts
    facts["droppedSites"] = dropped_sites
    facts["nonDroppedTallySites"] = other_class_sites
    return facts


def census_one(binary: str, spc_path: str, spc_dir: str, timeout_s: float) -> dict:
    """One capture's census record, including the run status and any error/refusal text."""
    name = os.path.basename(spc_path)
    spc_abs = os.path.abspath(spc_path)
    # The app is run from the repository root and handed a path relative to it, so the report's own
    # `spc:` line is stable across machines (and the report never depends on an absolute temp path).
    spc_rel = os.path.relpath(spc_abs, REPO_ROOT)
    run = run_report(binary, spc_rel, timeout_s)
    record = {
        "file": name,
        "spcRel": spc_rel,
        "bytes": os.path.getsize(spc_path),
        "sha256": sha256_file(spc_path),
        "status": run["status"],
        "exitCode": run["exitCode"],
        "stderr": run["stderr"].strip()[:2000],
    }
    # THE REFUSAL/ERROR TEXT, kept for any capture that does not come back as a normal CT report. A
    # refusal is a PASS condition when it is the named one (docs/94), so its sentence must survive into
    # the census rather than being reduced to a status word.
    if run["status"] != "ok":
        lines = []
        for line in (run["stdout"] + "\n" + run["stderr"]).splitlines():
            text = line.strip()
            if text and ("spc" in text.lower() or "refus" in text.lower() or "error" in text.lower()):
                lines.append(text[:400])
        record["reportText"] = lines[:12]
    if run["status"] == "ok":
        facts = parse_report(run["stdout"])
        record.update(facts)
        # A report that produced no track count or no diagnostic lines did not import the song, whatever
        # the exit code said; a capture outside the V4-CT reader is a measured misroute worth naming.
        if record["tracks"] is None:
            record["status"] = "no-report"
        elif record["route"] != "ct_v4":
            record["status"] = "wrong-driver"
        else:
            record["status"] = "ok"
        record["missingBank"] = not bool(record["bank"]["raw"])
        record["missingReader"] = not record["diagnostics"]
    else:
        record["tracks"] = None
    return record


# ---------------------------------------------------------------------------------------------------
# Corpus aggregation
# ---------------------------------------------------------------------------------------------------
def aggregate(files: list) -> dict:
    """Corpus-wide classes: one entry per distinct tally sentence, sites summed, songs listed."""
    classes = {}
    for record in files:
        for tally in record.get("tallies") or []:
            key = class_key(tally["count"], tally["text"])
            entry = classes.get(key)
            if entry is None:
                entry = {
                    "key": key,
                    "command": tally["command"],
                    "disposition": tally["disposition"],
                    "sites": 0,
                    "songs": [],
                    "sentence": tally["text"],
                }
                classes[key] = entry
            entry["sites"] += tally["count"]
            if record["file"] not in entry["songs"]:
                entry["songs"].append(record["file"])
    ranked = sorted(classes.values(),
                    key=lambda item: (DISPOSITION_RANK.get(item["disposition"], 99),
                                      -item["sites"], item["sentence"]))
    for rank, entry in enumerate(ranked):
        entry["rank"] = rank + 1
    total_sites = sum(entry["sites"] for entry in ranked)
    dropped = [entry for entry in ranked if entry["disposition"] == "dropped"]
    by_disposition = {}
    for entry in ranked:
        bucket = by_disposition.setdefault(entry["disposition"], {"classes": 0, "sites": 0})
        bucket["classes"] += 1
        bucket["sites"] += entry["sites"]
    return {
        "distinctClasses": len(ranked),
        "totalTallySites": total_sites,
        "droppedClasses": len(dropped),
        "droppedSites": sum(entry["sites"] for entry in dropped),
        "byDisposition": by_disposition,
        "classes": ranked,
    }


def command_matrix(files: list) -> dict:
    """Per named command: how many songs carry it and the site total (the audit's repeat-rate table)."""
    matrix = {}
    for command in NAMED_EFFECTS:
        songs = [record["file"] for record in files
                 if (record.get("effectCounts") or {}).get(command)]
        sites = sum((record.get("effectCounts") or {}).get(command, 0) for record in files)
        matrix[command] = {"songs": len(songs), "sites": sites, "songFiles": songs}
    return matrix


def build_census(binary: str, spc_dir: str, jobs: int, timeout_s: float, only: str = "") -> dict:
    spc_paths = sorted(
        os.path.join(spc_dir, name) for name in os.listdir(spc_dir) if name.lower().endswith(".spc")
    )
    if only:
        spc_paths = [path for path in spc_paths if only.lower() in os.path.basename(path).lower()]
    if not os.path.exists(binary):
        raise SystemExit("error: the app binary is missing: %s (this tool never builds it)" % binary)
    binary_abs = os.path.abspath(binary)
    started = _dt.datetime.now(_dt.timezone.utc)
    records = []
    if jobs <= 1:
        for index, path in enumerate(spc_paths):
            records.append(census_one(binary_abs, path, spc_dir, timeout_s))
            print("  [%2d/%2d] %-46s %s" % (index + 1, len(spc_paths), os.path.basename(path),
                                             records[-1]["status"]), flush=True)
    else:
        with concurrent.futures.ThreadPoolExecutor(max_workers=jobs) as pool:
            futures = {pool.submit(census_one, binary_abs, path, spc_dir, timeout_s): path
                       for path in spc_paths}
            done = 0
            for future in concurrent.futures.as_completed(futures):
                records.append(future.result())
                done += 1
                print("  [%2d/%2d] %-46s %s" % (done, len(spc_paths), os.path.basename(futures[future]),
                                                 records[-1]["status"]), flush=True)
    records.sort(key=lambda record: record["file"])
    elapsed = (_dt.datetime.now(_dt.timezone.utc) - started).total_seconds()
    statuses = {}
    for record in records:
        statuses[record["status"]] = statuses.get(record["status"], 0) + 1
    routes = {}
    for record in records:
        routes[record.get("route", "unknown")] = routes.get(record.get("route", "unknown"), 0) + 1
    census = {
        "format": FORMAT,
        "generatedUtc": _utc_now(),
        "elapsedSeconds": round(elapsed, 1),
        "binary": {
            "path": os.path.relpath(binary_abs, REPO_ROOT),
            "pathAbsolute": binary_abs,
            "bytes": os.path.getsize(binary_abs),
            "sha256": sha256_file(binary_abs),
            "mtimeUtc": _dt.datetime.fromtimestamp(os.path.getmtime(binary_abs), _dt.timezone.utc)
            .strftime("%Y-%m-%dT%H:%M:%SZ"),
            "lastWriteTimeLocal": _dt.datetime.fromtimestamp(os.path.getmtime(binary_abs))
            .strftime("%Y-%m-%d %H:%M:%S"),
        },
        "gitHead": git_head(),
        "fixture": {
            "spcDir": os.path.relpath(os.path.abspath(spc_dir), REPO_ROOT),
            "spcCount": len(records),
            "expectedSpcCount": EXPECTED_SPC_FILES,
        },
        "statusCounts": statuses,
        "routeCounts": routes,
        "files": records,
        "effectClassMatrix": command_matrix(records),
        "summary": aggregate(records),
    }
    return census


# ---------------------------------------------------------------------------------------------------
# Rendering
# ---------------------------------------------------------------------------------------------------
def _status_note(record: dict) -> str:
    if record["status"] == "ok":
        return ""
    if record["status"] == "wrong-driver":
        bank = (record.get("bank") or {}).get("raw") or ""
        detail = "routed to the `%s` reader, not the V4-CT reader" % record.get("route", "?")
        if bank:
            first = bank.split(";")[0]
            detail += "; the report's bank line reads: " + first[:200]
        return detail
    if record["status"] == "timeout":
        return "timed out (no report within the per-run bound)"
    if record["status"] == "no-report":
        return "no spc-tracks line (the import produced nothing)"
    text = record.get("reportText") or []
    if text:
        return text[0]
    detail = (record.get("stderr") or "").splitlines()
    return detail[0] if detail else record["status"]


def render_markdown(census: dict) -> str:
    files = census["files"]
    summary = census["summary"]
    matrix = census["effectClassMatrix"]
    lines = []
    lines.append("# Chrono Trigger corpus census")
    lines.append("")
    lines.append("Generated by `tools/ct_corpus_census.py` from the app's own `--report` converter")
    lines.append("diagnostics. Every number below is a sentence the converter printed; this tool does not")
    lines.append("re-derive any of it. Fixtures are gitignored, so the JSON beside this file is the")
    lines.append("reproducible record (regenerate with the command in that file's header).")
    lines.append("")
    lines.append("| fact | value |")
    lines.append("|---|---|")
    lines.append("| generated (UTC) | %s |" % census["generatedUtc"])
    lines.append("| git HEAD | `%s` |" % census["gitHead"])
    lines.append("| binary | `%s` (sha256 `%s`, %d bytes) |"
                 % (census["binary"]["path"], census["binary"]["sha256"][:16], census["binary"]["bytes"]))
    lines.append("| binary (absolute) | `%s` |" % census["binary"]["pathAbsolute"])
    lines.append("| binary LastWriteTime | %s |" % census["binary"]["lastWriteTimeLocal"])
    lines.append("| captures | %d of %d expected |"
                 % (census["fixture"]["spcCount"], census["fixture"]["expectedSpcCount"]))
    lines.append("| run status | %s |" % ", ".join("%s=%d" % item for item in
                                                    sorted(census["statusCounts"].items())))
    lines.append("| reader route | %s |" % ", ".join("%s=%d" % item
                                                     for item in sorted(census["routeCounts"].items())))
    lines.append("| elapsed | %s s |" % census["elapsedSeconds"])
    lines.append("")
    lines.append("## 1. Per capture")
    lines.append("")
    lines.append("`dropped` is the sum of the converter's own `N x <class> dropped` tallies for that")
    lines.append("song; `tallies` counts distinct classes; `echo` is tracks asking for echo versus tracks")
    lines.append("not; `ADSR default` is the bank line's `%s` sentence." % ADSR_DEFAULT.split(" is ")[0])
    lines.append("")
    lines.append("| file | title | reader | tracks | ticks | bank arts | tuned | untuned | dropped |"
                 " tallies | echo ask/not | routing disagrees | ADSR default | status |")
    lines.append("|---|---|---|---|---|---|---|---|---|---|---|---|---|---|")
    for record in files:
        row = record["file"]
        if record["status"] != "ok":
            row = "**%s**" % row
        lines.append("| %s | %s | %s | %s | %s | %s | %s | %s | %s | %s | %s | %s | %s | %s |"
                     % (row,
                        (record.get("title") or "").replace("|", "/"),
                        record.get("route") or "?",
                        record.get("tracks") if record.get("tracks") is not None else "-",
                        record.get("lengthTicks") if record.get("lengthTicks") is not None else "-",
                        record["bank"].get("articulations") if record["bank"].get("articulations")
                        is not None else "-",
                        record["bank"].get("tunedRows") if record["bank"].get("tunedRows")
                        is not None else "-",
                        record["bank"].get("untunedRows") if record["bank"].get("untunedRows")
                        is not None else "-",
                        record.get("droppedSites", "-"),
                        len(record.get("tallies") or []),
                        "%s/%s" % (record["echo"].get("ask", "-"), record["echo"].get("doNot", "-")),
                        "YES" if record["echo"].get("disagrees") else "no",
                        "YES" if record["bank"].get("adsrDefaultSentence") else "no",
                        record["status"]))
    lines.append("")
    anomalies = [record for record in files if record["status"] != "ok"]
    lines.append("### 1b. Captures that did not import through the V4-CT reader")
    lines.append("")
    if not anomalies:
        lines.append("None: all %d captures routed to the V4-CT reader and printed a report." % len(files))
    else:
        lines.append("| file | status | what the report said |")
        lines.append("|---|---|---|")
        for record in anomalies:
            lines.append("| %s | %s | %s |" % (record["file"], record["status"],
                                                _status_note(record).replace("|", "/")))
    lines.append("")
    lines.append("## 2. Corpus effect classes, ranked (dropped first)")
    lines.append("")
    lines.append("%d distinct tally classes, %d sites. A site is one conversion decision the converter"
                 % (summary["distinctClasses"], summary["totalTallySites"]))
    lines.append("counted: `6 x $CD pan slide dropped` is six sites.")
    lines.append("")
    lines.append("| rank | disposition | command | sites | songs | sentence |")
    lines.append("|---|---|---|---|---|---|")
    for entry in summary["classes"]:
        lines.append("| %d | %s | %s | %d | %d | %s |"
                     % (entry["rank"], entry["disposition"], entry["command"] or "-",
                        entry["sites"], len(entry["songs"]), entry["sentence"].replace("|", "/")))
    lines.append("")
    lines.append("## 3. Named effect classes, corpus repeat rate")
    lines.append("")
    lines.append("| class | songs | sites |")
    lines.append("|---|---|---|")
    for command in NAMED_EFFECTS:
        lines.append("| %s | %d | %d |" % (command, matrix[command]["songs"], matrix[command]["sites"]))
    lines.append("")
    return "\n".join(lines) + "\n"


def render_summary(census: dict, only: str = "") -> str:
    summary = census["summary"]
    lines = []
    lines.append("CT corpus census -- %d capture(s), git %s, binary %s"
                 % (len(census["files"]), census["gitHead"][:12], census["binary"]["sha256"][:16]))
    lines.append("status: %s" % ", ".join("%s=%d" % item for item in sorted(census["statusCounts"].items())))
    lines.append("routes: %s" % ", ".join("%s=%d" % item for item in sorted(census["routeCounts"].items())))
    anomalies = [record for record in census["files"] if record["status"] != "ok"]
    for record in anomalies:
        lines.append("  %-46s %-14s %s" % (record["file"], record["status"], _status_note(record)))
    lines.append("")
    lines.append("%d distinct tally classes, %d sites; dropped %d classes / %d sites."
                 % (summary["distinctClasses"], summary["totalTallySites"],
                    summary["droppedClasses"], summary["droppedSites"]))
    lines.append("")
    header = "%-4s %-12s %-5s %6s %5s  %s" % ("rank", "disposition", "cmd", "sites", "songs", "sentence")
    lines.append(header)
    lines.append("-" * len(header))
    for entry in summary["classes"]:
        sentence = entry["sentence"]
        if only and only.lower() not in sentence.lower() and \
                only.lower() not in " ".join(entry["songs"]).lower():
            continue
        lines.append("%-4d %-12s %-5s %6d %5d  %s"
                     % (entry["rank"], entry["disposition"], entry["command"] or "-",
                        entry["sites"], len(entry["songs"]), sentence))
    lines.append("")
    lines.append("Named effect classes (songs/sites):")
    matrix = census["effectClassMatrix"]
    lines.append("  " + "  ".join("%s %d/%d" % (command, matrix[command]["songs"],
                                                matrix[command]["sites"])
                                  for command in NAMED_EFFECTS))
    lines.append("")
    lines.append("Songs per dropped class:")
    for entry in summary["classes"]:
        if entry["disposition"] != "dropped":
            continue
        lines.append("  %-58s %2d site(s), %2d song(s): %s"
                     % (entry["sentence"][:58], entry["sites"], len(entry["songs"]),
                        ", ".join(entry["songs"][:6]) + (" ..." if len(entry["songs"]) > 6 else "")))
    return "\n".join(lines) + "\n"


# ---------------------------------------------------------------------------------------------------
# Entry point
# ---------------------------------------------------------------------------------------------------
def write_json(census: dict, path: str) -> None:
    os.makedirs(os.path.dirname(os.path.abspath(path)), exist_ok=True)
    with open(path, "w", encoding="utf-8", newline="\n") as handle:
        json.dump(census, handle, indent=1, ensure_ascii=False)
        handle.write("\n")


def write_text(text: str, path: str) -> None:
    os.makedirs(os.path.dirname(os.path.abspath(path)), exist_ok=True)
    with open(path, "w", encoding="utf-8", newline="\n") as handle:
        handle.write(text)


def main(argv: list) -> int:
    parser = argparse.ArgumentParser(
        description="Batch the app's own --report converter diagnostics over the CT .spc corpus.")
    parser.add_argument("--binary", default=DEFAULT_BINARY,
                        help="the app to run (default: build-ctdrv/ui/akseq-qt.exe; never built here)")
    parser.add_argument("--spc-dir", default=DEFAULT_SPC_DIR, help="the capture folder (default: CTSNES)")
    parser.add_argument("--json", default=DEFAULT_JSON, help="census JSON destination")
    parser.add_argument("--markdown", default=DEFAULT_MARKDOWN, help="census markdown destination")
    parser.add_argument("--jobs", type=int, default=4, help="concurrent app runs (default 4)")
    parser.add_argument("--timeout", type=float, default=DEFAULT_TIMEOUT_S,
                        help="per-run timeout in seconds (default %.0f)" % DEFAULT_TIMEOUT_S)
    parser.add_argument("--only", default="", help="run/render files whose name contains this text")
    parser.add_argument("--summary", action="store_true",
                        help="print the ranked corpus class table (runs the census if no JSON exists)")
    parser.add_argument("--reuse", action="store_true",
                        help="do not run the app: re-render from the existing JSON")
    args = parser.parse_args(argv[1:])

    if args.reuse or args.summary:
        if os.path.exists(args.json):
            with open(args.json, "r", encoding="utf-8") as handle:
                census = json.load(handle)
            if args.summary:
                sys.stdout.write(render_summary(census, only=args.only))
            if args.reuse and not args.summary:
                write_text(render_markdown(census), args.markdown)
                print("wrote %s (from %s)" % (args.markdown, args.json))
            if args.summary and not args.reuse:
                return 0
            if args.reuse and not args.summary:
                return 0
        elif args.reuse:
            print("error: no census JSON at %s; run without --reuse first" % args.json, file=sys.stderr)
            return 1
        # --summary with no JSON falls through to a run.

    census = build_census(args.binary, args.spc_dir, args.jobs, args.timeout, only=args.only)
    write_json(census, args.json)
    write_text(render_markdown(census), args.markdown)
    print("")
    print("wrote %s (%d capture(s))" % (args.json, len(census["files"])))
    print("wrote %s" % args.markdown)
    print("")
    sys.stdout.write(render_summary(census))
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv))
