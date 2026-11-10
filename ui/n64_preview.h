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
#include "akseq/codec/n64/n64_usf.h"
#include "akseq/driver/driver.h"
#include "akseq/driver/registry.h"
#include "akseq/play/akao_bank.h"  // readFileBytes: the one file reader every route uses

#include <cstddef>
#include <cstdint>
#include <algorithm>
#include <cctype>
#include <filesystem>
#include <optional>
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

// =============================================================================================
// THE USF SET ROUTE (issue 1, 2026-11-10): a folder of miniUSFs is ONE source
// =============================================================================================
//
// The user's report was "loading a folder full of miniUSFs does not load the music". A USF set is a
// PSF-family rip: each `.miniusf` names one sequence-table id of the same game and the folder ships one
// shared `.usflib` (the sparse ROM + save state, n64_usf.h). So the unit that opens is the SET, not the
// file: every extractable song becomes one Sequence blob (named from its own USF tags, which is where the
// real titles live), the folder's titles become the Songs tab, and the shared tables come from the
// library. The sparse ROM deliberately omits most of the soundfont/sample payloads, so when the user's
// game ROM sits beside the USFs (it does in the shipped fixture folders) the ROM locator supplies the
// Soundfont/SampleBank blobs - otherwise the sequences import and the bank degrades with its own NAMED
// report line (the honest state the importer already prints). Nothing is fabricated and nothing is written.

