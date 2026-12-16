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
#include "akseq/codec/n64/conker.h"
#include "akseq/codec/n64/banjo.h"  // buildBanjoSet: the ROM's asset table + both bank files
#include "akseq/codec/n64/banjo_tooie.h"  // buildBanjoTooieSet: FST + bt_zip + flat sound bank
#include "akseq/codec/n64/dk64.h"   // buildDk64Set: the MPT/Table 0 + LZB B1 bank files
#include "akseq/codec/n64/goldeneye.h"  // buildGoldenEyeSet: the ROM's music table + both bank files
#include "akseq/codec/n64/n64_usf.h"
#include "akseq/driver/driver.h"
#include "akseq/driver/registry.h"
#include "akseq/play/akao_bank.h"  // readFileBytes: the one file reader every route uses

#include <cstddef>
#include <cstdint>
#include <algorithm>
#include <cctype>
#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace akseq::ui {

using akseq::base::Code;

// Optional progress callback for long N64 ROM/USF/set loads (`percent < 0` means indeterminate).
using N64LoadProgressFn = std::function<void(int percent, const std::string& detail)>;

// ONE SONG THE OPENED SET OFFERS, as the Song List shows it and hands it back. `sequenceIndex` is the
// value the driver import takes as `ImportOptions::sourceSlot`; it is the set's Sequence-blob position, which
// is what the importer's `sequenceIndex` means (never a game-side id, docs/167 §167.2.8).
struct N64SongEntry {
  int sequenceIndex = -1;
  std::string title;   // the blob's own name when the loader knows one, else "Sequence <n>"
  // THE SEQUENCE'S OWN NAME/ID, as secondary text under `title` (user report 2026-11-12: "the song list should
  // populate with the song names attached to the song it's playing, not just the seq name"). A USF rip names
  // the song ("82a End Credits A") while the set's blob keeps the engine's own id ("seq_103.aseq"); a route
  // with no title to attach leaves this equal to `title`, which the list renders as one line.
  std::string sequenceName;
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
  // THE PICKED PATH WAS ONE `.miniusf` FILE, so this offer IS that song: exactly one row, and the shell's open
  // route imports it directly instead of raising the song-list picker (user report 2026-11-12: "when loading a
  // miniusf file the preview song list loads? that's odd. It should just load the song I load"). A folder, an
  // extracted set, a ROM and a set image always leave this false and keep their picker.
  bool singleSong = false;
};

