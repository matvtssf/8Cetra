"""Generate the embedded FF5/FF6 sample-library NAMES for the auto bank builder.

WHY THIS FILE EXISTS. The mapping bank built from a supplied game snapshot (FF5/FF6) used to name every row
"Sample NN", because the extractor only knows addresses and BRR bytes. That is enough to PLAY, but the drum
bake classifies a target row as percussion by NAME (`config::inferInstrumentKindFromName`), so with generic
names a game bank that loads kick/snare/crash rows reported zero percussion rows and FF7 drum-mode hits were
counted unmapped. The names live in the reference sample libraries the tree already tracks
(`library/banks/ff5.sample_library.json`, `library/banks/ff6.sample_library.json`); embedding them lets the builder name the rows
it extracts, in every build, without reading a fixture at run time.

The JSON manifests are the source of truth and are tracked (the .spc/.sfc fixtures are not). Regenerate with:

    python tools/make_snes_sample_names.py

NO NAMES ARE INVENTED: an empty name in the manifest stays an empty C string and the builder falls back to its
"Sample NN" placeholder, exactly as before.
"""

import json
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "core" / "include" / "akseq" / "codec" / "snes" / "snes_sample_names_generated.h"


def load_rows(path: Path, game: str):
    with path.open(encoding="utf-8") as handle:
        manifest = json.load(handle)
    rows = sorted(manifest["samples"], key=lambda row: row["index"])
    indexes = [row["index"] for row in rows]
    if indexes != list(range(1, len(rows) + 1)):
        raise SystemExit(f"{game}: manifest indexes are not 1..N: {indexes[:8]}...")
    return [row.get("name") or "" for row in rows]


def c_string(text: str) -> str:
    return '"' + text.replace("\\", "\\\\").replace('"', '\\"') + '"'


def array(name: str, names):
    lines = [f"inline constexpr std::size_t {name}Count = {len(names)};",
             f"inline constexpr const char* {name}[{len(names)}] = {{"]
    for start in range(0, len(names), 4):
        chunk = ", ".join(c_string(value) for value in names[start:start + 4])
        lines.append("    " + chunk + ",")
    lines.append("};")
    return "\n".join(lines)


def main():
    ff5 = load_rows(ROOT / "library" / "banks" / "ff5.sample_library.json", "ff5")
    ff6 = load_rows(ROOT / "library" / "banks" / "ff6.sample_library.json", "ff6")

    body = f"""// Akao Sequencer -- the FF5/FF6 sample-library names, embedded for the auto bank builder.
//
// GENERATED FILE - do not edit by hand. Regenerate with: python tools/make_snes_sample_names.py
//
// SOURCE: library/banks/ff5.sample_library.json ({len(ff5)} rows) and library/banks/ff6.sample_library.json ({len(ff6)} rows), the
// reference libraries the tree tracks. The names are the game's own words for its samples ("kick", "rsnare",
// "toms", ...); the builder uses them so a bank extracted from a supplied snapshot can say which row is a
// drum, which is what the drum bake classifies by (`config::inferInstrumentKindFromName`). An empty entry
// means the manifest has no name for that row, and the builder keeps its "Sample NN" placeholder.

#pragma once

#include <cstddef>
#include <string_view>

namespace akseq::codec::snes {{

// FF5: 0-based position in `kFf5LibrarySamples` (which is the manifest's `index` minus one).
{array('kFf5SampleNames', ff5)}

// FF6: 0-based library position (the slot map stores the manifest's 1-based `index`, so callers subtract one).
{array('kFf6SampleNames', ff6)}

// The name for a library position, or an empty view when the position is out of range or unnamed.
[[nodiscard]] inline std::string_view ff5LibraryName(int position) noexcept {{
  if (position < 0 || static_cast<std::size_t>(position) >= kFf5SampleNamesCount) return {{}};
  return kFf5SampleNames[position];
}}

[[nodiscard]] inline std::string_view ff6LibraryName(int position) noexcept {{
  if (position < 0 || static_cast<std::size_t>(position) >= kFf6SampleNamesCount) return {{}};
  return kFf6SampleNames[position];
}}

}}  // namespace akseq::codec::snes
"""
    OUT.write_text(body, encoding="utf-8", newline="\n")
    print(f"wrote {OUT.relative_to(ROOT)} ({len(ff5)} ff5 names, {len(ff6)} ff6 names)")


if __name__ == "__main__":
    main()

