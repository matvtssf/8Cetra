#!/usr/bin/env python3
"""check_driver_kit.py - keep the driver kit true (drivers/README.md + drivers/).

WHY THIS EXISTS (drivers/README.md driver kit, gap G-6). An MD that tells an LLM how to write a
driver is only useful while it is true, and docs/84 is the proof that a prose guide in this
repo can drift (it described 3 of 5 InputKinds and 4 of 7 OutputForms). This script is the
first half of the tripwire: it fails when the kit names a path, a contract identifier, an
enumerator or a pure virtual that no longer exists, and when the index stops listing it.
The second half (running it from ctest) needs a line in tests/CMakeLists.txt; until that
lands, run it by hand from the repository root:

    python tools/check_driver_kit.py

Exit code 0 = the kit matches the tree; 1 = it does not (the failures name the line).
Treat a failure as a docs defect: trust the header, fix the kit, and say so in the commit
(the header is the contract of record - drivers/README.md section 185.0).
"""

from __future__ import annotations

import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
KIT_ENTRY = ROOT / "library" / "drivers" / "README.md"
KIT_DIR = ROOT / "library" / "drivers"
CORE_INCLUDE = ROOT / "core" / "include"
DRIVER_H = CORE_INCLUDE / "akseq" / "driver" / "driver.h"
CATALOGUE_H = CORE_INCLUDE / "akseq" / "config" / "driver.h"
README = ROOT / "docs" / "README.md"
STUB = ROOT / "docs" / "185-driver-kit.md"

PATH_ROOTS = ("core/", "docs/", "library/", "tests/", "tools/", "locales/", "ui/")
# Tokens that are prose or shorthand, not paths/identifiers.
SKIP = {"core/include/akseq/hub"}


def kit_files() -> list[Path]:
    files = [KIT_ENTRY] + sorted(KIT_DIR.glob("*.md"))
    out: list[Path] = []
    for f in files:
        if f.is_file() and f not in out:
            out.append(f)
    return out


def backticked(text: str):
    return [m.group(1).strip() for m in re.finditer(r"`([^`\n]+)`", text)]


def source_search(haystack: str, needle: str) -> bool:
    return re.search(r"\b" + re.escape(needle) + r"\b", haystack) is not None


def core_headers_text() -> str:
    parts = []
    for path in CORE_INCLUDE.rglob("*.h"):
        try:
            parts.append(path.read_text(encoding="utf-8", errors="replace"))
        except OSError:
            pass
    return "\n".join(parts)


def enum_members(header: str, enum_name: str) -> list[str]:
    """The plain `Name = value` members of `enum class <enum_name>` in a header."""
    match = re.search(
        r"enum\s+class\s+" + re.escape(enum_name) + r"\s*:\s*[^{]+\{(.*?)\n\};",
        header,
        re.S,
    )
    if not match:
        return []
    body = match.group(1)
    # Drop // comments so a commented-out member is not counted.
    body = re.sub(r"//[^\n]*", "", body)
    return re.findall(r"^\s*([A-Za-z_][A-Za-z0-9_]*)\s*=", body, re.M)


def virtual_methods(header: str, class_name: str) -> list[str]:
    """The pure-virtual method names declared in `class <class_name>`."""
    match = re.search(
        r"class\s+" + re.escape(class_name) + r"\s*(?:final)?\s*(?::[^{]*)?\{(.*?)\n\};",
        header,
        re.S,
    )
    if not match:
        return []
    body = match.group(1)
    names = re.findall(r"\bvirtual\s+[^;=]*?\b([A-Za-z_][A-Za-z0-9_]*)\s*\(", body)
    return [n for n in names if n not in ("operator", class_name)]


