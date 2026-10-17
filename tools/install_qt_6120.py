"""tools/install_qt_6120.py -- install Qt 6.12.0 (LTS, open source) from download.qt.io without aqtinstall.

WHY THIS EXISTS. `aqtinstall` 3.3.0 (the newest on PyPI) cannot install Qt 6.12.0: it builds the path
`<repo>/qt6_6120/qt6_6120/Updates.xml`, the LEGACY layout, and Qt 6.12 publishes its packages per
architecture instead (`<repo>/qt6_6120/qt6_6120_msvc2022_64/Updates.xml`). Measured: the legacy path is 404
and the per-arch one is 200, so the failure is a path-layout change, not a network problem.

So this reads the repository's OWN `Updates.xml` -- the package list, the archive names and the package sizes
are the vendor's, not a list written here -- downloads the requested packages, and extracts them with py7zr.

AUDIT 04 S-09: the default destination is AKSEQ_QT_INSTALL_DIR or %USERPROFILE%\\Qt, NOT a system-wide C:\\Qt,
and an unattended run should be treated as a network mutation. The repository publishes a PACKAGE-level SHA1
(of package metadata), not a digest per archive, so authenticity for the archives themselves can only be
checked when the operator supplies one: --expect-sha1 ARCHIVE=SHA1. py7zr validates each archive's internal
CRC during extraction (corruption is caught; substitution is not).

USAGE:
    python tools/install_qt_6120.py                    # install 6.12.0 win64_msvc2022_64 into %USERPROFILE%\\Qt (or AKSEQ_QT_INSTALL_DIR)
    python tools/install_qt_6120.py --dest D:\\Qt --dry-run
"""
from __future__ import annotations

import os
import argparse
import hashlib
import re
import sys
import urllib.request
from pathlib import Path

REPO = "https://download.qt.io/online/qtsdkrepository/windows_x86/desktop"

# The packages this project needs, by the repository's own naming.
BASE_PACKAGES = [
    "qt.qt6.6120.win64_msvc2022_64",                 # qtbase (Qt6 Core/Gui/Widgets + moc/rcc/uic/windeployqt)
]
# Offered if the repository publishes them. MEASURED 2026-10-16: the 6.12.0 per-arch package list carries
# `qtimageformats` but NOT `qtsvg`, whose absence `tools/package_dist.ps1` would notice when it copies
# Qt6Svg.dll. A missing optional package is REPORTED and skipped, never silently treated as installed.
OPTIONAL_PACKAGES = [
    "qt.qt6.6120.addons.qtsvg.win64_msvc2022_64",      # Qt6Svg
    "qt.qt6.6120.addons.qtimageformats.win64_msvc2022_64",
]


def fetch(url: str, timeout: int = 120) -> bytes:
    with urllib.request.urlopen(url, timeout=timeout) as answer:  # noqa: S310 - a fixed https vendor URL
        return answer.read()


def package_blocks(xml: str) -> dict[str, str]:
    """Name -> the block's own text, from the repository's Updates.xml."""
    blocks = {}
    for match in re.finditer(r"<PackageUpdate>(.*?)</PackageUpdate>", xml, re.S):
        block = match.group(1)
        name = re.search(r"<Name>([^<]+)</Name>", block)
        if name:
            blocks[name.group(1)] = block
    return blocks


def archives_of(block: str) -> list[str]:
    field = re.search(r"<DownloadableArchives>([^<]*)</DownloadableArchives>", block)
    if not field or not field.group(1).strip():
        return []
    return [part.strip() for part in field.group(1).split(",") if part.strip()]


def version_of(block: str) -> str:
    """The package's build tag, which is PREFIXED to every archive name on disk.

    MEASURED: `DownloadableArchives` says `qtbase-Windows-...-X86_64.7z`, while the file in the repository is
    `6.12.0-0-202609280346qtbase-Windows-...-X86_64.7z` -- the tag comes from the block's own `<Version>`
    field, and the un-prefixed name is a 404. A path built from the field alone is the wrong path, which is
    the same class of mistake as the layout change that defeated aqtinstall.
    """
    field = re.search(r"<Version>([^<]+)</Version>", block)
    return field.group(1).strip() if field else ""


# WHICH OF THE BASE PACKAGE'S ARCHIVES THIS BUILD NEEDS. The 6.12.0 `qt.qt6.6120.win64_msvc2022_64` package
# bundles eight archives (`qtbase`, `qtsvg`, `qtdeclarative`, `qtdoc`, `qttools`, `qttranslations`,
# `d3dcompiler_47`, `opengl32sw`). This project links Qt6::Core, Qt6::Gui and Qt6::Widgets only:
#   * qtbase        - the three modules, plus moc/rcc/uic/windeployqt;
#   * qtsvg         - Qt6Svg, which `tools/package_dist.ps1` ships and windeployqt's qsvg plugin needs;
#   * qttools       - Qt6::LinguistTools, which `tools/locgen` uses if it is Qt-based;
#   * d3dcompiler   - the D3D shader compiler windeployqt deploys for the default RHI backend.
# DELIBERATELY SKIPPED: qtdeclarative (no QML in this project), qtdoc, qttranslations (the app has its own
# `locales/` catalogs and ships no .qm) and the 30 MB software OpenGL fallback.
ARCHIVE_PREFIXES = ("qtbase-", "qtsvg-", "qttools-", "d3dcompiler")