namespace n64_detail {

[[nodiscard]] inline std::string n64LowerExtension(const std::filesystem::path& path) {
  std::string extension = path.extension().string();
  std::transform(extension.begin(), extension.end(), extension.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return extension;
}

// True for a `.miniusf`/`.usf`/`.usflib` FILE, or a directory that holds at least one `.miniusf`.
[[nodiscard]] inline bool looksLikeUsfSource(const std::filesystem::path& path) {
  std::error_code ec;
  if (std::filesystem::is_directory(path, ec)) {
    for (std::filesystem::directory_iterator it(path, ec), end; it != end; it.increment(ec)) {
      if (ec) return false;
      if (!it->is_regular_file(ec)) continue;
      if (n64LowerExtension(it->path()) == ".miniusf") return true;
    }
    return false;
  }
  const std::string extension = n64LowerExtension(path);
  return extension == ".miniusf" || extension == ".usf" || extension == ".usflib";
}

// True when a DIRECTORY holds a raw N64 ROM (a `.z64`/`.n64`/`.v64` file) — the Open > Folder route uses
// this to recognise a ROM folder as an N64 source instead of a PSF collection.
[[nodiscard]] inline bool folderContainsN64Rom(const std::filesystem::path& path) {
  std::error_code ec;
  if (!std::filesystem::is_directory(path, ec)) return false;
  for (std::filesystem::directory_iterator it(path, ec), end; it != end; it.increment(ec)) {
    if (ec) return false;
    if (!it->is_regular_file(ec)) continue;
    const std::string extension = n64LowerExtension(it->path());
    if (extension == ".z64" || extension == ".n64" || extension == ".v64") return true;
  }
  return false;
}

// HOW A ROM LOCATOR DESCRIBED ONE IMAGE — shared by the ROM open route and the USF companion-ROM merge,
// so both recognise the same titles with the same locators and cannot drift.
struct N64RomLocation {
  akseq::codec::n64::N64SetImage set;
  std::string abiName;  // "sm64" / "oot" / "mm"
  std::string title;    // the cartridge header's, else the game code
  std::string detail;   // the locator's own report lines
};

[[nodiscard]] inline akseq::base::Result<N64RomLocation> locateRomBytes(
    const std::vector<std::uint8_t>& bytes, const std::string& pathText) {
  using namespace akseq::codec::n64;
  akseq::base::Result<N64RomLocation> answer;
  const N64RomProbe probe = probeN64Rom(bytes);
  if (probe.order == N64RomOrder::Unknown) {
    answer.error = {Code::BadSignature, "not an N64 ROM: " + pathText};
    return answer;
  }
  std::vector<std::uint8_t> normalised = normaliseN64Rom(bytes, probe.order);
  N64RomLocation located;
  located.title = probe.title.empty() ? probe.gameCode : probe.title;
  const bool sm64 = probe.gameCode == "NSME" || probe.gameCode == "NSMP" ||
                    probe.gameCode == "NSMJ" ||
                    probe.title.find("SUPER MARIO 64") != std::string::npos;
  const bool zelda = probe.gameCode == "CZLE" || probe.gameCode == "NZLE" ||
                     probe.gameCode == "CZME" || probe.gameCode == "NZME" ||
                     probe.title.find("ZELDA") != std::string::npos;
  std::string detail;
  akseq::base::Result<N64SetImage> result;
  if (sm64) {
    result = locateSm64Set(normalised, {}, &detail);
    located.abiName = "sm64";
  } else if (zelda) {
    result = locateOotSet(normalised, {}, &detail);
    located.abiName = "oot";
  } else {
    const char* order = probe.order == N64RomOrder::Z64   ? "z64"
                        : probe.order == N64RomOrder::V64 ? "v64"
                                                          : "n64";
    answer.error = {Code::UnsupportedValue,
                    "N64 ROM recognised (game code '" + probe.gameCode + "', title '" + located.title +
                        "', order " + order + "), but no audio locator for this title is wired; no "
                        "half set was built."};
    return answer;
  }
  if (!result.ok()) {
    answer.error = result.error;
    return answer;
  }
  located.set = std::move(result.value);
  located.detail = std::move(detail);
  answer.value = std::move(located);
  return answer;
}

// BUILD THE SET FOR A USF SOURCE. See the block comment above for the merge law.
[[nodiscard]] inline akseq::base::Result<N64LoadedSet> loadUsfSource(
    const std::filesystem::path& pickedPath) {
  using namespace akseq::codec::n64;
  std::error_code ec;
  const bool pickedDirectory = std::filesystem::is_directory(pickedPath, ec);
  const std::filesystem::path folder = pickedDirectory ? pickedPath : pickedPath.parent_path();
  akseq::codec::n64::UsfLoadOptions options;  // the USF loader's defaults: ABI inferred, decode-validated
  std::string catalogueDetail;
  auto catalogue = akseq::codec::n64::scanUsfFolder(folder, options, &catalogueDetail);
  if (!catalogue.ok()) {
    return n64Failure(catalogue.error.code, "USF set: " + catalogue.error.detail);
  }
  if (catalogue.value.songs.empty()) {
    return n64Failure(Code::NoSequence, "the USF folder holds no .miniusf song: " + folder.string());
  }
  const std::string sourceName =
      catalogue.value.game.empty() ? folder.filename().string() : catalogue.value.game;

  // THE COMPANION ROM DECIDES THE SHAPE. The sparse USF deliberately omits most soundfont/sample
  // payloads and its save state does not replace the ROM's AudioTables, so a set assembled from the USF
  // alone cannot align a song with its bank-set row. When the user's own game dump sits beside the USFs
  // (it does in the shipped fixture folders), the ROM locator's table-aligned set IS the set: it carries
  // the AudioTables (with the sequence table's own indices and gBankSetsData), the Soundfont and the
  // SampleBank. The USF catalogue then contributes what only the rip has — one row per track with its
  // real title and the rip's order — and rows whose sequence-table entry the ROM carries open through the
  // ordinary N64 import. A variation that differs only in save-state patches shares its sequence and is
  // named as such in the report; nothing is invented and the bank stays table-correct.
  std::optional<N64SetImage> companionSet;
  std::string companionNote;
  for (std::filesystem::directory_iterator it(folder, ec), end; it != end; it.increment(ec)) {
    if (ec) break;
    if (!it->is_regular_file(ec)) continue;
    const std::string extension = n64LowerExtension(it->path());
    if (extension != ".z64" && extension != ".n64" && extension != ".v64") continue;
    std::vector<std::uint8_t> romBytes;
    if (!akseq::play::readFileBytes(it->path(), romBytes) || romBytes.empty()) continue;
    auto located = locateRomBytes(romBytes, it->path().string());
    if (!located.ok()) {
      companionNote = "companion ROM " + it->path().filename().string() +
                      " refused: " + located.error.detail;
      continue;
    }
    const bool romIsSm64 = located.value.abiName == "sm64";
    const bool usfIsSm64 = catalogue.value.abi == MmlAbiId::Sm64;
    if (catalogue.value.abi != MmlAbiId::Unknown && romIsSm64 != usfIsSm64) {
      companionNote = "companion ROM " + it->path().filename().string() +
                      " skipped: game mismatch with the USF library";
      continue;
    }
    companionSet = std::move(located.value.set);
    companionNote = "companion ROM " + it->path().filename().string() +
                    " supplies the table-aligned set (AudioTables, soundfont, sample bank) the sparse "
                    "USF omits";
    break;
  }
  if (companionSet.has_value()) {
    N64LoadedSet loaded;
    loaded.set = std::move(*companionSet);
    loaded.sourceKind = "usf+rom";
    loaded.sourceName = sourceName;
    loaded.documentBytes = loaded.set.bytes;
    loaded.documentKind = "n64-set";
    loaded.abiName = n64AbiName(loaded.set.abiHint);
    const std::size_t sequenceCount = loaded.set.blobCount(N64BlobKind::Sequence);
    int unaddressed = 0;
    for (const akseq::codec::n64::UsfSongInfo& song : catalogue.value.songs) {
      const int index = song.sequenceTableIndex;
      if (index < 0 || static_cast<std::size_t>(index) >= sequenceCount) {
        ++unaddressed;
        continue;
      }
      N64SongEntry entry;
      entry.sequenceIndex = index;
      if (!song.track.empty() && !song.title.empty()) {
        entry.title = song.track + " " + song.title;
      } else if (!song.title.empty()) {
        entry.title = song.title;
      } else {
        entry.title = song.path.stem().string();
      }
      entry.bytes = loaded.set.blob(N64BlobKind::Sequence, index).size();
      loaded.songs.push_back(std::move(entry));
    }
    std::string note = catalogueDetail;
    if (!note.empty()) note += "\n";
    note += companionNote;
    if (unaddressed > 0) {
      note += "\n" + std::to_string(unaddressed) +
              " USF song(s) name a sequence entry this ROM does not carry and were not listed";
    }
    note += "\n" + std::to_string(loaded.songs.size()) +
            " USF track(s) listed; rows that differ only by save-state patch share a sequence, so the "
            "import plays that sequence's own bank (the rip's per-song patch is not reproduced)";
    loaded.locatorNote = note;
    if (loaded.songs.empty()) {
      return n64Failure(Code::NoSequence,
                        "the USF catalogue named no sequence the companion ROM carries: " +
                            folder.string());
    }
    return {.value = std::move(loaded), .error = {}};
  }

  // NO COMPANION ROM: the USF's own sequences are all that exists. One Sequence blob per extractable
  // song (named from its USF tags), with the library's recovered AudioTables/provenance when present; the
  // importer reports the bank degradation by name, because the payloads were never in the rip.
  // EVERY EXTRACTABLE SONG BECOMES ONE SEQUENCE BLOB. The first built image supplies the shared
  // AudioTables/provenance when the folder has no ROM; the song bytes are copied (the builder owns its
  // payloads). Songs whose sequence the sparse ROM did not carry are reported and omitted: a row that
  // cannot open is not shown.
  std::vector<std::vector<std::uint8_t>> sequences;
  std::vector<std::string> sequenceNames;
  std::optional<N64SetImage> base;
  std::string buildNotes;
  int skipped = 0;
  for (const akseq::codec::n64::UsfSongInfo& song : catalogue.value.songs) {
    if (!song.sequenceExtractable) {
      ++skipped;
      buildNotes += "skip: " + song.path.filename().string() + ": " + song.note + "\n";
      continue;
    }
    std::string songDetail;
    auto built = akseq::codec::n64::buildUsfSet(song.path, options, &songDetail);
    if (!built.ok()) {
      ++skipped;
      buildNotes += "skip: " + song.path.filename().string() + ": " +
                    akseq::base::codeName(built.error.code) + ": " + built.error.detail + "\n";
      continue;
    }
    std::span<const std::uint8_t> sequence;
    if (!base.has_value()) {
      base = std::move(built.value);
      sequence = base->blob(N64BlobKind::Sequence);
    } else {
      sequence = built.value.blob(N64BlobKind::Sequence);
    }
    if (sequence.empty()) {
      ++skipped;
      buildNotes += "skip: " + song.path.filename().string() + ": no sequence blob\n";
      continue;
    }
    std::string name;
    if (!song.track.empty() && !song.title.empty()) {
      name = song.track + " " + song.title;
    } else if (!song.title.empty()) {
      name = song.title;
    } else {
      name = song.path.stem().string();
    }
    sequenceNames.push_back(std::move(name));
    sequences.emplace_back(sequence.begin(), sequence.end());
  }
  if (sequenceNames.empty()) {
    return n64Failure(Code::NoSequence,
                      "the USF folder carries no extractable sequence (" + std::to_string(skipped) +
                          " song(s) refused): " + (buildNotes.empty() ? folder.string() : buildNotes));
  }

  // ASSEMBLE THE ONE IMAGE: the USF's recovered AudioTables/provenance (no payloads — see above), then
  // one Sequence blob per song in the folder's own file-name order.
  std::vector<N64SetInput> inputs;
  const N64SetImage& tables = *base;
  const auto addKind = [&inputs, &tables](N64BlobKind kind) {
    int indexOfKind = 0;
    for (const N64SetBlob& blob : tables.blobs) {
      if (blob.kind != kind) continue;
      const std::span<const std::uint8_t> payload = tables.blob(kind, indexOfKind);
      ++indexOfKind;
      if (payload.empty()) continue;
      inputs.push_back(N64SetInput{kind, blob.name, payload});
    }
  };
  addKind(N64BlobKind::AudioTables);
  addKind(N64BlobKind::EngineTable);
  for (std::size_t i = 0; i < sequences.size(); ++i) {
    inputs.push_back(N64SetInput{N64BlobKind::Sequence, sequenceNames[i], sequences[i]});
  }
  const MmlAbiId abi = catalogue.value.abi != MmlAbiId::Unknown
                           ? catalogue.value.abi
                           : tables.abiHint;
  std::string locatorNote = catalogueDetail;
  if (!buildNotes.empty()) locatorNote += (locatorNote.empty() ? "" : "\n") + buildNotes;
  auto merged = akseq::codec::n64::buildSetImage(inputs, abi, sourceName, locatorNote);
  if (!merged.ok()) {
    return n64Failure(merged.error.code, "USF set merge: " + merged.error.detail);
  }
  N64LoadedSet loaded;
  loaded.set = std::move(merged.value);
  loaded.sourceKind = "usf";
  loaded.sourceName = sourceName;
  loaded.documentBytes = loaded.set.bytes;
  loaded.documentKind = "n64-set";
  loaded.abiName = n64AbiName(abi);
  loaded.locatorNote = locatorNote;
  fillN64Songs(loaded);
  if (loaded.songs.empty()) {
    return n64Failure(Code::NoSequence, "the merged USF set carries no sequence blob: " + folder.string());
  }
  return {.value = std::move(loaded), .error = {}};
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
  // A DIRECTORY IS ONLY A CANDIDATE: it is returned when the path is a FILE inside a set, and checked when
  // it is a directory. Returning every directory here made the Open > Folder route's set test true for any
  // folder - a PSF folder was then handed to the N64 loader and stopped opening (regression 2026-11-10).
  if (std::filesystem::is_directory(path, ec)) {
    return looksLikeExtractedN64Set(path) ? path : std::filesystem::path{};
  }
  const std::filesystem::path parent = path.parent_path();
  if (!parent.empty() && looksLikeExtractedN64Set(parent)) return parent;
  const std::filesystem::path grand = parent.parent_path();
  if (!grand.empty() && looksLikeExtractedN64Set(grand)) return grand;
  return {};
}

// True when a DIRECTORY is an N64 source the Open > Folder route must hand to the N64 loader: a folder of
// miniUSFs, an extracted set, or a folder holding the game's raw ROM. ONE predicate for the branch and its
// test, so a widened test cannot silently re-claim a PSF folder (the 2026-11-10 regression).
[[nodiscard]] inline bool isN64SourceFolder(const std::filesystem::path& directory) noexcept {
  std::error_code ec;
  if (!std::filesystem::is_directory(directory, ec)) return false;
  return n64_detail::looksLikeUsfSource(directory) || looksLikeExtractedN64Set(directory) ||
         n64_detail::folderContainsN64Rom(directory);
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
  // A USF SET IS ITS OWN SOURCE KIND (issue 1, 2026-11-10): a folder of miniUSFs (or any one of the files)
  // opens the folder's set through the USF loader above. Tried FIRST because a USF file is neither an
  // extracted set directory nor a ROM, and a USF folder must not be handed to the extracted-set loader.
  if (n64_detail::looksLikeUsfSource(path)) {
    return n64_detail::loadUsfSource(path);
  }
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
