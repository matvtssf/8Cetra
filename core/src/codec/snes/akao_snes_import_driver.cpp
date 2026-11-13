// Akao Sequencer -- the SNES import-driver registry and the two drivers that fill it.
//
// See `akao_snes_import_driver.h` for why the schema exists. This file is the ONLY place that knows both
// games exist: each driver below is a thin adapter from the shared contract onto that game's own codec, so
// nothing is duplicated and nothing is rewritten. If a driver needs behaviour the contract cannot express,
// that is a finding about the CONTRACT rather than a reason to special-case a caller.

#include "akseq/codec/snes/akao_snes_import_driver.h"

#include "akseq/base/sha256.h"  // the content-keyed plan's track hash (generated fingerprints header)

#include "akseq/codec/snes/ninspc_spc.h"
// The app's own FF4 reference snapshot: the sound-effect decode needs its boot-copied tuning table (ARAM
// $FF00), which the synthesised image - driver image + effect bank only - does not carry.
#include "akseq/codec/snes/snes_export_base.h"

#include "akseq/codec/snes/akao_snes_v1.h"
#include "akseq/codec/snes/akao_snes_v3_convert.h"
#include "akseq/codec/snes/akao_snes_v3_rom.h"
// THE FF6 PATH. Its ROM loader is the whole import: FF6 ships its V4 headers in the cartridge, so unlike
// FF5 there is no snapshot to synthesise and no snapshot converter to keep in step with the ROM one.
#include "akseq/codec/snes/akao_snes_v4_convert.h"
#include "akseq/codec/snes/akao_snes_v4_rom.h"
// THE SOUND-EFFECT DECODE GOES THROUGH THE EXISTING FF6 ARAM DECODER: an effect is a resident ARAM
// command stream, so the image the driver plays from is synthesised (docs/127) and handed to the same
// probe/decode/convert path a snapshot takes.
#include "akseq/codec/snes/ff6_spc_encode.h"
#include "akseq/config/instrument_catalog.h"
#include "akseq/codec/snes/ff6_rom_songs_generated.h"
#include "akseq/codec/snes/ct_rom_slot_map_generated.h"
#include "akseq/codec/snes/ct_rom_sample_fingerprints_generated.h"  // content-keyed plan titles + hashes
#include "akseq/codec/snes/ct_rom_song_titles_generated.h"
// THE CHRONO TRIGGER SOUND-EFFECT NAMES. The cartridge names none: these are the Chrono Compendium
// pack's (generated header, provenance in its banner); the driver falls back to "Sound Effect XX" when
// the pack has no name. docs/130 records the attribution and the markers baked as facts.
#include "akseq/codec/snes/ct_sfx_names_generated.h"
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
#include <array>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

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
      // A REGIONAL REVISION CAN HOLD A SONG THE US TABLE HAS NO INDEX FOR (the Japan cartridge on the CT PSX
      // disc carries "Unknown Fanfare" at two headers the US plan does not name). The content-keyed plan is
      // matched on the track region's own SHA-256, so that song gets its capture's title instead of a
      // positional placeholder, and the index-keyed title above stays gated exactly as before.
      if (named == nullptr && entry.span != 0 &&
          static_cast<std::uint64_t>(entry.romTrackRegion) + entry.span <= rom.size()) {
        base::Sha256 hash;
        hash.update(rom.subspan(entry.romTrackRegion, entry.span));
        const std::array<std::uint8_t, 32> digest = hash.finish();
        std::uint64_t trackHash = 0;
        for (int byte = 7; byte >= 0; --byte) trackHash = (trackHash << 8) | digest[static_cast<std::size_t>(byte)];
        if (const CtRomContentPlan* content = ctRomContentPlanForTrackHash(trackHash);
            content != nullptr && content->title != nullptr && content->title[0] != '\0') {
          named = content->title;
        }
      }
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
  // build reads `library/banks/ff5.*.json` beside its executable instead of a directory that only exists in
  // the repository.
  for (const char* kind : {"instruments", "sample_library"}) {
    const auto map = nestedNameMap(akseq::config::instrumentCatalogPath("ff5", kind));
    const auto it = map.find(nameKey);
    if (it != map.end() && !isPlaceholderName(it->second)) return it->second;
  }
  return {};
}

// =============================================================================================
// SOUND EFFECTS (docs/124 section 124.1 D3; the evidence is docs/127)
// =============================================================================================
//
// THE USER'S REQUEST: "sound effects should be openable in the sequencer and treated the same way as a
// music sequence". An effect therefore has to become an `akao::Sequence` through the SAME converter the
// music path uses -- not a second, parallel translation. This block finds each game's effect bank and
// hands the existing decoder an image of the machine state the driver plays it from.
//
// WHERE THE EFFECTS ARE, in one line each (all measured this round; offsets and counts are in docs/127):
//
//   FF4  A bank of V1 command streams resident at ARAM $B300 (ROM 0x022258, 0x1700 bytes). The
//        driver's own sound-effect start routine at ARAM $15AD reads a 128-entry table at ARAM
//        $FD00 (ROM 0x0239CC) as `word[$FD00 + 4*id]` and `word[$FD00 + 4*id + 2]` and starts one
//        voice per entry word, so an effect is one or two streams.
//   FF5  The same architecture as FF6: a resident block ARAM $2C00..$4800 copied from ROM
//        0x041F97..0x043B97; its first 0x400 bytes are 256 table entries and the streams follow at
//        ARAM $3000.
//   FF6  A resident block ARAM $2C00..$4800 copied from ROM 0x05205E..0x053C5E; 256 table entries then
//        streams at ARAM $3000. The driver's `$E9`/`$EA` handlers at ARAM $1602/$1606 resolve an
//        operand n to `word[$2C00 + 4n]` / `word[$2C00 + 4n + 2]`, which is this table exactly.
//
// TWO THINGS THE READER SHOULD NOT HAVE TO REDISCOVER, both measured:
//
//   1. The streams are in the driver's OWN command format. Every effect walks to the driver's End
//      opcode with the driver's own operand-width table (FF4 204/205 streams, FF5 176/176 primary
//      pointers, FF6 250/250). That is what makes reusing the music decoder the honest route rather
//      than a convenience.
//   2. The instruments an effect selects are the RESIDENT boot samples (programs 0..7), not a song's
//      per-song samples -- which is exactly why an effect has no song index and why its decode needs
//      no per-song state beyond the resident bank.
//
// WHY THE ARAM IMAGE IS SYNTHESISED. An effect is not a ROM song: FF4's songs are catalogued in the
// cartridge and FF6's are V4 headers there, but an effect exists only as bytes the driver walks from a
// pointer it was handed. The decoder's input is therefore an ARAM image assembled from the cartridge:
// the real driver image, the real resident effect bank, and the track/voice pointers the driver would
// have been given. That is the same technique `buildFf5SpcFromRom` and `buildFf6AramImage` already use
// for music, applied to the one source that has no header of its own. The tests pin the decode result,
// so a broken assembly shows up as a bad sequence rather than as a silent success.

namespace {

// --- the synthetic-image scaffolding ---------------------------------------------------------

constexpr std::size_t kSfxSpcHeaderBytes = 0x100;
constexpr std::size_t kSfxSpcAramBytes = 0x10000;
constexpr std::size_t kSfxSpcDspBytes = 0x80;
constexpr std::size_t kSfxSpcBytes = kSfxSpcHeaderBytes + kSfxSpcAramBytes + kSfxSpcDspBytes;
constexpr std::size_t kSfxSpcAramOffset = kSfxSpcHeaderBytes;
constexpr std::size_t kSfxSpcDspOffset = kSfxSpcHeaderBytes + kSfxSpcAramBytes;

// A real `.spc` signature is all either loader checks; the rest of the 0x100-byte header is written
// the way a dump writes it (the `1A 1A 1A` marker and the version-minor byte) so the image is a
// well-formed file rather than a buffer that happens to start with the right text.
std::vector<std::uint8_t> makeSfxSpc(std::string_view title) {
  std::vector<std::uint8_t> spc(kSfxSpcBytes, 0);
  static constexpr char kSignature[] = "SNES-SPC700 Sound File Data";
  std::memcpy(spc.data(), kSignature, sizeof(kSignature) - 1);
  spc[0x21] = 0x1A;
  spc[0x22] = 0x1A;
  spc[0x23] = 0x1A;
  spc[0x24] = 0x1E;
  const std::size_t n = title.size() < 31 ? title.size() : 31;
  std::memcpy(spc.data() + 0x2E, title.data(), n);
  // THE S-DSP MAIN VOLUME (MVOL, registers $0C/$1C) IS NOT CAPTURED HERE, AND A ZERO READS AS SILENCE
  // (docs/175 WP-G). This image is SYNTHETIC -- zero-filled apart from the driver, the effect bank and the
  // pointers the caller writes -- so its DSP block is not a recording of the APU's output stage. WP-G's
  // measured hardware law makes the Player scale the DRY path by MVOL/127, which read 0 from this image and
  // silenced every ROM-route FF4/FF5 sound effect (measured: tests/ff4_sfx_oracle went from 21/21 to 8
  // failures, dry peak 0). A synthetic image has no captured main volume, so it keeps UNITY ($7F = the
  // register's maximum, and the level every synthetic-route render had before the MVOL law existed).
  // A caller that owns a real reference capture may overwrite these two bytes from it.
  spc[kSfxSpcDspOffset + 0x0C] = 0x7F;
  spc[kSfxSpcDspOffset + 0x1C] = 0x7F;
  return spc;
}

std::span<std::uint8_t> sfxSpcAram(std::vector<std::uint8_t>& spc) {
  return std::span<std::uint8_t>(spc.data() + kSfxSpcAramOffset, kSfxSpcAramBytes);
}

std::uint16_t sfxU16(std::span<const std::uint8_t> bytes, std::size_t at) {
  if (at + 2 > bytes.size()) return 0;
  return static_cast<std::uint16_t>(bytes[at] | (bytes[at + 1] << 8));
}

void sfxPutU16(std::span<std::uint8_t> bytes, std::size_t at, std::uint16_t value) {
  if (at + 2 > bytes.size()) return;
  bytes[at] = static_cast<std::uint8_t>(value & 0xFF);
  bytes[at + 1] = static_cast<std::uint8_t>(value >> 8);
}

// One stream walked with a game's own operand-width table. `terminated` is the whole validity claim:
// the driver would have read these bytes as commands, and reaching its End opcode is what proves the
// pointer names a stream rather than an address that merely looks like one.
struct SfxStreamWalk {
  bool terminated = false;
  std::size_t bytes = 0;
};

SfxStreamWalk walkSfxStream(std::span<const std::uint8_t> data, std::size_t offset,
                            std::span<const std::uint8_t> operandWidths, std::uint8_t firstCommand,
                            std::span<const std::uint8_t> endOpcodes) {
  SfxStreamWalk result;
  std::size_t at = offset;
  for (int guard = 0; guard < 20000; ++guard) {
    if (at >= data.size()) {
      result.bytes = at - offset;
      return result;  // ran off the bank: not a stream the driver could walk
    }
    const std::uint8_t op = data[at];
    if (op < firstCommand) {  // a note; one byte, no operands
      ++at;
      continue;
    }
    if (std::find(endOpcodes.begin(), endOpcodes.end(), op) != endOpcodes.end()) {
      result.terminated = true;
      result.bytes = at - offset + 1;
      return result;
    }
    const std::size_t index = static_cast<std::size_t>(op) - firstCommand;
    if (index >= operandWidths.size()) {
      result.bytes = at - offset;
      return result;
    }
    at += 1u + operandWidths[index];
  }
  result.bytes = at - offset;
  return result;
}

// The end-opcode sets, each from its game's own command table:
//   FF4 (docs/24 section 2): $F1 End, and $F7..$FF are End duplicates.
//   FF5 (the decoder's own switch in akakao_snes_v3.cpp): $F2 and $FC..$FF are End; $F0/$F1 are
//       LoopStart/LoopEnd, so a looped effect's stream runs past its LoopEnd to the End after it.
//   FF6 (docs/49 section 4): $EB..$EF are End, and so are $FD..$FF.
constexpr std::array<std::uint8_t, 10> kFf4SfxEndOpcodes{0xF1, 0xF7, 0xF8, 0xF9, 0xFA,
                                                         0xFB, 0xFC, 0xFD, 0xFE, 0xFF};
constexpr std::array<std::uint8_t, 5> kFf5SfxEndOpcodes{0xF2, 0xFC, 0xFD, 0xFE, 0xFF};
constexpr std::array<std::uint8_t, 8> kFf6SfxEndOpcodes{0xEB, 0xEC, 0xED, 0xEE,
                                                        0xEF, 0xFD, 0xFE, 0xFF};

// ONE EFFECT, in the form both the list and the decode consume.
struct SnesSfxEffect {
  int index = 0;
  // The stream start address of each voice, in the bank's own ARAM space. One or two.
  std::vector<std::uint16_t> voices;
  std::vector<std::size_t> voiceBytes;
  // True when the driver can reproduce this row from these bytes. False rows are still OFFERED (the
  // contract's `verified` field exists for exactly this) with `caveat` saying what is missing.
  bool verified = true;
  std::string caveat;
  // The first stream's ROM file offset; the row's address.
  std::uint32_t romAddress = 0;
  std::size_t byteLength = 0;

