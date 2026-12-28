// Akao Sequencer — ONE TARGET SOUND LIBRARY PER OUTPUT DRIVER, for the instrument-mapping modal.
//
// THE USER'S RULE, 2026-11-12, verbatim: "when one input driver is used (ie: open Zelda 64) and another
// output driver is used (ie: FF7, or FF9, these are examples and not limited to) .. that the mapping
// function should happen with EVERY CACHED DRIVER AND SOUND LIBRARY. EVERY ONE. ... it NEEDS TO HAPPEN FOR
// EVERY INPUT DRIVER TO EVERY OUTPUT DRIVER. The obvious exception is Impulse Tracker's output because that
// isn't technically a game."
//
// WHY THIS FILE EXISTS. `MainWindow::targetBankForMapping` (2026-10-18) built a target bank for exactly
// three writers - ff4/ff5/ff6 - from three fixture folders, refused `ct`, and answered "not a SNES writer"
// for every other registered id. That is the "only works for a few cross FF drivers" the user reported: the
// ff7/ff8/ff9/ffx/n64/ct/rd/actraiser/actraiser2/smw/sd2/sd3/smrpg/lufia1/lufia2 writers had no target
// library at all, so a song from another input driver could never be mapped onto them.
//
// THIS MODULE OWNS THE ANSWER for every registered output driver except `it`. For a driver id it answers
// with the driver's own playable bank plus one printable row name per articulation, resolved from the best
// data the app has, in this order:
//
//   1. THE LOADED DOCUMENT ITSELF, when it is the target's own game (`search.loadedSourceBank`), and the
//      project image for ff7 (`search.projectImage`, the FF7 host every import keeps in `flattened_`);
//   2. THE LOCAL LIBRARY CACHE (`library/drivers/<id>/`, `library/banks/<id>/`) - the user's own cached
//      driver engine and sound library, which is what the user's phrase "EVERY CACHED DRIVER AND SOUND
//      LIBRARY" names;
//   3. THE APP'S GAME-DATA FOLDERS (`FF4SNES/`, `FF9PSF/`, `Zelda64N64/`, ... under the search roots) -
//      the same relative folders the existing FF4/FF5/FF6 target-bank path already hunted, extended to
//      every family whose builder reads a cartridge, snapshot, set image or PSF;
//   4. A NAMED REFUSAL. Never a silent FF7 listing: the user's 2026-10-18 report was exactly that fallback
//      ("all music that's imported maps to FF7 samples only for the FF4 5 and 6 drivers ... I expect the
//      FF4 samples to be playing as the output to be mapped to").
//
// WHAT IT IS NOT. It runs no conversion. The modal's accepted answer is applied by the shell as a
// `programMap` on this bank plus a `Playback::load` with it as the override; every writer's own export
// trade is unchanged and documented where that writer lives. In particular the Impulse Tracker writer is
// REFUSED BY NAME here: its "library" is the module's own samples, not a game's, so the mapping has no
// target catalogue to offer (the user's stated exception).
//
// NAMES. The mapping modal lists one row per articulation; a bank's own `articulationNames` are used where
// the builder fills them, a builder that leaves them empty is named from its game's catalogue where one
// exists (`instrumentModelFromDriverCatalogue`), and the rest fall back to the bank's "Sample N" wording.
// That is why this type carries `rowNames` rather than making every caller re-derive a label.

#pragma once

#include "akseq/config/driver.h"
#include "akseq/play/akao_bank.h"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace akseq::ui {

// ONE OUTPUT DRIVER'S SOUND LIBRARY, ready for the mapping modal's OUTPUT column.
struct TargetLibraryChoice {
  // The target driver's playable bank, null when it could not be built (see `detail`).
  std::shared_ptr<const akseq::play::AkaoBank> bank;
  // One printable label per articulation. Empty means "use the bank's own names"; the dialog falls back
  // to its "Sample N" wording for an unnamed row.
  std::vector<std::string> rowNames;
  // The driver's catalogue title key (`driver.title.ff9`), for the modal's column heading.
  std::string titleKey;
  // WHY it was built or refused, in one printable sentence. Always non-empty.
  std::string detail;
  bool built = false;
  // Provenance of the image that built `bank`, used by arranged SPC exports to locate original BRR bytes
  // or know when the library came from the app-supplied base snapshot.
  std::filesystem::path sourceImagePath;
  std::string sourceImageKind;  // "rom", "spc", or empty
  bool sourceImageIsSuppliedBase = false;
  // Whether the modal should offer "Convert Original" beside the mapping. TRUE for every output writer that
  // can carry a KEPT source bank through the conversion: the SNES AKAO writers (the used samples are
  // transcoded to BRR into the .spc snapshot), ff7 (the bank is spliced into the host image), ff9 (the
  // bank's own collection is embedded in the PSF) and ffx (the bank becomes the WD bank). FALSE for ff8
  // (its export composes around the user's ff8.psflib and cannot carry a foreign bank, docs/180) and for
  // n64 (a sequence-only writer that never reads a bank): for those the honest answer is the arrangement
  // alone, so the modal does not offer a button that could not reach the file.
  bool offerConvertOriginal = false;
};

