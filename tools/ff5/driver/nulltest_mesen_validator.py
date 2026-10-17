"""NULL TEST on a TEAMMATE's validator. Does task-1's `validate_against_mesen()` actually
detect a wrong opcode length, or does it return ok=True regardless?

AGENTS.md section 5 states the test to apply: "Ask what a deliberately broken build would do
to your check; if the answer is 'still pass', the check is worthless." A 256/256 pass is only
evidence if the check FAILS when the input is wrong.

The attack: import task-1's module, leave its source file untouched, corrupt its opcode table
in memory one opcode at a time, and re-run its own validator. Nothing is written to their
directory - the corruption exists only in this process.

Reported per corruption: does validate_against_mesen() now report a mismatch? If it reports
ok=True for a table that is provably wrong, the validator cannot support the claim that the
table is right.
"""
from __future__ import annotations
from pathlib import Path

import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

ROOT = str(Path(__file__).resolve().parents[3])
DRIVER = os.path.join(ROOT, "scratch", "ff5", "driver")
MESEN = r"C:\InfinityTester\SNES Version\mesen-mcp\Core\SNES\Spc.Instructions.cpp"


def main() -> None:
    sys.path.insert(0, DRIVER)
    import spc700dis

    print("baseline: validate_against_mesen() on the table as shipped")
    base = spc700dis.validate_against_mesen(MESEN)
    print(f"  ok={base['ok']} checked={base['checked']} "
          f"mismatch={len(base['mismatch'])} missing={len(base['missing'])}")
    if not base["ok"]:
        print("  baseline already fails; the rest of this test is meaningless")
        return
    print()

    # find the opcode table on the module
    tables = []
    for k, v in vars(spc700dis).items():
        if isinstance(v, dict) and len(v) == 256:
            tables.append((k, v))
    print(f"opcode tables found on the module: {[k for k, _ in tables]}")
    form_bytes = getattr(spc700dis, "FORM_BYTES", None)
    print(f"FORM_BYTES present: {form_bytes is not None} ({len(form_bytes) if form_bytes else 0} forms)")
    if not tables or not form_bytes:
        print("  cannot run the corruption test")
        return
    print()

    # correlate the validator's mismatch report to a deliberately corrupted opcode
    print("inject one wrong LENGTH at a time and re-run THEIR validator:")
    print("  NOTE ON COVERAGE: my first run of this test used 15 opcodes and none of them was")
    print("  template-derived, so it would ALSO have passed on driver-analyst's broken table")
    print("  (they had all 32 BBS/BBC at 2 bytes because their regex missed Mesen's `BBS<0>()`")
    print("  spelling). The list below is extended with $D9 and the sixteen BBS/BBC opcodes")
    print("  precisely so the test exercises the class that was actually broken:")
    print("  null-testing a validator's VERDICT is not enough - its COVERAGE must be null-tested")
    print("  too. Credited to driver-analyst, who found their own version of this.")
    print(f"  {'opcode':>7} {'orig':>6} {'injected':>9}  detected?")
    detected = 0
    attempted = 0
    results = []
    for name, tbl in tables:
        for op in (0x06, 0x26, 0x46, 0x66, 0x86, 0xA6, 0xC6, 0xE6,
                   0x5E, 0xF8, 0xF9, 0xFC, 0x32, 0x00, 0xE8,
                   0xD9,                                    # the other opcode they had wrong
                   0x03, 0x13, 0x23, 0x33, 0x43, 0x53,      # BBS/BBC: Mesen spells these
                   0x63, 0x73, 0x83, 0x93, 0xA3, 0xB3,      #   BBS<0>() .. BBS<7>(),
                   0xC3, 0xD3, 0xE3, 0xF3):                 #   the class the regex missed
            orig = tbl[op]
            if not isinstance(orig, tuple) or len(orig) < 2:
                continue
            kind = orig[1]
            if not isinstance(kind, str) or kind not in form_bytes:
                continue
            cur = form_bytes[kind]
            alt = None
            for k2, n2 in sorted(form_bytes.items()):
                if n2 != cur and k2 not in ("dxind", "d8r"):
                    alt = k2
                    break
            if alt is None:
                continue
            # the CORRUPTION TARGET is the wrong-length form; record the length it implies
            attempted += 1
            tbl[op] = (orig[0], alt)
            try:
                r = spc700dis.validate_against_mesen(MESEN)
                det = (not r["ok"]) or bool(r["mismatch"])
            except Exception as e:  # noqa: BLE001
                det = True
                r = {"mismatch": [f"raised {type(e).__name__}"]}
            tbl[op] = orig
            detected += 1 if det else 0
            results.append((op, cur, form_bytes[alt], det))
    results.sort()
    for op, cur, new, det in results:
        print(f"  ${op:02X}   {cur:>6} {new:>9}  {'YES' if det else 'no  <== MISSED'}")

    print()
    print(f"corruptions attempted : {attempted}")
    print(f"detected by THEIR validator : {detected}")
    if attempted:
        print(f"detection rate        : {100.0 * detected / attempted:.1f}%")
    print()
    print("restore check: re-run baseline to confirm the table is back as shipped")
    after = spc700dis.validate_against_mesen(MESEN)
    print(f"  ok={after['ok']} (must be True; the file was never written)")
    print()
    print("VERDICT for the audit:")
    if attempted and detected == attempted:
        print("  task-1's Mesen validation DOES detect a wrong opcode length. It is a real")
        print("  check, not a vacuous one, and its 256/256 pass is evidence.")
    elif detected == 0:
        print("  task-1's Mesen validation DOES NOT detect a wrong opcode length. Its")
        print("  256/256 pass is therefore NOT evidence that the table is right.")
    else:
        print(f"  PARTIAL: detects {detected}/{attempted}. Stated as measured.")


if __name__ == "__main__":
    main()
