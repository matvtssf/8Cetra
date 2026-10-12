// Akao Sequencer -- the SNES import-driver registry and the two drivers that fill it.
//
// See `akao_snes_import_driver.h` for why the schema exists. This file is the ONLY place that knows both
// games exist: each driver below is a thin adapter from the shared contract onto that game's own codec, so
// nothing is duplicated and nothing is rewritten. If a driver needs behaviour the contract cannot express,
// that is a finding about the CONTRACT rather than a reason to special-case a caller.

#include "akseq/codec/snes/akao_snes_import_driver.h"

#include "akseq/codec/snes/akao_snes_v1.h"
#include "akseq/codec/snes/akao_snes_v3_convert.h"
#include "akseq/codec/snes/akao_snes_v3_rom.h"
// For `buildFf5MappingSource`, which answers the FF5 driver's `mappingRows`: the rows are the programs the
// song's SEQUENCE selects, so they come from the decoded events rather than from a table, and a caller
// cannot work them out without decoding first -- which is exactly why the driver answers this itself.
#include "akseq/codec/snes/akao_snes_v5_bank.h"

#include <algorithm>
#include <map>

namespace akseq::codec::snes {
namespace {

// The shared options translated into FF4's own. Written as one function rather than inline in the adapter so
// the two `decode` entries cannot drift: a field added to the contract and translated in only one of them
// would make a ROM song and a `.spc` song of the SAME GAME behave differently.
SnesConvertOptions ff4Options(const SnesImportOptions& o) {
  SnesConvertOptions out;
  for (const auto& [sampleId, program] : o.instrumentMapping) out.instrumentMapping[sampleId] = program;
  for (const auto& [sampleId, semis] : o.transpose) out.instrumentTransposeSemitones[sampleId] = semis;
  out.convertSwellsToExpressionFade = o.convertSwellsToExpressionFade;
  return out;
}

Ff5ConvertOptions ff5Options(const SnesImportOptions& o) {
  Ff5ConvertOptions out;
  for (const auto& [sampleId, program] : o.instrumentMapping) out.instrumentMapping[sampleId] = program;
  for (const auto& [sampleId, semis] : o.transpose) out.instrumentTransposeSemitones[sampleId] = semis;
  out.convertSwellsToExpressionFade = o.convertSwellsToExpressionFade;
  out.reverbType = o.reverbType;
  return out;
}

// --- FF4 -------------------------------------------------------------------------------------------

bool ff4ProbeRom(std::span<const std::uint8_t> rom) {
  // `probeSnesRom` reports what it found rather than a bool, and the distinction that matters here is
  // whether it found FF4'S OWN HEADER -- the eight little-endian track pointers at ARAM $2000 -- because a
  // song table is what makes a ROM enumerable.
  const SnesRomInfo info = probeSnesRom(rom);
  return info.valid && info.songCount > 0;
}

bool ff4ProbeSpc(std::span<const std::uint8_t> spc) {
  // THE FF4 SNAPSHOT IS RECOGNISED BY ITS OWN HEADER, not by "not FF5": `Ff5Probe` reports FF4's eight
  // in-range pointers at ARAM $2000 as a SEPARATE fact, precisely so a caller can tell the two games apart
  // without a fallback. FF4 has no probe function of its own, which is the asymmetry this schema exposes --
  // the right eventual fix is an `ff4ProbeSpc`, and until then the shared probe answers both.
  const auto loaded = loadSpc(spc);
  if (!loaded.ok()) return false;
  return probeFf5Spc(loaded.value).looksLikeFf4Header;
}

std::vector<SnesImportSong> ff4ListSongs(std::span<const std::uint8_t> rom) {
  std::vector<SnesImportSong> out;
  for (const SnesSongEntry& e : listSnesSongs(rom)) {
    SnesImportSong song;
    song.index = e.index;
    song.title = e.title;
    song.driverId = "ff4";
    song.verified = true;  // FF4's ROM path has no unverified set; every song it lists decodes.
    out.push_back(std::move(song));
  }
  return out;
}

std::vector<int> ff4MappingRows(std::span<const std::uint8_t> rom, int songIndex) {
  for (const SnesSongEntry& e : listSnesSongs(rom)) {
    if (e.index == songIndex) return e.sampleIds;
  }
  return {};
}

base::Result<akseq::codec::akao::Sequence> ff4DecodeRomSong(std::span<const std::uint8_t> rom,
                                                          int songIndex,
                                                          const SnesImportOptions& options) {
  const std::vector<SnesSongEntry> entries = listSnesSongs(rom);
  const auto it = std::find_if(entries.begin(), entries.end(),
                               [songIndex](const SnesSongEntry& e) { return e.index == songIndex; });
  if (it == entries.end()) {
    return {akseq::codec::akao::Sequence{},
            base::Error{base::Code::NoSequence,
                        "FF4: no song with index " + std::to_string(songIndex) + " in this ROM"}};
  }
  return decodeSnesSongToFf7(rom, songIndex, ff4Options(options));
}

base::Result<akseq::codec::akao::Sequence> ff4DecodeSpc(std::span<const std::uint8_t> spc,
                                                       const SnesImportOptions& options) {
  return decodeSpcToFf7(spc, ff4Options(options));
}

// --- FF5 -------------------------------------------------------------------------------------------

bool ff5ProbeRom(std::span<const std::uint8_t> rom) { return probeFf5Rom(rom).isFf5Rom; }
bool ff5ProbeSpc(std::span<const std::uint8_t> spc) {
  const auto loaded = loadSpc(spc);
  if (!loaded.ok()) return false;
  return probeFf5Spc(loaded.value).isFf5;
}

std::vector<SnesImportSong> ff5ListSongs(std::span<const std::uint8_t> rom) {
  std::vector<SnesImportSong> out;
  if (!probeFf5Rom(rom).isFf5Rom) return out;
  out.reserve(kFf5RomSongs.size());
  for (std::size_t i = 0; i < kFf5RomSongs.size(); ++i) {
    SnesImportSong song;
    song.index = static_cast<int>(i);
    song.title = kFf5RomSongs[i].title;
    song.driverId = "ff5";
    // THE VERIFIED FLAG TRAVELS WITH THE SONG, which is the point of carrying it here rather than making
    // every caller consult `ff5RomSongIsVerified` itself. It is what lets the shell choose the ROM route or
    // the snapshot beside it without knowing anything about FF5.
    song.verified = ff5RomSongIsVerified(i);
    out.push_back(std::move(song));
  }
  return out;
}

std::vector<int> ff5MappingRows(std::span<const std::uint8_t> rom, int songIndex) {
  if (songIndex < 0 || static_cast<std::size_t>(songIndex) >= kFf5RomSongs.size()) return {};
  // A SONG THAT IS NOT VERIFIED IS STILL ASKED ABOUT. The shell opens it from the snapshot beside the ROM,
  // and the modal it raises is the same modal, so the row count must be reported for it too -- returning
  // empty here would make the gate skip exactly the songs whose routing is most interesting.
  const auto image = buildFf5SpcFromRom(rom, kFf5RomSongs[static_cast<std::size_t>(songIndex)]);
  if (!image.ok()) return {};
  const auto loaded = loadSpc(*image);
  if (!loaded.ok()) return {};
  const auto song = decodeFf5SpcSong(*image);
  if (!song.ok()) return {};
  const Ff5MappingSource src = buildFf5MappingSource(loaded.value, song.value);
  return std::vector<int>(src.sourcePrograms.begin(), src.sourcePrograms.end());
}

base::Result<akseq::codec::akao::Sequence> ff5DecodeRomSong(std::span<const std::uint8_t> rom,
                                                          int songIndex,
                                                          const SnesImportOptions& options) {
  if (songIndex < 0 || static_cast<std::size_t>(songIndex) >= kFf5RomSongs.size()) {
    return {akseq::codec::akao::Sequence{},
            base::Error{base::Code::NoSequence,
                        "FF5: song index " + std::to_string(songIndex) + " is outside the table"}};
  }
  return decodeFf5RomSongToFf7(rom, static_cast<std::size_t>(songIndex), ff5Options(options));
}

base::Result<akseq::codec::akao::Sequence> ff5DecodeSpc(std::span<const std::uint8_t> spc,
                                                       const SnesImportOptions& options) {
  return decodeFf5SpcToFf7(spc, ff5Options(options));
}

// --- the registry ------------------------------------------------------------------------------------

// PROBE ORDER, and it is not arbitrary: FF5's probe requires the internal title to be `FINAL FANTASY 5`,
// while FF4's requires FF4's own song header at ARAM $2000, so the two cannot both claim one image. The
// order is therefore a statement of intent rather than a tie-break, and a future driver must be able to say
// the same -- `probeRom`/`probeSpc` decide by CONTENT, never by "nothing else matched".
constexpr SnesImportDriver kDrivers[] = {
    {"ff4", "Final Fantasy IV", ff4ProbeRom, ff4ProbeSpc, ff4ListSongs, ff4DecodeRomSong, ff4DecodeSpc,
     ff4MappingRows},
    {"ff5", "Final Fantasy V", ff5ProbeRom, ff5ProbeSpc, ff5ListSongs, ff5DecodeRomSong, ff5DecodeSpc,
     ff5MappingRows},
};

}  // namespace

std::span<const SnesImportDriver> snesImportDrivers() noexcept { return kDrivers; }

const SnesImportDriver* akaoSnesDriverForRom(std::span<const std::uint8_t> rom) noexcept {
  for (const SnesImportDriver& driver : kDrivers) {
    if (driver.probeRom != nullptr && driver.probeRom(rom)) return &driver;
  }
  return nullptr;
}

const SnesImportDriver* akaoSnesDriverForSpc(std::span<const std::uint8_t> spc) noexcept {
  for (const SnesImportDriver& driver : kDrivers) {
    if (driver.probeSpc != nullptr && driver.probeSpc(spc)) return &driver;
  }
  return nullptr;
}

const SnesImportDriver* akaoSnesDriverById(std::string_view id) noexcept {
  for (const SnesImportDriver& driver : kDrivers) {
    if (id == driver.id) return &driver;
  }
  return nullptr;
}

}  // namespace akseq::codec::snes
