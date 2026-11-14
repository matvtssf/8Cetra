# 185 — The driver kit (moved to `library/drivers/`)

the kit is now the contributors' folder [`library/drivers/`](../library/drivers/README.md). The entry file is
[`library/drivers/README.md`](../library/drivers/README.md); the templates are `library/drivers/standards.md`,
`library/drivers/fact-sheet.md`, `library/drivers/research.md`, `library/drivers/receipt.md`, and the instrument-library
catalogue format is `library/drivers/instruments.md`.

This number is kept so older links, commits and reports that cite "docs/185" still resolve; it has no
content of its own. The move happened 2026-11-13 at the user's request — *"put the input/output driver md
into the driver folder and have it ready for anyone who wants to add input/output drivers"* — so a
person (or their LLM) finds the guide next to the code it describes rather than inside the numbered
document archive.

**2026-11-13 folder consolidation (the user's request: fewer top-level folders).** The kit moved again from the
top-level `drivers/` into the portable library repository, as `library/drivers/`; the per-game instrument
catalogues moved from the top-level `instruments/` into `library/banks/`. The repository now has one
top-level data folder (library/) with drivers/, banks/ and samples/ inside it. Documents that name
the old top-level paths describe the pre-11-13 layout; the kit, config/instrument_catalog.h and
tools/package_dist.ps1 use the new ones.

The standard-of-record is unchanged: on any disagreement between the kit and
`core/include/akseq/driver/driver.h`, `registry.h`, `config/driver.h` or
`collection/song_catalog.h`, the header wins and the kit is a defect. `python tools/check_driver_kit.py`
is the tripwire that keeps the kit's paths, symbols, enumerators and interface methods existing.
