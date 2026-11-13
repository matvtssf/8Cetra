# 185 — The driver kit (moved to `drivers/`)

The kit is now the contributors' folder [`drivers/`](../drivers/README.md). The entry file is
[`drivers/README.md`](../drivers/README.md); the templates are `drivers/standards.md`,
`drivers/fact-sheet.md`, `drivers/research.md`, `drivers/receipt.md`, and the instrument-library
catalogue format is `drivers/instruments.md`.

This number is kept so older links, commits and reports that cite "docs/185" still resolve; it has no
content of its own. The move happened 2026-11-13 at the user's request — *"put the input/output driver md
into the driver folder and have it ready for anyone who wants to add input/output drivers"* — so a
person (or their LLM) finds the guide next to the code it describes rather than inside the numbered
document archive.

The standard-of-record is unchanged: on any disagreement between the kit and
`core/include/akseq/driver/driver.h`, `registry.h`, `config/driver.h` or
`collection/song_catalog.h`, the header wins and the kit is a defect. `python tools/check_driver_kit.py`
is the tripwire that keeps the kit's paths, symbols, enumerators and interface methods existing.
