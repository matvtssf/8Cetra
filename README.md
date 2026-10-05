# Akao Sequencer

A music editor for Final Fantasy VII's original PlayStation soundtrack.

It opens your own PSF/MiniPSF files and their `.psflib` sample library, decodes the AKAO
sequence into an editable score, shows that score as a piano-roll sequencer, plays it back
through an emulated PlayStation SPU using the original sample bank, and exports the edited
result back to a valid PSF that other players can load.

The defining constraint is **fidelity**: editing happens on a model that can be re-encoded to
the original bytes exactly, so an untouched song round-trips byte-for-byte.

## Status

**Phase 0 (design) complete. Milestone M1 (PSF container) in progress.**

Nothing user-facing exists yet. The work so far:

| Area | State |
|---|---|
| Design dossier (`docs/`) | Complete — scope, formats, architecture, verification, roadmap, risks, localization |
| M1 — PSF container | Read, `_lib` chain resolution, overlay flattening, byte-exact re-emit |
| M2 onward | Not started — see `docs/05-roadmap-and-milestones.md` |

## You must supply your own fixtures

This repository contains **no** music, sample, or PSF data. FF7's music and its sample bank are
Square Enix property, and much of the original sample material is itself sourced from commercial
sample libraries. We do not redistribute it in any form.

The test suite needs the FF7 PSF set and its `.psflib`. Place them in `testdata/` (git-ignored):

```
testdata/
  Final Fantasy 7.psflib
  101 The Prelude.minipsf
  ...
```

Tests that need fixtures **skip loudly** when the fixtures are absent. A skipped test is never
reported as a pass.

## Building

Requires a C++20 compiler and CMake 3.20+. zlib is used for the system copy if present;
otherwise a pinned zlib is fetched at configure time.

```sh
cmake -S . -B build
cmake --build build
```

On Windows with Visual Studio installed, configure from a developer shell so `cl` is on `PATH`.

## Usage

```sh
# Inspect one file: header, PS-X EXE fields, tags, `_lib` chain, flattened layout
psfinfo "testdata/101 The Prelude.minipsf"

# Verify the M1 acceptance gate (G1) over every MiniPSF in a directory
psfinfo --verify testdata
```

## Layout

```
core/    the engine: no UI, no toolkit types
  include/akseq/psf/   PSF1 container (read/write)
  src/psf/
tools/   command-line front ends
docs/    the design dossier — read docs/README.md first
```

## Documentation

Start at [docs/README.md](docs/README.md). Its decision log records every binding design
decision, and its verification log distinguishes claims checked against primary sources from
claims merely recalled.

## Licence

Not yet chosen — see `OQ-3` in [docs/06-risks-legal-and-open-questions.md](docs/06-risks-legal-and-open-questions.md).
All candidate dependencies are permissively licensed (zlib, MIT, ISC). A `LICENSE` file will be
added before the first public release.

## Acknowledgements

The PSF format was documented by Neill Corlett. AKAO decoding knowledge comes from
[VGMTrans](https://github.com/vgmtrans/vgmtrans) (zlib). The `_lib` chain algorithm follows the
PSF specification; [psflib](https://github.com/kode54/psflib) (MIT) is a useful independent
reference for it. See `docs/02-formats-psf-akao.md` §2.7 for the full list and licence status.
