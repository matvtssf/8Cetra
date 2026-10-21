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
// THE FF6 PATH. Its ROM loader is the whole import: FF6 ships its V4 headers in the cartridge, so unlike
// FF5 there is no snapshot to synthesise and no snapshot converter to keep in step with the ROM one.
#include "akseq/codec/snes/akao_snes_v4_convert.h"
#include "akseq/codec/snes/akao_snes_v4_rom.h"
#include "akseq/config/instrument_catalog.h"
#include "akseq/codec/snes/ff6_rom_songs_generated.h"
#include "akseq/codec/snes/ct_rom_slot_map_generated.h"
#include "akseq/codec/snes/ct_rom_song_titles_generated.h"
#include "akseq/codec/snes/ff6_sample_names.h"
#include "akseq/codec/snes/ff6_slot_map_generated.h"
// For `buildFf5MappingSource`, which answers the FF5 driver's `mappingRows`: the rows are the programs the
// song's SEQUENCE selects, so they come from the decoded events rather than from a table, and a caller
// cannot work them out without decoding first -- which is exactly why the driver answers this itself.
#include "akseq/codec/snes/akao_snes_v5_bank.h"
// The RECORDED slot table: the only join between an FF5 program and the library sample it holds,
// because the two sides are addressed in different spaces (see `make_ff5_slot_map.py`).
#include "akseq/codec/snes/ff5_slot_map_generated.h"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>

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
  out.replaceSoundbank = o.replaceSoundbank;
  return out;
}

Ff5ConvertOptions ff5Options(const SnesImportOptions& o) {
  Ff5ConvertOptions out;
  for (const auto& [sampleId, program] : o.instrumentMapping) out.instrumentMapping[sampleId] = program;
  for (const auto& [sampleId, semis] : o.transpose) out.instrumentTransposeSemitones[sampleId] = semis;
  out.convertSwellsToExpressionFade = o.convertSwellsToExpressionFade;
  out.reverbType = o.reverbType;
  out.deriveReverbFromEcho = o.deriveReverbFromEcho;
  out.useSampleIdsAsPrograms = o.replaceSoundbank;
  return out;
}

