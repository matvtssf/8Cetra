// Akao Sequencer — the per-output-driver sound-library resolver (see target_library.h).
//
// The header states the contract and the user's request. This file is the data hunt: for each registered
// output driver it asks the local library cache first, then the app's game-data folders, then the loaded
// document, and builds the driver's own bank through the codec's already-tested builder for that family.
// Every family is a small function whose only job is to find that family's bytes and call its builder; the
// dispatch at the bottom is the one place that names a driver id.

#include "target_library.h"

#include "n64_preview.h"

#include "akseq/base/error.h"
#include "akseq/codec/akao/akao_ff8_import.h"
#include "akseq/codec/akao/akao_ff9_import.h"
#include "akseq/codec/n64/n64_import.h"
#include "akseq/codec/ps2/square_ps2_import.h"
#include "akseq/codec/smd/smd_import.h"
#include "akseq/codec/snes/akao_snes_rd_rom.h"
#include "akseq/codec/snes/akao_snes_v1.h"
#include "akseq/codec/snes/akao_snes_v3_rom.h"
#include "akseq/codec/snes/akao_snes_v4_rom.h"
#include "akseq/codec/snes/ct_rom_slot_map_generated.h"
#include "akseq/codec/snes/ff5_sample_library_generated.h"
#include "akseq/codec/snes/ff5_slot_map_generated.h"
#include "akseq/codec/snes/ff6_rom_songs_generated.h"
#include "akseq/codec/snes/konami_spc.h"
#include "akseq/codec/snes/lufia_rom.h"
#include "akseq/codec/snes/lufia_spc.h"
#include "akseq/codec/snes/mmx1_spc.h"
#include "akseq/codec/snes/mmx2_spc.h"
#include "akseq/codec/snes/ninspc_cart.h"
#include "akseq/codec/snes/ninspc_spc.h"
#include "akseq/codec/snes/snes_export_base.h"
#include "akseq/codec/snes/suzuki_spc.h"
#include "akseq/config/instrument_catalog.h"
#include "akseq/config/instrument_model.h"
#include "akseq/driver/driver_repository.h"
#include "akseq/psf/psf_file.h"
#include "akseq/codec/gc/gc_set.h"
#include "akseq/codec/wii/wii_import.h"
#include "akseq/driver/registry.h"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace akseq::ui {
namespace {

namespace fs = std::filesystem;
using akseq::play::AkaoBank;
using BankPtr = std::shared_ptr<const AkaoBank>;

// ---------------------------------------------------------------------------------------------------------
// Small filesystem helpers. Every one is read-only; the resolver never writes into a cache or a fixture.
// ---------------------------------------------------------------------------------------------------------

bool isDirectory(const fs::path& path) {
  std::error_code ec;
  return !path.empty() && std::filesystem::is_directory(path, ec);
}

bool isFile(const fs::path& path) {
  std::error_code ec;
  return !path.empty() && std::filesystem::is_regular_file(path, ec);
}

std::string lowerExtension(const fs::path& path) {
  std::string ext = path.extension().string();
  std::transform(ext.begin(), ext.end(), ext.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return ext;
}

// The regular files directly inside `dir` whose extension is one of `extensions`, name-sorted so a
// caller's choice is deterministic across runs and machines.
std::vector<fs::path> filesWithExtensions(const fs::path& dir,
                                          std::initializer_list<std::string_view> extensions) {
  std::vector<fs::path> found;
  if (!isDirectory(dir)) return found;
  std::error_code ec;
  for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
    std::error_code entryError;
    if (!entry.is_regular_file(entryError)) continue;
    const std::string ext = lowerExtension(entry.path());
    for (const std::string_view wanted : extensions) {
      if (ext == wanted) {
        found.push_back(entry.path());
        break;
      }
    }
  }
  std::sort(found.begin(), found.end());
  return found;
}

bool readFileBytes(const fs::path& path, std::vector<std::uint8_t>* out) {
  return isFile(path) && akseq::play::readFileBytes(path, *out) && !out->empty();
}

// A directory list for one family's game-data folders: each search root joined with `names`, in the roots'
// order. A root that IS the named folder answers directly (a caller can pass `.../FF9PSF` as its root).
std::vector<fs::path> gameFolders(const TargetLibrarySearch& search,
                                  std::initializer_list<const char*> names) {
  std::vector<fs::path> dirs;
  std::vector<fs::path> roots = search.roots;
  if (!search.songFolder.empty()) roots.push_back(search.songFolder);
  if (roots.empty()) {
    std::error_code ec;
    roots.push_back(std::filesystem::current_path(ec));
  }
  for (const char* name : names) {
    for (const fs::path& root : roots) {
      if (root.empty()) continue;
      if (root.filename() == name) {
        dirs.push_back(root);
        continue;
      }
      dirs.push_back(root / name);
    }
  }
  return dirs;
}

// The files the local library cache holds for a game/driver: the stored driver engine (when the cache has
// one) followed by every stored sound-bank file with one of `extensions`.
std::vector<fs::path> cacheFiles(std::string_view id,
                                 std::initializer_list<std::string_view> extensions) {
  std::vector<fs::path> files;
  const fs::path engine = akseq::driver::driverEnginePath(id);
  if (!engine.empty()) files.push_back(engine);
  for (const fs::path& bank : filesWithExtensions(akseq::driver::soundBankDirectory(id), extensions)) {
    files.push_back(bank);
  }
  return files;
}

// ---------------------------------------------------------------------------------------------------------
// PSF loading: the project's own chain+flatten pair, the same one every import path uses.
// ---------------------------------------------------------------------------------------------------------
bool loadPsfImage(const fs::path& path, std::vector<std::uint8_t>* image, std::uint32_t* loadVma,
                  std::string* detail) {
  auto chain = akseq::psf::loadChain(path);
  if (!chain.ok()) {
    *detail = "chain load failed (" + std::string(akseq::base::codeName(chain.error.code)) + "): " +
              chain.error.detail;
    return false;
  }
  auto program = akseq::psf::flatten(chain.value);
  if (!program.ok()) {
    *detail = "flatten failed: " + program.error.detail;
    return false;
  }
  *image = std::move(program.value.image);
  *loadVma = program.value.loadVma;
  if (image->empty() || *loadVma == 0) {
    *detail = "the PSF flattened to an empty program image";
    return false;
  }
  return true;
}

// A flat `{"<number>": "<text>"}` label file (the instrument catalogues' `names` kind), read into a map.
// The project keeps this shape for the per-game name tables, whose numbers are library positions rather
// than model programs; a missing or unreadable file answers an empty map, which every caller treats as
// "no names", never as an error.
std::map<int, std::string> readFlatNameJson(const fs::path& path) {
  std::map<int, std::string> names;
  if (path.empty() || !isFile(path)) return names;
  std::ifstream in(path);
  if (!in) return names;
  std::string line;
  while (std::getline(in, line)) {
    const auto colon = line.find(':');
    const auto q1 = line.find('"');
    if (colon == std::string::npos || q1 == std::string::npos) continue;
    const auto q2 = line.find('"', q1 + 1);
    const auto q3 = line.find('"', colon + 1);
    if (q2 == std::string::npos || q3 == std::string::npos) continue;
    const auto q4 = line.find('"', q3 + 1);
    if (q4 == std::string::npos) continue;
    try {
      names[std::stoi(line.substr(q1 + 1, q2 - q1 - 1))] = line.substr(q3 + 1, q4 - q3 - 1);
    } catch (...) {
      // A malformed line is left out rather than aborting the file; the row keeps its fallback wording.
    }
  }
  return names;
}

// ---------------------------------------------------------------------------------------------------------
// One label per articulation, derived from a program-indexed catalogue (ff7's instruments/ff7.instruments.json).
// The catalogue is program-keyed, so the only honest join is through the bank's own program map: for each
// program the catalogue names, the articulation the Player would sound for it gets that name. A bank whose
// programMap is empty falls back to `program % count` (AkaoBank::articulationForProgram's documented rule),
// which is what the Player does too.
// ---------------------------------------------------------------------------------------------------------
std::vector<std::string> programIndexedRowNames(const AkaoBank& bank, std::string_view catalogueDriverId) {
  std::vector<std::string> names(bank.articulationCount());
  const akseq::config::InstrumentModel model =
      akseq::config::instrumentModelFromDriverCatalogue(catalogueDriverId);
  for (const akseq::config::Instrument& instrument : model.instruments) {
    if (instrument.name.empty()) continue;
    const std::size_t art = bank.articulationForProgram(instrument.program);
    if (art < names.size() && names[art].empty()) names[art] = instrument.name;
  }
  return names;
}

// A bank's own names, with the FF5-style "rows are library positions" join applied when the builder left
// them empty. The FF5 builder imports the whole cartridge library but names nothing; the library's names
// JSON is keyed by 1-based position, so row i is `names[i + 1]` in that file's vocabulary.
std::vector<std::string> bankRowNames(const AkaoBank& bank) {
  std::vector<std::string> names;
  names.reserve(bank.articulationCount());
  for (std::size_t art = 0; art < bank.articulationCount(); ++art) {
    names.push_back(bank.nameForArticulation(art));
  }
  return names;
}

bool anyNonEmpty(const std::vector<std::string>& names) {
  return std::any_of(names.begin(), names.end(), [](const std::string& name) { return !name.empty(); });
}

// THE GROUPED NAMES, for a bank that declares an `instrumentLayout` (FFX's WD bank): one name per REGION's
// articulation, from the instrument that owns the region. A bank with no layout answers all-empty.
std::vector<std::string> layoutRowNames(const AkaoBank& bank) {
  std::vector<std::string> names(bank.articulationCount());
  for (const akseq::config::BankInstrumentLayout& instrument : bank.instrumentLayout) {
    if (instrument.name.empty()) continue;
    for (const akseq::config::BankRegionLayout& region : instrument.regions) {
      if (region.articulation < 0) continue;
      const auto art = static_cast<std::size_t>(region.articulation);
      if (art < names.size() && names[art].empty()) names[art] = instrument.name;
    }
  }
  return names;
}

// THE LIBRARY ROWS AN FF5 SONG LOADS, ascending and deduped, from the recorded slot table. This is the same
// join `MainWindow::ff5BankWithNames` applies: `kFf5SlotMap[ordinal][slot]` is a 0-based library position and
// the names JSON is keyed 1-based. The bank's own builder puts the song's rows FIRST in this order, so row i
// of the built bank is `positions[i]` for i < positions.size().
std::vector<int> ff5LibraryPositions(int ordinal) {
  namespace snes = akseq::codec::snes;
  std::vector<int> positions;
  if (ordinal < 0 || ordinal >= snes::kFf5SlotMapRows) return positions;
  for (const std::int16_t position : snes::kFf5SlotMap[static_cast<std::size_t>(ordinal)]) {
    if (position < 0 || position >= static_cast<int>(snes::kFf5LibrarySampleCount)) continue;
    positions.push_back(static_cast<int>(position));
  }
  std::sort(positions.begin(), positions.end());
  positions.erase(std::unique(positions.begin(), positions.end()), positions.end());
  return positions;
}

// =========================================================================================================
// FF7 — the project image's own bank. This is the one target whose library is ALWAYS in memory: every
// non-FF7 import keeps an FF7 host image in `flattened_`, and the bank is `AkaoBank::find` on it, exactly
// the call `Playback::load` makes. The fixture fallback exists for a session that has no project image yet
// (an N64 load clears it), and uses the same `FF7PSF/` folder the shell already resolves a host from.
// =========================================================================================================
TargetLibraryChoice ff7Library(const TargetLibrarySearch& search) {
  TargetLibraryChoice choice;
  choice.titleKey = "driver.title.ff7";
  const fs::path preferenceFile = "FF7PSF/101 The Prelude.minipsf";
  BankPtr bank;
  std::string detail;
  if (search.projectImage != nullptr && !search.projectImage->empty()) {
    if (auto found = AkaoBank::find(*search.projectImage)) {
      bank = std::make_shared<const AkaoBank>(std::move(*found));
      detail = "the loaded project (FF7 host) image's own bank, " +
               std::to_string(bank->articulationCount()) + " articulation(s)";
    } else {
      detail = "the loaded project image carries no A7 bank (AkaoBank::find found none)";
    }
  }
  if (bank == nullptr) {
    std::vector<fs::path> files = cacheFiles("ff7", {".minipsf", ".psf", ".psflib"});
    for (const fs::path& folder : gameFolders(search, {"FF7PSF"})) {
      const fs::path preferred = folder / preferenceFile.filename();
      if (isFile(preferred)) files.push_back(preferred);
      for (const fs::path& file : filesWithExtensions(folder, {".minipsf", ".psf"})) {
        files.push_back(file);
      }
    }
    for (const fs::path& file : files) {
      std::vector<std::uint8_t> image;
      std::uint32_t loadVma = 0;
      std::string loadDetail;
      if (!loadPsfImage(file, &image, &loadVma, &loadDetail)) continue;
      if (auto found = AkaoBank::find(image)) {
        bank = std::make_shared<const AkaoBank>(std::move(*found));
        detail = "the FF7 host image \"" + file.filename().string() + "\", " +
                 std::to_string(bank->articulationCount()) + " articulation(s)";
        break;
      }
    }
  }
  if (bank == nullptr) {
    choice.detail = "ff7 target: no project image and no FF7 PSF beside the app, so the FF7 sound library "
                    "could not be located";
    return choice;
  }
  choice.bank = bank;
  choice.rowNames = programIndexedRowNames(*bank, "ff7");
  choice.detail = detail;
  choice.built = true;
  choice.offerConvertOriginal = true;  // the host-image splice carries the kept bank into the file
  return choice;
}

// =========================================================================================================
// FF4 / FF5 / FF6 — the SNES AKAO trio. The existing path (docs/88 §9.3) built these from their fixture
// cartridges; this version keeps that and adds the local cache first, and it reuses the app-supplied export
// base for a build without the cartridge, which is what this checkout's tree has always done for FF5/FF6.
// =========================================================================================================
TargetLibraryChoice snesAkaoLibrary(std::string_view id, const TargetLibrarySearch& search,
                                    std::initializer_list<const char*> folders) {
  TargetLibraryChoice choice;
  const akseq::config::MusicSystemDriver* driver = akseq::config::driverById(id);
  choice.titleKey = driver != nullptr ? std::string(driver->title) : std::string("driver.unknown");
  const std::string target(id);

  std::vector<fs::path> cartridges = cacheFiles(id, {".sfc", ".smc", ".bin"});
  for (const fs::path& folder : gameFolders(search, folders)) {
    for (const fs::path& file : filesWithExtensions(folder, {".sfc", ".smc", ".bin"})) {
      cartridges.push_back(file);
    }
  }
  BankPtr bank;
  std::string detail;
  std::string ff5Title;
  std::filesystem::path sourceImagePath;
  std::string sourceImageKind;
  bool sourceImageIsSuppliedBase = false;
  // WHY THE CARTRIDGE ROUTE DID NOT ANSWER. The fallback below used to overwrite `detail` with its own story,
  // so "the app-supplied export base" was the ONLY thing a user or a check could see even when a cartridge had
  // been found and its bank builder had refused with a precise reason. The FF4 -> FF6 arrangement report
  // (2026-11-17) is the case: FF6SNES carries its cartridge, the bank came back from the supplied base, and
  // nothing said whether the ROM had even been tried.
  std::string cartridgeTried;
  std::string cartridgeDetail;
  std::size_t cartridgesSeen = 0;
  for (const fs::path& cartridge : cartridges) {
    std::vector<std::uint8_t> rom;
    if (!readFileBytes(cartridge, &rom)) continue;
    // A PLACEHOLDER IS NOT A CARTRIDGE (docs/177): some fixture sets carry 1-byte `.sfc` stand-ins.
    if (rom.size() < 0x80000) continue;
    ++cartridgesSeen;
    std::string buildDetail;
    std::string songTitle;
    if (target == "ff6") {
      // THE TITLE MUST COME FROM FF6'S OWN TABLE, NOT THE GENERIC SNES ONE. `buildFf6BankForImport` keys its
      // PER-SONG program map on `kFf6RomSongs`, and `listSnesSongs` is the generic cartridge table: feeding it
      // a generic title made the builder answer "the song is not one of the 77 in the ROM table" for EVERY
      // cartridge, so the FF6 target library ALWAYS fell back to the app-supplied export base - 19 unnamed
      // samples, no program->sample map, the AKAO default envelope $FF/$E0 and unity key 72 for every row.
      // That is the user's "an FF4 song arranged to FF6 has its samples out of tune and FF6's vibrato and
      // reverb templates are not used" (2026-11-17): the arrangement was mapping onto a placeholder bank, not
      // onto FF6's own instruments. Same shape as the FF5 branch below, which has always used its own table.
      if (akseq::codec::snes::kFf6RomSongs[0].title != nullptr) {
        songTitle = std::string(akseq::codec::snes::kFf6RomSongs[0].title);
      }
    } else if (target == "ff5") {
      // Same reason, different table: FF5's slot map is keyed by the snapshot's ordinal, so the library
      // route names the FIRST ROM song as its representative (the bank still carries every library row;
      // the song's own rows come first, which is what makes the row names below join positionally).
      if (!akseq::codec::snes::kFf5RomSongs.empty()) {
        songTitle = std::string(akseq::codec::snes::kFf5RomSongs.front().title);
      }
    }
    ff5Title = target == "ff5" ? songTitle : std::string();
    BankPtr built = akseq::play::akaoSnesBankForImport(
        id, rom, {}, songTitle.empty() ? nullptr : songTitle.c_str(), &buildDetail);
    if (built != nullptr && !built->empty()) {
      bank = std::move(built);
      sourceImagePath = cartridge;
      sourceImageKind = "rom";
      sourceImageIsSuppliedBase = false;
      detail = "the " + target + " cartridge \"" + cartridge.filename().string() + "\", " +
               std::to_string(bank->articulationCount()) + " articulation(s)";
      if (!songTitle.empty()) {
        detail += ", program map / row order from its first ROM song (\"" + songTitle + "\")";
      }
      break;
    }
    if (!buildDetail.empty()) {
      detail = buildDetail;
      cartridgeTried = cartridge.filename().string();
      cartridgeDetail = buildDetail;
    }
  }
  if (bank == nullptr) {
    const std::span<const std::uint8_t> supplied = akseq::codec::snes::suppliedSnesExportBase(id);
    if (!supplied.empty()) {
      std::string buildDetail;
      BankPtr built = akseq::play::buildSnesAutoBankForImport({}, supplied, &buildDetail);
      if (built != nullptr && !built->empty()) {
        bank = std::move(built);
        sourceImagePath.clear();
        sourceImageKind = "spc";
        sourceImageIsSuppliedBase = true;
        detail = "the app-supplied " + target + " export base (a complete reference .spc; " + buildDetail + ")";
        detail += " [cartridge candidate(s) read: " + std::to_string(cartridgesSeen) + "]";
        if (!cartridgeTried.empty()) {
          detail += "; THE CARTRIDGE ROUTE FAILED FIRST on \"" + cartridgeTried + "\": " + cartridgeDetail;
        }
      } else {
        detail = "the app-supplied " + target + " export base yielded no bank: " + buildDetail;
      }
    }
  }
  if (bank == nullptr) {
    choice.detail = target + " target: no cartridge and no usable supplied export base was found, so the " +
                    target + " sound library cannot be built" +
                    (detail.empty() ? std::string() : " (" + detail + ")");
    return choice;
  }
  choice.bank = bank;
  choice.rowNames = bankRowNames(*bank);
  if (target == "ff5" && !anyNonEmpty(choice.rowNames)) {
    // FF5's builder leaves the names empty. The whole-library rows are the library positions in ascending
    // order, with the representative song's own rows first (see the builder's own comment), and the names
    // JSON is a flat `{"<1-based position>": "<name>"}` map. The same positional join the shell's
    // `ff5BankWithNames` applies to a one-song bank is applied here to the library bank.
    const std::map<int, std::string> names = readFlatNameJson(
        akseq::config::instrumentCatalogPath("ff5", "names"));
    if (!names.empty()) {
      const std::vector<int> positions = ff5LibraryPositions(0);
      std::size_t named = 0;
      for (std::size_t row = 0; row < positions.size() && row < choice.rowNames.size(); ++row) {
        const auto found = names.find(positions[row] + 1);  // +1: the names file is the JSON's 1-based index
        if (found == names.end() || found->second.empty()) continue;
        choice.rowNames[row] = found->second;
        ++named;
      }
      if (named > 0) {
        detail += ", " + std::to_string(named) + " row(s) named from the FF5 sample library";
      }
    }
  }
  choice.detail = detail;
  choice.built = true;
  choice.sourceImagePath = std::move(sourceImagePath);
  choice.sourceImageKind = std::move(sourceImageKind);
  choice.sourceImageIsSuppliedBase = sourceImageIsSuppliedBase;
  choice.offerConvertOriginal = true;
  return choice;
}

// =========================================================================================================
// CHRONO TRIGGER — V4-CT. The cross-game bank was refused as "Phase 2" because the sample slots are
// per-song snapshot state; the recorded per-song slot plan (`buildSnesRomSlotBankForImport`) is exactly
// what makes a representative CT bank buildable now. The ROM is preferred (it yields the slot-keyed rows);
// a CT `.spc` is the fallback, through the slot bank the snapshots prove.
// =========================================================================================================
TargetLibraryChoice ctLibrary(const TargetLibrarySearch& search) {
  TargetLibraryChoice choice;
  choice.titleKey = "driver.title.ct";
  std::vector<fs::path> cartridges = cacheFiles("ct", {".sfc", ".smc", ".bin"});
  std::vector<fs::path> snapshots = cacheFiles("ct", {".spc"});
  for (const fs::path& folder : gameFolders(search, {"CTSNES"})) {
    for (const fs::path& file : filesWithExtensions(folder, {".sfc", ".smc"})) cartridges.push_back(file);
    for (const fs::path& file : filesWithExtensions(folder, {".spc"})) snapshots.push_back(file);
  }
  BankPtr bank;
  std::string detail;
  std::filesystem::path sourceImagePath;
  std::string sourceImageKind;
  bool sourceImageIsSuppliedBase = false;
  for (const fs::path& cartridge : cartridges) {
    std::vector<std::uint8_t> rom;
    if (!readFileBytes(cartridge, &rom) || rom.size() < 0x100000) continue;
    for (std::size_t song = 0; song < akseq::codec::snes::kCtRomSongCount; ++song) {
      std::string buildDetail;
      BankPtr built = akseq::play::buildSnesRomSlotBankForImport(rom, static_cast<int>(song), &buildDetail);
      if (built != nullptr && !built->empty()) {
        bank = std::move(built);
        sourceImagePath = cartridge;
        sourceImageKind = "rom";
        sourceImageIsSuppliedBase = false;
        detail = "the Chrono Trigger cartridge \"" + cartridge.filename().string() +
                 "\" slot-keyed from its recorded plan for ROM song " + std::to_string(song) + ", " +
                 std::to_string(bank->articulationCount()) + " articulation(s)";
        break;
      }
    }
    if (bank != nullptr) break;
  }
  if (bank == nullptr) {
    for (const fs::path& snapshot : snapshots) {
      std::vector<std::uint8_t> spc;
      if (!readFileBytes(snapshot, &spc)) continue;
      std::string buildDetail;
      BankPtr built = akseq::play::buildSnesSpcSlotBankForImport(spc, &buildDetail);
      if (built != nullptr && !built->empty()) {
        bank = std::move(built);
        sourceImagePath = snapshot;
        sourceImageKind = "spc";
        sourceImageIsSuppliedBase = false;
        detail = "the Chrono Trigger snapshot \"" + snapshot.filename().string() + "\", " +
                 std::to_string(bank->articulationCount()) + " articulation(s)";
        break;
      }
    }
  }
  if (bank == nullptr) {
    const std::span<const std::uint8_t> supplied = akseq::codec::snes::suppliedSnesExportBase("ct");
    if (!supplied.empty()) {
      std::string buildDetail;
      BankPtr built = akseq::play::buildSnesSpcSlotBankForImport(supplied, &buildDetail);
      if (built != nullptr && !built->empty()) {
        bank = std::move(built);
        sourceImagePath.clear();
        sourceImageKind = "spc";
        sourceImageIsSuppliedBase = true;
        detail = "the app-supplied ct export base (a complete reference .spc; " + buildDetail + ")";
      }
    }
  }
  if (bank == nullptr) {
    choice.detail = "ct target: no Chrono Trigger cartridge or snapshot was found, so the V4-CT sound "
                    "library cannot be built";
    return choice;
  }
  choice.bank = bank;
  choice.rowNames = bankRowNames(*bank);
  choice.detail = detail;
  choice.built = true;
  choice.sourceImagePath = std::move(sourceImagePath);
  choice.sourceImageKind = std::move(sourceImageKind);
  choice.sourceImageIsSuppliedBase = sourceImageIsSuppliedBase;
  choice.offerConvertOriginal = true;
  return choice;
}

// =========================================================================================================
// RADICAL DREAMERS — the V4 BSGAME writer. No dedicated builder exists; the generic SNES auto bank reads the
// cartridge's packed BRR records, and a snapshot through the slot bank carries the song's own slot map.
// =========================================================================================================
TargetLibraryChoice rdLibrary(const TargetLibrarySearch& search) {
  TargetLibraryChoice choice;
  choice.titleKey = "driver.title.rd";
  std::vector<fs::path> roms = cacheFiles("rd", {".sfc", ".smc", ".bin"});
  std::vector<fs::path> snapshots = cacheFiles("rd", {".spc"});
  for (const fs::path& folder : gameFolders(search, {"RDSNES"})) {
    for (const fs::path& file : filesWithExtensions(folder, {".sfc", ".smc"})) roms.push_back(file);
    for (const fs::path& file : filesWithExtensions(folder, {".spc"})) snapshots.push_back(file);
  }
  BankPtr bank;
  std::string detail;
  std::filesystem::path sourceImagePath;
  std::string sourceImageKind;
  bool sourceImageIsSuppliedBase = false;
  for (const fs::path& snapshot : snapshots) {
    std::vector<std::uint8_t> spc;
    if (!readFileBytes(snapshot, &spc)) continue;
    std::string buildDetail;
    BankPtr built = akseq::play::buildSnesSpcSlotBankForImport(spc, &buildDetail);
    if (built != nullptr && !built->empty()) {
      bank = std::move(built);
      sourceImagePath = snapshot;
      sourceImageKind = "spc";
      sourceImageIsSuppliedBase = false;
      detail = "the Radical Dreamers snapshot \"" + snapshot.filename().string() + "\", " +
               std::to_string(bank->articulationCount()) + " articulation(s)";
      break;
    }
  }
  if (bank == nullptr) {
    for (const fs::path& romFile : roms) {
      std::vector<std::uint8_t> rom;
      if (!readFileBytes(romFile, &rom) || rom.size() < 0x100000) continue;
      std::string buildDetail;
      BankPtr built = akseq::play::buildSnesAutoBankForImport(rom, {}, &buildDetail);
      if (built != nullptr && !built->empty()) {
        bank = std::move(built);
        sourceImagePath = romFile;
        sourceImageKind = "rom";
        sourceImageIsSuppliedBase = false;
        detail = "the Radical Dreamers cartridge \"" + romFile.filename().string() + "\" auto bank, " +
                 std::to_string(bank->articulationCount()) + " articulation(s); " + buildDetail;
        break;
      }
    }
  }
  if (bank == nullptr) {
    const std::span<const std::uint8_t> supplied = akseq::codec::snes::suppliedSnesExportBase("rd");
    if (!supplied.empty()) {
      std::string buildDetail;
      BankPtr built = akseq::play::buildSnesSpcSlotBankForImport(supplied, &buildDetail);
      if (built != nullptr && !built->empty()) {
        bank = std::move(built);
        sourceImagePath.clear();
        sourceImageKind = "spc";
        sourceImageIsSuppliedBase = true;
        detail = "the app-supplied rd export base (a complete reference .spc; " + buildDetail + ")";
      }
    }
  }
  if (bank == nullptr) {
    choice.detail = "rd target: no Radical Dreamers cartridge or snapshot was found, so its sound library "
                    "cannot be built";
    return choice;
  }
  choice.bank = bank;
  choice.rowNames = bankRowNames(*bank);
  choice.detail = detail;
  choice.built = true;
  choice.sourceImagePath = std::move(sourceImagePath);
  choice.sourceImageKind = std::move(sourceImageKind);
  choice.sourceImageIsSuppliedBase = sourceImageIsSuppliedBase;
  choice.offerConvertOriginal = true;
  return choice;
}

// =========================================================================================================
// N-SPC (actraiser / actraiser2 / smw). The façade assembles the cartridge's song as an .spc snapshot and
// the N-SPC decoder/bank builder does the rest; a user's own .spc snapshot is tried first because it is
// the driver's own loaded state and needs no cartridge synthesis.
// =========================================================================================================
TargetLibraryChoice ninSpcLibrary(std::string_view id, const TargetLibrarySearch& search,
                                  std::initializer_list<const char*> folders) {
  TargetLibraryChoice choice;
  const akseq::config::MusicSystemDriver* driver = akseq::config::driverById(id);
  choice.titleKey = driver != nullptr ? std::string(driver->title) : std::string("driver.unknown");
  using namespace akseq::codec::snes;
  std::vector<fs::path> cartridges = cacheFiles(id, {".sfc", ".smc", ".bin"});
  std::vector<fs::path> snapshots = cacheFiles(id, {".spc"});
  for (const fs::path& folder : gameFolders(search, folders)) {
    for (const fs::path& file : filesWithExtensions(folder, {".sfc", ".smc"})) cartridges.push_back(file);
    for (const fs::path& file : filesWithExtensions(folder, {".spc"})) snapshots.push_back(file);
    // ActRaiser's set stores its two games in subfolders (ActRaiser1and2/1, ActRaiser1and2/2).
    if (!isDirectory(folder)) continue;
    std::error_code ec;
    for (const auto& entry : std::filesystem::directory_iterator(folder, ec)) {
      std::error_code entryError;
      if (!entry.is_directory(entryError)) continue;
      for (const fs::path& file : filesWithExtensions(entry.path(), {".sfc", ".smc"})) {
        cartridges.push_back(file);
      }
      for (const fs::path& file : filesWithExtensions(entry.path(), {".spc"})) snapshots.push_back(file);
    }
  }
  BankPtr bank;
  std::string detail;
  for (const fs::path& snapshot : snapshots) {
    std::vector<std::uint8_t> spc;
    if (!readFileBytes(snapshot, &spc)) continue;
    auto decoded = decodeNinSpcSpc(spc, NinSpcDecodeOptions{});
    if (!decoded.ok()) continue;
    std::string buildDetail;
    BankPtr built = akseq::play::buildNinSpcBankForImport(spc, decoded.value, &buildDetail);
    if (built != nullptr && !built->empty()) {
      bank = std::move(built);
      detail = "the " + std::string(id) + " snapshot \"" + snapshot.filename().string() + "\", " +
               std::to_string(bank->articulationCount()) + " articulation(s)";
      break;
    }
  }
  if (bank == nullptr) {
    for (const fs::path& cartridge : cartridges) {
      std::vector<std::uint8_t> rom;
      if (!readFileBytes(cartridge, &rom) || rom.size() < 0x40000) continue;
      const NinSpcCartProbe probe = probeNinSpcCart(rom);
      if (probe.game == NinSpcCartGame::None) continue;
      // The cartridge is the OTHER games' too: only the one whose driver id is this target may build it.
      if (id != ninSpcCartDriverId(probe.game)) continue;
      const std::vector<SnesImportSong> songs = listNinSpcCartSongs(rom, probe);
      for (std::size_t song = 0; song < songs.size() && song < 4 && bank == nullptr; ++song) {
        auto spc = buildNinSpcCartSongSpc(rom, probe, static_cast<int>(song));
        if (!spc.ok()) continue;
        auto decoded = decodeNinSpcSpc(spc.value, NinSpcDecodeOptions{});
        if (!decoded.ok()) continue;
        std::string buildDetail;
        BankPtr built = akseq::play::buildNinSpcBankForImport(spc.value, decoded.value, &buildDetail);
        if (built != nullptr && !built->empty()) {
          bank = std::move(built);
          detail = "the " + std::string(id) + " cartridge \"" + cartridge.filename().string() + "\" song " +
                   std::to_string(song) + ", " + std::to_string(bank->articulationCount()) +
                   " articulation(s)";
        }
      }
      if (bank != nullptr) break;
    }
  }
  if (bank == nullptr) {
    choice.detail = std::string(id) + " target: no N-SPC cartridge or snapshot was found, so its sound "
                                      "library cannot be built";
    return choice;
  }
  choice.bank = bank;
  choice.rowNames = bankRowNames(*bank);
  choice.detail = detail;
  choice.built = true;
  choice.offerConvertOriginal = true;
  return choice;
}

// =========================================================================================================
// SD2 — Secret of Mana has no per-game builder; the generic SNES slot bank (its programs ARE slots) or the
// auto bank reads its cartridge. A snapshot first, because the slot bank is the measured route.
// =========================================================================================================
TargetLibraryChoice sd2Library(const TargetLibrarySearch& search) {
  TargetLibraryChoice choice;
  choice.titleKey = "driver.title.sd2";
  std::vector<fs::path> cartridges = cacheFiles("sd2", {".sfc", ".smc", ".bin"});
  std::vector<fs::path> snapshots = cacheFiles("sd2", {".spc"});
  for (const fs::path& folder : gameFolders(search, {"SD2SNES"})) {
    for (const fs::path& file : filesWithExtensions(folder, {".sfc", ".smc"})) cartridges.push_back(file);
    for (const fs::path& file : filesWithExtensions(folder, {".spc"})) snapshots.push_back(file);
  }
  BankPtr bank;
  std::string detail;
  for (const fs::path& snapshot : snapshots) {
    std::vector<std::uint8_t> spc;
    if (!readFileBytes(snapshot, &spc)) continue;
    std::string buildDetail;
    BankPtr built = akseq::play::buildSnesSpcSlotBankForImport(spc, &buildDetail);
    if (built != nullptr && !built->empty()) {
      bank = std::move(built);
      detail = "the Secret of Mana snapshot \"" + snapshot.filename().string() + "\", " +
               std::to_string(bank->articulationCount()) + " articulation(s)";
      break;
    }
  }
  if (bank == nullptr) {
    for (const fs::path& romFile : cartridges) {
      std::vector<std::uint8_t> rom;
      if (!readFileBytes(romFile, &rom) || rom.size() < 0x100000) continue;
      std::string buildDetail;
      BankPtr built = akseq::play::buildSnesAutoBankForImport(rom, {}, &buildDetail);
      if (built != nullptr && !built->empty()) {
        bank = std::move(built);
        detail = "the Secret of Mana cartridge \"" + romFile.filename().string() + "\" auto bank, " +
                 std::to_string(bank->articulationCount()) + " articulation(s)";
        break;
      }
    }
  }
  if (bank == nullptr) {
    choice.detail = "sd2 target: no Secret of Mana cartridge or snapshot was found, so its sound library "
                    "cannot be built";
    return choice;
  }
  choice.bank = bank;
  choice.rowNames = bankRowNames(*bank);
  choice.detail = detail;
  choice.built = true;
  choice.offerConvertOriginal = true;
  return choice;
}

// =========================================================================================================
// SUZUKI (sd3 / smrpg). The decoder + bank builder read a snapshot; there is no cartridge route, so the
// fixture snapshot is the library source.
// =========================================================================================================
TargetLibraryChoice suzukiLibrary(std::string_view id, const TargetLibrarySearch& search,
                                  std::initializer_list<const char*> folders) {
  TargetLibraryChoice choice;
  const akseq::config::MusicSystemDriver* driver = akseq::config::driverById(id);
  choice.titleKey = driver != nullptr ? std::string(driver->title) : std::string("driver.unknown");
  using namespace akseq::codec::snes;
  std::vector<fs::path> snapshots = cacheFiles(id, {".spc"});
  for (const fs::path& folder : gameFolders(search, folders)) {
    for (const fs::path& file : filesWithExtensions(folder, {".spc"})) snapshots.push_back(file);
  }
  BankPtr bank;
  std::string detail;
  for (const fs::path& snapshot : snapshots) {
    std::vector<std::uint8_t> spc;
    if (!readFileBytes(snapshot, &spc)) continue;
    auto decoded = decodeSuzukiSpc(spc, SuzukiDecodeOptions{});
    if (!decoded.ok()) continue;
    std::string buildDetail;
    BankPtr built = akseq::play::buildSuzukiSpcBankForImport(spc, decoded.value, &buildDetail);
    if (built != nullptr && !built->empty()) {
      bank = std::move(built);
      detail = "the " + std::string(id) + " snapshot \"" + snapshot.filename().string() + "\", " +
               std::to_string(bank->articulationCount()) + " articulation(s)";
      break;
    }
  }
  if (bank == nullptr) {
    choice.detail = std::string(id) + " target: no Suzuki snapshot was found, so its sound library cannot "
                                      "be built";
    return choice;
  }
  choice.bank = bank;
  choice.rowNames = bankRowNames(*bank);
  choice.detail = detail;
  choice.built = true;
  choice.offerConvertOriginal = true;
  return choice;
}

// =========================================================================================================
// KONAMI SNES V1-V6 (Contra III / Dracula X) — a snapshot is the direct route.
// =========================================================================================================
TargetLibraryChoice konamisnesLibrary(std::string_view id, const TargetLibrarySearch& search,
                                      std::initializer_list<const char*> folders) {
  TargetLibraryChoice choice;
  const akseq::config::MusicSystemDriver* driver = akseq::config::driverById(id);
  choice.titleKey = driver != nullptr ? std::string(driver->title) : std::string("driver.unknown");
  using namespace akseq::codec::snes;
  std::vector<fs::path> snapshots = cacheFiles(id, {".spc"});
  for (const fs::path& folder : gameFolders(search, folders)) {
    for (const fs::path& file : filesWithExtensions(folder, {".spc"})) snapshots.push_back(file);
  }
  BankPtr bank;
  std::string detail;
  for (const fs::path& snapshot : snapshots) {
    std::vector<std::uint8_t> spc;
    if (!readFileBytes(snapshot, &spc)) continue;
    auto decoded = decodeKonamiSnesSpc(spc);
    if (!decoded.ok()) continue;
    std::string buildDetail;
    BankPtr built = akseq::play::buildKonamiSnesSpcBankForImport(spc, decoded.value, nullptr,
                                                                nullptr, &buildDetail);
    if (built != nullptr && !built->empty()) {
      bank = std::move(built);
      detail = "the " + std::string(id) + " snapshot \"" + snapshot.filename().string() + "\", " +
               std::to_string(bank->articulationCount()) + " articulation(s)";
      break;
    }
  }
  if (bank == nullptr) {
    choice.detail = "no usable Konami SNES (.spc) snapshot found in the local library cache or KonamiSNES folder";
    return choice;
  }
  choice.bank = bank;
  choice.rowNames = bankRowNames(*bank);
  choice.detail = detail;
  choice.built = true;
  choice.offerConvertOriginal = true;
  return choice;
}

// =========================================================================================================
// CAPCOM V3 (Mega Man X / X2 / X3) — a snapshot is the direct route (decoded via MMX2 or MMX1 reader).
// =========================================================================================================
TargetLibraryChoice capcomv3Library(std::string_view id, const TargetLibrarySearch& search,
                                    std::initializer_list<const char*> folders) {
  TargetLibraryChoice choice;
  const akseq::config::MusicSystemDriver* driver = akseq::config::driverById(id);
  choice.titleKey = driver != nullptr ? std::string(driver->title) : std::string("driver.unknown");
  using namespace akseq::codec::snes;
  std::vector<fs::path> snapshots = cacheFiles(id, {".spc"});
  for (const fs::path& folder : gameFolders(search, folders)) {
    for (const fs::path& file : filesWithExtensions(folder, {".spc"})) snapshots.push_back(file);
  }
  BankPtr bank;
  std::string detail;
  for (const fs::path& snapshot : snapshots) {
    std::vector<std::uint8_t> spc;
    if (!readFileBytes(snapshot, &spc)) continue;
    auto decoded = decodeMmx2Spc(spc);
    if (!decoded.ok()) decoded = decodeMmx1Spc(spc);
    if (!decoded.ok()) continue;
    std::string buildDetail;
    BankPtr built = akseq::play::buildMmx2SpcBankForImport(spc, decoded.value, nullptr, &buildDetail);
    if (built != nullptr && !built->empty()) {
      bank = std::move(built);
      detail = "the " + std::string(id) + " snapshot \"" + snapshot.filename().string() + "\", " +
               std::to_string(bank->articulationCount()) + " articulation(s)";
      break;
    }
  }
  if (bank == nullptr) {
    choice.detail = "no usable Capcom V3 (.spc) snapshot found in the local library cache or MMX1SNES/MMX2SNES/MMX3SNES folders";
    return choice;
  }
  choice.bank = bank;
  choice.rowNames = bankRowNames(*bank);
  choice.detail = detail;
  choice.built = true;
  choice.offerConvertOriginal = true;
  return choice;
}

// =========================================================================================================
// LUFIA 1 / 2 — the Neverland driver. A snapshot is the direct route; the cached cartridge (the library's
// own lufia1/lufia2 sound bank) synthesises one through the ROM route.
// =========================================================================================================
TargetLibraryChoice lufiaLibrary(std::string_view id, const TargetLibrarySearch& search,
                                 std::initializer_list<const char*> folders) {
  TargetLibraryChoice choice;
  const akseq::config::MusicSystemDriver* driver = akseq::config::driverById(id);
  choice.titleKey = driver != nullptr ? std::string(driver->title) : std::string("driver.unknown");
  using namespace akseq::codec::snes;
  std::vector<fs::path> roms = cacheFiles(id, {".sfc", ".smc", ".bin"});
  std::vector<fs::path> snapshots = cacheFiles(id, {".spc"});
  for (const fs::path& folder : gameFolders(search, folders)) {
    for (const fs::path& file : filesWithExtensions(folder, {".sfc", ".smc"})) roms.push_back(file);
    for (const fs::path& file : filesWithExtensions(folder, {".spc"})) snapshots.push_back(file);
  }
  BankPtr bank;
  std::string detail;
  for (const fs::path& snapshot : snapshots) {
    std::vector<std::uint8_t> spc;
    if (!readFileBytes(snapshot, &spc)) continue;
    auto decoded = decodeLufiaSpc(spc);
    if (!decoded.ok()) continue;
    std::string buildDetail;
    BankPtr built = akseq::play::buildLufiaSpcBankForImport(spc, decoded.value, nullptr, &buildDetail);
    if (built != nullptr && !built->empty()) {
      bank = std::move(built);
      detail = "the " + std::string(id) + " snapshot \"" + snapshot.filename().string() + "\", " +
               std::to_string(bank->articulationCount()) + " articulation(s)";
      break;
    }
  }
  if (bank == nullptr) {
    for (const fs::path& romFile : roms) {
      std::vector<std::uint8_t> rom;
      if (!readFileBytes(romFile, &rom)) continue;
      const LufiaRomInfo info = probeLufiaRom(rom);
      if (info.version == LufiaVersion::Unknown) continue;
      auto songs = listLufiaRomSongs(rom);
      if (!songs.ok() || songs.value.empty()) continue;
      auto spc = buildLufiaSpcFromRom(rom, 0);
      if (!spc.ok()) continue;
      auto decoded = decodeLufiaSpc(spc.value);
      if (!decoded.ok()) continue;
      std::string buildDetail;
      BankPtr built = akseq::play::buildLufiaSpcBankForImport(spc.value, decoded.value, nullptr, &buildDetail);
      if (built != nullptr && !built->empty()) {
        bank = std::move(built);
        detail = "the " + std::string(id) + " cartridge \"" + romFile.filename().string() +
                 "\" synthesised from ROM song 0, " + std::to_string(bank->articulationCount()) +
                 " articulation(s)";
        break;
      }
    }
  }
  if (bank == nullptr) {
    choice.detail = std::string(id) + " target: no Lufia cartridge or snapshot was found, so its sound "
                                      "library cannot be built";
    return choice;
  }
  choice.bank = bank;
  choice.rowNames = bankRowNames(*bank);
  choice.detail = detail;
  choice.built = true;
  choice.offerConvertOriginal = true;
  return choice;
}

// =========================================================================================================
// FF8 — the cached driver base's two RESIDENT collections (buildFf8ResidentBank, docs/62 §6.3). This is
// the row the local library cache can actually answer: `library/drivers/ff8/ff8.psflib` is the base image
// with no song overlay, and the resident collections are the driver's own global instruments.
// =========================================================================================================
TargetLibraryChoice ff8Library(const TargetLibrarySearch& search) {
  TargetLibraryChoice choice;
  choice.titleKey = "driver.title.ff8";
  std::vector<fs::path> bases = cacheFiles("ff8", {".psflib"});
  for (const fs::path& folder : gameFolders(search, {"FF8PSF"})) {
    const fs::path preferred = folder / "ff8.psflib";
    if (isFile(preferred)) bases.push_back(preferred);
  }
  BankPtr bank;
  std::string detail;
  for (const fs::path& base : bases) {
    std::vector<std::uint8_t> image;
    std::uint32_t loadVma = 0;
    std::string loadDetail;
    if (!loadPsfImage(base, &image, &loadVma, &loadDetail)) continue;
    auto built = akseq::codec::akao::buildFf8ResidentBank(image, loadVma);
    if (!built.ok()) {
      detail = "the FF8 base image \"" + base.filename().string() + "\" was refused: " + built.error.detail;
      continue;
    }
    bank = std::make_shared<const AkaoBank>(std::move(built.value.bank));
    detail = "the cached FF8 driver base \"" + base.filename().string() + "\": " + built.value.detail;
    break;
  }
  if (bank == nullptr) {
    choice.detail = "ff8 target: no FF8 driver base (ff8.psflib) was found in the local library cache or "
                    "beside the app, so the FF8 sound library cannot be built" +
                    (detail.empty() ? std::string() : " (" + detail + ")");
    return choice;
  }
  choice.bank = bank;
  choice.rowNames = bankRowNames(*bank);
  choice.detail = detail;
  choice.built = true;
  choice.offerConvertOriginal = false;  // the FF8 writer composes around the user's ff8.psflib
  return choice;
}

// =========================================================================================================
// FF9 — the cached self-contained FF9 document. `library/drivers/ff9/ff9.psf` is a full FF9 song (driver
// prefix + its collection), which `importFf9` turns into the FF9 bank the mapping modal lists. A fixture
// document beside the app is the fallback.
// =========================================================================================================
TargetLibraryChoice ff9Library(const TargetLibrarySearch& search) {
  TargetLibraryChoice choice;
  choice.titleKey = "driver.title.ff9";
  std::vector<fs::path> documents = cacheFiles("ff9", {".psf"});
  for (const fs::path& folder : gameFolders(search, {"FF9PSF"})) {
    for (const fs::path& file : filesWithExtensions(folder, {".psf"})) documents.push_back(file);
  }
  BankPtr bank;
  std::string detail;
  for (const fs::path& document : documents) {
    std::vector<std::uint8_t> image;
    std::uint32_t loadVma = 0;
    std::string loadDetail;
    if (!loadPsfImage(document, &image, &loadVma, &loadDetail)) continue;
    auto imported = akseq::codec::akao::importFf9(image, loadVma);
    if (!imported.ok()) {
      detail = "the FF9 document \"" + document.filename().string() + "\" was refused: " +
               imported.error.detail;
      continue;
    }
    if (imported.value.bank.articulations.empty()) {
      detail = "the FF9 document \"" + document.filename().string() + "\" carried no collection";
      continue;
    }
    bank = std::make_shared<const AkaoBank>(std::move(imported.value.bank));
    detail = "the FF9 document \"" + document.filename().string() + "\"'s own collection, " +
             std::to_string(bank->articulationCount()) + " articulation(s)";
    break;
  }
  if (bank == nullptr) {
    choice.detail = "ff9 target: no FF9 document was found in the local library cache or beside the app, "
                    "so the FF9 sound library cannot be built" +
                    (detail.empty() ? std::string() : " (" + detail + ")");
    return choice;
  }
  choice.bank = bank;
  choice.rowNames = bankRowNames(*bank);
  choice.detail = detail;
  choice.built = true;
  choice.offerConvertOriginal = true;  // the FF9 writer embeds the kept bank's own collection
  return choice;
}

// =========================================================================================================
// XENOGEARS (PSX SMD/WDS) — the WDS banks live in a song's PSF container.
// =========================================================================================================
TargetLibraryChoice xgpsxLibrary(const TargetLibrarySearch& search) {
  TargetLibraryChoice choice;
  choice.titleKey = "driver.title.xgpsx";
  std::vector<fs::path> documents = cacheFiles("xgpsx", {".psf", ".minipsf"});
  for (const fs::path& folder : gameFolders(search, {"XGPSX"})) {
    for (const fs::path& file : filesWithExtensions(folder, {".psf", ".minipsf"})) {
      documents.push_back(file);
    }
  }
  BankPtr bank;
  std::string detail;
  for (const fs::path& document : documents) {
    std::vector<std::uint8_t> image;
    std::uint32_t loadVma = 0;
    std::string loadDetail;
    if (!loadPsfImage(document, &image, &loadVma, &loadDetail)) continue;
    auto imported = akseq::codec::smd::importXg(image, loadVma);
    if (!imported.ok()) {
      detail = "the Xenogears document \"" + document.filename().string() + "\" was refused: " +
               imported.error.detail;
      continue;
    }
    if (imported.value.bank.articulations.empty()) {
      detail = "the Xenogears document \"" + document.filename().string() + "\" carried no WDS bank";
      continue;
    }
    bank = std::make_shared<const AkaoBank>(std::move(imported.value.bank));
    detail = "the Xenogears document \"" + document.filename().string() + "\"'s own WDS bank, " +
             std::to_string(bank->articulationCount()) + " articulation(s)";
    break;
  }
  if (bank == nullptr) {
    choice.detail = "xgpsx target: no usable Xenogears PSF was found in the local library cache or XGPSX "
                    "folder, so the Xenogears sound library cannot be built" +
                    (detail.empty() ? std::string() : " (" + detail + ")");
    return choice;
  }
  choice.bank = bank;
  choice.rowNames = bankRowNames(*bank);
  choice.detail = detail;
  choice.built = true;
  choice.offerConvertOriginal = true;
  return choice;
}

// =========================================================================================================
// FFX / PS2 — the WD bank lives in a SONG's PSF2 container (`musicNNN.bgm` + `waveNNNN.wd`); the cached
// ffx.psf2lib is driver code only. A song PSF2 beside the app is therefore the library source.
// =========================================================================================================
TargetLibraryChoice ffxLibrary(const TargetLibrarySearch& search) {
  TargetLibraryChoice choice;
  choice.titleKey = "driver.title.ffx";
  std::vector<fs::path> containers = cacheFiles("ffx", {".minipsf2", ".psf2"});
  for (const fs::path& folder : gameFolders(search, {"FFXPS2"})) {
    for (const fs::path& file : filesWithExtensions(folder, {".minipsf2", ".psf2"})) {
      containers.push_back(file);
    }
  }
  BankPtr bank;
  std::vector<std::string> rowNames;
  std::string detail;
  for (const fs::path& container : containers) {
    auto parsed = akseq::psf::parseFile(container);
    if (!parsed.ok() || !parsed.value.isPsf2) continue;
    std::span<const std::uint8_t> bgm;
    std::span<const std::uint8_t> wd;
    for (const auto& [name, bytes] : parsed.value.psf2Files) {
      std::string lower = name;
      std::transform(lower.begin(), lower.end(), lower.begin(),
                     [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
      if (lower.size() >= 4 && lower.compare(lower.size() - 4, 4, ".bgm") == 0) bgm = bytes;
      if (lower.size() >= 3 && lower.compare(lower.size() - 3, 3, ".wd") == 0) wd = bytes;
    }
    if (bgm.empty() || wd.empty()) continue;
    auto imported = akseq::codec::ps2::importSquarePs2(bgm, wd);
    if (!imported.ok() || imported.value.bank.articulations.empty()) {
      detail = "the FFX container \"" + container.filename().string() + "\" was refused: " +
               (imported.ok() ? std::string("its WD bank is empty") : imported.error.detail);
      continue;
    }
    bank = std::make_shared<const AkaoBank>(std::move(imported.value.bank));
    // THE WD BANK DECLARES ITS GROUPING (one instrument per key-region chain), and that layout carries the
    // instrument's own label: "WD 130 instrument 0". Name each region's articulation from it, then fall back
    // to the importer's own instrument rows for any articulation the layout does not cover.
    rowNames = layoutRowNames(*bank);
    if (!anyNonEmpty(rowNames)) {
      rowNames.assign(bank->articulationCount(), std::string());
      for (const auto& row : imported.value.instrumentRows) {
        const std::size_t art = bank->articulationForProgram(row.program);
        if (art < rowNames.size() && rowNames[art].empty() && !row.label.empty()) rowNames[art] = row.label;
      }
    }
    detail = "the FFX song container \"" + container.filename().string() + "\"'s WD bank, " +
             std::to_string(bank->articulationCount()) + " articulation(s)";
    break;
  }
  if (bank == nullptr) {
    choice.detail = "ffx target: no FFX song container (a .minipsf2 carrying a WD bank) was found, so the "
                    "FFX sound library cannot be built" +
                    (detail.empty() ? std::string() : " (" + detail + ")");
    return choice;
  }
  // A row the importer did not name keeps the bank's own fallback wording; fill it from the bank if it has
  // names at all.
  if (rowNames.empty()) rowNames = bankRowNames(*bank);
  choice.bank = bank;
  choice.rowNames = std::move(rowNames);
  choice.detail = detail;
  choice.built = true;
  choice.offerConvertOriginal = true;  // the WD writer transcodes the kept bank into the PSF2 bank
  return choice;
}

// =========================================================================================================
// NINTENDO 64 — a cached set image first, then the USF/ROM fixture folders through the same loader the open
// route uses. The bank is the set import's own bank for its first sequence: the N64 writer's sound universe
// is the set's soundfonts, and that import is the one path that builds them into a playable bank.
// =========================================================================================================
TargetLibraryChoice n64Library(const TargetLibrarySearch& search) {
  TargetLibraryChoice choice;
  choice.titleKey = "driver.title.n64";
  std::vector<fs::path> sources = cacheFiles("n64", {".bin", ".n64set", ".n64s"});
  for (const fs::path& folder : gameFolders(search, {"Zelda64N64", "Mario64N64"})) {
    if (isDirectory(folder)) sources.push_back(folder);
  }
  BankPtr bank;
  std::vector<std::string> rowNames;
  std::string detail;
  for (const fs::path& source : sources) {
    auto loaded = loadN64SetFromPath(source);
    if (!loaded.ok()) {
      detail = "the N64 source \"" + source.string() + "\" was refused: " + loaded.error.detail;
      continue;
    }
    if (loaded.value.songs.empty()) continue;
    // THE SET'S SOUNDFONTS are not enumerable without a sequence (the bank is built from a sequence's own
    // program uses), so the library is the UNION-ish best representative the set can offer: import up to
    // this many of its sequences and keep the one whose bank carries the most articulations. A mapping
    // target needs the widest palette the data supports, and taking the first sequence alone can expose a
    // handful of rows for a set whose other songs use dozens.
    constexpr std::size_t kMaxProbeSequences = 12;
    std::size_t bestRows = 0;
    for (std::size_t index = 0; index < loaded.value.songs.size() && index < kMaxProbeSequences;
         ++index) {
      akseq::codec::n64::N64ImportOptions options;
      options.sequenceIndex = loaded.value.songs[index].sequenceIndex;
      auto imported = akseq::codec::n64::importN64Set(loaded.value.set, options);
      if (!imported.ok() || !imported.value.hasBank || imported.value.bank.articulations.empty()) continue;
      const std::size_t rows = imported.value.bank.articulationCount();
      if (rows < bestRows) continue;
      bestRows = rows;
      bank = std::make_shared<const AkaoBank>(imported.value.bank);
      rowNames.assign(bank->articulationCount(), std::string());
      for (const auto& row : imported.value.instrumentRows) {
        const std::size_t art = bank->articulationForProgram(row.program);
        if (art < rowNames.size() && rowNames[art].empty() && !row.label.empty()) rowNames[art] = row.label;
      }
      detail = "the N64 set \"" + source.string() + "\" sequence " +
               std::to_string(options.sequenceIndex) + "'s bank (the widest of " +
               std::to_string(kMaxProbeSequences) + " probed), " +
               std::to_string(bank->articulationCount()) + " articulation(s)";
    }
    if (bank != nullptr) break;
  }
  if (bank == nullptr) {
    choice.detail = "n64 target: no cached N64 set and no N64 fixture set beside the app, so the N64 sound "
                    "library cannot be built" +
                    (detail.empty() ? std::string() : " (" + detail + ")");
    return choice;
  }
  if (rowNames.empty()) rowNames = bankRowNames(*bank);
  choice.bank = bank;
  choice.rowNames = std::move(rowNames);
  choice.detail = detail;
  choice.built = true;
  choice.offerConvertOriginal = true;
  return choice;
}

// =========================================================================================================
// GameCube / Wii (`gc`) — cached GC/Wii set or fixture folders (`gc/wiishop`, `gc/mm9`, `gc/windwaker*`,
// `gc/twilight`), imported via the registered `gc` driver so Wii RBNK/RWAR, JAI v1, and JAS2 sets expose a
// unified target bank for cross-driver Arrange & Convert.
// =========================================================================================================
TargetLibraryChoice gcLibrary(const TargetLibrarySearch& search) {
  TargetLibraryChoice choice;
  choice.titleKey = "driver.title.gc";
  std::vector<fs::path> sources = cacheFiles("gc", {".gcset", ".baa", ".wad"});
  for (const fs::path& folder :
       gameFolders(search, {"gc/wiishop", "gc/mm9", "gc/windwakerdemo", "gc/windwaker", "gc/twilight",
                            "wiishop", "mm9", "windwakerdemo", "windwaker", "twilight"})) {
    if (isDirectory(folder)) sources.push_back(folder);
  }
  const akseq::driver::InputDriver* const gcDriver = akseq::driver::inputDriverById("gc");
  if (gcDriver == nullptr) {
    choice.detail = "gc target: the built-in gc input driver is not registered in this build";
    return choice;
  }
  BankPtr bank;
  std::vector<std::string> rowNames;
  std::string detail;
  for (const fs::path& source : sources) {
    std::vector<std::uint8_t> setBytes;
    if (isDirectory(source)) {
      auto dirHasApp = [](const fs::path& dir) {
        std::error_code ec;
        for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
          if (!entry.is_regular_file()) continue;
          std::string ext = entry.path().extension().string();
          std::transform(ext.begin(), ext.end(), ext.begin(),
                         [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
          if (ext == ".app") return true;
        }
        return false;
      };
      fs::path wiiRoot;
      if (dirHasApp(source)) {
        wiiRoot = source;
      } else {
        std::error_code ec;
        for (const auto& entry : std::filesystem::directory_iterator(source, ec)) {
          if (entry.is_directory() && dirHasApp(entry.path())) {
            wiiRoot = entry.path();
            break;
          }
        }
      }
      if (!wiiRoot.empty()) {
        std::string wiiError;
        auto builtWii = akseq::codec::wii::buildWiiSetFromExtractedFolder(wiiRoot, &wiiError);
        if (!builtWii.ok()) {
          detail = "the Wii folder \"" + wiiRoot.string() + "\" was refused: " +
                   (wiiError.empty() ? builtWii.error.detail : wiiError);
          continue;
        }
        setBytes = std::move(builtWii.value);
      } else {
        std::string buildDetail;
        auto builtSet = akseq::codec::gc::buildSetFromDirectory(source, &buildDetail);
        if (!builtSet.ok()) {
          detail = "the GC/Wii folder \"" + source.string() + "\" was refused: " + builtSet.error.detail;
          continue;
        }
        auto serialised = akseq::codec::gc::serialiseSetImage(builtSet.value);
        if (!serialised.ok()) {
          detail = "the GC/Wii folder \"" + source.string() + "\" could not be packed: " +
                   serialised.error.detail;
          continue;
        }
        setBytes = std::move(serialised.value);
      }
    } else {
      std::ifstream in(source, std::ios::binary);
      setBytes.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
      if (setBytes.empty()) continue;
    }
    akseq::driver::InputBytes input;
    input.image = setBytes;
    input.kind = akseq::driver::InputKind::SetImage;
    input.path = source.string();
    std::vector<int> slots;
    if (gcDriver->hasCatalogue()) {
      auto cat = gcDriver->list(input);
      if (cat.ok()) {
        for (std::size_t i = 0; i < cat.value.music.size() && slots.size() < 8; ++i) {
          slots.push_back(cat.value.music[i].sourceIndex);
        }
      }
    }
    if (slots.empty()) slots.push_back(0);
    std::size_t bestRows = 0;
    for (const int slot : slots) {
      akseq::driver::ImportOptions opts;
      opts.sourceSlot = slot;
      auto imported = gcDriver->read(input, opts);
      if (!imported.ok() || imported.value.bank.articulations.empty()) {
        if (!imported.ok() && detail.empty()) {
          detail = "the GC/Wii source \"" + source.string() + "\": " + imported.error.detail;
        }
        continue;
      }
      const std::size_t rows = imported.value.bank.articulationCount();
      if (bank != nullptr && rows <= bestRows) continue;
      bestRows = rows;
      bank = std::make_shared<const AkaoBank>(std::move(imported.value.bank));
      rowNames = bankRowNames(*bank);
      detail = "the GC/Wii source \"" + source.string() + "\" slot " + std::to_string(slot) + "'s bank, " +
               std::to_string(rows) + " articulation(s)";
    }
    if (bank != nullptr) break;
  }
  if (bank == nullptr) {
    choice.detail = "gc target: no cached GC/Wii set and no GC/Wii fixture folder beside the app, so the "
                    "GC/Wii sound library cannot be built" +
                    (detail.empty() ? std::string() : " (" + detail + ")");
    return choice;
  }
  choice.bank = bank;
  choice.rowNames = std::move(rowNames);
  choice.detail = detail;
  choice.built = true;
  choice.offerConvertOriginal = true;
  return choice;
}

}  // namespace

int driverReferenceKey(std::string_view driverId) noexcept {
  return driverId == "n64" ? 39 : 60;
}

int defaultCrossDriverTranspose(std::string_view sourceDriverId,
                                std::string_view targetDriverId) noexcept {
  return driverReferenceKey(targetDriverId) - driverReferenceKey(sourceDriverId);
}

bool targetWriterEmbedsConvertedBank(std::string_view targetDriverId) noexcept {
  if (targetDriverId == "ff7" || targetDriverId == "ff9" || targetDriverId == "ffx") return true;
  return akseq::config::isSnesWriterDriverId(targetDriverId);
}

bool targetCarriesConvertedSourceBank(std::string_view targetDriverId) noexcept {
  // EVERY REGISTERED OUTPUT DRIVER EXCEPT `it` (tracker export) SUPPORTS "CONVERT ORIGINAL" IN THE SESSION:
  // `targetWriterEmbedsConvertedBank` tracks which drivers also serialize the kept source bank into their
  // exported container, while `ff8`, `n64`, and `gc` still play/audition the converted source bank live in
  // 8Cetra through the session bank.
  if (targetDriverId == "it" || targetDriverId == "genesis" || targetDriverId == "segacd" ||
      targetDriverId == "genesis32x" || targetDriverId == "alttp") {
    // alttp is a pre-existing registered writer with no target-library route in this checkout.
    return false;
  }
  return akseq::config::driverById(targetDriverId) != nullptr;
}

bool targetHasSoundLibrary(std::string_view targetDriverId) noexcept {
  // THE ONE EXCEPTION, IN ONE PLACE (see target_library.h). `resolveTargetLibrary` below states the same
  // answer as a refusal; the sentence here is the predicate a model/catalogue caller can ask.
  return targetDriverId != "it" && targetDriverId != "genesis" && targetDriverId != "segacd" &&
         targetDriverId != "genesis32x";
}

TargetLibraryChoice resolveTargetLibrary(std::string_view targetDriverId,
                                         const TargetLibrarySearch& search) {
  const std::string id(targetDriverId);
  if (id.empty()) {
    TargetLibraryChoice choice;
    choice.detail = "no output driver was named, so there is no target sound library";
    return choice;
  }
  if (akseq::config::driverById(id) == nullptr) {
    TargetLibraryChoice choice;
    choice.detail = "the target '" + id + "' is not in the driver catalogue";
    return choice;
  }
  // THE USER'S EXCEPTION, STATED HERE SO NO CALLER CAN FORGET IT: Impulse Tracker's output is a software
  // mixer whose "library" is the module's own samples, not a game's sound library, so there is no target
  // catalogue to map onto.
  if (id == "it") {
    TargetLibraryChoice choice;
    choice.titleKey = "driver.title.it";
    choice.detail = "Impulse Tracker output is the exception: its sound library is the module's own samples, "
                    "so there is no game library to map onto";
    return choice;
  }
  if (id == "genesis" || id == "segacd" || id == "genesis32x") {
    TargetLibraryChoice choice;
    const akseq::config::MusicSystemDriver* driver = akseq::config::driverById(id);
    choice.titleKey = driver != nullptr ? std::string(driver->title) : std::string("driver.unknown");
    choice.detail = "the Genesis-family target has no separate game sound-library catalogue: its FM "
                    "patches and source PCM are the document's own voice material";
    return choice;
  }
  // THE CONVERT-ORIGINAL RULE IS THE PREDICATE, NOT A PER-FAMILY LITERAL: a family that builds a library
  // cannot forget to say whether its writer can carry a kept source bank, because the answer comes from the
  // same place the shell's convert path and the dialog use (targetCarriesConvertedSourceBank).
  akseq::ui::TargetLibraryChoice choice;
  if (id == "ff7") choice = ff7Library(search);
  else if (id == "ff8") choice = ff8Library(search);
  else if (id == "ff9") choice = ff9Library(search);
  else if (id == "ff4") choice = snesAkaoLibrary(id, search, {"FF4SNES"});
  else if (id == "ff5") choice = snesAkaoLibrary(id, search, {"FF5SNES"});
  else if (id == "ff6") choice = snesAkaoLibrary(id, search, {"FF6SNES"});
  else if (id == "ct") choice = ctLibrary(search);
  else if (id == "rd") choice = rdLibrary(search);
  else if (id == "ffx") choice = ffxLibrary(search);
  else if (id == "actraiser") choice = ninSpcLibrary(id, search, {"ActRaiser1and2"});
  else if (id == "actraiser2") choice = ninSpcLibrary(id, search, {"ActRaiser1and2"});
  else if (id == "smw") choice = ninSpcLibrary(id, search, {"SMW"});
  else if (id == "sd2") choice = sd2Library(search);
  else if (id == "sd3") choice = suzukiLibrary(id, search, {"SD3SNES"});
  else if (id == "smrpg") choice = suzukiLibrary(id, search, {"SMRPGSNES"});
  else if (id == "lufia1") choice = lufiaLibrary(id, search, {"Lufia1SNES"});
  else if (id == "lufia2") choice = lufiaLibrary(id, search, {"Lufia2SNES"});
  else if (id == "capcomv3") choice = capcomv3Library(id, search, {"MMX1SNES", "MMX2SNES", "MMX3SNES"});
  else if (id == "konaminspc") choice = ninSpcLibrary(id, search, {"KonamiSNES"});
  else if (id == "konamisnes") choice = konamisnesLibrary(id, search, {"KonamiSNES"});
  else if (id == "xgpsx") choice = xgpsxLibrary(search);
  else if (id == "n64") choice = n64Library(search);
  else if (id == "gc") choice = gcLibrary(search);
  else {
    choice.detail = "the target '" + id + "' is a registered writer without a target-library route; this "
                    "is a programming error in the resolver's dispatch, not a missing file";
    return choice;
  }
  choice.offerConvertOriginal = targetCarriesConvertedSourceBank(id);
  return choice;
}

}  // namespace akseq::ui
