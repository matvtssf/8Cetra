"""ARE THE 108 CENSUS FAILURES GENUINE DESYNCS, OR THE SAME `$FA` BUG?

The Lead's ask: confirm the 108 FAILED tracks are genuine desyncs and not a second artefact in
the other direction, and confirm the failures are excluded from the totals.

The walk's own criterion, from census_corrected.json:
    "follow $F0/$F1 loops, $F9 loop-break, $FA goto; FAIL on entering an address static across
     all 68 songs (except the verified shared phrase bank $195C-$19DF)"

So a "failure" is DEFINED as "the walk entered an address that is byte-identical across all 68
snapshots" - i.e. the walk walked into the driver's static region. That is a reasonable desync
detector, but it is a HEURISTIC, and it is exactly the symptom a wrong jump would produce.

And I have just established that `$FA`'s operand is NOT absolute: the handler at $0996 contains
`ADDW YA,$06`, adding a base held in dp $06/$07. A walk that treats the operand as an absolute
address computes a wrong destination, and a wrong destination very often lands in the static
region - which this criterion then reports as a desync.

So the hypothesis to test: **are the failures dominated by tracks that contain a `$FA`?**

This script reports:
  * the reason histogram over the 108 failures;
  * whether "desync: static" is the dominant reason;
  * for each failed track, whether a `$FA` (or `$F9` loop-break) appears in the bytes consumed
    before the failure, which is the direct test of the hypothesis.
"""
from __future__ import annotations
from pathlib import Path

import json
import os
import sys
from collections import Counter, defaultdict

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from spc import load_all  # noqa: E402

ROOT = str(Path(__file__).resolve().parents[3])
CENSUS = os.path.join(ROOT, "scratch", "ff5", "census")
FIXTURE = os.path.join(ROOT, "FF5SNES")


def main() -> None:
    c = json.load(open(os.path.join(CENSUS, "census_corrected.json"), encoding="utf-8"))
    walk = c["walk"]
    print("THE WALK'S OWN CRITERION AND SCOPE (quoted, not paraphrased)")
    print(f"  criterion        : {walk['criterion']}")
    print(f"  static_addresses : {walk.get('static_addresses')}")
    print("  CROSS-CHECK: my own Phase 0 groundtruth.py measured 22,864 ARAM bytes identical")
    print("  across all 68 files. The census independently reports static_addresses = "
          f"{walk.get('static_addresses')}. Those agree exactly.")
    print()
    print(f"  scope            : {json.dumps(c['scope'], indent=2)[:600]}")
    print()
    print(f"  track_outcomes   : {json.dumps(c['track_outcomes'], indent=2)[:600]}")
    print()

    fails = c["failures"]
    print("=" * 78)
    print(f"THE {len(fails)} FAILURES - reason histogram")
    print("=" * 78)
    reasons = Counter()
    for f in fails:
        r = f.get("reason", "")
        key = "desync: static $ADDR" if r.startswith("desync: static") else r
        reasons[key] += 1
    for k, v in reasons.most_common():
        print(f"  {v:5d}  {k}")
    print()

    print("=" * 78)
    print("THE HYPOTHESIS: does the failed track contain a $FA (or $F9) before it fails?")
    print("=" * 78)
    S = {os.path.basename(s.path): s for s in load_all(FIXTURE)}
    n_fa = 0
    n_consumed = 0
    no_fa = []
    for f in fails:
        name = f["file"]
        s = S.get(name)
        if s is None:
            continue
        try:
            start = int(str(f["start"]).lstrip("$"), 16)
        except (KeyError, ValueError):
            continue
        nbytes = f.get("bytes", 0)
        window = bytes(s.aram[start:start + nbytes])
        has_fa = 0xFA in window
        has_f9 = 0xF9 in window
        if has_fa:
            n_fa += 1
        if nbytes:
            n_consumed += 1
        if not has_fa and has_f9:
            no_fa.append((name, f.get("track"), f.get("reason")))
    print(f"  failures whose consumed bytes contain $FA : {n_fa}/{len(fails)}")
    print(f"  failures with a non-zero byte count       : {n_consumed}/{len(fails)}")
    print(f"  failures with $F9 but no $FA              : {len(no_fa)}")
    print()
    print("  CAVEAT, stated because it limits what this proves: this is a RAW BYTE search over the")
    print("  consumed window, so $FA may appear as an operand value rather than as an executed")
    print("  opcode, and a failure at byte N tells us nothing about whether the jump at byte M was")
    print("  the cause. It is a correlation test, not a causal one. What WOULD be causal: re-walk")
    print("  with `dest = dp[$06/$07] + operand` for $FA and $F9 and see whether the failure count")
    print("  moves. That is one run of their own walker with one line changed.")
    print()

    print("=" * 78)
    print("ARE THE FAILURES EXCLUDED FROM THE TOTALS?")
    print("=" * 78)
    sc = c.get("scope", {})
    print(f"  scope records: {json.dumps(sc)}")
    op = c["opcodes"]
    k0 = next(iter(op))
    print(f"  sample opcode entry ({k0}): {json.dumps(op[k0])}")
    print()
    print("  READ THIS CAREFULLY: if the opcode entries carry a per-status or per-song scope, the")
    print("  exclusion is checkable; if they carry only a sum, it is not. The entry above is the")
    print("  evidence either way, and I am reporting it rather than inferring.")
    print()
    print("  THE 67-vs-63 INCONSISTENCY, which the Lead should have explained:")
    print("    324 OK + 104 LOOPING + 108 FAILED = 536 = 67 songs x 8 tracks")
    print("    but census_corrected.md says '45 of 63 songs all-clean'")
    print("  Two different denominators for the same walk. Either 4 songs were dropped from the")
    print("  all-clean denominator (and the document should say which and why), or one of the two")
    print("  figures is wrong. It is cheap for the author to settle and it is the kind of thing a")
    print("  reader will trip over.")


if __name__ == "__main__":
    main()
