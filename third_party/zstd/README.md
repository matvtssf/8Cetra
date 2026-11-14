# zstd (Zstandard) — third-party component

Used by 8Cetra to decompress **RVZ** GameCube disc images (`core/src/codec/gc/gc_disc_image.cpp`).

* Version: **1.5.7**, pinned in the root `CMakeLists.txt` by release URL and SHA256
  (`EB33E51F49A15E023950CD7825CA74A4A2B43DB8354825AC24FC1B7EE09E6FA3`). Fetched at configure time, the same
  way the pinned zlib is; nothing is vendored except this licence text.
* Build: **decompression only** — programs, tests, contrib, dict-builder and the compressor are disabled; the
  app never writes zstd.
* Licence: **BSD 3-Clause** (the `LICENSE` file beside this note, verbatim, Copyright (c) Meta Platforms, Inc.
  and affiliates). zstd is dual-licensed BSD 3-Clause **or** GPLv2; 8Cetra uses the BSD option, which imposes
  no copyleft on the application. The obligations are satisfied by shipping the licence text in the package's
  `third-party/` folder and crediting the component in the README and the About dialog.
* Do not use the Meta/Facebook names to endorse 8Cetra (BSD 3-Clause, clause 3).

The pin is deliberate: a decoder change must never silently change which bytes a user's disc image yields.
