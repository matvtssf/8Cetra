// THE LOCAL LIBRARY CACHE QUESTION (the user, 2026-11-12: "all input drivers should be asking the user
// if they want to save a local cache when a folder or ROM is loaded, and it should be warning that a
// more full cache would be obtained if they loaded a full library instead of an individual song").
//
// Every load that builds a cache — a ROM, a disc, an N64 set, or the driver engine an opened PSF
// companion carries — used to STORE SILENTLY (the `storeSoundBank` / `storeDriverEngine` calls in the
// shell's load routes, each guarded by a `hasGameCache`/`hasDriverEngine` check). The cache badge on
// the Songs card ("Local Library: Cached") then appeared without the user ever choosing it, and the
// one place that spoke about the cache was the Clear button. This is the one place the question is
// asked instead, and the one place the single-song-vs-full-library difference is said out loud.
//
// WHAT EACH VARIANT SAYS (both truthful about what is stored):
//   * a full load (ROM / disc / whole-library set) asks plainly: the cache holds THIS LOAD's sound
//     data — the whole cartridge or set — and future sessions skip rebuilding it;
//   * an individual-song cache that is genuinely THINNER than the full library's (`fullLibrary =
//     false`, today the one-song `.miniusf` set) adds the warning: loading the whole library instead
//     of an individual song gives a fuller cache;
//   * a driver-engine store (ff8.psflib / ffx.psf2lib / an FF9 prefix, carried by the opened song) is
//     the same engine whether the song came from a single file or a folder, so it asks with the FULL
//     wording — warning there would be a sentence about a difference this cache does not have.
//
// A CHECK RUN (`suppressModals`, every `--selftest-*`/`--export-psf` run) does not open a modal: it
// keeps the silent store, which is exactly what those runs did before this existed.

#pragma once

#include <cstdint>
#include <span>
#include <string>

class QWidget;

namespace akseq::ui {

// What the cache question decided. `Skipped` covers "nothing to ask" — an empty payload or a cache
// that already exists (the first cache wins, exactly as the old guards did).
enum class LibraryCacheAnswer {
  Saved,
  Declined,
  Skipped,
};

// THE SET/BANK QUESTION. Ask (unless suppressed), store on Yes. `gameId` is the library's game id the
// store is keyed by ("ff5", "smw", "n64", ...); `bytes` is the image the load built; `fileName` is the
// display name of the file it came from; `fullLibrary` is false exactly when this cache is one song of
// a bigger library and the warning applies.
[[nodiscard]] LibraryCacheAnswer maybeStoreLibraryCache(
    QWidget* parent, const std::string& gameId, std::span<const std::uint8_t> bytes,
    const std::string& fileName, bool fullLibrary, bool suppressModals);

// THE DRIVER-ENGINE QUESTION, for the companion libraries an opened PSF/PSF2 song carries
// (ff8.psflib, ffx.psf2lib, an FF9 document's own prefix). Same rules; the engine is keyed by driver
// id and the wording is always the full-cache one (see the header comment).
[[nodiscard]] LibraryCacheAnswer maybeStoreDriverEngine(QWidget* parent, const std::string& driverId,
                                                        std::span<const std::uint8_t> bytes,
                                                        bool suppressModals);

// THE QUESTION TEXT, one place so the dialog and a check cannot disagree. Exposed for the headless
// checks the same way `ExportLimitDialog::summary` is.
[[nodiscard]] std::string libraryCacheQuestion(const std::string& gameName,
                                               const std::string& fileName, bool fullLibrary);

}  // namespace akseq::ui
