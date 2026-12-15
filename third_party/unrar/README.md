# UnRAR — third-party component

Used by 8Cetra to read and decompress **RAR** and **RSN** (SNES SPC album) archives (`core/src/archive/archive_reader.cpp`).

* Version: **7.3.3**, pinned in the root `CMakeLists.txt` by release URL and SHA256
  (`D4221A218C58BE33154E0ABA4249B6F5EB022E9F72FA7BA3D61906F63BE8C970`). Fetched at configure time, the same
  way the pinned zstd is; nothing is vendored except this licence text.
* Build: **decompression only** (`RARDLL;UNRAR;SILENT`) compiled into static library `libunrar_static`.
* Licence: **UnRAR freeware licence** (the `LICENSE` file beside this note, verbatim, Copyright Alexander L. Roshal / RARLAB).
  UnRAR source code may be used in any software to handle RAR archives without limitations free of charge, but
  cannot be used to develop a RAR (WinRAR) compatible archiver and to re-create the RAR compression algorithm,
  which is proprietary. Distribution of modified UnRAR source code in separate form or as a part of other
  software is permitted, provided that the full text of paragraph 2 of the licence is included in documentation
  and source code comments.