def wanted_archives(names: list[str]) -> list[str]:
    return [name for name in names if name.startswith(ARCHIVE_PREFIXES)]


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--dest", default=os.environ.get('AKSEQ_QT_INSTALL_DIR', str(Path.home() / 'Qt')))
    parser.add_argument("--version", default="6.12.0")
    parser.add_argument("--arch", default="win64_msvc2022_64")
    parser.add_argument("--dry-run", action="store_true")
    parser.add_argument("--expect-sha1", action="append", default=[], metavar="ARCHIVE=SHA1",
                        help="verify one downloaded archive against an operator-supplied SHA1 (repeatable). "
                             "Needed because the online repository's Updates.xml publishes a package-level "
                             "SHA1 (of package metadata), not a digest per downloadable archive.")
    args = parser.parse_args()

    expected_sha1 = {}
    for spec in args.expect_sha1:
        name, _, digest = spec.partition("=")
        if not name or len(digest) != 40 or any(c not in "0123456789abcdefABCDEF" for c in digest):
            print(f"bad --expect-sha1 '{spec}': expected ARCHIVE=<40 hex chars>", file=sys.stderr)
            return 2
        expected_sha1[name] = digest.lower()

    version_dir = "qt6_" + args.version.replace(".", "")
    # THE DIRECTORY DROPS THE `win64_` PREFIX the package name keeps: the repository offers
    # `qt6_6120_msvc2022_64/` while the package inside it is `qt.qt6.6120.win64_msvc2022_64`. Measured: the
    # `win64_` spelling is a 404 and the short one is 200, which is exactly the kind of detail a hardcoded
    # path gets wrong once and then blames the network for.
    arch_dir = f"{version_dir}_{args.arch.replace('win64_', '')}"
    base_url = f"{REPO}/{version_dir}/{arch_dir}"
    print(f"reading {base_url}/Updates.xml")
    xml = fetch(f"{base_url}/Updates.xml").decode("utf-8", "replace")
    blocks = package_blocks(xml)
    print(f"the repository lists {len(blocks)} package(s)")

    wanted = sorted(name for name in blocks if name in BASE_PACKAGES)
    missing = [name for name in BASE_PACKAGES if name not in blocks]
    if missing:
        print(f"REFUSING: the repository does not offer {missing}")
        return 2
    optional = sorted(name for name in blocks if name in OPTIONAL_PACKAGES)
    absent = sorted(name for name in OPTIONAL_PACKAGES if name not in blocks)
    for name in optional:
        wanted.append(name)
    if absent:
        print(f"NOTE: not published by this repository, so NOT installed: {absent}")

    install_dir = Path(args.dest) / args.version / args.arch
    total = 0
    for name in wanted:
        tag = version_of(blocks[name])
        for archive in wanted_archives(archives_of(blocks[name])):
            url = f"{base_url}/{name}/{tag}{archive}"
            print(f"  {name}: {archive}")
            if args.dry_run:
                continue
            with urllib.request.urlopen(url, timeout=600) as answer:  # noqa: S310 - a fixed https vendor URL
                data = answer.read()
            # AUDIT 04 S-09: optional authenticity check. The repository does not publish per-archive digests,
            # so an operator who has one (from a signed release note, an internal mirror, etc.) can supply it;
            # a mismatch refuses the run instead of extracting unverified bytes. py7zr also validates the
            # archives' own CRCs during extraction, which catches corruption but not substitution.
            want = expected_sha1.get(archive)
            if want is not None:
                got = hashlib.sha1(data).hexdigest()
                if got != want:
                    print(f"FAIL: {archive} SHA1 {got} != expected {want}; refusing to install", file=sys.stderr)
                    return 1
                print("    SHA1 verified against --expect-sha1")
            total += len(data)
            local = install_dir / "_download" / archive
            local.parent.mkdir(parents=True, exist_ok=True)
            local.write_bytes(data)
            print(f"    {len(data) / 1e6:.1f} MB -> {local}")
    if args.dry_run:
        return 0
    print(f"downloaded {total / 1e6:.1f} MB into {install_dir}")

    import py7zr  # imported late so --dry-run works without it

    for archive in sorted((install_dir / "_download").glob("*.7z")):
        print(f"extracting {archive.name}")
        with py7zr.SevenZipFile(archive, mode="r") as z:
            z.extractall(path=install_dir)
    print(f"Qt {args.version} installed at {install_dir}")
    print(f"  qmake:        {install_dir / 'bin' / 'qmake.exe'}")
    print(f"  windeployqt:  {install_dir / 'bin' / 'windeployqt.exe'}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
