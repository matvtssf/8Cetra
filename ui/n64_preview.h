// Akao Sequencer — the NINTENDO 64 family's open route: path → set image → song list → driver import.
//
// WHY THIS FILE EXISTS. The N64 import is a LOADER-BUILT pipeline (docs/167 §167.2.8/§167.8.3): a user's
// source is either a raw ROM (`.z64/.n64/.v64`) or an extracted set directory, and neither is what the
// registered `n64` input driver reads. The driver contract takes ONE span of a loader-built SET IMAGE
// ("N64S"), so somebody has to (a) read the user's source without mutating it, (b) locate/build the set image
// through the already-tested codec routes, and (c) name which song of the set the session should import.
// This header is that somebody's whole contract, in one place, so the shell, the headless checks and a
// screenshot run cannot disagree about what "open an N64 ROM" means.
//
// ROUTES, in the order they are tried (docs/167 §167.8, docs/168 N5):
//   * a DIRECTORY: the extracted-set loader (`buildSetFromExtractedFiles`), which recognises the census
//     layouts of both games (`segments/` + `seq/` for Zelda64; `sound_data.ctl/.tbl` + `sequences/` for SM64).
//   * a RAW ROM: byte-order probe + normalise, then the title's structural locator: SM64's ALSeqFile chain
//     (`locateSm64Set`) or the Zelda64 dmadata -> Yaz0 -> segment tiling -> AudioTable walk (`locateOotSet`).
//     A title neither locator claims is REFUSED BY NAME — never fed to the PSF loader and never a half set.
//   * a SET IMAGE file (an `N64S` container written by the project): parsed directly, for a check or a
//     future `.8ct` anchor.
//
// THE USER'S BYTES ARE THE NATIVE ANCHOR (docs/167 §167.8.3): the ROM is read, normalised into a NEW buffer
// for the locator, and never written to; the extracted directory is read-only. The loaded set image is the
// one span the driver receives.
//
// ONE IMPORT ROUTE. `importN64SetSong` builds the `InputBytes{kind=SetImage}` and runs the registered `n64`
// driver's `read` with `ImportOptions::sourceSlot` naming the sequence — the same plugin contract the IT
// module route uses, so a future N64 driver implementation that is not this one still opens.
//
// HEADER-ONLY, like `it_preview.h` and `song_list_filter.h`: pure functions over the codec/registry, no
// globals, no state, no Qt.

#pragma once

#include "akseq/base/error.h"
#include "akseq/codec/n64/mml_abi.h"
#include "akseq/codec/n64/mml_seq.h"  // MmlDecodeOptions/Stats: the first-music-member probe
#include "akseq/codec/n64/n64_locate.h"
#include "akseq/codec/n64/n64_rom.h"
#include "akseq/codec/n64/n64_set.h"
#include "akseq/driver/driver.h"
#include "akseq/driver/registry.h"
#include "akseq/play/akao_bank.h"  // readFileBytes: the one file reader every route uses

#include <cstddef>
#include <cstdint>
#include <algorithm>
#include <cctype>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace akseq::ui {

using akseq::base::Code;

// ONE SONG THE OPENED SET OFFERS, as the Song List shows it and hands it back. `sequenceIndex` is the
// value the driver import takes as `ImportOptions::sourceSlot`; it is the set's Sequence-blob position, which
// is what the importer's `sequenceIndex` means (never a game-side id, docs/167 §167.2.8).
struct N64SongEntry {
  int sequenceIndex = -1;
  std::string title;   // the blob's own name when the loader knows one, else "Sequence <n>"
  std::size_t bytes = 0;
};

// THE RESULT OF OPENING AN N64 SOURCE, before any song is imported.
struct N64LoadedSet {
  akseq::codec::n64::N64SetImage set;
  std::vector<N64SongEntry> songs;
  // "rom" / "extracted-set" / "set-image": where the set came from (printed by reports, not parsed).
  std::string sourceKind;
  // The user's own source bytes for the hex/document view. A ROM keeps the file's bytes exactly as read
  // (the native anchor, docs/167 §167.8.3); an extracted set has no single file, so its document is the set
  // image the loader built.
  std::vector<std::uint8_t> documentBytes;
  std::string documentKind;
  std::string sourceName;   // the probe's title, or "extracted: <dir>"
  std::string abiName;      // "sm64" / "oot" / "mm"; empty when the set states neither
  std::string locatorNote;  // the locator/loader report (also on the set image)
};