// THE ONE DRIVER WITH TWO PATHS. `arrange` is the difference between the modal's Convert and Arrange
// buttons (docs/50 section 13 and the header of `akao_snes_v4_convert.h`), and it is translated here for
// the same reason the other two are: a field added to the contract and translated in only one place would
// make the modal's two buttons behave identically and look like a UI fault.
Ff6ConvertOptions ff6Options(const SnesImportOptions& o) {
  Ff6ConvertOptions out;
  for (const auto& [sampleId, program] : o.instrumentMapping) out.instrumentMapping[sampleId] = program;
  for (const auto& [sampleId, semis] : o.transpose) out.instrumentTransposeSemitones[sampleId] = semis;
  out.convertSwellsToExpressionFade = o.convertSwellsToExpressionFade;
  out.reverbType = o.reverbType;
  out.deriveReverbFromEcho = o.deriveReverbFromEcho;
  out.arrange = o.arrange;
  out.replaceSoundbank = o.replaceSoundbank;
  out.cpuJumpBranch = o.cpuJumpBranch;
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
    // FF4 IS THE ONE DRIVER WHOSE SONG CATALOG IS IN THE CARTRIDGE, so its address is a ROM file offset
    // and the shell can label the row "ROM offset" without qualification.
    song.address = e.romOffset;
    song.length = e.length;
    song.addressIsAram = false;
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
    // FF5'S ADDRESS IS AN ARAM BASE, NOT A ROM OFFSET, and the flag says so. The whole table is ARAM
    // state and the ROM has no song table (see the field's comment in the header); every song is copied
    // to `aramBase` when it plays, so that IS the address, and `dataLength` is the song's own extent.
    song.address = kFf5RomSongs[i].aramBase;
    song.length = kFf5RomSongs[i].dataLength;
    song.addressIsAram = true;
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

// --- FF6 -------------------------------------------------------------------------------------------

bool ff6ProbeRom(std::span<const std::uint8_t> rom) { return probeFf6Rom(rom).isFf6Rom; }

// FF6 HAS NO SNAPSHOT PATH, and saying so here is the point of `probeSpc` being allowed to be null.
//
// The user's constraint is explicit: the `.spc` files are musical reference and oracle only, because the
// whole sample library must be supported for the output library that is coming, and "SPC support comes
// later". So rather than a probe that answers "no", this driver's `probeSpc` is NULL -- a driver that
// cannot read an image says so by not offering the method, which the contract above calls out as "a fact
// about the driver rather than an error for the caller to interpret".
// THE NAME OF A SONG THE CARTRIDGE DOES NOT NAME.
//
// The generated table's titles are research: they were read out of the game's own naming and confirmed
// against snapshots. A header DISCOVERED in an image the table does not describe has no such name, and a
// driver that invented one would be putting words in the game's mouth. So what is printed is a POSITION,
// which is exactly what is known: which song of this image, and where its header sits.
std::string ff6DiscoveredTitle(const Ff6RomSong& song, std::size_t ordinal) {
  char buf[64];
  std::snprintf(buf, sizeof buf, "Song %02zu (ROM 0x%06X)", ordinal + 1, song.romHeader);
  return std::string(buf);
}

std::vector<SnesImportSong> ff6ListSongs(std::span<const std::uint8_t> rom) {
  std::vector<SnesImportSong> out;
  // WHICH LIST: the generated table when this image's bytes are the ones it describes, and otherwise the
  // headers the format's own predicate finds in the image. `ff6SongsForImage` decides by CONTENT, so a
  // renamed image of the same game still gets its 77 real titles.
  bool generatedTable = false;
  const std::vector<Ff6RomSong> songs = ff6SongsForImage(rom, &generatedTable);
  if (songs.empty()) return out;
  // CHRONO TRIGGER'S TITLES, from the matched snapshots. The V4 cartridge names none of its songs, so a
  // discovered header has only a POSITION -- but CT's 82 real songs were each matched to a snapshot whose
  // ID666 title is the game's own, and `tools/make_ct_rom_slot_map.py` bakes those names per ROM header index
  // (the same index this list uses: both walk the format's own predicate in ROM order). The 13 headers with
  // no match keep the positional placeholder, because a title is a claim and those are not songs (one is
  // index 0 and twelve are mis-shaped spans, per the generator's report). The COUNT GUARD matters: a
  // different dump that found a different number of headers must not be titled with this image's names.
  const Ff6RomProbe probe = probeFf6Rom(rom);
  const bool ctTitles = probe.isFf6Rom && probe.variant == Ff6Variant::ChronoTrigger &&
                        songs.size() == kCtRomSongTitleCount;
  out.reserve(songs.size());
  for (std::size_t i = 0; i < songs.size(); ++i) {
    const Ff6RomSong& entry = songs[i];
    SnesImportSong song;
    song.index = static_cast<int>(i);
    if (generatedTable) {
      song.title = std::string(entry.title);
    } else if (ctTitles) {
      // THE SPAN GATE, not the variant alone: the title table is INDEX-keyed with no checksum of its own, so
      // the same gate the ROM bank uses (`ctRomSongPlan(i)` matched, and its recorded track span is this
      // header's) is what proves a discovered header is the song the snapshot named. A patched CT dump whose
      // headers moved keeps the honest positional placeholder rather than another header's title.
      const CtRomSongPlan* plan = ctRomSongPlan(static_cast<int>(i));
      const char* named = plan != nullptr && plan->matched != 0 && plan->trackSpan == entry.span
                              ? ctRomSongTitle(static_cast<int>(i))
                              : nullptr;
      song.title = named != nullptr ? std::string(named) : ff6DiscoveredTitle(entry, i);
    } else {
      song.title = ff6DiscoveredTitle(entry, i);
    }
    song.driverId = "ff6";
    // THE VERIFIED FLAG TRAVELS WITH THE SONG, so a caller can offer a song with a stated caveat rather
    // than hiding it. Four of the 77 end at an `$FC CpuControlledJump` whose destination the game CPU
    // writes (docs/49 section 11), and their decode is a LOWER BOUND -- which the song's own import
    // reports. Unlike FF5, the flag here is not "can this be reproduced at all": every FF6 song decodes,
    // and what differs is whether the decode is the WHOLE song. For a discovered header the flag is its
    // own `trackCount`: a header with no track pointer at all is not a song.
    song.verified = entry.trackCount > 0;
    // THE ADDRESS IS A REAL ROM FILE OFFSET: `romHeader` is the 36-byte V4 header's own position in the
    // image, and the song's bytes are that header (`0x24`) followed by its track region (`span`, whose end
    // is the header's `endAddr`). So the extent is header + span and not span alone — the header carries
    // the track pointers and the instrument set, and a byte count that omitted it would under-report every
    // song in the game.
    song.address = entry.romHeader;
    song.length = static_cast<std::size_t>(0x24) + entry.span;
    song.addressIsAram = false;
    out.push_back(std::move(song));
  }
  return out;
}

std::vector<int> ff6MappingRows(std::span<const std::uint8_t> rom, int songIndex) {
  // THE SONG IS RESOLVED THE SAME WAY THE LIST BUILT IT, so a row set and a song can never disagree: the
  // index is a position in `ff6SongsForImage`, not in the generated table. That distinction is what lets a
  // V4 image whose songs the table does not describe still ask for a mapping.
  Ff6RomSong song;
  if (!ff6RomSongAt(rom, songIndex, &song)) return {};
  const Ff6RomProbe probe = probeFf6Rom(rom);
  if (!probe.isFf6Rom) return {};
  // THE ROWS ARE THE SAMPLES THE SONG ACTUALLY NAMES. FF6's `$DC ProgramChange` writes its operand
  // straight into SRCN, so the operand IS the sample number -- there is no drum table and no KEY_BIAS to
  // translate it through (docs/49 section 10A) -- and the mapping modal's rows are therefore read out of
  // the decoded sequence rather than from a directory the song would have to carry.
  //
  // A SONG THAT DOES NOT DECODE STILL ANSWERS. Returning empty for a song whose walk stopped early would
  // hide exactly the songs whose mapping is most interesting, which is the defect the contract's
  // `mappingRows` comment records for FF5.
  auto decoded = decodeFf6RomSong(rom, song, Ff6DecodeOptions{}, probe.driverRomBase);
  if (!decoded.ok()) return {};
  return decoded.value.sampleIds;
}

base::Result<akseq::codec::akao::Sequence> ff6DecodeRomSong(std::span<const std::uint8_t> rom,
                                                           int songIndex,
                                                           const SnesImportOptions& options) {
  if (songIndex < 0) {
    return {akseq::codec::akao::Sequence{},
            base::Error{base::Code::NoSequence,
                        "FF6: song index " + std::to_string(songIndex) + " is outside the song list"}};
  }
  // ONE CALL, and it resolves the song, the driver's base and the id the same way the list did.
  return decodeFf6RomSongToFf7(rom, static_cast<std::size_t>(songIndex), ff6Options(options));
}

// FF6'S OWN NAMES, JOINED THROUGH THE SONG'S SLOT TABLE. This returned an empty string for the whole
// first round of FF6 work, on the reasoning that the user names every sample themselves so a driver that
// invented names would be putting words in their mouth. That reasoning was right about INVENTING and wrong
// about the job: the names are not the driver's to invent, but they ARE the driver's to LOOK UP, and
// `SnesImportDriver::nameForRow` is the seam that exists for exactly this.
//
// WHAT THE EMPTY STRING COST, reported from use: *"FF6 imports are not showing the BRR samples and the
// likely FF7 matches in the mapping modal"*. The rows were built and the input bank was right; with no
// name on a row the modal cannot label it and, far more importantly, `matchInstrumentForName` has nothing
// to score against -- so the OUTPUT column came back "no suggestion" on every row even though the FF7
// catalogue does name `flute`, `banjo`, `marimba`, `kick`, `snare`, `tamb` and the rest.
//
// THE JOIN IS PROGRAM -> LIBRARY ROW -> NAME, and the two hops are different numbering schemes:
//   * `ff6LibraryRowFor(song, program)` is the manifest's own 1-BASED `index` field;
//   * `ff6LibraryNameAt` indexes the generated table, which is 0-BASED.
// The conversion happens once, here, at the crossing -- and it is the same `row - 1` the bank builder
// needed. Getting it wrong is not a crash but a one-place shift where every instrument takes its
// neighbour's name, which is why it is written out rather than folded into the lookup.
//
// THE NAMES ARE FF6'S DATA, SO THEY ARE ONLY THIS IMAGE'S WHEN THE IMAGE IS FF6's. Both hops below address
// FF6's own sample library through FF6's own per-song slot map, keyed by the song's ordinal in the
// generated table; for any other V4 image every step would be about a different game's samples. The honest
// answer there is NO NAME at all -- empty is a legitimate answer the caller already handles -- rather than
// a wrong name that the scorer would then match against the FF7 catalogue.
std::string ff6NameForRow(std::span<const std::uint8_t> rom, int songIndex, int program) {
  if (program < 0) return {};
  const Ff6RomProbe probe = probeFf6Rom(rom);
  if (!probe.isFf6Rom || !probe.tableMatches) return {};
  if (songIndex < 0 || static_cast<std::size_t>(songIndex) >= kFf6RomSongCount) return {};
  const std::int16_t row = ff6LibraryRowFor(songIndex, program);
  if (row == kFf6NoLibraryRow) return {};
  return ff6LibraryNameAt(static_cast<std::size_t>(row - 1));
}

// --- THE DRIVERS' OWN INSTRUMENT NAMES ---------------------------------------------------------------
//
// WHY THE DRIVER ANSWERS THIS. FF4's names are keyed by SAMPLE ID and FF5's by the LIBRARY's index over
// unique samples, reached through a recorded slot table -- two different joins over two different key
// spaces. That difference is real and belongs in the driver. What does NOT belong in the caller is a branch
// per game: `ui/shell.cpp` resolved FF5's names itself, in a block whose comments record FIVE separate
// faults it took to get right (a length gate that could never pass, a 24-byte ROM search that matched
// low-ROM padding, restricting that search to real addresses and finding nothing, ARAM compared against ROM
// offsets, and a name read bounded by the wrong brace). Every one of those was found by staring at the
// join, which is the argument for it living where the data does.

// A small flat JSON scan: `"<key>": "<value>"` pairs, used for both name files. No dependency, and tolerant
// of key order, which the sorted writers make non-obvious -- an earlier round read the name BACKWARD only
// and silently found nothing in the file that had it the other way round.
std::map<std::string, std::string> flatStringMap(const std::filesystem::path& path) {
  std::map<std::string, std::string> out;
  std::ifstream in(path);
  if (!in) return out;
  std::string line;
  while (std::getline(in, line)) {
    const auto colon = line.find(':');
    if (colon == std::string::npos) continue;
    const auto q1 = line.find('"');
    const auto q2 = line.find('"', q1 + 1);
    const auto q3 = line.find('"', colon + 1);
    const auto q4 = line.find('"', q3 + 1);
    if (q1 == std::string::npos || q2 == std::string::npos || q3 == std::string::npos ||
        q4 == std::string::npos) {
      continue;
    }
    out[line.substr(q1 + 1, q2 - q1 - 1)] = line.substr(q3 + 1, q4 - q3 - 1);
  }
  return out;
}

// A name file's placeholders are the extractor describing a row, not a name anyone chose.
bool isPlaceholderName(const std::string& n) {
  return n.empty() || n.rfind("Sample ", 0) == 0 || n.rfind("Instrument ", 0) == 0 ||
         n.rfind("Boot ", 0) == 0 || n.rfind("Resident ", 0) == 0;
}

// THE NAME FOR AN ENTRY, from a file whose entries are OBJECTS.
//
// A LINE-ORIENTED SCAN DOES NOT WORK HERE, and this is the bug worth recording: `FF5SNES/instruments.json`
// is nested -- `"<index>": { "blocks": ..., "contentHash": "...", "name": "b3", ... }` -- so taking the
// FIRST quoted string on a line labelled `contentHash` yields the field name rather than any key, and the
// whole file reduces to two pseudo-entries. Measured: a scan of that shape returned **2 entries** for a
// 40-entry file, with the "keys" being `contentHash` and `name`. Every lookup then missed and every row came
// back unnamed, which in the modal is indistinguishable from a user who has named nothing.
//
// The parse below walks the object structure instead. It is deliberately small -- no JSON dependency -- but
// it tracks DEPTH, so a nested value cannot be mistaken for a top-level key.
std::map<std::string, std::string> nestedNameMap(const std::filesystem::path& path) {
  std::map<std::string, std::string> out;
  std::ifstream in(path);
  if (!in) return out;
  std::string body((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());

  // Find each `"<digits>": {` entry, then the `"name": "..."` inside it. Bounded by the entry's own closing
  // brace, which is the boundary a previous round got wrong in the other direction (it compared against the
  // first inner key and so rejected every entry).
  std::size_t at = 0;
  while (at < body.size()) {
    const auto q1 = body.find('"', at);
    if (q1 == std::string::npos) break;
    const auto q2 = body.find('"', q1 + 1);
    if (q2 == std::string::npos) break;
    const std::string key = body.substr(q1 + 1, q2 - q1 - 1);
    at = q2 + 1;
    // A key of digits only; anything else is a field name inside an entry and is skipped.
    if (key.empty() || key.find_first_not_of("0123456789") != std::string::npos) continue;
    const auto open = body.find('{', at);
    if (open == std::string::npos) break;
    const auto close = body.find('}', open);
    if (close == std::string::npos) break;
    const auto nameKey = body.find("\"name\"", open);
    if (nameKey != std::string::npos && nameKey < close) {
      const auto colon = body.find(':', nameKey);
      if (colon != std::string::npos) {
        const auto v1 = body.find('"', colon + 1);
        const auto v2 = body.find('"', v1 + 1);
        if (v1 != std::string::npos && v2 != std::string::npos) {
          const std::string value = body.substr(v1 + 1, v2 - v1 - 1);
          if (!isPlaceholderName(value)) out[key] = value;
        }
      }
    }
    at = close;
  }
  return out;
}

// FF4: the row IS a sample id, and the names file is keyed by it.
std::string ff4NameForRow(std::span<const std::uint8_t>, int, int row) {
  // THE CATALOGUE IS RESOLVED, NOT HARD-CODED (config/instrument_catalog.h): `ff4.names.json` is found
  // beside the executable (published build) or through the working directory (source tree), and the
  // pre-migration `FF4SNES/names.json` is still read when it is the only file present.
  static const std::map<std::string, std::string> names =
      flatStringMap(akseq::config::instrumentCatalogPath("ff4", "names"));
  const auto it = names.find(std::to_string(row));
  if (it != names.end() && !isPlaceholderName(it->second)) return it->second;
  return ff4SampleName(row);
}

// FF5: the row is a PROGRAM (a sample slot), and the name belongs to the SAMPLE that slot holds. The bridge
// is the RECORDED slot table, because it cannot be derived: the modal knows a program and an ARAM address,
// the library knows a ROM offset, and for a real snapshot the bytes differ too.
std::string ff5NameForRow(std::span<const std::uint8_t> image, int songIndex, int row) {
  // `image` is genuinely unused, and saying so is better than an unnamed parameter: the FF5 address is the
  // SONG ORDINAL, not anything read from the bytes, because the slot table was recorded per snapshot in the
  // same sorted order the song table uses. The parameter stays so both drivers present the same shape -- a
  // caller must not have to know which of the two reads its image.
  (void)image;
  if (row < 0 || row >= 42) return {};
  if (songIndex < 0 || static_cast<std::size_t>(songIndex) >= kFf5SlotMapRows) return {};
  // A 0-BASED LIBRARY POSITION. The slot table records the position the ROM bytes were found at, which is
  // what indexes `kFf5LibrarySamples[]`; the NAME FILES are keyed by the library's `index` field, which
  // `make_ff5_sample_library.py` emits 1-BASED. The two differ by exactly one.
  //
  // THIS WAS THE DEFECT. The table used to store the file's `index`, so this lookup asked the name files
  // about the NEXT sample: measured over 101, 107, 110, 111 and 218, every loaded slot held the sample of
  // the row one LOWER than the table claimed, and a name lookup was off by the same one. The bank still
  // played a complete, plausible instrument -- which is why the user's report is "samples are still
  // defaulting to FF7 samples" rather than "the wrong instrument plays".
  const int libraryPosition =
      kFf5SlotMap[static_cast<std::size_t>(songIndex)][static_cast<std::size_t>(row)];
  if (libraryPosition < 0) return {};
  const std::string nameKey = std::to_string(libraryPosition + 1);
  // THE USER'S FILE FIRST, then the generated one: `instruments.json` is the file a person edits, and a
  // generated copy must never win over it. BOTH ARE NESTED, so both use `nestedNameMap`; the flat scan is for
  // FF4's differently-shaped file. Both paths are RESOLVED (config/instrument_catalog.h), so a published
  // build reads `instruments/ff5.*.json` beside its executable instead of a directory that only exists in
  // the repository.
  for (const char* kind : {"instruments", "sample_library"}) {
    const auto map = nestedNameMap(akseq::config::instrumentCatalogPath("ff5", kind));
    const auto it = map.find(nameKey);
    if (it != map.end() && !isPlaceholderName(it->second)) return it->second;
  }
  return {};
}

// --- the registry ------------------------------------------------------------------------------------

// PROBE ORDER, and it is not arbitrary: each probe claims an image by THE DRIVER'S OWN CONTENT, so no two
// can claim the same one. FF4's wants the V1 driver's VCmdExec fingerprint and a resolvable song catalog
// (`probeSnesRom`); FF5's wants the V3 driver image byte for byte at the offset its generated table's ARAM
// addresses assume; FF6's wants the V4 driver's note ladder, wherever it is, plus at least one V4 song
// header -- and NONE of the three looks at the cartridge's internal title, which is a game's name rather
// than a fact about the music system. The order is therefore a statement of intent rather than a tie-break,
// and a future driver must be able to say the same: `probeRom`/`probeSpc` decide by CONTENT, never by
// "nothing else matched".
constexpr SnesImportDriver kDrivers[] = {
    {"ff4", "Final Fantasy IV", ff4ProbeRom, ff4ProbeSpc, ff4ListSongs, ff4DecodeRomSong, ff4DecodeSpc,
     ff4MappingRows, ff4NameForRow},
    {"ff5", "Final Fantasy V", ff5ProbeRom, ff5ProbeSpc, ff5ListSongs, ff5DecodeRomSong, ff5DecodeSpc,
     ff5MappingRows, ff5NameForRow},
    // FF6'S `probeSpc` AND `decodeSpc` ARE NULL, AND THAT IS THE DRIVER SAYING WHAT IT IS. A V4 song is
    // read from the cartridge; a snapshot is not an import path here (the user's constraint, and the
    // reason the whole sample library is being built from the ROM). Null is the contract's own way of
    // saying "this driver cannot do that", so the shell does not have to special-case the game.
    {"ff6", "Final Fantasy VI", ff6ProbeRom, nullptr, ff6ListSongs, ff6DecodeRomSong, nullptr,
     ff6MappingRows, ff6NameForRow},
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