// WHERE TO LOOK. The shell fills this from the session: the FF7 host image every import keeps, the loaded
// document's own bank (when it is the target's game), and the roots the app resolves game data from
// (normally the working directory - where the fixture folders live - and the opened song's folder).
struct TargetLibrarySearch {
  const std::vector<std::uint8_t>* projectImage = nullptr;  // `flattened_`: an FF7 host image
  std::shared_ptr<const akseq::play::AkaoBank> loadedSourceBank;  // the document's own bank, if any
  // Folders to resolve the app's game-data folders under, in order. Empty = the current directory only.
  std::vector<std::filesystem::path> roots;
  // The folder the loaded song came from (tried after `roots`), for a per-game file beside the song.
  std::filesystem::path songFolder;
};

// THE SHARED "CAN THIS TARGET RUN A KEPT SOURCE BANK IN THIS SESSION?" RULE. True for every registered
// output driver except `it` (tracker export). File writers that cannot embed a custom bank (ff8, n64, gc)
// still run Convert Original cleanly inside the live session bank (so the user can audition or convert any
// source on that target's playback engine), while `targetWriterEmbedsConvertedBank` distinguishes which
// drivers actually serialize that converted source bank into an exported game file.
[[nodiscard]] bool targetCarriesConvertedSourceBank(std::string_view targetDriverId) noexcept;

// DOES THIS TARGET HAVE A SOUND LIBRARY AT ALL? False for exactly one registered output driver: `it`, whose
// output is a module carrying its own samples ("Impulse Tracker's output because that isn't technically a
// game" - the user's exception, restated at `resolveTargetLibrary`). Every other driver writes a game's
// sequence against a bank of that game's own.
//
// IT EXISTS SO THE EXCEPTION HAS ONE HOME. The 2026-11-21 report - "converting a Twilight Princess song to
// Impulse Tracker and all the instrument names are using FF7 instruments??" - was a caller that asked
// `targetInstrumentManifestPath()` for the target's catalogue and got the project's FF7 one back, because that
// function answers FF7 for every driver. A driver with no library has no catalogue, and a caller that needs
// one must say "this target has none" instead of borrowing FF7's.
[[nodiscard]] bool targetHasSoundLibrary(std::string_view targetDriverId) noexcept;

// True when the target's file writer serializes the converted source bank into its exported file (ff7
// host-image splice, ff9 embedded collection, ffx WD bank, and SNES BRR snapshots). False for ff8, n64,
// and gc, whose on-disk sequence writers bind to external/resident libraries while still supporting live
// in-session source-bank conversion.
[[nodiscard]] bool targetWriterEmbedsConvertedBank(std::string_view targetDriverId) noexcept;

// Reference unity key used by each driver's default pitch table (N64 uses 39, every other driver uses MIDI
// middle C = 60).
[[nodiscard]] int driverReferenceKey(std::string_view driverId) noexcept;

// Signed semitone shift needed to align sequences imported from `sourceDriverId` onto `targetDriverId`'s
// default pitch reference (e.g. n64 -> ff7 yields +21, ff7 -> n64 yields -21).
[[nodiscard]] int defaultCrossDriverTranspose(std::string_view sourceDriverId,
                                              std::string_view targetDriverId) noexcept;

// Resolve the target driver's own sound library. `targetDriverId` is a registered output driver id
// (ff7, ff8, ff9, ff4, ff5, ff6, ct, rd, ffx, actraiser, actraiser2, smw, sd2, sd3, smrpg, lufia1,
// lufia2, n64, gc); `it` is refused by name. An unknown id is refused by name too, never answered with FF7.
[[nodiscard]] TargetLibraryChoice resolveTargetLibrary(std::string_view targetDriverId,
                                                       const TargetLibrarySearch& search);

}  // namespace akseq::ui