  // THE ROW'S TITLE, when the driver has one. Empty for FF4/FF5/FF6: none of those cartridges names
  // its effects, so the list prints "Sound Effect NN". Chrono Trigger's names come from the Chrono
  // Compendium pack (a research claim, attributed in docs/130 and in the generated header), which is
  // why the title travels on the effect rather than being formatted by `sfxSongsToImport`.
  std::string title;
  // CT ONLY: the sample programs this effect selects that are NOT among the cartridge's resident
  // sample slots 0..8. Such a row decodes correctly but cannot SOUND faithfully from the resident
  // bank -- the game loads those samples per song -- so the decode says so (docs/130 section 5).
  std::vector<int> nonResidentPrograms;
  // CT ONLY: true when the table's FIRST stream word is null and the SECOND word starts the effect
  // (ids 0x67 and 0x80; the oracle captures show the driver playing that second stream). The sound is
  // the same -- the one stream becomes the effect's first track -- but the row's provenance is
  // different and the decode says so.
  bool secondWordOnly = false;
};

std::string sfxTitle(int index) {
  char buf[32];
  std::snprintf(buf, sizeof buf, "Sound Effect %02X", index);
  return std::string(buf);
}

// THE OPTIONS A SOUND EFFECT DECODES WITH.
//
// A SOUND EFFECT HAD NO MAPPING MODAL, so it must play the source's OWN sample slots: the programs an
// effect's stream selects are the resident sample numbers (FF4 0..6, FF5 0..7, FF6 0..7 = the DIR slots),
// and they are the only thing a resident-slot bank can resolve. The music path's options carry an
// instrument mapping because a song is usually arranged onto FF7 programs; an effect is not arranged, it
// is heard. So when the caller supplies no mapping -- which is what the Song List's effect preview does --
// `replaceSoundbank` is turned on, which is the converters' own switch for "keep the source program
// numbers". A caller that DOES supply a mapping keeps it, because that is a deliberate choice.
SnesImportOptions sfxDecodeOptions(const SnesImportOptions& options) {
  SnesImportOptions effective = options;
  if (effective.instrumentMapping.empty()) effective.replaceSoundbank = true;
  return effective;
}

// A row in the shape the Song List's second tab shows. The address is a real ROM offset in all three
// games -- the effect's first stream lives in the cartridge and is copied to ARAM verbatim -- so the
// `addressIsAram` flag stays false and the list can label it "ROM offset" without qualification.
std::vector<SnesImportSong> sfxSongsToImport(const std::vector<SnesSfxEffect>& effects,
                                             const char* driverId) {
  std::vector<SnesImportSong> out;
  out.reserve(effects.size());
  for (const SnesSfxEffect& effect : effects) {
    SnesImportSong row;
    row.index = effect.index;
    // The driver's own title when it has one (CT's research names); the positional placeholder is the
    // fallback and the honest answer for a cartridge that names nothing.
    row.title = effect.title.empty() ? sfxTitle(effect.index) : effect.title;
    row.driverId = driverId;
    row.verified = effect.verified;
    row.address = effect.romAddress;
    row.length = effect.byteLength;
    row.addressIsAram = false;
    out.push_back(std::move(row));
  }
  return out;
}

// --- FF4 -------------------------------------------------------------------------------------
//
// The bank is code-and-data loaded at boot: the driver upload is ROM 0x020687.. (ARAM $0800..), and
// the effect bank is ROM 0x022258..0x023958 copied to ARAM $B300. The 128-entry table is ROM
// 0x0239CC, resident at ARAM $FD00 (the driver's start routine computes `$FD00 + 4*id`).
constexpr std::uint32_t kFf4SfxTableRom = 0x0239CC;
constexpr std::size_t kFf4SfxTableBytes = 0x200;
constexpr std::uint32_t kFf4SfxDataRom = 0x022258;
constexpr std::size_t kFf4SfxDataBytes = 0x1700;
constexpr std::uint16_t kFf4SfxTableAram = 0xFD00;
constexpr std::uint16_t kFf4SfxDataAram = 0xB300;
constexpr int kFf4SfxCount = 128;
constexpr std::uint32_t kFf4DriverRom = 0x020687;
constexpr std::uint16_t kFf4DriverAram = 0x0800;
constexpr std::size_t kFf4DriverBytes = 0x1800;
constexpr std::uint16_t kFf4TrackPointersAram = 0x2000;

// THE FF4 DRIVER'S SOUND-EFFECT TICK, IN SECONDS. The driver's main loop waits for timer 0
// (`$FA = 0x24`), i.e. 125 us * 0x24 = 4.5 ms (docs/24 section 5; the same law the music tempo uses,
// `ff4TempoToBpm` in akao_snes_v1.cpp), and its effect clock at `$097B` adds 120 to an 8-bit
// accumulator every pass, carrying once per 256/120 = 2.1333 passes: 4.5 ms * 256/120 = 9.6 ms.
// The derivation, the measurement over all 126 spcplay fixtures, and what the old 158 BPM constant got
// wrong are recorded at the tempo block in `ff4DecodeRomSoundEffect`.
constexpr double kFf4SfxTickSeconds = 0.0045 * 256.0 / 120.0;

// The driver's catalog offsets are for the UNHEADERED image; a copier header is stripped the same way
// the rest of the FF4 path strips it.
std::span<const std::uint8_t> sfxCleanRom(std::span<const std::uint8_t> rom) {
  if (rom.size() % 1024 == 512) return rom.subspan(512);
  return rom;
}

bool inFf4SfxBank(std::uint16_t address) {
  return address >= kFf4SfxDataAram &&
         static_cast<std::uint32_t>(address) < kFf4SfxDataAram + kFf4SfxDataBytes;
}

std::vector<SnesSfxEffect> ff4SoundEffects(std::span<const std::uint8_t> romBytes) {
  std::vector<SnesSfxEffect> out;
  const std::span<const std::uint8_t> rom = sfxCleanRom(romBytes);
  if (!probeSnesRom(romBytes).valid) return out;
  if (rom.size() < kFf4SfxTableRom + kFf4SfxTableBytes ||
      rom.size() < kFf4SfxDataRom + kFf4SfxDataBytes) {
    return out;
  }
  const std::span<const std::uint8_t> table = rom.subspan(kFf4SfxTableRom, kFf4SfxTableBytes);
  const std::span<const std::uint8_t> data = rom.subspan(kFf4SfxDataRom, kFf4SfxDataBytes);
  const std::span<const std::uint8_t> operandWidths = ff4DocumentedCommandLengths();

  // THE TABLE IS ACCEPTED ONLY IF ITS POINTERS LAND IN THE RESIDENT BANK. The ROM offsets above are
  // this image family's; a revision whose bank moved must answer "no effects detected" rather than
  // walk whatever happens to sit at those offsets.
  int entries = 0;
  int inBank = 0;
  for (int id = 0; id < kFf4SfxCount; ++id) {
    const std::uint16_t first = sfxU16(table, static_cast<std::size_t>(4 * id));
    const std::uint16_t second = sfxU16(table, static_cast<std::size_t>(4 * id + 2));
    if (first == 0) continue;
    ++entries;
    if (inFf4SfxBank(first)) ++inBank;
    if (second != 0 && inFf4SfxBank(second)) ++inBank;
  }
  if (entries < 100 || inBank < entries) return out;

  for (int id = 0; id < kFf4SfxCount; ++id) {
    const std::size_t at = static_cast<std::size_t>(4 * id);
    const std::uint16_t first = sfxU16(table, at);
    if (first == 0) continue;  // no entry: no row
    const std::uint16_t second = sfxU16(table, at + 2);
    // THE DRIVER'S OWN START RULE, restated: it starts the first voice only when the entry's two
    // words differ and the second voice only when the NEXT entry's first word differs from this one's
    // second word. Equal adjacent words are how this table encodes an empty slot. Applying the rule
    // here is what keeps a listed effect equal to what the cartridge would start.
    const std::uint16_t next =
        id + 1 < kFf4SfxCount ? sfxU16(table, static_cast<std::size_t>(4 * (id + 1))) : 0;
    std::vector<std::uint16_t> voices;
    if (first != 0 && second != first) voices.push_back(first);
    if (second != 0 && next != second) voices.push_back(second);
    if (voices.empty()) continue;  // an empty slot is not an effect, and is not listed as one

    SnesSfxEffect effect;
    effect.index = id;
    effect.romAddress = kFf4SfxDataRom + (first - kFf4SfxDataAram);
    for (const std::uint16_t voice : voices) {
      const SfxStreamWalk walk = walkSfxStream(data, voice - kFf4SfxDataAram, operandWidths,
                                               static_cast<std::uint8_t>(0xD2), kFf4SfxEndOpcodes);
      effect.voices.push_back(voice);
      effect.voiceBytes.push_back(walk.bytes);
      effect.byteLength += walk.bytes;
      if (!walk.terminated) {
        effect.verified = false;
        effect.caveat = "the stream at ARAM $" + std::to_string(voice) +
                        " does not walk to the driver's End opcode";
      }
    }
    out.push_back(std::move(effect));
  }
  return out;
}

base::Result<akseq::codec::akao::Sequence> ff4DecodeRomSoundEffect(
    std::span<const std::uint8_t> rom, int sfxIndex, const SnesImportOptions& options) {
  const std::vector<SnesSfxEffect> effects = ff4SoundEffects(rom);
  const auto found = std::find_if(effects.begin(), effects.end(),
                                  [sfxIndex](const SnesSfxEffect& e) { return e.index == sfxIndex; });
  if (found == effects.end()) {
    return {akseq::codec::akao::Sequence{},
            base::Error{base::Code::NoSequence,
                        "FF4: no sound effect with index " + std::to_string(sfxIndex) +
                            " in this ROM"}};
  }
  const std::span<const std::uint8_t> clean = sfxCleanRom(rom);
  std::vector<std::uint8_t> spc = makeSfxSpc(sfxTitle(found->index));
  std::span<std::uint8_t> aram = sfxSpcAram(spc);
  // The driver image, the resident effect bank, and the voice pointers at ARAM $2000 -- the three
  // pieces of machine state an FF4 sound effect needs. No sample data is copied: the effect names the
  // resident boot samples, which are not in the ROM image.
  if (clean.size() < kFf4DriverRom + kFf4DriverBytes ||
      clean.size() < kFf4SfxDataRom + kFf4SfxDataBytes) {
    return {akseq::codec::akao::Sequence{},
            base::Error{base::Code::TooSmall, "FF4: the ROM is too small to hold the effect bank"}};
  }
  std::memcpy(aram.data() + kFf4DriverAram, clean.data() + kFf4DriverRom, kFf4DriverBytes);
  std::memcpy(aram.data() + kFf4SfxDataAram, clean.data() + kFf4SfxDataRom, kFf4SfxDataBytes);
  for (std::size_t t = 0; t < found->voices.size(); ++t) {
    sfxPutU16(aram, kFf4TrackPointersAram + 2 * t, found->voices[t]);
  }
  // THE DRIVER'S BOOT-COPIED TUNING TABLE AT ARAM $FF00. The key-on pitch code reads it
  // (`$0F17: MOV A,$FF00+Y` -> `$0300+X`) and multiplies every note's register by it: byte < $80 scales by
  // 1 + m/256, byte >= $80 by m/256. Every FF4 snapshot on this machine carries the same eight bytes,
  // [225 x6, 0, 0], and the user's reference capture is the image the app itself supplies
  // (`suppliedSnesExportBase("ff4")`), so copy it from there rather than leave the synthesised image's
  // zeros. WITHOUT IT the $D6 register arithmetic starts from a base 225/256 too low and, for the notes
  // whose shifted target wraps 16 bits, lands in the wrong octave - which is what the effect 36
  // "2090 Hz -> 3998 Hz becomes 2049 -> 1159" defect is.
  bool tuningBootTableCopied = false;
  {
    const std::span<const std::uint8_t> base = suppliedSnesExportBase("ff4");
    if (base.size() >= kSpcAramOffset + 0xFF00 + 8) {
      std::memcpy(aram.data() + 0xFF00, base.data() + kSpcAramOffset + 0xFF00, 8);
      tuningBootTableCopied = true;
    }
  }
  // THE SOUND-EFFECT PATH'S TWO DIFFERENCES FROM A SONG:
  //  * the ROM is handed to the decoder because the synthesised image carries only the driver image and
  //    the effect bank, not the driver's boot-copied 0xDC envelope programs at ARAM $1D00/$F900 - the
  //    programs live in ROM at the pointer table 0x022214 (effect 02's two are programs 12 and 14, both
  //    rising ramps, and they are the fade-in the user reports as missing);
  //  * the program re-arms at every key-on, which is how the driver makes that ramp audible on each note
  //    of a sound effect (see `SnesConvertOptions::rearmVolumeEnvelopePerNote`).
  akseq::codec::snes::SnesConvertOptions decodeOptions = ff4Options(sfxDecodeOptions(options));
  decodeOptions.rearmVolumeEnvelopePerNote = true;
  // The driver's key-on ADSR is flat (sustain rate 0 = hold); $DD's GAIN rate is the post-program decay
  // only, and `recordNoteEnvelope` already carries that as model data.
  decodeOptions.voiceSustainHolds = true;
  // THE STARTING OCTAVE FOR THE EFFECT TRACKS, from the reference snapshot's own SFX channel cells
  // ($02C0 + $1C = $02DC and $02C0 + $1E = $02DE; the driver keys notes as cell*12 + class and `$15AD`
  // never clears the cells). Measured 7/7 in every FF4 capture; the decoder's song-start default is 6,
  // and since only 30 of the 126 effect streams set `$DA` on every voice, that default plays the opening
  // notes of most effects a whole octave low - the user's "a lot of the FF4 spcs are playing the wrong
  // pitch or octave". If the two cells ever disagree the first is used and the mismatch is reported.
  std::uint8_t sfxOctaveCells[2] = {static_cast<std::uint8_t>(kFf4OctaveStart),
                                    static_cast<std::uint8_t>(kFf4OctaveStart)};
  // THE INITIAL SAMPLE ID, from the same reference snapshot (`$02C1 + $1C = $02DD`, `$02C1 + $1E = $02DF`).
  // `$15AD` does not reset it either, so a voice whose first note precedes its first `$DB` keys with the
  // captured value; 32 of the 126 effects have such a voice.
  std::uint8_t sfxSampleCells[2] = {0, 0};
  {
    const std::span<const std::uint8_t> base = suppliedSnesExportBase("ff4");
    constexpr std::size_t kSfxOctaveCellAram = 0x02DC;  // $02C0 + channel byte offsets $1C / $1E
    constexpr std::size_t kSfxSampleCellAram = 0x02DD;  // $02C1 + the same offsets
    if (base.size() >= kSpcAramOffset + kSfxOctaveCellAram + 2) {
      sfxOctaveCells[0] = base[kSpcAramOffset + kSfxOctaveCellAram];
      sfxOctaveCells[1] = base[kSpcAramOffset + kSfxOctaveCellAram + 2];
      decodeOptions.initialOctave = sfxOctaveCells[0];
    }
    if (base.size() >= kSpcAramOffset + kSfxSampleCellAram + 2) {
      sfxSampleCells[0] = base[kSpcAramOffset + kSfxSampleCellAram];
      sfxSampleCells[1] = base[kSpcAramOffset + kSfxSampleCellAram + 2];
    }
  }
  base::Result<akseq::codec::akao::Sequence> decoded = decodeSpcToFf7(spc, decodeOptions, clean);
  if (!decoded.ok()) return decoded;
  // The driver's post-program GAIN decay is exponential in amplitude; the recorded decay endpoints are
  // precise, so ask the Player to interpolate between them geometrically instead of linearly.
  decoded.value.driverExpressionDecaysExponential = true;
  // THE INITIAL SAMPLE THE DRIVER WOULD KEY WITH: a voice whose first note comes before its first `$DB`
  // uses the channel's captured sample cell (the model otherwise plays the player's default program 0,
  // which on channel 7 is sample 2's slot - the user's "some of them use the wrong tone sample").
  std::size_t seededSamples = 0;
  for (std::size_t t = 0; t < decoded.value.tracks.size() && t < 2; ++t) {
    auto& events = decoded.value.tracks[t].events;
    bool hasNote = false;
    bool programBeforeNote = false;
    for (const auto& e : events) {
      if (e.category == akseq::codec::akao::Category::Note) {
        hasNote = true;
        break;
      }
      if (e.opcode == 0xA1) programBeforeNote = true;
    }
    const int sampleId = sfxSampleCells[t];
    if (!hasNote || programBeforeNote || sampleId == 0) continue;
    // The model's program operand: in replace-bank mode it IS the FF4 sample id; a caller that supplied a
    // mapping gets the mapped program, exactly as the decoder's own `$DB` handler would produce.
    int program = sampleId;
    if (!decodeOptions.replaceSoundbank) {
      for (const auto& entry : options.instrumentMapping) {
        if (entry.first == sampleId) {
          program = entry.second;
          break;
        }
      }
    }
    akseq::codec::akao::Event change;
    change.opcode = 0xA1;
    change.category = akseq::codec::akao::Category::Control;
    change.mnemonic = "ProgramChange";
    change.tick = 0;
    change.operandBytes = 1;
    change.raw[0] = static_cast<std::uint8_t>(program & 0xFF);
    change.operand = program;
    events.insert(events.begin(), change);
    ++seededSamples;
  }
  // ---- `$D6`'s PITCH ENVELOPE, REPRODUCED IN THE DRIVER'S OWN REGISTER SPACE ----------------------
  //
  // WHAT THE DRIVER DOES (read from scratch/ff4_audit/ff4_spc_driver.asm; every step below reproduced
  // against the Mesen register traces sfx036_trace.jsonl / sfx108_trace.jsonl digit-for-digit):
  //
  //   AT KEY-ON ($0AB3-$0B17, $0A3B-$0AB0): F = the note's 14-bit register, built from the $1877
  //   frequency table, the octave shift and the $FF00 tuning multiplier. The armed $D6 amplitude `a`
  //   ($0461) is a SIGNED count of TWELFTHS OF AN OCTAVE; the driver shifts F into a target `S`:
  //     positive a: n = a/12 APPLICATIONS of ASL/ROL (16-bit, wrapping), remainder r = a%12;
  //     negative a: LSR/ROR while the 8-bit counter `a + 12` does not carry; r = the byte after the carry,
  //                 n shifts (11 for $80, so a dive aims at ~0);
  //   then target = S + (q & $FF) * r + (((q >> 8) * r) & $FF), q = S / 12, all 16-bit. NOTE the middle
  //   terms: the first is the FULL 16-bit (q&$FF)*r and the second keeps only the LOW BYTE of
  //   (q>>8)*r (`$0AF0: MOV Y,#$00`). delta = |F - target|.
  //
  //   EVERY TICK AFTER THE DELAY ($1166-$11B2): inc = floor($FFFF / length); acc += inc (16-bit);
  //   offset = delta_hi * acc_hi + ((delta_lo * acc_hi) >> 8) -- only the accumulator's HIGH byte enters,
  //   so the glide is not linear in ticks; register = (F +/- offset) (16-bit wrap, sign = amplitude bit
  //   7), then the DSP's PITCH register is 14 bits, so the audible value is register & $3FFF (a WRAP, not
  //   a clamp: effect 02's long note reaches 35450, which the DSP sees as 2682).
  //
  // WHY THE OLD ENDPOINT WAS WRONG: it applied the shift literally to the MODEL's base (262 for effect
  // 36, because the synthetic image's $FF00 tuning table was zero) and never applied the delta/offset
  // mechanism, so the recorded `to` either wrapped to the wrong octave or bent by 30+ semitones. The
  // cartridge's own landing for effect 36's key-93 note is 16376 (+2.2 st from its 14400 base) and the
  // rendered f0 rises 2090 -> 3998 Hz; the old model fell 2049 -> 1159 Hz.
  //
  // ONE `DriverPitchSlide` PER COVERED NOTE, capped to the note's own sounding span: the driver re-arms
  // the envelope at every key-on, so a note hears only the steps that fall inside its own lifetime.
  {
    std::array<std::uint16_t, 12> freqTable{};
    for (std::size_t i = 0; i < freqTable.size(); ++i) {
      freqTable[i] = static_cast<std::uint16_t>(aram[0x1877 + 2 * i] |
                                                (aram[0x1877 + 2 * i + 1] << 8));
    }
    // $0A47-$0AA3: the key counts from semitone 10 of the table's octave; the wrap halves once; the
    // table octave is 4; the tuning byte applies the VGMTrans law (byte < $80: 1 + m/256, else m/256).
    const auto tunedRegister = [&](int key, std::uint8_t slot) -> std::uint16_t {
      int a = key - 10;
      int wrap = 0;
      while (a < 0) {
        a += 12;
        ++wrap;
      }
      const int tableOctave = a / 12;
      const int semi = a % 12;
      std::uint32_t f = freqTable[static_cast<std::size_t>(semi)];
      if (wrap != 0) f >>= 1;
      if (tableOctave > 4) {
        f <<= (tableOctave - 4);
      } else if (tableOctave < 4) {
        f >>= (4 - tableOctave);
      }
      f &= 0xFFFFu;
      const std::uint8_t m = aram[0xFF00 + slot];
      const std::uint32_t scaled = ((f * m) >> 8) & 0xFFFFu;
      return static_cast<std::uint16_t>(m < 0x80 ? (scaled + f) & 0xFFFFu : scaled);
    };
    // THE SHIFTED TARGET, exactly as `$0AB3-$0AF6` computes it (see the block comment above).
    const auto driverTarget = [](std::uint16_t base, std::uint8_t amp) -> std::uint16_t {
      std::uint32_t s = base;
      int remainder = 0;
      if ((amp & 0x80u) == 0u) {
        int a = amp;
        while (a >= 12) {
          s = (s << 1) & 0xFFFFu;
          a -= 12;
        }
        remainder = a;
      } else {
        int a = amp;
        for (;;) {
          s >>= 1;
          const int sum = a + 12;
          a = sum & 0xFF;
          if (sum > 0xFF) break;
        }
        remainder = a;
      }
      const std::uint32_t quotient = s / 12u;
      const std::uint32_t highTerm =
          ((quotient >> 8) * static_cast<std::uint32_t>(remainder)) & 0xFFu;
      const std::uint32_t target =
          (s + (quotient & 0xFFu) * static_cast<std::uint32_t>(remainder) + highTerm) & 0xFFFFu;
      return static_cast<std::uint16_t>(target);
    };
    // THE REGISTER THE DRIVER ACTUALLY WRITES AFTER `steps` GLIDE TICKS (`$1166-$11B2`, `$13A7-$13BD`).
    const auto driverLanding = [](std::uint16_t base, std::uint16_t target, bool up, int length,
                                  int steps) -> std::uint16_t {
      const std::uint32_t delta =
          base >= target ? static_cast<std::uint32_t>(base - target)
                         : static_cast<std::uint32_t>(target - base);
      const std::uint32_t increment = length > 0 ? 0xFFFFu / static_cast<std::uint32_t>(length) : 0u;
      const std::uint32_t accumulator =
          increment * static_cast<std::uint32_t>(std::clamp(steps, 0, std::max(length, 0)));
      const std::uint32_t accumulatorHigh = accumulator >> 8;
      const std::uint32_t offset = ((delta >> 8) * accumulatorHigh +
                                    (((delta & 0xFFu) * accumulatorHigh) >> 8)) &
                                   0xFFFFu;
      const std::uint32_t sum =
          (static_cast<std::uint32_t>(base) + (up ? offset : 0u) - (up ? 0u : offset)) & 0xFFFFu;
      return static_cast<std::uint16_t>(sum & 0x3FFFu);
    };
    std::size_t recorded = 0;
    for (auto& track : decoded.value.tracks) {
      auto& events = track.events;
      // THE SOUNDING SPAN OF EACH NOTE, precomputed because the `0xA4` that bends a note is written AFTER
      // it and the ties that extend it come after the `0xA4` too. A covered note is split as
      // note(head), 0xA4, tie...; the span is the note's own delta time plus the following ties.
      std::vector<int> noteSpan(events.size(), 0);
      std::vector<std::int32_t> noteTick(events.size(), 0);
      for (std::size_t i = 0; i < events.size(); ++i) {
        if (events[i].category != akseq::codec::akao::Category::Note) continue;
        int span = std::max(events[i].deltaTime, 1);
        for (std::size_t j = i + 1; j < events.size(); ++j) {
          if (events[j].category == akseq::codec::akao::Category::Tie) {
            span += std::max(events[j].deltaTime, 0);
            continue;
          }
          if (events[j].opcode == 0xA4) continue;  // the bent note's own pitch event
          break;
        }
        noteSpan[i] = span;
        noteTick[i] = events[i].tick;
      }
      int key = -1;
      std::uint8_t slot = 0;
      std::size_t noteIndex = events.size();
      for (std::size_t i = 0; i < events.size(); ++i) {
        auto& e = events[i];
        if (e.category == akseq::codec::akao::Category::Note) {
          key = e.key;
          noteIndex = i;
        }
        if (e.opcode == 0xA5) {
          key = e.operand * 12;  // the octave event; the note class adds on the next Note
        }
        if (e.opcode == 0xA1) {
          // The converter's replace-bank mode emits the raw `0xDB` operand: slot = operand - 0x40.
          const int operand = e.operand;
          slot = static_cast<std::uint8_t>(operand >= 0x40 ? operand - 0x40 : operand);
        }
        if (e.opcode == 0xA4 && noteIndex < events.size() && key >= 0) {
          const std::uint16_t base = tunedRegister(key, slot);
          if (base != 0) {
            const int lengthOperand = e.raw[0] == 0 ? 256 : e.raw[0];
            // THE DELAY BEFORE THE FIRST STEP. `$D6` operand 1 + 1 is the countdown; the driver decrements
            // it on the key-on's own tick and STEPS from tick (delay + 1) onwards, so a note shorter than
            // the delay hears no step at all. The split of the covered note puts the `0xA4` where the delay
            // is (`ff4SlideHeadTicks`), so the A4's distance from the note's start is that delay.
            const int delayTicks = std::max<std::int32_t>(e.tick - noteTick[noteIndex], 0);
            const int audibleSteps =
                std::min(lengthOperand, std::max(noteSpan[noteIndex] - delayTicks, 0));
            const std::uint16_t target = driverTarget(base, e.raw[1]);
            const bool up = (e.raw[1] & 0x80u) == 0u;
            // THE SLIDE ONLY AUDIBLY COVERS THE NOTE: record the register the note lives to hear, which
            // is the driver's own stepped position at `audibleSteps` glide ticks - not the glide's final
            // target (recording that would compress a 255-tick dive into a dozen ticks).
            const std::uint16_t landing =
                driverLanding(base, target, up, lengthOperand, audibleSteps);
            e.raw[0] = static_cast<std::uint8_t>(std::clamp(audibleSteps, 1, 255));
            akseq::codec::akao::DriverPitchSlide slide;
            slide.tick = e.tick;
            slide.track = static_cast<std::uint8_t>(&track - decoded.value.tracks.data());
            slide.length = e.raw[0];
            slide.base = base;
            slide.from = base;
            slide.to = landing;
            decoded.value.driverPitchSlides.push_back(slide);
            ++recorded;
          }
          noteIndex = events.size();
        }
      }
    }
    if (recorded != 0) {
      decoded.value.diagnostics.push_back(
          "sound effect " + sfxTitle(found->index) + ": " + std::to_string(recorded) +
          " $D6 pitch envelope(s) recorded in the driver's own register space (one per covered note, "
          "length capped to the note's sounding span; the target, the per-tick offset and the 14-bit "
          "DSP wrap are the driver's own arithmetic - see the comment at this site)");
    }
  }
  // ---- THE EFFECT'S TICK CLOCK, FROM THE DRIVER'S OWN TIMER, NOT FROM ONE MEASURED EFFECT --------
  //
  // A sound effect's NOTE LENGTHS and delays are counted in the driver's sound-effect tick, which is
  // not a song tempo: the driver generates it from a FIXED accumulator, independent of whatever song is
  // playing. `$097B`: `MOV A,#$78 / ADC A,$39 / BCC` -- every main-loop pass adds 120 to the 8-bit $39
  // and carries once per 256/120 = 2.1333 passes, in BOTH the song-tick and the no-song-tick path. So
  // one effect tick is 2.1333 main loops (the assembly's "sound effect tempo is 120" comment is this
  // accumulator, and it is NOT 120 BPM).
  //
  // The main loop waits for timer 0 (`$FA = 0x24`) at `$0893`, and that timer's period is already
  // pinned by this decoder's own (oracle-verified) tempo law in `akao_snes_v1.cpp`:
  // `bpm = 60000000 / (48 * (125 * 0x24)) * tempo/256`, i.e. one main loop = 125 us * 0x24 = 4.5 ms
  // (docs/24 section 5). Therefore
  //
  //     effect tick = 4.5 ms * 256/120 = 9.6 ms exactly,
  //     model BPM   = 60 / (48 * 0.0096) = 130.2083...,  period = ff7PeriodForBpm(...) = 27995.
  //
  // MEASURED against the user's spcplay fixtures (all 126 effects rendered; 102 non-looping ones whose
  // ff4_sfx_NNN.spc render is short enough to time): the audible span divided by the decoded lastTick
  // has median 9.62 ms/tick, with the pure single-note effects 6/7/8 at 10.07/9.97/9.91 ms and effect 02
  // at 2155 ms of content for 224 ticks = 9.62 ms. That is 9.6 ms together with each sample's own
  // release tail, and it is NOT 120 BPM (10.4167 ms, 8.5% slow) and NOT 158 BPM (7.91 ms, 17.6% fast).
  //
  // WHAT USED TO BE HERE: every effect was forced to period 33970 (158 BPM) because ONE effect (108)
  // measured 3.12 s against the neutral 120 BPM's 4.20 s. That fitted 108 and made every other effect
  // play 17.6% fast - the user's "you can hear ours is faster than it should be" on effect 02. The
  // default 120 BPM the decoder writes when a stream never sets a tempo is also wrong by 8.5% for
  // effects, which is why this rewrite is needed at all rather than just deleting the old constant.
  //
  // Effect streams do not set a tempo: `$D2` (the tempo command) returns early for sound-effect
  // channels (`$0CFE: CMP X,#$10 / BCS` -> RET), so the synthetic 120 BPM event the decoder inserts is
  // the only one there is and it must be replaced. Songs are decoded by a different entry point and are
  // untouched. Effects from this cartridge were never authored against a song tempo to inherit: the
  // tick clock above is fixed hardware timing.
  for (auto& track : decoded.value.tracks) {
    for (auto& e : track.events) {
      if (e.opcode != 0xE8) continue;
      const std::uint16_t period = ff7PeriodForBpm(60.0 / (48.0 * kFf4SfxTickSeconds));
      e.raw[0] = static_cast<std::uint8_t>(period & 0xFF);
      e.raw[1] = static_cast<std::uint8_t>((period >> 8) & 0xFF);
      e.operand = period;
    }
  }
  decoded.value.diagnostics.push_back(
      "sound effect " + sfxTitle(found->index) +
      ": decoded from the resident FF4 effect bank at ARAM $B300 (ROM 0x022258), table at ROM "
      "0x0239CC, " + std::to_string(found->voices.size()) + " voice(s)");
  if (tuningBootTableCopied) {
    char tuning[192];
    std::snprintf(tuning, sizeof tuning,
                  "sound effect %s: tuning table ARAM $FF00 = [%u %u %u %u %u %u %u %u] copied from the "
                  "supplied FF4 reference snapshot; the key-on pitch code multiplies every note's register "
                  "by it and the synthesised image would otherwise read zeros",
                  sfxTitle(found->index).c_str(), static_cast<unsigned>(aram[0xFF00]),
                  static_cast<unsigned>(aram[0xFF01]), static_cast<unsigned>(aram[0xFF02]),
                  static_cast<unsigned>(aram[0xFF03]), static_cast<unsigned>(aram[0xFF04]),
                  static_cast<unsigned>(aram[0xFF05]), static_cast<unsigned>(aram[0xFF06]),
                  static_cast<unsigned>(aram[0xFF07]));
    decoded.value.diagnostics.push_back(tuning);
  }
  {
    char octave[240];
    std::snprintf(octave, sizeof octave,
                  "sound effect %s: the effect tracks start at octave %u, the reference snapshot's SFX "
                  "channel cells ($02DC/$02DE = %u/%u); the song default is %d and most effect streams do "
                  "not set $DA before their first note, so a 6 here plays the opening notes an octave low",
                  sfxTitle(found->index).c_str(), static_cast<unsigned>(decodeOptions.initialOctave),
                  static_cast<unsigned>(sfxOctaveCells[0]), static_cast<unsigned>(sfxOctaveCells[1]),
                  kFf4OctaveStart);
    decoded.value.diagnostics.push_back(octave);
  }
  if (seededSamples > 0) {
    char sample[240];
    std::snprintf(sample, sizeof sample,
                  "sound effect %s: %zu voice(s) start on the reference snapshot's SFX sample cell "
                  "($02DD/$02DF = %u/%u) because their first note precedes any $DB; the model's default "
                  "program 0 is otherwise what they would key with",
                  sfxTitle(found->index).c_str(), seededSamples,
                  static_cast<unsigned>(sfxSampleCells[0]), static_cast<unsigned>(sfxSampleCells[1]));
    decoded.value.diagnostics.push_back(sample);
  }
  if (!found->verified) {
    decoded.value.diagnostics.push_back("this effect is offered with a caveat: " + found->caveat);
  }
  return decoded;
}

// --- FF5 -------------------------------------------------------------------------------------
//
// Resident block ARAM $2C00..$4800 == ROM 0x041F97..0x043B97; the first 0x400 bytes are 256 entries
// of (u16, u16) and the streams follow at block offset 0x400 (ARAM $3000).
constexpr std::uint32_t kFf5SfxBlockRom = 0x041F97;
constexpr std::size_t kFf5SfxBlockBytes = 0x1C00;
constexpr std::uint16_t kFf5SfxBlockAram = 0x2C00;
constexpr std::size_t kFf5SfxTableBytes = 0x400;
constexpr std::uint16_t kFf5SfxDataAram = 0x3000;
constexpr int kFf5SfxCount = 256;
constexpr std::size_t kFf5OperandWidthTableAram = 0x1887;

bool inFf5SfxData(std::uint16_t address) {
  return address >= kFf5SfxDataAram &&
         static_cast<std::uint32_t>(address) < kFf5SfxBlockAram + kFf5SfxBlockBytes;
}

std::vector<SnesSfxEffect> ff5SoundEffects(std::span<const std::uint8_t> rom) {
  std::vector<SnesSfxEffect> out;
  if (!probeFf5Rom(rom).isFf5Rom) return out;
  if (rom.size() < kFf5SfxBlockRom + kFf5SfxBlockBytes) return out;
  if (kFf5DriverImage.size() < kFf5OperandWidthTableAram + 46) return out;
  const std::span<const std::uint8_t> block = rom.subspan(kFf5SfxBlockRom, kFf5SfxBlockBytes);
  const std::span<const std::uint8_t> table = block.first(kFf5SfxTableBytes);
  const std::span<const std::uint8_t> operandWidths = kFf5DriverImage.subspan(kFf5OperandWidthTableAram, 46);

  int entries = 0;
  int inBank = 0;
  for (int id = 0; id < kFf5SfxCount; ++id) {
    const std::uint16_t first = sfxU16(table, static_cast<std::size_t>(4 * id));
    const std::uint16_t second = sfxU16(table, static_cast<std::size_t>(4 * id + 2));
    if (first == 0) continue;
    ++entries;
    if (inFf5SfxData(first)) ++inBank;
    if (second != 0 && inFf5SfxData(second)) ++inBank;
  }
  if (entries < 100 || inBank < entries) return out;

  for (int id = 0; id < kFf5SfxCount; ++id) {
    const std::size_t at = static_cast<std::size_t>(4 * id);
    const std::uint16_t first = sfxU16(table, at);
    if (first == 0) continue;
    const std::uint16_t second = sfxU16(table, at + 2);
    std::vector<std::uint16_t> voices;
    voices.push_back(first);
    if (second != 0 && second != first) voices.push_back(second);
    SnesSfxEffect effect;
    effect.index = id;
    effect.romAddress = kFf5SfxBlockRom + (static_cast<std::size_t>(first) - kFf5SfxBlockAram);
    for (const std::uint16_t voice : voices) {
      const SfxStreamWalk walk =
          walkSfxStream(block, static_cast<std::size_t>(voice) - kFf5SfxBlockAram, operandWidths,
                        static_cast<std::uint8_t>(0xD2), kFf5SfxEndOpcodes);
      effect.voices.push_back(voice);
      effect.voiceBytes.push_back(walk.bytes);
      effect.byteLength += walk.bytes;
      if (!walk.terminated) {
        effect.verified = false;
        effect.caveat = "the stream at ARAM $" + std::to_string(voice) +
                        " does not walk to the driver's End opcode";
      }
    }
    out.push_back(std::move(effect));
  }
  return out;
}

base::Result<akseq::codec::akao::Sequence> ff5DecodeRomSoundEffect(
    std::span<const std::uint8_t> rom, int sfxIndex, const SnesImportOptions& options) {
  const std::vector<SnesSfxEffect> effects = ff5SoundEffects(rom);
  const auto found = std::find_if(effects.begin(), effects.end(),
                                  [sfxIndex](const SnesSfxEffect& e) { return e.index == sfxIndex; });
  if (found == effects.end()) {
    return {akseq::codec::akao::Sequence{},
            base::Error{base::Code::NoSequence,
                        "FF5: no sound effect with index " + std::to_string(sfxIndex) +
                            " in this ROM"}};
  }
  if (rom.size() < kFf5SfxBlockRom + kFf5SfxBlockBytes) {
    return {akseq::codec::akao::Sequence{},
            base::Error{base::Code::TooSmall, "FF5: the ROM is too small to hold the effect bank"}};
  }
  std::vector<std::uint8_t> spc = makeSfxSpc(sfxTitle(found->index));
  std::span<std::uint8_t> aram = sfxSpcAram(spc);
  // The driver image is the shared generated one (the same bytes every FF5 song decode starts from);
  // it carries the operand-width and note-length tables the decoder locates by pattern.
  if (kFf5DriverImage.empty() || kFf5DriverImage.size() > aram.size()) {
    return {akseq::codec::akao::Sequence{},
            base::Error{base::Code::CorruptHeader, "FF5: the generated driver image is unavailable"}};
  }
  std::memcpy(aram.data(), kFf5DriverImage.data(), kFf5DriverImage.size());
  std::memcpy(aram.data() + kFf5SfxBlockAram,
              rom.data() + kFf5SfxBlockRom, kFf5SfxBlockBytes);
  // THE STREAMS ARE COPIED TO SCRATCH ARAM BEFORE DECODING, and the reason is the snapshot probe,
  // not the effect data. `decodeFf5SpcSong` identifies an FF5 image by its eight zero-page pointers:
  // at least two distinct in-region starts whose minimum gap is 8 bytes. An effect's real streams can
  // be 1 to 7 bytes apart (measured over the table: many pairs are closer than 8), and a one-voice
  // effect leaves one pointer -- both are legitimate effects the probe would refuse. So each voice's
  // bytes are copied UNCHANGED to a scratch region with the starts spaced, and the pointers name the
  // copies. This is lossless because the FF5 effect streams contain no `$FA`/`$F9` jumps (measured
  // over every stream in the bank: 0 of them), so no address inside a stream depends on where it sits.
  constexpr std::uint16_t kFf5SfxScratchAram = 0x8000;
  constexpr std::uint16_t kFf5SfxScratchLimit = 0xC000;
  constexpr std::uint16_t kFf5SfxFillerAram = 0xC000;
  const std::span<const std::uint8_t> block = rom.subspan(kFf5SfxBlockRom, kFf5SfxBlockBytes);
  const std::span<const std::uint8_t> operandWidths =
      kFf5DriverImage.subspan(kFf5OperandWidthTableAram, 46);
  std::uint16_t scratch = kFf5SfxScratchAram;
  std::vector<std::uint16_t> startAddresses;
  for (const std::uint16_t voice : found->voices) {
    const std::size_t off = static_cast<std::size_t>(voice) - kFf5SfxBlockAram;
    const SfxStreamWalk walk = walkSfxStream(block, off, operandWidths,
                                             static_cast<std::uint8_t>(0xD2), kFf5SfxEndOpcodes);
    if (!walk.terminated || scratch + walk.bytes + 16 > kFf5SfxScratchLimit) {
      return {akseq::codec::akao::Sequence{},
              base::Error{base::Code::NoSequence,
                          "FF5: the sound effect's stream cannot be placed for the decode"}};
    }
    std::memcpy(aram.data() + scratch, block.data() + off, walk.bytes);
    startAddresses.push_back(scratch);
    // SPACED BY AT LEAST 16 BYTES so the probe's minimum-gap test sees distinct starts even when the
    // two source streams are adjacent bytes in the bank.
    scratch = static_cast<std::uint16_t>(
        scratch + std::max<std::size_t>(walk.bytes, 16));
  }
  // A filler pointer far from the copies makes the zero-page array pass the probe's well-spaced
  // requirement even when the effect has one voice or its two streams are adjacent. Its stream is a
  // single End byte, so it contributes no notes; the track it leaves is dropped below.
  aram[kFf5SfxFillerAram] = 0xFF;  // End
  for (std::size_t t = 0; t < startAddresses.size(); ++t) {
    sfxPutU16(aram, kFf5TrackPointerDp + 2 * t, startAddresses[t]);
  }
  sfxPutU16(aram, kFf5TrackPointerDp + 2 * startAddresses.size(), kFf5SfxFillerAram);
  // THE SONG IS DECODED WITH TRACK-START RECOVERY OFF, and this is not a shortcut: that recovery
  // exists because a REAL snapshot's dp pointers are live cursors into a song found by its relocation
  // header. Here the pointers ARE the effect's stream starts, written by this function, and a
  // recovery pass would replace them with whatever header-shaped bytes the synthetic image contains.
  // The decode is therefore `decodeFf5SpcSong` (recovery off) then the same converter the ROM path
  // uses, rather than `decodeFf5SpcToFf7` which hard-codes recovery on.
  Ff5DecodeOptions decodeOptions;
  decodeOptions.recoverTrueTrackStarts = false;
  // A synthesised image's `$FA`/`$F9` operands were not relocated by any loader, so the walk must use
  // the zero-page base -- the same marker `buildFf5SpcFromRom` sets by writing PC 0.
  decodeOptions.jumpBaseFromZeroPage = true;
  base::Result<Ff5Song> song = decodeFf5SpcSong(spc, decodeOptions);
  if (!song.ok()) return {akseq::codec::akao::Sequence{}, song.error};
  base::Result<akseq::codec::akao::Sequence> decoded =
      convertFf5SongToFf7(song.value, ff5Options(sfxDecodeOptions(options)));
  if (!decoded.ok()) return decoded;
  // THE WALK KEEPS A TRACK PER POINTER, so the scaffolding pointer and the six zero cells leave
  // placeholder tracks behind. Only the effect's own voices are the effect; drop every other track.
  if (decoded.value.tracks.size() > found->voices.size()) {
    decoded.value.tracks.resize(found->voices.size());
  }
  decoded.value.diagnostics.push_back(
      "sound effect " + sfxTitle(found->index) +
      ": decoded from the resident FF5 effect bank at ARAM $2C00 (ROM 0x041F97), " +
      std::to_string(found->voices.size()) + " voice(s)");
  if (!found->verified) {
    decoded.value.diagnostics.push_back("this effect is offered with a caveat: " + found->caveat);
  }
  return decoded;
}

// --- CHRONO TRIGGER (V4-CT) ---------------------------------------------------------------
//
// THE SAME ARCHITECTURE AS FF6, MOVED AND WITH DIFFERENT COMMAND WIDTHS. Chrono Trigger is a
// `Ff6Variant::ChronoTrigger` image to `probeFf6Rom` (docs/94), so its effects are reached through
// the ff6 driver's own two members -- the variant decides everything below. Measured
// (scratch/ctsfx/detect/probe_a..e, the evidence in docs/130):
//
//   effect table  256 x two LE u16 at ARAM $2F00 == ROM 0x07430B, copied up by the boot upload
//                 together with the streams: block = 0x400 table + 0x1400 streams, ARAM
//                 $2F00..$46FF == ROM 0x07430B..0x074B0B.
//   streams       ARAM $3300..$46FF. Walked with CT's OWN 60-byte command-length table (ROM
//                 0x073891 == driver base + $13CC): the command space starts at $C4 because
//                 0x100 - 60 = 0xC4, and CT's $FD is VolumeAlt (1 operand), NOT an End. The end
//                 opcodes are therefore {EB,EC,ED,EE,EF,FE,FF} -- FF6's set minus $FD.
//   voices        a word of 0 starts no voice. 181 ids have a first stream; 0x67 and 0x80 have a
//                 NULL first word and a valid SECOND word ($37B6 / $3A76), and their oracle captures
//                 show the driver's live cursor inside that second stream (dp $20 = $37BB / $3A85
//                 with dp $8E = the id) -- so a row is playable when EITHER word names a stream.
//                 That is exactly the pack's 183 .spc files. FLATTENED: 353 streams, 0 desyncs.
//   jumps         $E9/$EA are JumpToSfxLo/Hi: `E9 n` continues at word[$2F00+4n], `EA n` at
//                 +4n+2, and a null destination ends the voice. Measured over the 183 rows: 41 rows
//                 / 75 sites use them, 5 distinct destinations ($46EC and $46F0 -- the [0xFE] tail
//                 -- $4244, $424E, $3EFF); every flattened stream reaches an End with no cycle, max
//                 88 bytes. The music decoder treats $E9/$EA as a no-op, so the rows are FLATTENED
//                 here exactly as FF6's are; that is what lets the shared decoder read them.
//   loops         `$E2 LoopStart count` with count 0 is the driver's infinite loop. After
//                 flattening 53 rows carry one; the pack's [LOOPS] set (51) is a subset, the two
//                 extras being 0xE3 and 0xF4 (both "not used in events"). That 51/51 containment is
//                 the cross-check that the id -> table -> name join is right (docs/130 section 4).
//
// THE DECODE IS A SYNTHESISED MACHINE STATE, the FF6 route with CT's own layout: the real driver
// image at ARAM $0200, the real resident effect bank at $2F00, the flattened voices in a pool at
// $4A00, and a V4 header at $2000 (D = $2024, E = $5C24 -- CT's driver loads a song header at $2000
// and its track region at $2024). The existing `decodeFf6AramSongToFf7` then probes the image as the
// V4-CT variant (its ladder/table check) and converts with CT's own command meanings and tempo law.
constexpr std::uint32_t kCtSfxDriverRomFallback = 0x0724C5;  // where the CT cartridge keeps it
constexpr std::uint32_t kCtSfxBankRom = 0x07430B;
constexpr std::size_t kCtSfxBankBytes = 0x1800;
constexpr std::uint16_t kCtSfxBankAram = 0x2F00;
constexpr std::size_t kCtSfxTableBytes = 0x400;
constexpr std::uint16_t kCtSfxStreamAram = kCtSfxBankAram + static_cast<std::uint16_t>(kCtSfxTableBytes);
constexpr std::uint16_t kCtSfxStreamAramEnd =
    kCtSfxBankAram + static_cast<std::uint16_t>(kCtSfxBankBytes);
constexpr int kCtSfxCount = 256;
// 0x100 - 60: the driver's 60-byte command-length table covers $C4..$FF, so $C4 is where commands
// begin and every byte below it is a one-byte note. Derived, not transcribed (the FF6 constant
// `kFf6FirstCommand` happens to be the same value, but CT's table is the one this walk uses).
constexpr std::uint8_t kCtSfxFirstCommand = 0xC4;
constexpr std::array<std::uint8_t, 7> kCtSfxEndOpcodes{0xEB, 0xEC, 0xED, 0xEE,
                                                      0xEF, 0xFE, 0xFF};
// The synthetic V4 song: CT's driver loads the header at $2000 and the track region at $2024
// (kCtSongAramBase), so the header sits 0x24 bytes before the region exactly as V4 requires.
constexpr std::uint16_t kCtSfxTrackHeaderAram = 0x2000;
constexpr std::uint16_t kCtSfxTrackRegionAram = kCtSongAramBase;
constexpr std::uint16_t kCtSfxFlatPoolAram = 0x4A00;
// E: above the flattened pool and below the 64 KiB end. The span $2024..$5C24 (0x3C00) also covers
// the real effect bank copied at $2F00; a V4 song region may be that long (the capacity is 0xE3DC).
constexpr std::uint16_t kCtSfxRegionEndAram = 0x5C24;
constexpr std::size_t kCtSfxFlatMaxBytes = 0x800;
// The cartridge's boot-resident SFX samples are DIR slots 0..8 (scratch/ctsfx/HANDOFF.md section B,
// measured in all 183 oracle captures). A `$DC ProgramChange` operand IS the SRC slot for this
// driver, so a program outside 0..8 selects a sample the game loads per song -- EXCEPT slot 16, which is
// the driver's own pulse-width-modulated square wave (docs/94 section 6): the resident-SFX bank carries a
// synthesised row for it (docs/131 section 6), so it is served and must not be reported as a gap.
constexpr int kCtSfxResidentSlotCount = 9;
constexpr int kCtSfxPwmSlot = 16;
// THE SRCN A CT SOUND EFFECT'S VOICE STARTS ON, before its stream's first `$DC` (docs/130 section 5).
// The driver's SFX start leaves the voice on sample slot 2; a stream with no `$DC` therefore still keys
// slot 2. MEASURED from the Mesen traces (scratch/ctsfx/mcp/evidence): effect 0x4B voice 0 has no `$DC`
// and reads SRCN 2; 0xFE has none and reads SRCN 2. The 17 no-`$DC` effects are 00 04 06 08 40 4B 5C 75
// 7B 88 94 9D B0 D7 DF E7 FE. This is a SOUND-EFFECT-ONLY value: music passes 0 (no override).
constexpr int kCtSfxInitialProgram = 2;

static_assert(kCtSfxStreamAram == 0x3300, "the CT stream area's ARAM base moved");
static_assert(kCtSfxStreamAramEnd == 0x4700, "the CT stream area's ARAM end moved");
static_assert(kCtSfxTrackRegionAram == 0x2024, "CT's song track region moved");
static_assert(kCtSfxTrackHeaderAram + 0x24 == kCtSfxTrackRegionAram,
              "the V4 header must sit 0x24 bytes before its track region");
static_assert(kCtSfxFirstCommand + 60 == 0x100, "the CT command table covers $C4..$FF");

bool inCtSfxStreams(std::uint16_t address) {
  return address >= kCtSfxStreamAram &&
         static_cast<std::uint32_t>(address) < kCtSfxStreamAramEnd;
}

// Flatten one CT effect stream: copy its bytes, and where it ends in an `$E9`/`$EA` jump, resolve the
// destination through the effect table itself (CT's table base == the block base, so the entry is at
// `4*n` / `4*n+2` in the block) and continue with the target's bytes. Measured over the 183 rows: 5
// distinct destinations, no cycles, every row reaches an End at depth <= 8; the bounds make a future
// cycle a refusal rather than a hang. `programs` collects the `$DC` operands in execution order.
bool flattenCtSfxStream(std::span<const std::uint8_t> block, std::uint16_t startAram,
                        std::span<const std::uint8_t> operandWidths, std::vector<std::uint8_t>* out,
                        std::vector<int>* programs, int depth) {
  if (depth > 8 || out->size() > kCtSfxFlatMaxBytes) return false;
  if (startAram < kCtSfxBankAram) return false;
  std::size_t off = static_cast<std::size_t>(startAram) - kCtSfxBankAram;
  for (int guard = 0; guard < 4096; ++guard) {
    if (off >= block.size()) return false;
    const std::uint8_t op = block[off];
    if (op < kCtSfxFirstCommand) {
      out->push_back(op);
      ++off;
      continue;
    }
    if (std::find(kCtSfxEndOpcodes.begin(), kCtSfxEndOpcodes.end(), op) !=
        kCtSfxEndOpcodes.end()) {
      out->push_back(0xEB);  // a CT End (one byte, no operands): the flattened stream stops here
      return true;
    }
    if (op == 0xE9 || op == 0xEA) {  // JumpToSfxLo / JumpToSfxHi
      if (off + 1 >= block.size()) return false;
      const std::size_t operand = block[off + 1];
      const std::size_t tableAt = 4 * operand + (op == 0xE9 ? 0u : 2u);
      if (tableAt + 2 > block.size()) return false;
      const std::uint16_t destination = sfxU16(block, tableAt);
      if (destination == 0) {  // the handler treats a null destination as End
        out->push_back(0xEB);
        return true;
      }
      if (!inCtSfxStreams(destination)) return false;
      return flattenCtSfxStream(block, destination, operandWidths, out, programs, depth + 1);
    }
    const std::size_t index = static_cast<std::size_t>(op) - kCtSfxFirstCommand;
    if (index >= operandWidths.size()) return false;
    const std::size_t length = 1u + operandWidths[index];
    if (off + length > block.size()) return false;
    if (op == 0xDC && length >= 2) programs->push_back(block[off + 1]);  // ProgramChange == SRCN
    out->insert(out->end(), block.begin() + static_cast<std::ptrdiff_t>(off),
                block.begin() + static_cast<std::ptrdiff_t>(off + length));
    off += length;
  }
  return false;
}

std::vector<SnesSfxEffect> ctSoundEffects(std::span<const std::uint8_t> rom) {
  std::vector<SnesSfxEffect> out;
  const Ff6RomProbe probe = probeFf6Rom(rom);
  if (!probe.isFf6Rom || probe.variant != Ff6Variant::ChronoTrigger) return out;
  if (rom.size() < kCtSfxBankRom + kCtSfxBankBytes) return out;
  const std::span<const std::uint8_t> block = rom.subspan(kCtSfxBankRom, kCtSfxBankBytes);
  const std::span<const std::uint8_t> operandWidths =
      ff6DocumentedCommandLengthsForVariant(Ff6Variant::ChronoTrigger);
  if (operandWidths.size() < 60) return out;

  // THE TABLE IS ACCEPTED ONLY IF EVERY NON-ZERO WORD LANDS IN THE RESIDENT STREAM AREA. The ROM
  // offsets above are this image family's; a revision whose bank moved must answer "no effects
  // detected" rather than walk whatever happens to sit at those offsets. MEASURED on the CT
  // cartridge: 183 rows with at least one valid word, 0 words outside the stream area.
  int entries = 0;
  int outside = 0;
  for (int id = 0; id < kCtSfxCount; ++id) {
    const std::uint16_t first = sfxU16(block, static_cast<std::size_t>(4 * id));
    const std::uint16_t second = sfxU16(block, static_cast<std::size_t>(4 * id + 2));
    if (first != 0) {
      ++entries;
      if (!inCtSfxStreams(first)) ++outside;
    }
    if (second != 0) {
      if (!inCtSfxStreams(second)) ++outside;
    }
  }
  if (entries < 150 || outside != 0) return out;

  for (int id = 0; id < kCtSfxCount; ++id) {
    const std::size_t at = static_cast<std::size_t>(4 * id);
    const std::uint16_t first = sfxU16(block, at);
    const std::uint16_t second = sfxU16(block, at + 2);
    // A ROW IS PLAYABLE WHEN EITHER WORD NAMES A STREAM. 0x67 and 0x80 have a null first word and a
    // valid second one; the driver starts the voice that exists, and the oracle captures show it
    // (docs/130 section 3), so they are listed rather than dropped.
    std::vector<std::uint16_t> voices;
    if (first != 0 && inCtSfxStreams(first)) voices.push_back(first);
    if (second != 0 && second != first && inCtSfxStreams(second)) voices.push_back(second);
    if (voices.empty()) continue;

    SnesSfxEffect effect;
    effect.index = id;
    const bool firstValid = first != 0 && inCtSfxStreams(first);
    effect.secondWordOnly = !firstValid;
    effect.romAddress = kCtSfxBankRom + (static_cast<std::size_t>(voices.front()) - kCtSfxBankAram);
    const char* name = ctSfxOracleNameFor(id);
    effect.title = name != nullptr ? name : sfxTitle(id);
    std::vector<int> programs;
    for (const std::uint16_t voice : voices) {
      std::vector<std::uint8_t> flat;
      const bool ok = flattenCtSfxStream(block, voice, operandWidths, &flat, &programs, 0);
      // `voices` holds the SOURCE addresses; the byte count is the flattened (executed) extent, as
      // for FF6.
      effect.voices.push_back(voice);
      effect.voiceBytes.push_back(flat.size());
      effect.byteLength += flat.size();
      if (!ok) {
        effect.verified = false;
        effect.caveat = "the stream at ARAM $" + std::to_string(voice) +
                        " contains a sound-effect jump this build cannot follow";
      }
    }
    std::sort(programs.begin(), programs.end());
    programs.erase(std::unique(programs.begin(), programs.end()), programs.end());
    for (const int program : programs) {
      // Slot 16 is the driver's PWM pulse: the resident-SFX bank synthesises its row (docs/131 section 6),
      // so only the per-song sample slots beyond the resident set are a genuine coverage gap.
      if (program == kCtSfxPwmSlot) continue;
      if (program < 0 || program >= kCtSfxResidentSlotCount) effect.nonResidentPrograms.push_back(program);
    }
    out.push_back(std::move(effect));
  }
  return out;
}

base::Result<akseq::codec::akao::Sequence> ctDecodeRomSoundEffect(
    std::span<const std::uint8_t> rom, int sfxIndex, const SnesImportOptions& options) {
  const std::vector<SnesSfxEffect> effects = ctSoundEffects(rom);
  const auto found = std::find_if(effects.begin(), effects.end(),
                                  [sfxIndex](const SnesSfxEffect& e) { return e.index == sfxIndex; });
  if (found == effects.end()) {
    return {akseq::codec::akao::Sequence{},
            base::Error{base::Code::NoSequence,
                        "Chrono Trigger: no sound effect with index " + std::to_string(sfxIndex) +
                            " in this ROM"}};
  }
  const Ff6RomProbe probe = probeFf6Rom(rom);
  if (!probe.isFf6Rom || probe.variant != Ff6Variant::ChronoTrigger) {
    return {akseq::codec::akao::Sequence{},
            base::Error{base::Code::BadSignature,
                        "Chrono Trigger: this image is not the V4-CT driver's"}};
  }
  if (probe.driverRomBase == kFf6DriverBaseUnknown) {
    return {akseq::codec::akao::Sequence{},
            base::Error{base::Code::BadSignature,
                        "Chrono Trigger: the V4-CT driver image was not located in this ROM"}};
  }
  if (rom.size() < kCtSfxBankRom + kCtSfxBankBytes) {
    return {akseq::codec::akao::Sequence{},
            base::Error{base::Code::TooSmall,
                        "Chrono Trigger: the ROM is too small to hold the effect bank"}};
  }
  const std::span<const std::uint8_t> block = rom.subspan(kCtSfxBankRom, kCtSfxBankBytes);
  const std::span<const std::uint8_t> operandWidths =
      ff6DocumentedCommandLengthsForVariant(Ff6Variant::ChronoTrigger);

  // 1. The machine state: the real driver image at ARAM $0200, the real resident effect bank at $2F00.
  if (static_cast<std::size_t>(probe.driverRomBase) + kCtDriverImageBytes > rom.size()) {
    return {akseq::codec::akao::Sequence{},
            base::Error{base::Code::TooSmall,
                        "Chrono Trigger: the driver image runs past the end of the ROM"}};
  }
  std::vector<std::uint8_t> image(0x10000, 0);
  const std::span<std::uint8_t> aram(image);
  std::memcpy(aram.data() + kFf6DriverAramBase, rom.data() + probe.driverRomBase,
              kCtDriverImageBytes);
  std::memcpy(aram.data() + kCtSfxBankAram, block.data(), kCtSfxBankBytes);

  // 2. Flatten each voice into the synthetic song's region, and remember where it went.
  std::size_t pool = kCtSfxFlatPoolAram;
  std::vector<std::uint16_t> flatAddresses;
  for (const std::uint16_t source : found->voices) {
    std::vector<std::uint8_t> flat;
    std::vector<int> programs;
    if (!flattenCtSfxStream(block, source, operandWidths, &flat, &programs, 0)) {
      return {akseq::codec::akao::Sequence{},
              base::Error{base::Code::NoSequence,
                          "Chrono Trigger: the sound effect's stream at ARAM $" +
                              std::to_string(source) + " contains a jump this build cannot follow"}};
    }
    if (pool + flat.size() > kCtSfxRegionEndAram) {
      return {akseq::codec::akao::Sequence{},
              base::Error{base::Code::TooSmall,
                          "Chrono Trigger: the flattened effect does not fit in the synthetic song "
                          "region"}};
    }
    std::memcpy(aram.data() + pool, flat.data(), flat.size());
    flatAddresses.push_back(static_cast<std::uint16_t>(pool));
    pool += flat.size();
  }

  // 3. The V4 header the decoder validates: D = CT's track region, E = end, eight track pointers, and
  // the header itself 0x24 bytes before the region. A pointer equal to E is this format's NULL, so the
  // unused voices are E. The second pointer set is mirrored, as docs/49 section 14.5 measured the
  // cartridge does.
  sfxPutU16(aram, kCtSfxTrackHeaderAram, kCtSfxTrackRegionAram);
  sfxPutU16(aram, kCtSfxTrackHeaderAram + 2, kCtSfxRegionEndAram);
  for (int track = 0; track < 8; ++track) {
    const std::uint16_t pointer =
        static_cast<std::size_t>(track) < flatAddresses.size()
            ? flatAddresses[static_cast<std::size_t>(track)]
            : kCtSfxRegionEndAram;
    sfxPutU16(aram, kCtSfxTrackHeaderAram + 4 + 2 * static_cast<std::size_t>(track), pointer);
    sfxPutU16(aram, kCtSfxTrackHeaderAram + 20 + 2 * static_cast<std::size_t>(track), pointer);
  }

  // 4. The existing V4-CT ARAM decoder + converter (the same call a CT snapshot takes).
  //
  // AND WITH THE DRIVER'S INITIAL SRCN. A V4-CT sound effect's voice starts on sample slot 2 and only a
  // `$DC` in the stream changes it; the 17 no-`$DC` effects (00 04 06 08 40 4B 5C 75 7B 88 94 9D B0 D7
  // DF E7 FE) therefore play slot 2 on hardware. MEASURED from the Mesen traces (scratch/ctsfx/mcp/
  // evidence): effect 0x4B voice 0 has no `$DC` and reads SRCN 2, and 0xFE reads SRCN 2. The decoder's
  // `initialProgram` is 0 for every music decode, so this is the only path that changes.
  Ff6ConvertOptions convertOptions = ff6Options(sfxDecodeOptions(options));
  convertOptions.initialProgram = kCtSfxInitialProgram;
  convertOptions.ctEffectPlayer = true;  // docs/152: the effect player's $DF is not a sustain level
  base::Result<akseq::codec::akao::Sequence> decoded =
      decodeFf6AramSongToFf7(aram, convertOptions);
  if (!decoded.ok()) return decoded;
  // AND THE EFFECT PLAYER'S OWN ECHO, WHICH IS A DRIVER CONSTANT, NOT A SONG ONE. The converter's
  // fallback above carries the FF6 corpus echo (EFB $64, EVOL $19) because a ROM-side FF6 song has no
  // registers to read; the CT sound-effect captures DO. In all 183 oracle captures' DSP state the
  // effect player's echo is identical: EDL 5 (80 ms), EFB $41 (65/128 = 0.508), EVOL $14/$14
  // (20/128 = 0.156), FIR C0 $7F (127, near-unity) with taps 1..7 zero, and per-voice EON following the
  // effect's own $D4 routing (which the per-track 0xC2/0xC3 cues already carry). The corpus fallback's
  // 0.78 feedback ring 10 dB hotter at the tenth 80 ms tap and was the dominant audible defect of the
  // whole-set comparison (measured 2026-10-28: effect 03's tail ran 1.5 s against the hardware's none).
  {
    akseq::codec::akao::SnesEchoState& echo = decoded.value.snesEcho;
    echo.present = true;
    echo.enabled = true;
    echo.delay = 5;
    echo.feedback = 0x41;
    echo.volume = 0x14;
    echo.fir = {0x7F, 0, 0, 0, 0, 0, 0, 0};
    echo.source =
        "Chrono Trigger effect player: EDL 5, EFB $41, EVOL $14, FIR C0 $7F -- constant in all 183 "
        "sound-effect oracle captures' DSP registers (measured 2026-10-28); routing is the effect's "
        "own $D4 per-voice sends";
  }
  decoded.value.diagnostics.push_back(
      std::string("sound effect ") + (found->title.empty() ? sfxTitle(found->index) : found->title) +
      ": decoded from the resident Chrono Trigger (V4-CT) effect bank at ARAM $2F00 (ROM 0x07430B), " +
      std::to_string(found->voices.size()) + " voice(s), $E9/$EA jumps flattened");
  if (found->secondWordOnly) {
    decoded.value.diagnostics.push_back(
        "this row's first table word at ARAM $2F00 is null: the cartridge starts only its SECOND "
        "stream, which this decode places as the effect's first track (measured from the oracle "
        "capture's live cursor; docs/130 section 3)");
  }
  if (!found->nonResidentPrograms.empty()) {
    std::string programs;
    for (const int program : found->nonResidentPrograms) {
      if (!programs.empty()) programs += ", ";
      programs += std::to_string(program);
    }
    decoded.value.diagnostics.push_back(
        "program(s) " + programs + " select per-song sample slots the cartridge does not hold resident " +
        "(not DIR slots 0..8 and not the slot-16 PWM pulse), so the resident-SFX bank cannot carry them: " +
        "the game loads those samples with the current song (docs/130 section 5, docs/131 section 6)");
  }
  if (!found->verified) {
    decoded.value.diagnostics.push_back("this effect is offered with a caveat: " + found->caveat);
  }
  // THE EFFECT PLAYER APPLIES THE FIRST SLIDE STEP AT KEY-ON (CT ONLY, measured). Effect 0x00 "Cursor
  // selection"'s 00.spc oracle saves KON=`0x80` PENDING on voice 7 with PITCH=7,030; the from-t0 capture says
  // voice 7 is the only voice that sounds and its first audible pitch is 7,030; the decoded note's own base is
  // 5,716 (slot 2's measured tuning word at key 77). 7,030 - 5,716 is exactly one step of the effect's `$C8
  // (12,+24)` register slide, so the driver has advanced the slide once by the time the note keys on. Music
  // decode does NOT set this (there the note starts at its own base; see the Lavos series in docs/94 6C2).
  // The fact lives on the Sequence because the Player builds cues from the sequence alone, and monitor, MCP
  // render and WAV export all use that same Player.
  decoded.value.snesSfxFirstSlideAtKeyOn = true;
  decoded.value.diagnostics.push_back(
      "the effect player applies the first slide step at key-on (measured: the 00.spc oracle saves PITCH "
      "7,030 with KON pending on voice 7, one $C8 step above the note's 5,716 base), so a slide armed before "
      "the track's first note starts one step in");
  return decoded;
}

// --- FF6 -------------------------------------------------------------------------------------
//
// Resident block ARAM $2C00..$4800 == ROM 0x05205E..0x053C5E; 256 table entries then streams at block
// offset 0x400 (ARAM $3000). The driver's $E9/$EA commands are jumps INTO this table, and an effect's
// stream may end with one; the decoder treats $E9/$EA as a no-op, so each effect is FLATTENED here --
// the jump is followed and the target's bytes are appended -- before it is handed to the decoder.
constexpr std::uint32_t kFf6SfxBlockRom = 0x05205E;
constexpr std::size_t kFf6SfxBlockBytes = 0x1C00;
constexpr std::uint16_t kFf6SfxBlockAram = 0x2C00;
constexpr std::size_t kFf6SfxTableBytes = 0x400;
constexpr std::uint16_t kFf6SfxDataAram = 0x3000;
constexpr std::uint16_t kFf6SfxTableAram = 0x2C00;
constexpr int kFf6SfxCount = 256;
constexpr std::uint16_t kFf6TrackRegionAram = 0x1C24;
constexpr std::uint16_t kFf6TrackHeaderAram = kFf6TrackRegionAram - 0x24;
// The flattened streams are placed inside the synthetic song's own region, above the effect bank.
constexpr std::uint16_t kFf6SfxFlatPoolAram = 0x4A00;
// The synthetic song region: D = $1C24, span = 0x4000 (E = $5C24). Long enough that every voice
// pointer (in the $4A00 pool) is inside the region the V4 header describes, and short enough to fit.
constexpr std::uint16_t kFf6SfxRegionSpan = 0x4000;
constexpr std::size_t kFf6SfxFlatMaxBytes = 0x800;

bool inFf6SfxData(std::uint16_t address) {
  return address >= kFf6SfxDataAram &&
         static_cast<std::uint32_t>(address) < kFf6SfxBlockAram + kFf6SfxBlockBytes;
}

// Flatten one FF6 effect stream: copy its bytes, and where it ends in an `$E9`/`$EA` jump, follow the
// table and continue with the target's bytes. The bank's jump graph was measured acyclic for every
// effect (docs/127), so the recursion terminates; the depth and size bounds turn any future cycle
// into a refusal rather than a hang.
bool flattenFf6SfxStream(std::span<const std::uint8_t> block, std::uint16_t startAram,
                         std::span<const std::uint8_t> operandWidths, std::vector<std::uint8_t>* out,
                         int depth) {
  if (depth > 8 || out->size() > kFf6SfxFlatMaxBytes) return false;
  std::size_t off = static_cast<std::size_t>(startAram) - kFf6SfxBlockAram;
  for (int guard = 0; guard < 4096; ++guard) {
    if (off >= block.size()) return false;
    const std::uint8_t op = block[off];
    if (op < 0xC4) {
      out->push_back(op);
      ++off;
      continue;
    }
    if (std::find(kFf6SfxEndOpcodes.begin(), kFf6SfxEndOpcodes.end(), op) !=
        kFf6SfxEndOpcodes.end()) {  // End
      out->push_back(0xEB);
      return true;
    }
    if (op == 0xE9 || op == 0xEA) {
      const std::size_t operand = block[off + 1];
      const std::size_t tableAt = 4 * operand + (op == 0xE9 ? 0u : 2u);
      if (tableAt + 2 > block.size()) return false;
      const std::uint16_t destination = sfxU16(block, tableAt);
      if (destination == 0) {  // the handler treats a null destination as End
        out->push_back(0xEB);
        return true;
      }
      return flattenFf6SfxStream(block, destination, operandWidths, out, depth + 1);
    }
    const std::size_t index = static_cast<std::size_t>(op) - 0xC4;
    if (index >= operandWidths.size()) return false;
    const std::size_t length = 1u + operandWidths[index];
    if (off + length > block.size()) return false;
    out->insert(out->end(), block.begin() + static_cast<std::ptrdiff_t>(off),
                block.begin() + static_cast<std::ptrdiff_t>(off + length));
    off += length;
  }
  return false;
}

std::vector<SnesSfxEffect> ff6SoundEffects(std::span<const std::uint8_t> rom) {
  std::vector<SnesSfxEffect> out;
  const Ff6RomProbe probe = probeFf6Rom(rom);
  if (!probe.isFf6Rom) return out;
  // CHRONO TRIGGER IS A VARIANT OF THIS DRIVER, NOT A SEPARATE ONE (docs/94): the same member answers
  // for it, and the variant decides the bank, the command widths, the end set and the decode layout.
  if (probe.variant == Ff6Variant::ChronoTrigger) return ctSoundEffects(rom);
  if (probe.variant != Ff6Variant::FinalFantasy6) return out;
  if (rom.size() < kFf6SfxBlockRom + kFf6SfxBlockBytes) return out;
  const std::span<const std::uint8_t> block = rom.subspan(kFf6SfxBlockRom, kFf6SfxBlockBytes);
  const std::span<const std::uint8_t> table = block.first(kFf6SfxTableBytes);
  const std::span<const std::uint8_t> operandWidths = ff6DocumentedCommandLengths();
  if (operandWidths.size() < 46) return out;

  int entries = 0;
  int inBank = 0;
  for (int id = 0; id < kFf6SfxCount; ++id) {
    const std::uint16_t first = sfxU16(table, static_cast<std::size_t>(4 * id));
    const std::uint16_t second = sfxU16(table, static_cast<std::size_t>(4 * id + 2));
    if (first == 0) continue;
    ++entries;
    if (inFf6SfxData(first)) ++inBank;
    if (second != 0 && inFf6SfxData(second)) ++inBank;
  }
  if (entries < 200 || inBank < entries) return out;

  for (int id = 0; id < kFf6SfxCount; ++id) {
    const std::size_t at = static_cast<std::size_t>(4 * id);
    const std::uint16_t first = sfxU16(table, at);
    if (first == 0) continue;
    const std::uint16_t second = sfxU16(table, at + 2);
    std::vector<std::uint16_t> voices;
    voices.push_back(first);
    if (second != 0 && second != first) voices.push_back(second);
    SnesSfxEffect effect;
    effect.index = id;
    effect.romAddress = kFf6SfxBlockRom + (static_cast<std::size_t>(first) - kFf6SfxBlockAram);
    for (std::size_t v = 0; v < voices.size(); ++v) {
      std::vector<std::uint8_t> flat;
      const bool ok = flattenFf6SfxStream(block, voices[v], operandWidths, &flat, 0);
      // `voices` holds the SOURCE addresses: the decode flattens again from the ROM. The byte count
      // is what the row's `length` reports, so it is the flattened (executed) extent.
      effect.voices.push_back(voices[v]);
      effect.voiceBytes.push_back(flat.size());
      effect.byteLength += flat.size();
      if (!ok) {
        effect.verified = false;
        effect.caveat = "the stream at ARAM $" + std::to_string(voices[v]) +
                        " contains a sound-effect jump this build cannot follow";
      }
    }
    out.push_back(std::move(effect));
  }
  return out;
}

base::Result<akseq::codec::akao::Sequence> ff6DecodeRomSoundEffect(
    std::span<const std::uint8_t> rom, int sfxIndex, const SnesImportOptions& options) {
  // CHRONO TRIGGER'S ROW IS DECODED BY THE CT PATH (docs/130): the same V4 driver family, different
  // bank/table/layout. The variant is the probe's finding, never a caller's flag.
  const Ff6RomProbe imageProbe = probeFf6Rom(rom);
  if (imageProbe.isFf6Rom && imageProbe.variant == Ff6Variant::ChronoTrigger) {
    return ctDecodeRomSoundEffect(rom, sfxIndex, options);
  }
  const std::vector<SnesSfxEffect> effects = ff6SoundEffects(rom);
  const auto found = std::find_if(effects.begin(), effects.end(),
                                  [sfxIndex](const SnesSfxEffect& e) { return e.index == sfxIndex; });
  if (found == effects.end()) {
    return {akseq::codec::akao::Sequence{},
            base::Error{base::Code::NoSequence,
                        "FF6: no sound effect with index " + std::to_string(sfxIndex) +
                            " in this ROM"}};
  }
  const Ff6RomProbe probe = probeFf6Rom(rom);
  if (!probe.isFf6Rom || probe.driverRomBase == kFf6DriverBaseUnknown) {
    return {akseq::codec::akao::Sequence{},
            base::Error{base::Code::BadSignature,
                        "FF6: the V4 driver image was not located in this ROM"}};
  }
  if (rom.size() < kFf6SfxBlockRom + kFf6SfxBlockBytes) {
    return {akseq::codec::akao::Sequence{},
            base::Error{base::Code::TooSmall, "FF6: the ROM is too small to hold the effect bank"}};
  }
  const std::span<const std::uint8_t> block = rom.subspan(kFf6SfxBlockRom, kFf6SfxBlockBytes);
  const std::span<const std::uint8_t> operandWidths = ff6DocumentedCommandLengths();

  // 1. The machine state: the real driver image at ARAM $0200 and the real resident effect bank.
  std::vector<std::uint8_t> image(0x10000, 0);
  const std::span<std::uint8_t> aram(image);
  constexpr std::size_t kDriverCopyBytes = 0x1A00;  // through the static tables the probe reads
  if (probe.driverRomBase + kDriverCopyBytes > rom.size()) {
    return {akseq::codec::akao::Sequence{},
            base::Error{base::Code::TooSmall, "FF6: the driver image runs past the end of the ROM"}};
  }
  std::memcpy(aram.data() + kFf6DriverAramBase, rom.data() + probe.driverRomBase,
              kDriverCopyBytes);
  std::memcpy(aram.data() + kFf6SfxBlockAram, block.data(), kFf6SfxBlockBytes);

  // 2. Flatten each voice into the synthetic song's region, and remember where it went.
  std::size_t pool = kFf6SfxFlatPoolAram;
  std::vector<std::uint16_t> flatAddresses;
  for (const std::uint16_t source : found->voices) {
    std::vector<std::uint8_t> flat;
    if (!flattenFf6SfxStream(block, source, operandWidths, &flat, 0)) {
      return {akseq::codec::akao::Sequence{},
              base::Error{base::Code::NoSequence,
                          "FF6: the sound effect's stream at ARAM $" + std::to_string(source) +
                              " contains a jump this build cannot follow"}};
    }
    if (pool + flat.size() > kFf6TrackRegionAram + kFf6SfxRegionSpan) {
      return {akseq::codec::akao::Sequence{},
              base::Error{base::Code::TooSmall,
                          "FF6: the flattened effect does not fit in the synthetic song region"}};
    }
    std::memcpy(aram.data() + pool, flat.data(), flat.size());
    flatAddresses.push_back(static_cast<std::uint16_t>(pool));
    pool += flat.size();
  }

  // 3. The V4 header the decoder validates: D = the track region, E = end, eight track pointers, and
  // the header itself 0x24 bytes before the region. A pointer equal to E is this format's NULL, so the
  // unused voices are E. The region's span is set so every flattened voice address lies inside it.
  const std::uint16_t endAram = static_cast<std::uint16_t>(kFf6TrackRegionAram + kFf6SfxRegionSpan);
  sfxPutU16(aram, kFf6TrackHeaderAram, kFf6TrackRegionAram);
  sfxPutU16(aram, kFf6TrackHeaderAram + 2, endAram);
  for (int track = 0; track < 8; ++track) {
    const std::uint16_t pointer =
        static_cast<std::size_t>(track) < flatAddresses.size() ? flatAddresses[static_cast<std::size_t>(track)]
                                                              : endAram;
    sfxPutU16(aram, kFf6TrackHeaderAram + 4 + 2 * static_cast<std::size_t>(track), pointer);
    // The header's second pointer set is mirrored, as docs/49 section 14.5as measured the cartridge
    // does for 75 of its 77 songs; the decoder reads it but attaches no meaning to it.
    sfxPutU16(aram, kFf6TrackHeaderAram + 20 + 2 * static_cast<std::size_t>(track), pointer);
  }

  // 4. The existing FF6 ARAM decoder + converter.
  base::Result<akseq::codec::akao::Sequence> decoded =
      decodeFf6AramSongToFf7(aram, ff6Options(sfxDecodeOptions(options)));
  if (!decoded.ok()) return decoded;
  decoded.value.diagnostics.push_back(
      "sound effect " + sfxTitle(found->index) +
      ": decoded from the resident FF6 effect bank at ARAM $2C00 (ROM 0x05205E), " +
      std::to_string(found->voices.size()) + " voice(s), jumps flattened");
  if (!found->verified) {
    decoded.value.diagnostics.push_back("this effect is offered with a caveat: " + found->caveat);
  }
  return decoded;
}

// --- the N-SPC family (docs/132): three profiles, one snapshot reader -------------------------

bool ninSpcProbeSpcFor(NinSpcProfile wanted, std::span<const std::uint8_t> spc) {
  if (spc.size() < 0x100 + 0x10000 + 0x80) return false;
  const NinSpcProbe probe = probeNinSpcSpc(spc.subspan(0x100, 0x10000));
  return probe.isNinSpc && probe.profile == wanted;
}

base::Result<akseq::codec::akao::Sequence> ninSpcDecodeSpcFor(NinSpcProfile wanted,
                                                              std::span<const std::uint8_t> spc,
                                                              const SnesImportOptions&) {
  if (spc.size() < 0x100 + 0x10000 + 0x80) {
    return base::Result<akseq::codec::akao::Sequence>{
        {}, base::Error{base::Code::CorruptHeader, "N-SPC: the file is shorter than an SPC snapshot"}};
  }
  const NinSpcProbe probe = probeNinSpcSpc(spc.subspan(0x100, 0x10000));
  if (!probe.isNinSpc || probe.profile != wanted) {
    return base::Result<akseq::codec::akao::Sequence>{
        {},
        base::Error{base::Code::UnsupportedVersion,
                    std::string("N-SPC: this snapshot is ") +
                        (probe.isNinSpc ? ninSpcProfileName(probe.profile)
                                        : (probe.reason.empty() ? "not an N-SPC driver this build reads"
                                                                : probe.reason))}};
  }
  base::Result<NinSpcSong> song = decodeNinSpcSpc(spc);
  if (!song.ok()) return base::Result<akseq::codec::akao::Sequence>{ {}, song.error };
  return base::Result<akseq::codec::akao::Sequence>{ std::move(song.value.sequence), base::Error{} };
}

// WHICH ROWS THE MAPPING MODAL WOULD SHOW: the logical programs this snapshot's song actually
// names (its `$E0` bytes, resolved), so the user sees the instrument set the music uses rather
// than 128 table slots. `songIndex` is unused — a snapshot holds one song.
std::vector<int> ninSpcMappingRows(const NinSpcProfile wanted, std::span<const std::uint8_t> spc) {
  std::vector<int> rows;
  if (!ninSpcProbeSpcFor(wanted, spc)) return rows;
  base::Result<NinSpcSong> song = decodeNinSpcSpc(spc);
  if (!song.ok()) return rows;
  for (int logical = 0; logical < 0x80 && logical < static_cast<int>(song.value.programMap.size());
       ++logical) {
    if (song.value.programMap[static_cast<std::size_t>(logical)] >= 0) rows.push_back(logical);
  }
  return rows;
}

// WHAT TO CALL ONE OF THOSE ROWS. The instrument table carries no names, so a row is named by its
// own number and the sample slot it selects — a real fact from the snapshot, not a placeholder.
std::string ninSpcNameForRow(const NinSpcProfile wanted, std::span<const std::uint8_t> spc, int row) {
  if (!ninSpcProbeSpcFor(wanted, spc) || row < 0 || row >= 0x80) return {};
  base::Result<NinSpcSong> song = decodeNinSpcSpc(spc);
  if (!song.ok() || row >= static_cast<int>(song.value.instruments.size())) return {};
  const auto& slot = song.value.instruments[static_cast<std::size_t>(row)];
  if (!slot.used) return {};
  return "Instrument " + std::to_string(row) + " (SRCN " + std::to_string(slot.srcn) + ")";
}

bool ninSpcProbeSpcActr(std::span<const std::uint8_t> spc) {
  return ninSpcProbeSpcFor(NinSpcProfile::QuintetActR, spc);
}
bool ninSpcProbeSpcActr2(std::span<const std::uint8_t> spc) {
  return ninSpcProbeSpcFor(NinSpcProfile::QuintetActR2, spc);
}
bool ninSpcProbeSpcSmw(std::span<const std::uint8_t> spc) {
  return ninSpcProbeSpcFor(NinSpcProfile::Earlier, spc);
}
base::Result<akseq::codec::akao::Sequence> ninSpcDecodeSpcActr(
    std::span<const std::uint8_t> spc, const SnesImportOptions& options) {
  return ninSpcDecodeSpcFor(NinSpcProfile::QuintetActR, spc, options);
}
base::Result<akseq::codec::akao::Sequence> ninSpcDecodeSpcActr2(
    std::span<const std::uint8_t> spc, const SnesImportOptions& options) {
  return ninSpcDecodeSpcFor(NinSpcProfile::QuintetActR2, spc, options);
}
base::Result<akseq::codec::akao::Sequence> ninSpcDecodeSpcSmw(
    std::span<const std::uint8_t> spc, const SnesImportOptions& options) {
  return ninSpcDecodeSpcFor(NinSpcProfile::Earlier, spc, options);
}

std::vector<int> ninSpcMappingRowsActr(std::span<const std::uint8_t> image, int) {
  return ninSpcMappingRows(NinSpcProfile::QuintetActR, image);
}
std::vector<int> ninSpcMappingRowsActr2(std::span<const std::uint8_t> image, int) {
  return ninSpcMappingRows(NinSpcProfile::QuintetActR2, image);
}
std::vector<int> ninSpcMappingRowsSmw(std::span<const std::uint8_t> image, int) {
  return ninSpcMappingRows(NinSpcProfile::Earlier, image);
}
std::string ninSpcNameActr(std::span<const std::uint8_t> image, int, int row) {
  return ninSpcNameForRow(NinSpcProfile::QuintetActR, image, row);
}
std::string ninSpcNameActr2(std::span<const std::uint8_t> image, int, int row) {
  return ninSpcNameForRow(NinSpcProfile::QuintetActR2, image, row);
}
std::string ninSpcNameSmw(std::span<const std::uint8_t> image, int, int row) {
  return ninSpcNameForRow(NinSpcProfile::Earlier, image, row);
}

// --- the contract's two members, per driver --------------------------------------------------

std::vector<SnesImportSong> ff4ListSoundEffects(std::span<const std::uint8_t> rom) {
  return sfxSongsToImport(ff4SoundEffects(rom), "ff4");
}
std::vector<SnesImportSong> ff5ListSoundEffects(std::span<const std::uint8_t> rom) {
  return sfxSongsToImport(ff5SoundEffects(rom), "ff5");
}
std::vector<SnesImportSong> ff6ListSoundEffects(std::span<const std::uint8_t> rom) {
  return sfxSongsToImport(ff6SoundEffects(rom), "ff6");
}

}  // namespace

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
     ff4MappingRows, ff4NameForRow, ff4ListSoundEffects, ff4DecodeRomSoundEffect},
    {"ff5", "Final Fantasy V", ff5ProbeRom, ff5ProbeSpc, ff5ListSongs, ff5DecodeRomSong, ff5DecodeSpc,
     ff5MappingRows, ff5NameForRow, ff5ListSoundEffects, ff5DecodeRomSoundEffect},
    // FF6'S `probeSpc` AND `decodeSpc` ARE NULL, AND THAT IS THE DRIVER SAYING WHAT IT IS. A V4 song is
    // read from the cartridge; a snapshot is not an import path here (the user's constraint, and the
    // reason the whole sample library is being built from the ROM). Null is the contract's own way of
    // saying "this driver cannot do that", so the shell does not have to special-case the game.
    {"ff6", "Final Fantasy VI", ff6ProbeRom, nullptr, ff6ListSongs, ff6DecodeRomSong, nullptr,
     ff6MappingRows, ff6NameForRow, ff6ListSoundEffects, ff6DecodeRomSoundEffect},
    // THE N-SPC FAMILY (docs/132): snapshot-only readers — `probeRom`/`listSongs` are NULL because
    // a cartridge holds no SPC image this reader can walk (the game loads songs into ARAM at run
    // time; the ROM path is a later round's decision, and null is the contract's way of saying
    // so). Three ids, one per profile, because the id is what the default output target, the Song
    // List and the user's exports name.
    {"actraiser", "ActRaiser", nullptr, ninSpcProbeSpcActr, nullptr, nullptr, ninSpcDecodeSpcActr,
     ninSpcMappingRowsActr, ninSpcNameActr, nullptr, nullptr},
    {"actraiser2", "ActRaiser 2", nullptr, ninSpcProbeSpcActr2, nullptr, nullptr,
     ninSpcDecodeSpcActr2, ninSpcMappingRowsActr2, ninSpcNameActr2, nullptr, nullptr},
    {"smw", "Super Mario World", nullptr, ninSpcProbeSpcSmw, nullptr, nullptr, ninSpcDecodeSpcSmw,
     ninSpcMappingRowsSmw, ninSpcNameSmw, nullptr, nullptr},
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