[[nodiscard]] inline const char* n64AbiName(akseq::codec::n64::MmlAbiId abi) noexcept {
  using akseq::codec::n64::MmlAbiId;
  switch (abi) {
    case MmlAbiId::Sm64: return "sm64";
    case MmlAbiId::Oot: return "oot";
    case MmlAbiId::Mm: return "mm";
    case MmlAbiId::Unknown: break;
  }
  return "unknown";
}

namespace n64_detail {

[[nodiscard]] inline akseq::base::Result<N64LoadedSet> n64Failure(Code code, std::string detail) {
  akseq::base::Result<N64LoadedSet> answer;
  answer.error = {code, std::move(detail)};
  return answer;
}

// The song list from the set's Sequence blobs: one row per blob, in table order, named from the blob's
// out-of-band name when the loader set one (the extracted route names rows after their source files).
inline void fillN64Songs(N64LoadedSet& loaded) {
  loaded.songs.clear();
  int sequence = 0;
  for (const akseq::codec::n64::N64SetBlob& blob : loaded.set.blobs) {
    if (blob.kind != akseq::codec::n64::N64BlobKind::Sequence) continue;
    N64SongEntry entry;
    entry.sequenceIndex = sequence++;
    const std::string sourceName = blob.name;
    entry.title = sourceName.empty() ? "Sequence " + std::to_string(entry.sequenceIndex) : sourceName;
    // A `.prg` blob is the engine's program/macro data, not a playable sequence (the Zelda64 extraction
    // names it so). Say that in the title; `defaultN64Member` skips these, and the Song List row is honest.
    if (sourceName.find(".prg") != std::string::npos) entry.title += " (program)";
    entry.bytes = blob.size;
    loaded.songs.push_back(std::move(entry));
  }
}

}  // namespace n64_detail

// True when `directory` is an extracted N64 set this build's loader recognises: the roles `n64_set.h`
// documents for the two games (Zelda64 `segments/Audioseq`; SM64 `sound_data.ctl`+`.tbl`; or a pre-built
// descriptor payload). Used by the Open route to recognise the SET when the user picks a file inside it,
// because a native file dialog returns files, not folders.
[[nodiscard]] inline bool looksLikeExtractedN64Set(const std::filesystem::path& directory) noexcept {
  std::error_code ec;
  if (std::filesystem::exists(directory / "segments" / "Audioseq", ec)) return true;
  if (std::filesystem::exists(directory / "sound_data.ctl", ec)) return true;
  if (std::filesystem::exists(directory / "tables" / "audio_tables.bin", ec)) return true;
  return false;
}

// The extracted-set root a picked path belongs to: the directory itself, else its parent or grandparent (a
// user may pick a file inside `segments/`, `seq/` or `sequences/`). Empty when it is not an extracted set.
[[nodiscard]] inline std::filesystem::path extractedN64SetRoot(const std::filesystem::path& path) noexcept {
  std::error_code ec;
  if (std::filesystem::is_directory(path, ec)) return path;
  const std::filesystem::path parent = path.parent_path();
  if (!parent.empty() && looksLikeExtractedN64Set(parent)) return parent;
  const std::filesystem::path grand = parent.parent_path();
  if (!grand.empty() && looksLikeExtractedN64Set(grand)) return grand;
  return {};
}