def main() -> int:
    failures: list[str] = []

    files = kit_files()
    if not KIT_ENTRY.is_file():
        failures.append(f"the kit entry is missing: {KIT_ENTRY}")
    if len(files) < 4:
        failures.append(f"drivers/ is missing templates (found {len(files) - 1})")
    if not DRIVER_H.is_file() or not CATALOGUE_H.is_file():
        failures.append("the contract headers are missing (driver.h / config/driver.h)")
    if failures:
        for f in failures:
            print(f"FAIL  {f}")
        return 1

    texts: list[tuple[Path, str]] = [(f, f.read_text(encoding="utf-8", errors="replace")) for f in files]
    combined = "\n".join(t for _, t in texts)
    headers = core_headers_text()

    def fail(where: Path, message: str) -> None:
        failures.append(f"{where.name}: {message}")

    # --- 1. every backticked path exists -----------------------------------------------------
    for path, text in texts:
        for token in backticked(text):
            token = token.rstrip(".,;:)]}")
            if any(ch in token for ch in "*<>…$"):
                continue
            if token in SKIP:
                continue
            if not token.startswith(PATH_ROOTS):
                continue
            # `docs/02` / `drivers/README.md` shorthand -> docs/NN-*.md
            short = re.fullmatch(r"docs/(\d{1,3})", token)
            if short:
                if not list((ROOT / "docs").glob(f"{short.group(1)}-*.md")):
                    fail(path, f"docs shorthand names no document: `{token}`")
                continue
            if not (ROOT / token).exists():
                fail(path, f"path does not exist: `{token}`")

    # --- 2. every backticked Class::member exists in the headers ------------------------------
    for path, text in texts:
        for token in backticked(text):
            if "::" not in token:
                continue
            member = token.split("::")[-1].strip()
            if not re.fullmatch(r"[A-Za-z_][A-Za-z0-9_]*", member):
                continue
            if not source_search(headers, member):
                fail(path, f"contract symbol does not exist in core/include: `{token}`")

    # --- 3. every InputKind / OutputForm enumerator is named by the kit ----------------------
    driver_h = DRIVER_H.read_text(encoding="utf-8", errors="replace")
    for enum_name in ("InputKind", "OutputForm"):
        members = enum_members(driver_h, enum_name)
        if not members:
            failures.append(f"could not parse enum class {enum_name} from driver.h")
            continue
        for member in members:
            if not source_search(combined, member):
                failures.append(f"the kit never names {enum_name}::{member} (the enum changed?)")

    # --- 4. every pure virtual of the two interfaces is named somewhere in the kit -----------
    for class_name in ("InputDriver", "OutputDriver"):
        methods = virtual_methods(driver_h, class_name)
        if not methods:
            failures.append(f"could not parse class {class_name} from driver.h")
            continue
        for method in methods:
            if not source_search(combined, method):
                failures.append(f"the kit never names {class_name}::{method}() (the contract grew)")

    # --- 5. the index and the stub still point at the kit -----------------------------------
    # The kit lives in the portable library repository (`library/drivers/`), and docs/README.md is
    # allowed to reach it through the `docs/185-driver-kit.md` moved-from stub: that chain is what keeps
    # old links working, so it is checked as a chain rather than as one direct row.
    readme = README.read_text(encoding="utf-8", errors="replace") if README.is_file() else ""
    if "185-driver-kit.md" not in readme and "library/drivers/README.md" not in readme:
        failures.append(
            "docs/README.md indexes neither the 185 stub nor library/drivers/README.md (the driver kit)")
    if not STUB.is_file():
        failures.append("docs/185-driver-kit.md (the moved-from stub) is missing")
    else:
        stub = STUB.read_text(encoding="utf-8", errors="replace")
        if "library/drivers/README.md" not in stub:
            failures.append("docs/185-driver-kit.md does not point at library/drivers/README.md")
    if "library/drivers/README.md" not in combined:
        failures.append("the kit does not name its own entry file (library/drivers/README.md)")
    # Every template in the folder must be named by the kit (a new template nobody links to is
    # invisible to the person or LLM handed the entry file).
    for f in kit_files():
        if f == KIT_ENTRY:
            continue
        if f.name not in combined:
            failures.append(f"the kit never names its own template {f.name}")

    if failures:
        print(f"driver kit check: {len(failures)} failure(s)")
        for f in failures:
            print(f"FAIL  {f}")
        return 1
    print(f"driver kit check: OK ({len(files)} files, paths, symbols, enumerators and "
          f"pure virtuals all agree with the tree)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
