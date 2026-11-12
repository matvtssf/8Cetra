// Akao Sequencer — the PSF container writer for OUTPUT DRIVERS (docs/83 §6).
//
// A driver produces BYTES, not files: the plugin contract deliberately keeps container I/O out of the
// driver so a driver is a pure function and its tests need no filesystem (driver.h). This module is the
// other half: it asks the driver to encode, then turns the result into a PSF on disk according to the
// driver's declared form.
//
//   * SequenceBlock — NOT written here. That is the FF7 host-image path (`edit::exportSong`), which
//     patches a container the user already has. Writing it here would need a host image this struct does
//     not carry, and having two FF7 writers is exactly the drift the plugin contract exists to prevent.
//   * Overlay       — a MiniPSF: a PS-X EXE image whose text is the overlay at VMA 0x80100000, with
//                     `_lib = result.libraryName`. The driver's PS-X EXE header fields come from the
//                     optional template when one is given, otherwise a synthetic header is written (a
//                     miniPSF's entry point is in its library; `flatten` takes PC/SP from the deepest
//                     library, so the overlay's own values are not what plays the file).
//   * TextImage     — a self-contained PSF: the user's own driver base (0..0xF0000 of a real document)
//                     followed by the driver's data text, written through `psf::makeSelfContained` so the
//                     result carries its driver and names no library. This is how FF9's output works: the
//                     app never ships or embeds the driver; the user's file supplies it.
//
// The writer also applies the export dialog's tag overrides (title/artist/comment/length/fade). The
// tags are applied AFTER the container is built, because `makeSelfContained` and `serialize` both rebuild
// the tag section and an override applied earlier is silently thrown away (the defect `song_edit.cpp`
// records).
#pragma once

#include "akseq/base/error.h"
#include "akseq/driver/driver.h"

#include <filesystem>
#include <map>
#include <string>

namespace akseq::driver {

struct PsfWriteRequest {
  // The driver to encode with. Not null.
  const OutputDriver* driver = nullptr;
  // The song model and the driver base (FF9: a real document's flattened image; FF8: the psflib if the
  // caller has it). See OutputRequest.
  OutputRequest song;
  // Where the PSF is written. The caller resolves the filename (including the `.psf`/`.minipsf` naming
  // rule: a file that names a library keeps `.minipsf`; a self-contained one gets `.psf`).
  std::filesystem::path outputPath;
  // TextImage: the user's own document whose first 0xF0000 bytes are the driver + boot patch. Ignored by
  // the Overlay form unless it is also wanted for its PS-X EXE header.
  std::filesystem::path templatePath;
  // Tag overrides, applied last: "title", "artist", "comment", "length", "fade".
  std::map<std::string, std::string> tags;
  // If true or if outputPath ends with .psf, build a self-contained PSF with inlined driver base/library.
  bool selfContained = false;
};

struct PsfWriteResult {
  std::filesystem::path outputPath;
  // Which container was written, so a caller can name it honestly (a MiniPSF that names a library must
  // not be called .psf; a self-contained file must not be called .minipsf).
  OutputForm form = OutputForm::Overlay;
  // THE `_lib` VALUE THE WRITTEN FILE CARRIES, for the Overlay form only — the companion file the
  // destination folder needs beside it. Empty for every other form (a self-contained file, a PSF2
  // container and a TextImage name no library). MEASURED 2026-11-12 (the io-driver audit): the shell's
  // companion copy used the driver-BASE document's filename instead, and an FF8 export composed around
  // the opened song copied the SONG beside the exported overlay while the overlay's `_lib` names
  // ff8.psflib — a pair no PSF player resolves.
  std::string libraryName;
  // What the driver reported (mapped/relocated/converted/approximated/dropped) plus the writer notes.
  OutputReport report;
};

// Encode and write. Errors: a null driver, a missing output path, a driver that cannot encode the song,
// a SequenceBlock form (see the header comment), or an I/O/container failure. On failure nothing is left
// behind: the file is written only after the bytes serialize successfully.
[[nodiscard]] base::Result<PsfWriteResult> writePsf(const PsfWriteRequest& request);

}  // namespace akseq::driver