// The Open card's N64 ROM extensions (`io.filter.n64Rom`): the content probe decides, the extension routes.
[[nodiscard]] inline bool hasN64RomExtension(const std::filesystem::path& path) {
  std::string extension = path.extension().string();
  std::transform(extension.begin(), extension.end(), extension.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return extension == ".z64" || extension == ".n64" || extension == ".v64";
}

// The set member an OPEN should import first. On both ABIs member 0 is the engine's SFX program rather than
// a song (docs/165 §3.2, docs/166 §9.4), and the Zelda64 extraction marks its program/macro blobs `.prg`
// (the loader names rows after their source files), so:
//   * SM64: member 1 (the first music sequence) when the set has one;
//   * Zelda64: the first member that is not a `.prg` program (the music sequences start after them).
// Returns -1 only for an empty offer.
[[nodiscard]] inline int defaultN64Member(std::string_view abiName,
                                          const std::vector<N64SongEntry>& songs) {
  if (songs.empty()) return -1;
  if (abiName != "sm64") {
    for (std::size_t i = 0; i < songs.size(); ++i) {
      if (songs[i].title.find(".prg") == std::string::npos) return static_cast<int>(i);
    }
    return 0;
  }
  return songs.size() > 1 ? 1 : 0;
}

// THE FIRST MEMBER THAT DECODES TO NOTES. A ROM-located set names its sequence blobs uniformly
// (`seq_<n>.aseq`, n64_locate.cpp), so "first non-`.prg`" cannot find the first MUSIC member there — the
// engine-program blobs carry no note commands. This probes the first `maxProbes` members with the ABI's own
// walker (decode only, no bank) and returns the first index whose decoded stream carries at least one note;
// -1 when none does (the caller then falls back to `defaultN64Member`/member 0).
[[nodiscard]] inline int firstN64MemberWithNotes(const akseq::codec::n64::N64SetImage& set,
                                                 akseq::codec::n64::MmlAbiId abi, int maxProbes = 16) {
  const akseq::codec::n64::MmlAbi* row = akseq::codec::n64::mmlAbi(abi);
  if (row == nullptr) return -1;
  const int count = static_cast<int>(set.blobCount(akseq::codec::n64::N64BlobKind::Sequence));
  for (int i = 0; i < count && i < maxProbes; ++i) {
    const std::span<const std::uint8_t> bytes =
        set.blob(akseq::codec::n64::N64BlobKind::Sequence, i);
    if (bytes.empty()) continue;
    akseq::codec::n64::MmlDecodeOptions options;
    options.length = static_cast<std::uint32_t>(bytes.size());
    akseq::codec::n64::MmlDecodeStats stats;
    const auto decoded = akseq::codec::n64::decodeMmlSequence(bytes, abi, options, &stats);
    if (decoded.ok() && stats.notes > 0) return i;
  }
  return -1;
}

// OPEN A USER'S N64 SOURCE: a ROM file, an extracted-set directory, or an N64S set-image file. The set is
// built/located through the codec's own tested routes; every failure is a NAMED `Result` error with the
// locator's/loader's detail, never a partial set. The user's files are read-only and never written.
[[nodiscard]] inline akseq::base::Result<N64LoadedSet> loadN64SetFromPath(
    const std::filesystem::path& path) {
  using namespace akseq::codec::n64;
  std::error_code ec;
  const bool isDirectory = std::filesystem::is_directory(path, ec);
  if (isDirectory) {
    std::string detail;
    auto built = buildSetFromExtractedFiles(path, MmlAbiId::Unknown, &detail);
    if (!built.ok()) {
      return n64_detail::n64Failure(built.error.code, "extracted N64 set: " + built.error.detail);
    }
    N64LoadedSet loaded;
    loaded.set = std::move(built.value);
    loaded.sourceKind = "extracted-set";
    // The directory's own name is the honest source label ("census/oot" for a research extraction).
    loaded.sourceName = "extracted: " + path.filename().string();
    loaded.documentBytes = loaded.set.bytes;
    loaded.documentKind = "n64-set";
    loaded.abiName = n64AbiName(loaded.set.abiHint);
    loaded.locatorNote = loaded.set.locatorNote.empty() ? std::move(detail) : loaded.set.locatorNote;
    n64_detail::fillN64Songs(loaded);
    if (loaded.songs.empty()) {
      return n64_detail::n64Failure(Code::NoSequence,
                                    "the extracted N64 set carries no sequence blob: " + path.string());
    }
    return {.value = std::move(loaded), .error = {}};
  }

  std::vector<std::uint8_t> bytes;
  if (!akseq::play::readFileBytes(path, bytes) || bytes.empty()) {
    return n64_detail::n64Failure(Code::Io, "cannot read " + path.string());
  }
  const N64RomProbe probe = probeN64Rom(bytes);
  if (probe.order != N64RomOrder::Unknown) {
    // A RAW ROM. The locator gets a NEW normalised buffer; the file's own bytes stay the document/anchor.
    std::vector<std::uint8_t> normalised = normaliseN64Rom(bytes, probe.order);
    const std::string title = probe.title.empty() ? probe.gameCode : probe.title;
    // THE TITLE'S STRUCTURAL LOCATOR (docs/167 §167.8.2). SM64 is the measured, wired route. Zelda64 is
    // this build's open increment: until the OoT locator lands, a Zelda64 ROM is refused BY NAME with the
    // increment that owns it — the same honesty the old status-bar placeholder asked for, but now reported
    // as an error the caller can print.
    if (probe.gameCode == "NSME" || probe.gameCode == "NSMP" || probe.gameCode == "NSMJ" ||
        probe.title.find("SUPER MARIO 64") != std::string::npos) {
      std::string detail;
      auto located = locateSm64Set(normalised, {}, &detail);
      if (!located.ok()) {
        return n64_detail::n64Failure(located.error.code,
                                      "SM64 audio locator: " + located.error.detail);
      }
      N64LoadedSet loaded;
      loaded.set = std::move(located.value);
      loaded.sourceKind = "rom";
      loaded.sourceName = title;
      loaded.documentBytes = std::move(bytes);
      loaded.documentKind = "n64-rom";
      loaded.abiName = "sm64";
      loaded.locatorNote = loaded.set.locatorNote.empty() ? std::move(detail) : loaded.set.locatorNote;
      n64_detail::fillN64Songs(loaded);
      if (loaded.songs.empty()) {
        return n64_detail::n64Failure(Code::NoSequence,
                                      "the SM64 set located no sequence blob: " + path.string());
      }
      return {.value = std::move(loaded), .error = {}};
    }
    if (probe.gameCode == "CZLE" || probe.gameCode == "NZLE" || probe.gameCode == "CZME" ||
        probe.gameCode == "NZME" || probe.title.find("ZELDA") != std::string::npos) {
      // THE ZELDA64 ROUTE (docs/166 §2.2-§2.4): dmadata -> Yaz0 -> segment tiling -> AudioTable walk, then
      // the same `N64SetImage` the extracted path builds. A version the locator does not recognise is its
      // named refusal, never a half set.
      std::string detail;
      auto located = locateOotSet(normalised, {}, &detail);
      if (!located.ok()) {
        return n64_detail::n64Failure(located.error.code,
                                      "Zelda64 audio locator: " + located.error.detail);
      }
      N64LoadedSet loaded;
      loaded.set = std::move(located.value);
      loaded.sourceKind = "rom";
      loaded.sourceName = title;
      loaded.documentBytes = std::move(bytes);
      loaded.documentKind = "n64-rom";
      loaded.abiName = n64AbiName(loaded.set.abiHint);
      loaded.locatorNote = loaded.set.locatorNote.empty() ? std::move(detail) : loaded.set.locatorNote;
      n64_detail::fillN64Songs(loaded);
      if (loaded.songs.empty()) {
        return n64_detail::n64Failure(Code::NoSequence,
                                      "the Zelda64 set located no sequence blob: " + path.string());
      }
      return {.value = std::move(loaded), .error = {}};
    }
    return n64_detail::n64Failure(Code::UnsupportedValue,
                                  "N64 ROM recognised (game code '" + probe.gameCode + "', title '" +
                                      title + "', order " +
                                      (probe.order == N64RomOrder::Z64   ? "z64"
                                       : probe.order == N64RomOrder::V64 ? "v64"
                                                                         : "n64") +
                                      "), but no audio locator for this title is wired; no half set "
                                      "was built.");
  }

  // NOT A ROM: a set image written by a builder/anchor is accepted directly (the same span the driver reads).
  auto parsed = parseSetImage(bytes);
  if (!parsed.ok()) {
    return n64_detail::n64Failure(
        parsed.error.code,
        "not an N64 ROM (container probe: Unknown) and not an N64 set image: " + path.string());
  }
  N64LoadedSet loaded;
  loaded.set = std::move(parsed.value);
  loaded.sourceKind = "set-image";
  loaded.sourceName = path.filename().string();
  loaded.documentBytes = std::move(bytes);
  loaded.documentKind = "n64-set";
  loaded.abiName = n64AbiName(loaded.set.abiHint);
  loaded.locatorNote = loaded.set.locatorNote;
  n64_detail::fillN64Songs(loaded);
  if (loaded.songs.empty()) {
    return n64_detail::n64Failure(Code::NoSequence,
                                  "the N64 set image carries no sequence blob: " + path.string());
  }
  return {.value = std::move(loaded), .error = {}};
}

// THE ONE IMPORT ROUTE: the registered `n64` driver reads the set image and imports the named sequence.
// `sourceSlot` is the set's Sequence-blob position (`N64SongEntry::sequenceIndex`); the driver maps it to
// the importer's `sequenceIndex`, and an out-of-range value comes back as the importer's named refusal.
[[nodiscard]] inline akseq::base::Result<akseq::driver::ImportedSong> importN64SetSong(
    const akseq::codec::n64::N64SetImage& set, int sourceSlot, const std::string& path) {
  const akseq::driver::InputDriver* driver = akseq::driver::inputDriverById("n64");
  if (driver == nullptr || driver->kind() != akseq::driver::InputKind::SetImage) {
    akseq::base::Result<akseq::driver::ImportedSong> answer;
    answer.error = {Code::UnsupportedValue, "the 'n64' input driver is not registered"};
    return answer;
  }
  akseq::driver::InputBytes input;
  input.kind = akseq::driver::InputKind::SetImage;
  input.image = std::span<const std::uint8_t>(set.bytes);
  input.loadVma = 0;
  input.path = path;
  akseq::driver::ImportOptions options;
  options.sourceSlot = sourceSlot;
  return driver->read(input, options);
}

}  // namespace akseq::ui