[[nodiscard]] inline const char* n64AbiName(akseq::codec::n64::MmlAbiId abi) noexcept {
  using akseq::codec::n64::MmlAbiId;
  switch (abi) {
    case MmlAbiId::Sm64: return "sm64";
    case MmlAbiId::Oot: return "oot";
    case MmlAbiId::Mm: return "mm";
    case MmlAbiId::Conker: return "conker";
  case MmlAbiId::GoldenEye: return "goldeneye";
  case MmlAbiId::BanjoKazooie: return "banjo-kazooie";
  case MmlAbiId::Dk64: return "dk64";
  case MmlAbiId::BanjoTooie: return "banjo-tooie";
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
    // The blob's own name is what a titled row shows as SECONDARY text; a route with no richer title leaves
    // the two equal and the list renders a single line.
    entry.sequenceName = sourceName;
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
  // THE GAME'S IDENTITY IS A HINT, NOT A GATE (user, 2026-11-12: "we need to remove any gates.. if these
  // sound drivers are in other N64 games we need to be able to automatically be able to play them even though
  // they're not technically supported ... we should be allowing 'joeblow 64' if it supports the same music
  // system Mario 64 or Zelda uses"). The two locators are STRUCTURAL - the SM64 one walks a gMusicData ALSeqFile
  // chain, the Zelda64 one walks dmadata -> Yaz0 -> the AudioTable segments - so neither needs to know the
  // game's name. What the header buys is the ORDER: the named title's system is tried first because it is the
  // cheaper and less ambiguous attempt, and the other system is then tried as a fallback. An unknown title (any
  // other N64 game) tries both. Only when NEITHER system recognises the ROM is it refused, and that refusal
  // names both attempts.
  const bool sm64Named = probe.gameCode == "NSME" || probe.gameCode == "NSMP" ||
                         probe.gameCode == "NSMJ" ||
                         probe.title.find("SUPER MARIO 64") != std::string::npos;
  const bool zeldaNamed = probe.gameCode == "CZLE" || probe.gameCode == "NZLE" ||
                          probe.gameCode == "CZME" || probe.gameCode == "NZME" ||
                          probe.title.find("ZELDA") != std::string::npos;
  // CONKER'S BAD FUR DAY (2026-11-28): the third N64 audio family. Its system is structural too - an asset
  // directory whose audio bank carries an `S1` compact-sequence bank and an RZIP `B1` control graph - so the
  // same "identity is a hint, not a gate" law applies: a named title is tried first, and any other cartridge
  // falls back to it after the two EAL systems.
  const bool conkerNamed = probe.gameCode == "NFUE" || probe.gameCode == "NFUP" ||
                           probe.title.find("CONKER") != std::string::npos;
  // GOLDENEYE 007 (2026-11-28): the fourth family, and the STOCK SDK player - its ROM carries a music table of
  // `1172` compact sequences and two `B1` bank files, so `buildGoldenEyeSet` recognises it structurally (it
  // needs no title). NGEE/NGEP are the US/European game codes; the title check covers a re-dump.
  const bool goldenEyeNamed = probe.gameCode == "NGEE" || probe.gameCode == "NGEP" ||
                              probe.title.find("GOLDENEYE") != std::string::npos ||
                              probe.title.find("GOLDEN EYE") != std::string::npos;
  // BANJO-KAZOOIE (2026-11-28): the fifth family - an asset table whose music entries inflate from `1172`
  // chunks to compact sequences, over two `B1` bank files (`banjo.h`). NBKE/NBKP are the US/European codes.
  const bool banjoNamed = probe.gameCode == "NBKE" || probe.gameCode == "NBKP" ||
                          probe.title.find("BANJO-KAZOOIE") != std::string::npos ||
                          probe.title.find("BANJO KAZOOIE") != std::string::npos;
  // BANJO-TOOIE (2026-11-29): the seventh family - 4-byte FST asset table with bt_zip 32-track
  // sequences over a flat sound bank (`banjo_tooie.h`). NB7E/NB7P/NB7J are US/EU/JP codes.
  const bool banjoTooieNamed = probe.gameCode == "NB7E" || probe.gameCode == "NB7P" ||
                               probe.gameCode == "NB7J" ||
                               probe.title.find("BANJO TOOIE") != std::string::npos ||
                               probe.title.find("BANJO-TOOIE") != std::string::npos;
  // DONKEY KONG 64 (2026-11-28): the sixth family - Master Pointer Table -> Table 0 of GZIP compact
  // sequences over two BlastCorps-LZB `B1` bank files (`dk64.h`). NDOE/NDOP/NDOJ are US/EU/JP codes.
  const bool dk64Named = probe.gameCode == "NDOE" || probe.gameCode == "NDOP" ||
                         probe.gameCode == "NDOJ" ||
                         probe.title.find("DONKEY KONG 64") != std::string::npos;
  struct SystemAttempt {
    const char* system;  // "sm64" / "zelda64" / "conker" / "goldeneye" / "banjo-kazooie" / "banjo-tooie" / "dk64"
    akseq::base::Result<N64SetImage> result;
    std::string detail;
  };
  std::vector<SystemAttempt> attempts;
  const auto attempt = [&](const char* system) -> bool {
    std::string detail;
    akseq::base::Result<N64SetImage> result;
    const std::string_view name(system);
    if (name == "sm64") {
      result = locateSm64Set(normalised, {}, &detail);
    } else if (name == "zelda64") {
      result = locateOotSet(normalised, {}, &detail);
    } else if (name == "goldeneye") {
      result = buildGoldenEyeSet(normalised, &detail);
    } else if (name == "banjo-kazooie") {
      result = buildBanjoSet(normalised, &detail);
    } else if (name == "banjo-tooie") {
      result = buildBanjoTooieSet(normalised, &detail);
    } else if (name == "dk64") {
      result = buildDk64Set(normalised, &detail);
    } else {
      result = buildConkerSet(normalised, MmlAbiId::Conker, &detail);
    }
    if (!result.ok()) {
      attempts.push_back({system, std::move(result), std::move(detail)});
      return false;
    }
    located.set = std::move(result.value);
    located.detail = std::move(detail);
    return true;
  };
  // The order: the named system first (cheapest, least ambiguous), then the others. The structural locators are
  // disjoint enough that a wrong first guess only costs a scan: SM64 walks a gMusicData ALSeqFile chain, the
  // Zelda64 one walks dmadata -> Yaz0 -> AudioTable, Conker's an asset directory with an `S1` + RZIP `B1`
  // signature, GoldenEye's a music table of `1172` chunks whose first entries inflate to compact sequences,
  // Banjo-Kazooie's an asset table of {count, 0xffffffff, metas} whose music assets do the same, Banjo-Tooie's
  // a 4-byte FST of `bt_zip` 32-track sequences over a flat bank, and DK64's a Master Pointer Table -> Table 0
  // of GZIP compact sequences over LZB `B1` banks.
  std::vector<const char*> order;
  if (banjoTooieNamed) {
    order = {"banjo-tooie", "banjo-kazooie", "dk64", "goldeneye", "conker", "sm64", "zelda64"};
  } else if (dk64Named) {
    order = {"dk64", "banjo-kazooie", "banjo-tooie", "goldeneye", "conker", "sm64", "zelda64"};
  } else if (goldenEyeNamed) {
    order = {"goldeneye", "banjo-kazooie", "banjo-tooie", "dk64", "conker", "sm64", "zelda64"};
  } else if (banjoNamed) {
    order = {"banjo-kazooie", "banjo-tooie", "dk64", "goldeneye", "conker", "sm64", "zelda64"};
  } else if (conkerNamed) {
    order = {"conker", "goldeneye", "banjo-kazooie", "banjo-tooie", "dk64", "sm64", "zelda64"};
  } else if (sm64Named) {
    order = {"sm64", "zelda64", "conker", "goldeneye", "banjo-kazooie", "banjo-tooie", "dk64"};
  } else if (zeldaNamed) {
    order = {"zelda64", "sm64", "conker", "goldeneye", "banjo-kazooie", "banjo-tooie", "dk64"};
  } else {
    order = {"sm64", "zelda64", "conker", "goldeneye", "banjo-kazooie", "banjo-tooie", "dk64"};
  }
  bool recognised = false;
  for (const char* system : order) {
    if (attempt(system)) {
      recognised = true;
      break;
    }
  }
  if (!recognised) {
    std::string reasons;
    for (const SystemAttempt& failed : attempts) {
      if (!reasons.empty()) reasons += "; ";
      reasons += std::string(failed.system) + ": " +
                 std::string(akseq::base::codeName(failed.result.error.code)) + ": " +
                 failed.result.error.detail;
    }
    const char* romOrderText = probe.order == N64RomOrder::Z64   ? "z64"
                               : probe.order == N64RomOrder::V64 ? "v64"
                                                                 : "n64";
    answer.error = {Code::UnsupportedValue,
                    "N64 ROM recognised (game code '" + probe.gameCode + "', title '" + located.title +
                        "', order " + romOrderText +
                        ") but none of the known N64 audio systems was found in it, so no half set "
                        "was built (" +
                        reasons + ")"};
    return answer;
  }
  // THE ABI COMES FROM THE SET THE LOCATOR BUILT. MM is an Oot-family set whose hint says Mm.
  located.abiName = std::string(n64AbiName(located.set.abiHint));
  // SAY WHICH SYSTEM ANSWERED, AND WHETHER THE TITLE NAMED IT - the honesty line a later reader needs when a
  // game we have never catalogued opens.
  const bool named = sm64Named || zeldaNamed || conkerNamed || goldenEyeNamed || banjoNamed ||
                     banjoTooieNamed || dk64Named;
  std::string head = named ? "audio system: " + located.abiName + " (named by the cartridge header)"
                           : "audio system: " + located.abiName +
                                 " (NOT named by this build - recognised structurally from the ROM's own "
                                 "tables; game code '" + probe.gameCode + "', title '" + located.title + "')";
  if (!located.detail.empty()) head += "\n" + located.detail;
  located.detail = std::move(head);
  answer.value = std::move(located);
  return answer;
}

// THE NAME A USF RIP ATTACHES TO ITS SONG. A rip's tags carry a set-ordering label ("82a") and the song's
// title ("End Credits A"); either may be absent, and the file name is the last honest fallback. One rule,
// used by the folder route, the single-file route and the companion-title attachment, so the three cannot
// label the same song differently.
[[nodiscard]] inline std::string usfSongTitle(const akseq::codec::n64::UsfSongInfo& song) {
  if (!song.track.empty() && !song.title.empty()) return song.track + " " + song.title;
  if (!song.title.empty()) return song.title;
  return song.path.stem().string();
}

// THE SET BLOB'S OWN NAME for one Sequence ordinal ("seq_103.aseq"), or empty when the set does not name it.
// This is the SECONDARY text a titled row keeps: the rip's title is the song, the blob name is the engine's
// own id.
[[nodiscard]] inline std::string sequenceBlobNameForOrdinal(
    const akseq::codec::n64::N64SetImage& set, int ordinal) {
  using akseq::codec::n64::N64BlobKind;
  if (ordinal < 0) return {};
  int sequence = 0;
  for (const akseq::codec::n64::N64SetBlob& blob : set.blobs) {
    if (blob.kind != N64BlobKind::Sequence) continue;
    if (sequence == ordinal) return blob.name;
    ++sequence;
  }
  return {};
}

// THE GAME ROM BESIDE A USF SOURCE. The sparse USF deliberately omits most soundfont/sample payloads and its
// save state does not replace the ROM's AudioTables, so a set assembled from the USF alone cannot align a song
// with its bank-set row. When the user's own game dump sits beside the USFs (it does in the shipped fixture
// folders), the ROM locator's table-aligned set IS the set: it carries the AudioTables (with the sequence
// table's own indices and gBankSetsData), the Soundfont and the SampleBank. Shared by the folder route and the
// single-file route so both recognise the same titles with the same locators and cannot drift.
[[nodiscard]] inline bool n64AbisCompatible(akseq::codec::n64::MmlAbiId a,
                                            akseq::codec::n64::MmlAbiId b) noexcept {
  using akseq::codec::n64::MmlAbiId;
  if (a == MmlAbiId::Unknown || b == MmlAbiId::Unknown || a == b) return true;
  const bool aZelda = (a == MmlAbiId::Oot || a == MmlAbiId::Mm);
  const bool bZelda = (b == MmlAbiId::Oot || b == MmlAbiId::Mm);
  if (aZelda && bZelda) return true;
  const auto isCompact = [](MmlAbiId abi) {
    return abi == MmlAbiId::Conker || abi == MmlAbiId::GoldenEye ||
           abi == MmlAbiId::BanjoKazooie || abi == MmlAbiId::Dk64 ||
           abi == MmlAbiId::BanjoTooie;
  };
  return (a == MmlAbiId::Conker && isCompact(b)) || (b == MmlAbiId::Conker && isCompact(a));
}

[[nodiscard]] inline std::string normalizeUsfMatchText(std::string_view text) {
  std::string out;
  out.reserve(text.size());
  bool prevSpace = true;
  for (unsigned char ch : text) {
    if (std::isalnum(ch)) {
      out.push_back(static_cast<char>(std::tolower(ch)));
      prevSpace = false;
    } else if (!prevSpace) {
      out.push_back(' ');
      prevSpace = true;
    }
  }
  while (!out.empty() && out.back() == ' ') out.pop_back();
  return out;
}

[[nodiscard]] inline int usfTitleTokenOverlap(std::string_view a, std::string_view b) {
  const std::string na = normalizeUsfMatchText(a);
  const std::string nb = normalizeUsfMatchText(b);
  if (na.empty() || nb.empty()) return 0;
  if (na == nb) return 1000;
  std::vector<std::string_view> tokensA;
  std::size_t pos = 0;
  while (pos < na.size()) {
    const std::size_t space = na.find(' ', pos);
    const std::size_t end = space == std::string::npos ? na.size() : space;
    if (end > pos) tokensA.push_back(std::string_view(na).substr(pos, end - pos));
    if (space == std::string::npos) break;
    pos = space + 1;
  }
  int hits = 0;
  for (std::string_view tok : tokensA) {
    if (tok.size() >= 2 && nb.find(tok) != std::string::npos) ++hits;
  }
  if (nb.find(na) != std::string::npos || na.find(nb) != std::string::npos) hits += 3;
  return hits;
}

[[nodiscard]] inline int resolveUsfSongAgainstCompanionRom(
    const akseq::codec::n64::UsfSongInfo& song, const akseq::codec::n64::N64SetImage& companionSet) {
  using akseq::codec::n64::N64BlobKind;
  const std::size_t sequenceCount = companionSet.blobCount(N64BlobKind::Sequence);
  if (song.sequenceTableIndex >= 0 && static_cast<std::size_t>(song.sequenceTableIndex) < sequenceCount) {
    return song.sequenceTableIndex;
  }
  if (!song.sequenceFingerprint.empty()) {
    std::vector<int> matches;
    for (std::size_t i = 0; i < sequenceCount; ++i) {
      const std::span<const std::uint8_t> seq = companionSet.blob(N64BlobKind::Sequence, static_cast<int>(i));
      if (seq.size() < song.sequenceFingerprint.size()) continue;
      if (std::search(seq.begin(), seq.end(), song.sequenceFingerprint.begin(), song.sequenceFingerprint.end()) !=
          seq.end()) {
        matches.push_back(static_cast<int>(i));
      }
    }
    if (matches.size() == 1) return matches.front();
    if (!matches.empty()) {
      int bestOrdinal = matches.front();
      int bestScore = -1;
      for (int ord : matches) {
        const std::string blobName = sequenceBlobNameForOrdinal(companionSet, ord);
        const int score = usfTitleTokenOverlap(song.title, blobName);
        if (score > bestScore) {
          bestScore = score;
          bestOrdinal = ord;
        }
      }
      return bestOrdinal;
    }
  }
  if (!song.title.empty()) {
    int bestOrdinal = -1;
    int bestScore = 0;
    for (std::size_t i = 0; i < sequenceCount; ++i) {
      const std::string blobName = sequenceBlobNameForOrdinal(companionSet, static_cast<int>(i));
      if (blobName.rfind("Sequence ", 0) == 0 || blobName.rfind("seq_", 0) == 0) continue;
      const int score = usfTitleTokenOverlap(song.title, blobName);
      if (score > bestScore) {
        bestScore = score;
        bestOrdinal = static_cast<int>(i);
      }
    }
    if (bestScore >= 2) return bestOrdinal;
  }
  return -1;
}

[[nodiscard]] inline std::optional<akseq::codec::n64::N64SetImage> companionRomSet(
    const std::filesystem::path& folder, akseq::codec::n64::MmlAbiId usfAbi, std::string* companionNote) {
  std::optional<akseq::codec::n64::N64SetImage> companionSet;
  std::error_code ec;
  for (std::filesystem::directory_iterator it(folder, ec), end; it != end; it.increment(ec)) {
    if (ec) break;
    if (!it->is_regular_file(ec)) continue;
    const std::string extension = n64LowerExtension(it->path());
    if (extension != ".z64" && extension != ".n64" && extension != ".v64") continue;
    std::vector<std::uint8_t> romBytes;
    if (!akseq::play::readFileBytes(it->path(), romBytes) || romBytes.empty()) continue;
    auto located = locateRomBytes(romBytes, it->path().string());
    if (!located.ok()) {
      if (companionNote != nullptr) {
        *companionNote = "companion ROM " + it->path().filename().string() +
                         " refused: " + located.error.detail;
      }
      continue;
    }
    if (!n64AbisCompatible(located.value.set.abiHint, usfAbi)) {
      if (companionNote != nullptr) {
        *companionNote = "companion ROM " + it->path().filename().string() +
                         " skipped: game mismatch with the USF library";
      }
      continue;
    }
    companionSet = std::move(located.value.set);
    if (companionNote != nullptr) {
      *companionNote = "companion ROM " + it->path().filename().string() +
                       " supplies the table-aligned set (AudioTables, soundfont, sample bank) the sparse "
                       "USF omits";
    }
    break;
  }
  return companionSet;
}

[[nodiscard]] inline akseq::base::Result<N64LoadedSet> loadUsfSingleSong(
    const std::filesystem::path& pickedFile, const N64LoadProgressFn& progress = {});

// BUILD THE SET FOR A USF SOURCE. See the block comment above for the merge law.
[[nodiscard]] inline akseq::base::Result<N64LoadedSet> loadUsfSource(
    const std::filesystem::path& pickedPath, const N64LoadProgressFn& progress = {}) {
  using namespace akseq::codec::n64;
  std::error_code ec;
  const bool pickedDirectory = std::filesystem::is_directory(pickedPath, ec);
  const std::filesystem::path folder = pickedDirectory ? pickedPath : pickedPath.parent_path();
  akseq::codec::n64::UsfLoadOptions options;  // the USF loader's defaults: ABI inferred, decode-validated
  if (progress) progress(-1, "Scanning USF folder: " + folder.filename().string());
  std::string catalogueDetail;
  auto catalogue = akseq::codec::n64::scanUsfFolder(folder, options, &catalogueDetail);
  if (!catalogue.ok()) {
    if (!pickedDirectory && n64LowerExtension(pickedPath) == ".usflib" &&
        catalogue.error.code == Code::BadSignature) {
      return loadUsfSingleSong(pickedPath, progress);
    }
    return n64Failure(catalogue.error.code, "USF set: " + catalogue.error.detail);
  }
  if (catalogue.value.songs.empty()) {
    return n64Failure(Code::NoSequence, "the USF folder holds no .miniusf song: " + folder.string());
  }
  const std::string sourceName =
      catalogue.value.game.empty() ? folder.filename().string() : catalogue.value.game;

  // THE COMPANION ROM DECIDES THE SHAPE. See `companionRomSet` for the merge law: the ROM's table-aligned
  // set IS the set and the USF catalogue contributes one row per track with its real title and the rip's
  // order. A variation that differs only in save-state patches shares its sequence and is named as such in
  // the report; nothing is invented and the bank stays table-correct.
  if (progress) progress(-1, "Checking companion N64 ROM...");
  std::string companionNote;
  std::optional<N64SetImage> companionSet = companionRomSet(folder, catalogue.value.abi, &companionNote);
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
    int fromCompanionRom = 0;
    for (const akseq::codec::n64::UsfSongInfo& song : catalogue.value.songs) {
      const int index = resolveUsfSongAgainstCompanionRom(song, loaded.set);
      if (index < 0 || static_cast<std::size_t>(index) >= sequenceCount) {
        ++unaddressed;
        continue;
      }
      if (!song.sequenceExtractable) ++fromCompanionRom;
      N64SongEntry entry;
      entry.sequenceIndex = index;
      entry.title = usfSongTitle(song);
      entry.sequenceName = sequenceBlobNameForOrdinal(loaded.set, index);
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
    if (fromCompanionRom > 0) {
      note += "\n" + std::to_string(fromCompanionRom) +
              " row(s) play the companion ROM's copy of their sequence because the sparse USF does not carry "
              "those bytes";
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
  std::vector<std::vector<std::uint8_t>> sequences;
  std::vector<std::string> sequenceNames;
  std::optional<N64SetImage> base;
  std::string buildNotes;
  int skipped = 0;
  const std::size_t totalSongs = catalogue.value.songs.size();
  for (std::size_t songIdx = 0; songIdx < totalSongs; ++songIdx) {
    const akseq::codec::n64::UsfSongInfo& song = catalogue.value.songs[songIdx];
    if (progress) {
      const int pct = static_cast<int>(((songIdx + 1) * 100) / totalSongs);
      progress(pct, song.path.filename().string() + " (" + std::to_string(songIdx + 1) + "/" +
                        std::to_string(totalSongs) + ")");
    }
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
    sequenceNames.push_back(usfSongTitle(song));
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
  // THE REBUILT BANK TRAVELS WITH THE FIRST SONG'S SET. A packed-sequence USF carries no bank file, but the
  // loader rebuilds one from the save state's loaded ALBank (n64_usf's LoadedAlBank); without these two blobs
  // the merged folder set would list every song and play them with no instruments.
  addKind(N64BlobKind::ConkerControl);
  addKind(N64BlobKind::SampleBank);
  for (std::size_t i = 0; i < sequences.size(); ++i) {
    inputs.push_back(N64SetInput{N64BlobKind::Sequence, sequenceNames[i], sequences[i]});
  }
  const MmlAbiId abi = catalogue.value.abi != MmlAbiId::Unknown
                           ? catalogue.value.abi
                           : tables.abiHint;
  std::string locatorNote = catalogueDetail;
  if (!buildNotes.empty()) locatorNote += (locatorNote.empty() ? "" : "\n") + buildNotes;
  if (progress) progress(99, "Merging USF set...");
  auto merged = akseq::codec::n64::buildSetImage(inputs, abi, sourceName, locatorNote);
  if (!merged.ok()) {
    return n64Failure(merged.error.code, "USF set merge: " + merged.error.detail);
  }
  merged.value.compactBankPointers = tables.compactBankPointers;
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

// ONE `.miniusf` FILE IS ONE SONG (user report 2026-11-12: "when loading a miniusf file the preview song list
// loads? that's odd. It should just load the song I load").
[[nodiscard]] inline akseq::base::Result<N64LoadedSet> loadUsfSingleSong(
    const std::filesystem::path& pickedFile, const N64LoadProgressFn& progress) {
  using namespace akseq::codec::n64;
  akseq::codec::n64::UsfLoadOptions options;  // defaults: ABI inferred, decode-validated
  if (progress) progress(-1, "Inspecting " + pickedFile.filename().string());
  std::string songDetail;
  auto inspected = akseq::codec::n64::inspectUsfSong(pickedFile, options, &songDetail);
  if (!inspected.ok()) {
    return n64Failure(inspected.error.code, "USF song: " + inspected.error.detail);
  }
  const akseq::codec::n64::UsfSongInfo& song = inspected.value;
  const std::filesystem::path folder = pickedFile.parent_path();
  const std::string sourceName =
      song.game.empty() ? pickedFile.parent_path().filename().string() : song.game;

  if (progress) progress(-1, "Loading companion N64 ROM...");
  std::string companionNote;
  std::optional<N64SetImage> companionSet = companionRomSet(folder, song.abi, &companionNote);
  N64LoadedSet loaded;
  loaded.singleSong = true;
  loaded.sourceName = sourceName;
  loaded.documentKind = "n64-set";
  if (companionSet.has_value()) {
    const int ordinal = resolveUsfSongAgainstCompanionRom(song, *companionSet);
    const std::size_t sequenceCount = companionSet->blobCount(N64BlobKind::Sequence);
    if (ordinal >= 0 && static_cast<std::size_t>(ordinal) < sequenceCount) {
      loaded.set = std::move(*companionSet);
      loaded.sourceKind = "usf-file+rom";
      loaded.documentBytes = loaded.set.bytes;
      loaded.abiName = n64AbiName(loaded.set.abiHint);
      N64SongEntry entry;
      entry.sequenceIndex = ordinal;
      entry.title = usfSongTitle(song);
      entry.sequenceName = sequenceBlobNameForOrdinal(loaded.set, ordinal);
      entry.bytes = loaded.set.blob(N64BlobKind::Sequence, ordinal).size();
      loaded.songs.push_back(std::move(entry));
      std::string note = songDetail;
      if (!note.empty()) note += "\n";
      note += companionNote;
      if (!song.sequenceExtractable) {
        note += "\nthis song's sequence bytes are NOT carried by the USF rip (" + song.note +
                "); the companion ROM supplies that sequence, so the song plays its ROM copy";
      }
      note += "\n1 track listed: this open is the one .miniusf picked, not the folder's catalogue";
      loaded.locatorNote = note;
      return {.value = std::move(loaded), .error = {}};
    }
    if (song.sequenceExtractable) {
      std::string buildDetail;
      auto built = akseq::codec::n64::buildUsfSet(pickedFile, options, &buildDetail);
      if (built.ok()) {
        std::vector<N64SetInput> inputs;
        for (const N64SetBlob& blob : companionSet->blobs) {
          if (blob.kind == N64BlobKind::Sequence) continue;
          int indexOfKind = 0;
          for (const N64SetBlob& prev : companionSet->blobs) {
            if (&prev == &blob) break;
            if (prev.kind == blob.kind) ++indexOfKind;
          }
          const std::span<const std::uint8_t> payload = companionSet->blob(blob.kind, indexOfKind);
          if (!payload.empty()) inputs.push_back(N64SetInput{blob.kind, blob.name, payload});
        }
        const std::span<const std::uint8_t> usfSeq = built.value.blob(N64BlobKind::Sequence);
        inputs.push_back(N64SetInput{N64BlobKind::Sequence, usfSongTitle(song), usfSeq});
        std::string note = songDetail + "\n" + companionNote +
                           "\n1 track listed: USF sequence combined with companion ROM bank";
        auto hybrid = buildSetImage(inputs, companionSet->abiHint, sourceName, note);
        if (hybrid.ok()) {
          loaded.set = std::move(hybrid.value);
          loaded.sourceKind = "usf-file+rom-bank";
          loaded.documentBytes = loaded.set.bytes;
          loaded.abiName = n64AbiName(loaded.set.abiHint);
          N64SongEntry entry;
          entry.sequenceIndex = 0;
          entry.title = usfSongTitle(song);
          entry.sequenceName = usfSongTitle(song);
          entry.bytes = loaded.set.blob(N64BlobKind::Sequence).size();
          loaded.songs.push_back(std::move(entry));
          loaded.locatorNote = std::move(note);
          return {.value = std::move(loaded), .error = {}};
        }
      }
    }
    std::string detail = "the picked USF song '" + usfSongTitle(song) + "' names sequence " +
                         std::to_string(ordinal) + ", which the companion ROM's set does not carry (" +
                         std::to_string(sequenceCount) + " sequence(s))";
    if (!song.sequenceExtractable) {
      detail += "; the USF rip itself does not carry this song's sequence bytes: " + song.note;
    }
    return n64Failure(Code::NoSequence, detail);
  }

  // NO COMPANION ROM: the file's own set, built through the SAME builder the folder route uses (the sparse USF
  // omits the soundfont/sample payloads, so the importer reports the bank degradation by name; nothing is
  // fabricated).
  std::string buildDetail;
  if (progress) progress(-1, "Extracting USF sequence: " + pickedFile.filename().string());
  auto built = akseq::codec::n64::buildUsfSet(pickedFile, options, &buildDetail);
  if (!built.ok()) {
    return n64Failure(built.error.code, "USF song: " + built.error.detail);
  }
  loaded.set = std::move(built.value);
  loaded.sourceKind = "usf-file";
  loaded.documentBytes = loaded.set.bytes;
  loaded.abiName = n64AbiName(loaded.set.abiHint != MmlAbiId::Unknown ? loaded.set.abiHint : song.abi);
  N64SongEntry entry;
  entry.sequenceIndex = 0;  // the built image carries exactly one Sequence blob: this song's
  entry.title = usfSongTitle(song);
  entry.sequenceName = sequenceBlobNameForOrdinal(loaded.set, 0);
  entry.bytes = loaded.set.blob(N64BlobKind::Sequence).size();
  loaded.songs.push_back(std::move(entry));
  std::string note = buildDetail;
  if (note.empty()) note = songDetail;
  note += "\n1 track listed: this open is the one .miniusf picked, not the folder's catalogue";
  loaded.locatorNote = note;
  return {.value = std::move(loaded), .error = {}};
}

// TITLE A SET'S ROWS FROM THE USF RIP THAT SITS BESIDE IT (user report 2026-11-12: "the song list should
// populate with the song names attached to the song it's playing, not just the seq name").
//
// A ROM (or an extracted set) carries no song titles in its sequence table, so its rows were named after the
// Sequence blobs the locator built: "seq_103.aseq" and nothing else. A USF rip names every sequence it carries,
// and `UsfSongInfo::sequenceTableIndex` is ALREADY this build's dense Sequence-blob ordinal (measured on the
// fixtures: "82a End Credits A" -> blob 102 = seq_103.aseq; the catalogue row and the blob ordinal agree, there
// is no id-minus-one step) - so a rip sitting beside the ROM titles the ROM's own rows with no reordering, and
// the blob name stays as the row's secondary text. The library's ABI must match the set's: a foreign game's
// titles would be worse than the honest seq names, so a mismatch attaches nothing and says so.
// A FOLDER'S USF TITLES, SCANNED ONCE PER SESSION (user report 2026-11-12: "loading songs is very slow too").
//
// The title attachment above is a LIST-NAMING cost, not an import cost, so it must not be paid per open. The
// scan reads every `.miniusf` in the rip (109 files in the Zelda64 fixture), and a ROM open used to do that
// fresh every time - the measured cost of the first version was +0.5 s on a sidecar folder (and the folder ride
// happens on every open of the same ROM). The cache is keyed by the folder's own cheap signature (the
// `*.miniusf` count and the newest write time among them), so a re-open of the same source is free and an
// edited rip is still re-read. Only the TITLES are cached: the sequence bytes and the bank still come from the
// set image, which the caller built.
struct UsfTitleScan {
  akseq::codec::n64::MmlAbiId abi = akseq::codec::n64::MmlAbiId::Unknown;
  bool ok = false;
  std::string failure;                       // the named refusal, when !ok
  std::map<int, std::string> titlesByOrdinal;  // USF sequence-table ordinal -> song title
};

struct UsfTitleSignature {
  std::size_t songFiles = 0;
  std::filesystem::file_time_type newest{};

  [[nodiscard]] bool operator==(const UsfTitleSignature& other) const noexcept {
    return songFiles == other.songFiles && newest == other.newest;
  }
};

namespace detail {

// The folder's cheap identity: how many `*.miniusf`/`*.usf` files it holds and when the newest was written.
// One directory pass, no file is opened.
[[nodiscard]] inline UsfTitleSignature usfTitleSignature(const std::filesystem::path& folder) {
  UsfTitleSignature signature;
  std::error_code ec;
  for (std::filesystem::directory_iterator it(folder, ec), end; it != end; it.increment(ec)) {
    if (ec) break;
    if (!it->is_regular_file(ec)) continue;
    const std::string extension = n64LowerExtension(it->path());
    if (extension != ".miniusf" && extension != ".usf") continue;
    ++signature.songFiles;
    const auto written = it->last_write_time(ec);
    if (!ec && written > signature.newest) signature.newest = written;
  }
  return signature;
}

// A title scan is only worth its cost when at least one `.miniusf` actually names a song. The Conker
// fixture's 173 minis carry artist/game tags but no title/track, so the full scan (which reads the
// 7.4 MB library for every song) took 6-10 s and attached nothing. A self-contained `.usf` may carry
// its own title, so its presence keeps the scan.
[[nodiscard]] inline bool usfMinisCarrySongTitles(const std::filesystem::path& folder) {
  std::error_code ec;
  for (std::filesystem::directory_iterator it(folder, ec), end; it != end; it.increment(ec)) {
    if (ec) return true;  // cannot answer cheaply: keep the old scan
    if (!it->is_regular_file(ec)) continue;
    const std::string extension = n64LowerExtension(it->path());
    if (extension == ".usf") return true;
    if (extension != ".miniusf") continue;
    std::vector<std::uint8_t> bytes;
    if (!akseq::play::readFileBytes(it->path(), bytes) || bytes.empty()) return true;
    std::string text(bytes.begin(), bytes.end());
    const std::size_t tagAt = text.find("[TAG]");
    if (tagAt == std::string::npos) continue;
    // The PSF tag block is lines of key=value; a title is the `title` key, a track label is `track`.
    for (std::size_t pos = tagAt + 5; pos < text.size();) {
      std::size_t lineEnd = pos;
      while (lineEnd < text.size() && text[lineEnd] != '\r' && text[lineEnd] != '\n') ++lineEnd;
      const std::string_view line(text.data() + pos, lineEnd - pos);
      if (line.rfind("title=", 0) == 0 && line.size() > 6) return true;
      if (line.rfind("track=", 0) == 0 && line.size() > 6) return true;
      pos = lineEnd;
      while (pos < text.size() && (text[pos] == '\r' || text[pos] == '\n')) ++pos;
    }
  }
  return false;
}

// Scan once per (folder, signature). A cache hit is a hash lookup; a miss is the one real scan.
[[nodiscard]] inline akseq::base::Result<UsfTitleScan> scanUsfTitlesCached(
    const std::filesystem::path& folder) {
  static std::map<std::string, std::pair<UsfTitleSignature, UsfTitleScan>> cache;
  const std::string key = folder.lexically_normal().string();
  const UsfTitleSignature signature = usfTitleSignature(folder);
  const auto found = cache.find(key);
  if (found != cache.end() && found->second.first == signature) {
    if (!found->second.second.ok) {
      return akseq::base::Result<UsfTitleScan>{
          UsfTitleScan{}, akseq::base::Error{Code::BadSignature, found->second.second.failure, 0}};
    }
    return akseq::base::Result<UsfTitleScan>{found->second.second, akseq::base::Error{}};
  }
  // THE CHEAP SCAN OPTIONS: titles need the tags and the save-state patch's sequence id, not the sequence
  // bytes' decode validation nor the AudioTables descriptor - the set image the caller already built carries
  // those. Both options exist on UsfLoadOptions for exactly this reason.
  akseq::codec::n64::UsfLoadOptions options;
  options.validateByDecode = false;
  options.includeAudioTables = false;
  std::string catalogueDetail;
  auto catalogue = akseq::codec::n64::scanUsfFolder(folder, options, &catalogueDetail);
  UsfTitleScan scan;
  if (!catalogue.ok()) {
    scan.failure = std::string(akseq::base::codeName(catalogue.error.code)) + ": " + catalogue.error.detail;
    cache[key] = {signature, scan};
    return akseq::base::Result<UsfTitleScan>{scan,
                                             akseq::base::Error{Code::BadSignature, scan.failure, 0}};  }
  scan.ok = true;
  scan.abi = catalogue.value.abi;
  for (const akseq::codec::n64::UsfSongInfo& song : catalogue.value.songs) {
    if (song.sequenceTableIndex < 0) continue;
    // FIRST TRACK NAMING A BLOB WINS: two variations that differ only by save-state patch share a sequence,
    // and the list keeps the blob's own order (one row per blob), so the first rip title is the name shown.
    scan.titlesByOrdinal.emplace(song.sequenceTableIndex, usfSongTitle(song));
  }
  cache[key] = {signature, scan};
  return akseq::base::Result<UsfTitleScan>{std::move(scan), akseq::base::Error{}};
}

}  // namespace detail

inline void attachCompanionUsfTitles(N64LoadedSet& loaded, const std::filesystem::path& sourcePath,
                                     akseq::codec::n64::MmlAbiId setAbi,
                                     const N64LoadProgressFn& progress = {}) {
  using akseq::codec::n64::MmlAbiId;
  using akseq::codec::n64::N64BlobKind;
  std::error_code ec;
  const std::filesystem::path folder =
      std::filesystem::is_directory(sourcePath, ec) ? sourcePath : sourcePath.parent_path();
  if (!looksLikeUsfSource(folder)) return;  // no rip beside this source: the seq names stand
  const auto appendNote = [&loaded](const std::string& line) {
    loaded.locatorNote += (loaded.locatorNote.empty() ? "" : "\n") + line;
  };
  if (!detail::usfMinisCarrySongTitles(folder)) {
    appendNote("companion USF rip not scanned for titles: its .miniusf files carry no title/track tag");
    return;
  }
  if (progress) progress(-1, "Scanning companion USF titles...");
  auto catalogue = detail::scanUsfTitlesCached(folder);
  if (!catalogue.ok()) {
    appendNote("companion USF rip not used for titles: " + catalogue.error.detail);
    return;
  }
  if (!n64AbisCompatible(setAbi, catalogue.value.abi)) {
    appendNote("companion USF rip not used for titles: its library is a different game");
    return;
  }
  const std::size_t sequenceCount = loaded.set.blobCount(N64BlobKind::Sequence);
  std::map<int, std::string>& titlesByOrdinal = catalogue.value.titlesByOrdinal;
  int outside = 0;
  for (const auto& [ordinal_, title] : titlesByOrdinal) {
    (void)title;
    if (ordinal_ < 0 || static_cast<std::size_t>(ordinal_) >= sequenceCount) ++outside;
  }
  int named = 0;
  for (N64SongEntry& row : loaded.songs) {
    const auto found = titlesByOrdinal.find(row.sequenceIndex);
    if (found == titlesByOrdinal.end()) continue;
    row.title = found->second;
    ++named;
  }
  std::string note = "companion USF rip supplies " + std::to_string(named) + " song title(s)";
  if (outside > 0) {
    note += "; " + std::to_string(outside) +
            " rip track(s) name a sequence this set does not carry";
  }
  appendNote(note);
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
  const int count = static_cast<int>(set.blobCount(akseq::codec::n64::N64BlobKind::Sequence));
  // THE COMPACT-SEQUENCE FAMILIES have no MML opcode table: their sequences are decoded by Conker's own decoder,
  // which reports the note count itself. GoldenEye 007's table starts with "No Music" (a lone control track, no
  // notes) and ends with the Nulls, so the probe is what keeps the first open on a real song. Banjo-Kazooie's
  // track ids start on "Blank"/"Scrap" the same way.
  if (abi == akseq::codec::n64::MmlAbiId::Conker || abi == akseq::codec::n64::MmlAbiId::GoldenEye ||
      abi == akseq::codec::n64::MmlAbiId::BanjoKazooie || abi == akseq::codec::n64::MmlAbiId::Dk64 ||
      abi == akseq::codec::n64::MmlAbiId::BanjoTooie) {
    const auto layout = abi == akseq::codec::n64::MmlAbiId::BanjoTooie
                            ? akseq::codec::n64::ConkerSequenceLayout::BanjoTooie32
                            : akseq::codec::n64::ConkerSequenceLayout::Standard16;
    for (int i = 0; i < count && i < maxProbes; ++i) {
      const std::span<const std::uint8_t> bytes =
          set.blob(akseq::codec::n64::N64BlobKind::Sequence, i);
      if (bytes.empty()) continue;
      const auto decoded = akseq::codec::n64::decodeConkerSequence(bytes, 100000, layout);
      if (decoded.ok() && decoded->notes > 0) return i;
    }
    return -1;
  }
  const akseq::codec::n64::MmlAbi* row = akseq::codec::n64::mmlAbi(abi);
  if (row == nullptr) return -1;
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
    const std::filesystem::path& path, const N64LoadProgressFn& progress = {}) {
  using namespace akseq::codec::n64;
  std::error_code ec;
  // A USF SET IS ITS OWN SOURCE KIND (issue 1, 2026-11-10): a folder of miniUSFs (or any one of the files)
  // opens the folder's set through the USF loader above. Tried FIRST because a USF file is neither an
  // extracted set directory nor a ROM, and a USF folder must not be handed to the extracted-set loader.
  // A PICKED `.miniusf` FILE IS ONE SONG, NOT THE FOLDER (user report 2026-11-12: "when loading a miniusf file
  // the preview song list loads? that's odd. It should just load the song I load"). A folder - and the shared
  // `.usflib`, which is a library rather than a song - keeps the set route and its picker.
  if (n64_detail::looksLikeUsfSource(path)) {
    std::error_code fileEc;
    const std::string extension = n64_detail::n64LowerExtension(path);
    const bool pickedSongFile = std::filesystem::is_regular_file(path, fileEc) &&
                                (extension == ".miniusf" || extension == ".usf");
    if (pickedSongFile) return n64_detail::loadUsfSingleSong(path, progress);
    return n64_detail::loadUsfSource(path, progress);
  }
  const bool isDirectory = std::filesystem::is_directory(path, ec);
  if (isDirectory) {
    if (progress) progress(-1, "Reading extracted N64 set: " + path.filename().string());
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

  if (progress) progress(-1, "Reading " + path.filename().string());
  std::vector<std::uint8_t> bytes;
  if (!akseq::play::readFileBytes(path, bytes) || bytes.empty()) {
    return n64_detail::n64Failure(Code::Io, "cannot read " + path.string());
  }
  const N64RomProbe probe = probeN64Rom(bytes);
  if (probe.order != N64RomOrder::Unknown) {
    // A RAW ROM. `locateRomBytes` owns BOTH the named-title fast path and the structural trial of either music
    // system (the user's 2026-11-12 "no gates for other games using the same system" request), so this is the
    // ONE place that decides how a ROM is read - the open route no longer carries a second copy of that law.
    if (progress) {
      progress(-1, "Locating audio tables: " +
                       (probe.title.empty() ? path.filename().string() : probe.title));
    }
    auto located = n64_detail::locateRomBytes(bytes, path.string());
    if (!located.ok()) {
      return n64_detail::n64Failure(located.error.code, located.error.detail);
    }
    N64LoadedSet loaded;
    loaded.set = std::move(located.value.set);
    loaded.sourceKind = "rom";
    loaded.sourceName = std::move(located.value.title);
    loaded.documentBytes = std::move(bytes);
    loaded.documentKind = "n64-rom";
    loaded.abiName = std::move(located.value.abiName);
    loaded.locatorNote =
        loaded.set.locatorNote.empty() ? std::move(located.value.detail) : loaded.set.locatorNote;
    n64_detail::fillN64Songs(loaded);
    if (loaded.songs.empty()) {
      return n64_detail::n64Failure(Code::NoSequence,
                                    "the located N64 set carries no sequence blob: " + path.string());
    }
    // THE RIP BESIDE THE ROM TITLES ITS ROWS (user report 2026-11-12, item 5): the sequence table stores no
    // names, so without this the list is "seq_<n>.aseq" and nothing else.
    n64_detail::attachCompanionUsfTitles(loaded, path, loaded.set.abiHint, progress);
    return {.value = std::move(loaded), .error = {}};
  }

  // NOT A ROM: a set image written by a builder/anchor is accepted directly (the same span the driver reads).
  if (progress) progress(-1, "Parsing N64 set image: " + path.filename().string());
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
    const akseq::codec::n64::N64SetImage& set, int sourceSlot, const std::string& path,
    std::shared_ptr<akseq::codec::n64::ConkerSampleCache> conkerCache = {}) {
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
  options.n64ConkerCache = std::move(conkerCache);
  return driver->read(input, options);
}

}  // namespace akseq::ui
