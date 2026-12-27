// Akao Sequencer — the built-in INPUT drivers (FF7 native, FF8 V3_1, FF9 V3_2, and the two PlayStation
// non-AKAO systems: Sony PSY-Q SEQ+VAB and the TOSE "SNTp" engine).
//
// Each adapter is a thin translation of an existing, already-tested importer into the plugin contract:
// the point of this file is the INTERFACE, not new decoding. A third-party input driver can be written
// against the same contract with no access to this file (docs/84).
#include "akseq/driver/registry.h"

#include "it_drivers.h"  // the Impulse Tracker (.it) adapters (docs/138)
#include "akseq/driver/genesis_drivers.h"  // VGM/VGZ input and the Genesis-family target adapters

#include "akseq/codec/akao/akao_ff8_import.h"
#include "akseq/codec/akao/akao_ff9_import.h"
#include "akseq/codec/akao/akao_pe_import.h"
#include "akseq/codec/nds/nds_import.h"
#include "akseq/codec/gc/gc_audio_archive.h"
#include "akseq/codec/gc/gc_bake_to_psx.h"
#include "akseq/codec/gc/gc_import.h"
#include "akseq/codec/gc/gc_jai.h"
#include "akseq/codec/gc/gc_jai_seq.h"
#include "akseq/codec/gc/gc_jai_song.h"
#include "akseq/play/gc_engine.h"
#include "akseq/codec/gc/gc_set.h"
#include "akseq/codec/wii/wii_import.h"
#include "akseq/codec/n64/n64_import.h"
#include "akseq/codec/n64/musyx.h"
#include "akseq/codec/n64/n64_set.h"
#include "akseq/codec/n64/n64_sfx.h"
#include "akseq/codec/psx/sntp_import.h"
#include "akseq/codec/ps2/square_ps2_import.h"
#include "akseq/codec/smd/smd_import.h"
#include "akseq/codec/psx/sony_seq_import.h"
#include "akseq/psf/psf_file.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <map>

namespace akseq::driver {
namespace {

// THE SONG'S NATIVE INSTRUMENTS AND SAMPLES, for the Instruments and Samples tabs (2026-11-14, user: "Loading
// FF4's wads shows FF7's instruments ... I am seeing 0 samples in the sample list"). The hub score already
// carries the source's own sample names/ids and its instrument->region map; this turns that graph into the
// editor's InstrumentModel instead of leaving the panel on the FF7 fallback bank. Programs come from the
// namespaced id (`gc:<bank>:programN` / `wii:<bank>:programN`); the display names are the source family's,
// never a GM/FF7 label.
config::InstrumentModel sourceInstrumentModelFromHub(const hub::HubScore& score, std::string_view family) {
  config::InstrumentModel model;
  std::map<std::string, int> sampleIds;
  for (const hub::HubSample& sample : score.samples) {
    config::Sample row;
    row.id = static_cast<int>(model.samples.size());
    row.name = sample.name.empty() ? sample.id : sample.name;
    row.source = std::string(family) + " source sample";
    row.unityKey = sample.rootKey;
    sampleIds.emplace(sample.id, row.id);
    model.samples.push_back(std::move(row));
  }
  for (const hub::HubInstrument& instrument : score.instruments) {
    config::Instrument row;
    int program = -1;
    int bank = -1;
    const std::string& id = instrument.id;
    const std::size_t programAt = id.rfind("program");
    if (programAt != std::string::npos) {
      program = std::atoi(id.c_str() + programAt + 7);
    }
    if (id.rfind("gc:", 0) == 0) {
      const std::size_t colon = id.find(':', 3);
      if (colon != std::string::npos) bank = std::atoi(id.c_str() + 3);
    }
    row.program = program;
    row.kind = instrument.kind == hub::HubInstrument::Kind::Drum ? config::InstrumentKind::Drum
                                                                 : config::InstrumentKind::Melodic;
    if (row.kind == config::InstrumentKind::Drum) {
      row.name = std::string(family) + " drum kit (program " + std::to_string(program) + ")";
    } else if (bank >= 0) {
      row.name = std::string(family) + " bank " + std::to_string(bank) + " program " +
                 std::to_string(program);
    } else {
      row.name = std::string(family) + " program " + std::to_string(program);
    }
    row.source = std::string(family) + " source instrument";
    for (const hub::HubRegion& region : instrument.regions) {
      const auto found = sampleIds.find(region.sample);
      if (found == sampleIds.end()) continue;
      config::InstrumentRegion mapped;
      mapped.lowKey = region.lowKey;
      mapped.highKey = region.highKey;
      mapped.sample = found->second;
      mapped.volume = static_cast<int>(std::lround(std::clamp(region.volume, 0.0, 1.0) * 127.0));
      if (std::find(row.samples.begin(), row.samples.end(), mapped.sample) == row.samples.end()) {
        row.samples.push_back(mapped.sample);
      }
      row.regions.push_back(mapped);
    }
    for (const hub::HubDrumRecord& record : instrument.drumRecords) {
      const auto found = sampleIds.find(record.sample);
      if (found == sampleIds.end()) continue;
      config::InstrumentDrumRecord mapped;
      mapped.key = record.key;
      mapped.sample = found->second;
      mapped.relUnityKey = record.relUnityKey;
      mapped.volume = record.volume;
      if (std::find(row.samples.begin(), row.samples.end(), mapped.sample) == row.samples.end()) {
        row.samples.push_back(mapped.sample);
      }
      row.drumRecords.push_back(mapped);
    }
    model.instruments.push_back(std::move(row));
  }
  return model;
}

// THE GC DOCUMENT'S OWN PROGRAM SPACE IS ITS SLOT TABLE (2026-11-16). The user's law: "the midi export
// should be its own format that is based on what the central format is doing." A BMS document addresses
// instruments by the (bank, program) pairs its tracks select — published, in first-use order, as
// `instrumentSlots`, and the display sequence's `0xA1` operands ARE those slot numbers (gc_import). The
// model rows therefore carry `program = slot`, one row per slot, with the hub instrument's own key
// regions and the hub's sample ids (which index the native PCM 0..N-1). The earlier hub-indexed rows
// numbered programs by the SOURCE bank's own numbering, which no consumer of the document - the MIDI
// writer, the SF2 writer, the track rows - could line up with the operands.
config::InstrumentModel gcSlotInstrumentModelFromHub(
    const hub::HubScore& score, const std::vector<codec::gc::GcInstrumentSlot>& slots) {
  config::InstrumentModel model;
  std::map<std::string, int> sampleIds;
  for (const hub::HubSample& sample : score.samples) {
    config::Sample row;
    row.id = static_cast<int>(model.samples.size());
    row.name = sample.name.empty() ? sample.id : sample.name;
    row.source = "GC source sample";
    row.unityKey = sample.rootKey;
    sampleIds.emplace(sample.id, row.id);
    model.samples.push_back(std::move(row));
  }
  const auto instrumentFor = [&score](int bankId, int program) -> const hub::HubInstrument* {
    const std::string wanted =
        "gc:" + std::to_string(bankId) + ":program" + std::to_string(program);
    for (const hub::HubInstrument& instrument : score.instruments) {
      if (instrument.id == wanted) return &instrument;
    }
    return nullptr;
  };
  model.instruments.reserve(slots.size());
  for (std::size_t slot = 0; slot < slots.size(); ++slot) {
    config::Instrument row;
    row.program = static_cast<int>(slot);
    row.name = "GC bank " + std::to_string(slots[slot].bankId) + " program " +
               std::to_string(slots[slot].program);
    row.source = "GC source instrument";
    const hub::HubInstrument* source = instrumentFor(slots[slot].bankId, slots[slot].program);
    row.kind = source != nullptr && source->kind == hub::HubInstrument::Kind::Drum
                   ? config::InstrumentKind::Drum
                   : config::InstrumentKind::Melodic;
    if (source != nullptr) {
      for (const hub::HubRegion& region : source->regions) {
        const auto found = sampleIds.find(region.sample);
        if (found == sampleIds.end()) continue;
        config::InstrumentRegion mapped;
        mapped.lowKey = region.lowKey;
        mapped.highKey = region.highKey;
        mapped.sample = found->second;
        mapped.volume = static_cast<int>(std::lround(std::clamp(region.volume, 0.0, 1.0) * 127.0));
        if (std::find(row.samples.begin(), row.samples.end(), mapped.sample) == row.samples.end()) {
          row.samples.push_back(mapped.sample);
        }
        row.regions.push_back(mapped);
      }
    }
    model.instruments.push_back(std::move(row));
  }
  return model;
}

// ---- FF7 (VERSION_1_0) -------------------------------------------------------------------------
//
// FF7 has no imported sample bank: its samples travel in the host image the PSF was flattened from,
// so an FF7 session plays through the host bank it already carries. The adapter therefore produces an
// empty bank and a label that says so, instead of inventing one from the host image (the host image is
// not an import input; it belongs to the session).
class Ff7InputDriver final : public InputDriver {
 public:
  [[nodiscard]] std::string_view id() const noexcept override { return "ff7"; }
  [[nodiscard]] config::AkaoVersion version() const noexcept override {
    return config::AkaoVersion::V1_0;
  }
  [[nodiscard]] InputKind kind() const noexcept override { return InputKind::PsfImage; }

  [[nodiscard]] bool canRead(const InputBytes& bytes) const noexcept override {
    if (bytes.kind != InputKind::PsfImage || bytes.image.size() < 0x20) return false;
    if (codec::akao::looksLikeFf8Image(bytes.image) || codec::akao::looksLikeFf9Image(bytes.image)) {
      return false;
    }
    // The FF7 test is the decoder's own: a V1_0 header at a plausible offset with a walkable track
    // table. It is the most expensive predicate of the three, which is why it runs last.
    return codec::akao::decode(bytes.image, bytes.loadVma).ok();
  }

  [[nodiscard]] base::Result<ImportedSong> read(const InputBytes& bytes,
                                                const ImportOptions&) const override {
    ImportedSong song;
    auto decoded = codec::akao::decode(bytes.image, bytes.loadVma);
    if (!decoded.ok()) return {.value = std::move(song), .error = decoded.error};
    song.sequence = std::move(decoded.value);
    // THE OVERLAY'S DRUM KITS, decoded into the model (akao_seq.h's drumKits): the FF7 family's
    // 0xEC kits live beside the sequence, and every consumer — the IT writer's per-drum instruments,
    // the projections — reads them from here rather than re-parsing the image.
    song.sequence.decodeDrumKits(bytes.image);
    song.bankLabel = "FF7 host image bank";
    song.sourceDriverId = std::string(id());
    song.report = song.sequence.diagnostics;
    return {.value = std::move(song), .error = {}};
  }
};

// ---- FF8 (VERSION_3_1) -------------------------------------------------------------------------
class Ff8InputDriver final : public InputDriver {
 public:
  [[nodiscard]] std::string_view id() const noexcept override { return "ff8"; }
  [[nodiscard]] config::AkaoVersion version() const noexcept override {
    return config::AkaoVersion::V3_1;
  }
  [[nodiscard]] InputKind kind() const noexcept override { return InputKind::PsfImage; }

  [[nodiscard]] bool canRead(const InputBytes& bytes) const noexcept override {
    return bytes.kind == InputKind::PsfImage && codec::akao::looksLikeFf8Image(bytes.image);
  }

  [[nodiscard]] base::Result<ImportedSong> read(const InputBytes& bytes,
                                                const ImportOptions& options) const override {
    codec::akao::Ff8ImportOptions importOptions;
    importOptions.mergeEmptyTracks = options.mergeEmptyTracks;
    // FF8's importer has no length clamp: its execution-order walk does not overrun the tag the way
    // FF9's does (docs/76 Section 5 measured only FF9), so the option is unused on this path.
    (void)options.maxSeconds;
    auto imported = codec::akao::importFf8(bytes.image, bytes.loadVma, importOptions);
    ImportedSong song;
    if (!imported.ok()) return {.value = std::move(song), .error = imported.error};
    song.sequence = std::move(imported.value.sequence);
    song.bank = std::move(imported.value.bank);
    song.bankLabel = "FF8 sample bank";
    song.sourceDriverId = std::string(id());
    song.report = song.sequence.diagnostics;
    return {.value = std::move(song), .error = {}};
  }
};

// ---- FF9 (VERSION_3_2) -------------------------------------------------------------------------
class Ff9InputDriver final : public InputDriver {
 public:
  [[nodiscard]] std::string_view id() const noexcept override { return "ff9"; }
  [[nodiscard]] config::AkaoVersion version() const noexcept override {
    return config::AkaoVersion::V3_2;
  }
  [[nodiscard]] InputKind kind() const noexcept override { return InputKind::PsfImage; }

  [[nodiscard]] bool canRead(const InputBytes& bytes) const noexcept override {
    return bytes.kind == InputKind::PsfImage && codec::akao::looksLikeFf9Image(bytes.image);
  }

  [[nodiscard]] base::Result<ImportedSong> read(const InputBytes& bytes,
                                                const ImportOptions& options) const override {
    codec::akao::Ff9ImportOptions importOptions;
    importOptions.mergeEmptyTracks = options.mergeEmptyTracks;
    importOptions.maxSeconds = options.maxSeconds;
    auto imported = codec::akao::importFf9(bytes.image, bytes.loadVma, importOptions);
    ImportedSong song;
    if (!imported.ok()) return {.value = std::move(song), .error = imported.error};
    song.sequence = std::move(imported.value.sequence);
    song.bank = std::move(imported.value.bank);
    song.bankLabel = "FF9 sample bank";
    song.sourceDriverId = std::string(id());
    song.report = song.sequence.diagnostics;
    return {.value = std::move(song), .error = {}};
  }
};

const Ff7InputDriver kFf7;
const Ff8InputDriver kFf8;
const Ff9InputDriver kFf9;

// ---- PARASITE EVE (VERSION_2) -------------------------------------------------------------------
//
// The fourth AKAO PlayStation generation this build reads. Its predicate is STRUCTURAL — the 0x20-byte
// sequence header with a 24-bit track mask at 0x10 and a pointer table at 0x20, plus a VERSION_2 sample
// collection — so it is asked before the FF7 decoder's general one, which would otherwise decode the
// image with VERSION_1_0's table offsets and produce a wrong import rather than a slow one.
class PeInputDriver final : public InputDriver {
 public:
  [[nodiscard]] std::string_view id() const noexcept override { return "pe"; }
  [[nodiscard]] config::AkaoVersion version() const noexcept override {
    return config::AkaoVersion::V2;
  }
  [[nodiscard]] InputKind kind() const noexcept override { return InputKind::PsfImage; }

  [[nodiscard]] bool canRead(const InputBytes& bytes) const noexcept override {
    return bytes.kind == InputKind::PsfImage && codec::akao::looksLikePeImage(bytes.image);
  }

  [[nodiscard]] base::Result<ImportedSong> read(const InputBytes& bytes,
                                                const ImportOptions& options) const override {
    codec::akao::PeImportOptions importOptions;
    // The container's `length` tag is how much of the song to unroll (docs/235 §235.4): every track's
    // body jumps back to itself, so the importer repeats it in execution order until the window is
    // covered. Without it the pass cap alone ends the walk and the song is one pass long.
    importOptions.maxSeconds = options.maxSeconds;
    auto imported = codec::akao::importPe(bytes.image, bytes.loadVma, importOptions);
    ImportedSong song;
    if (!imported.ok()) return {.value = std::move(song), .error = imported.error};
    song.sequence = std::move(imported.value.sequence);
    song.bank = std::move(imported.value.bank);
    song.bankLabel = "Parasite Eve sample bank";
    song.sourceDriverId = std::string(id());
    song.report = imported.value.stats.diagnostics;
    song.versionText = "AKAO VERSION_2";
    return {.value = std::move(song), .error = {}};
  }
};

const PeInputDriver kPe;

// ---- THE PLAYSTATION NON-AKAO SYSTEMS (docs/100-105) ---------------------------------------------
//
// Four driver ids for two decoders: FF5 PSX and FF Origins FF1 both read Sony's PSY-Q `libsnd`
// SEQ+VAB pack, and FF6 PSX and Chrono Trigger PSX both read the TOSE "SNTp" engine. The id names the
// GAME, because that is what the Song List, the output-target rule and the user's imports talk about;
// the decoder is shared, and the game is decided structurally (the FF5 pack descriptor / the FF1
// complete-VAB pair; the SNTp overlay address 0x80150000 vs 0x80170000), never by the file name.
class PsxInputDriver final : public InputDriver {
 public:
  using DetectFn = bool (*)(std::span<const std::uint8_t>, std::uint32_t) noexcept;
  using GameFn = std::string (*)(std::span<const std::uint8_t>, std::uint32_t) noexcept;
  using ImportFn = base::Result<codec::psx::PsxImport> (*)(
      std::span<const std::uint8_t>, std::uint32_t, const codec::psx::PsxImportOptions&);

  PsxInputDriver(std::string_view id, std::string_view game, config::AkaoVersion version,
                 DetectFn detect, GameFn gameOf, ImportFn import)
      : id_(id), game_(game), version_(version), detect_(detect), gameOf_(gameOf), import_(import) {}

  [[nodiscard]] std::string_view id() const noexcept override { return id_; }
  [[nodiscard]] config::AkaoVersion version() const noexcept override { return version_; }
  [[nodiscard]] InputKind kind() const noexcept override { return InputKind::PsfImage; }

  [[nodiscard]] bool canRead(const InputBytes& bytes) const noexcept override {
    if (bytes.kind != InputKind::PsfImage || bytes.image.size() < 0x40) return false;
    if (!detect_(bytes.image, bytes.loadVma)) return false;
    // The structural predicate says "some pack of this family"; the game predicate says WHICH game.
    // An id must not claim its sibling's set, or the Song List would label FF5 PSX as FF1 Origins.
    return gameOf_(bytes.image, bytes.loadVma) == game_;
  }

  [[nodiscard]] base::Result<ImportedSong> read(const InputBytes& bytes,
                                                const ImportOptions& options) const override {
    codec::psx::PsxImportOptions importOptions;
    importOptions.mergeEmptyTracks = options.mergeEmptyTracks;
    importOptions.maxSeconds = options.maxSeconds;
    // The registry path has no target-driver context; keep every part (the PSX corpora are <=16 tracks,
    // so the model ceiling is not reached either way).
    importOptions.maxModelTracks = codec::akao::kV3MaxTracks;
    auto imported = import_(bytes.image, bytes.loadVma, importOptions);
    ImportedSong song;
    if (!imported.ok()) return {.value = std::move(song), .error = imported.error};
    song.sequence = std::move(imported.value.sequence);
    song.bank = std::move(imported.value.bank);
    song.bankLabel = imported.value.bankLabel;
    song.sourceDriverId = std::string(id());
    song.report = imported.value.stats.diagnostics;
    return {.value = std::move(song), .error = {}};
  }

 private:
  std::string_view id_;
  std::string_view game_;
  config::AkaoVersion version_;
  DetectFn detect_;
  GameFn gameOf_;
  ImportFn import_;
};

const PsxInputDriver kFf5Psx("ff5psx", "ff5psx", config::AkaoVersion::SonySeqVab,
                             &codec::psx::looksLikeSonySeqImage, &codec::psx::sonySeqGameId,
                             &codec::psx::importSonySeq);
const PsxInputDriver kFf1Psx("ff1psx", "ff1psx", config::AkaoVersion::SonySeqVab,
                             &codec::psx::looksLikeSonySeqImage, &codec::psx::sonySeqGameId,
                             &codec::psx::importSonySeq);
const PsxInputDriver kFf6Psx("ff6psx", "ff6psx", config::AkaoVersion::ToseSntp,
                             &codec::psx::looksLikeSntpImage, &codec::psx::sntpGameId,
                             &codec::psx::importSntp);
const PsxInputDriver kCtPsx("ctpsx", "ctpsx", config::AkaoVersion::ToseSntp,
                            &codec::psx::looksLikeSntpImage, &codec::psx::sntpGameId,
                            &codec::psx::importSntp);

// ---- SQUARE SMD/WDS (XENOGEARS, FINAL FANTASY TACTICS) -------------------------------------------
//
// The third PlayStation non-AKAO source (2026-10-21, docs/118). The engine is Square's SMD sequence + WDS
// sample-bank system; the adapter is the same thin translation as its two siblings: detection is the
// decoder's own structural predicate, and the read hands back the FF7-shaped model plus the synthesised
// WDS bank. Its default output target is ff9 (config::kSourceOutputTargets), like the Sony/TOSE rows.
//
// TWO GAME ROWS FOR ONE DECODER, the Sony/TOSE precedent: the id names the GAME (what the Song List and the
// target rule talk about) and the game is decided STRUCTURALLY by the bank variant — FFT's `dwds` versus
// Xenogears' `wds ` (codec::smd::smdGameId). The sequence language and the dispatch table are the same.
class SmdInputDriver final : public InputDriver {
 public:
  using GameFn = std::string (*)(std::span<const std::uint8_t>, std::uint32_t);

  SmdInputDriver(std::string_view id, GameFn gameOf) : id_(id), gameOf_(gameOf) {}

  [[nodiscard]] std::string_view id() const noexcept override { return id_; }
  [[nodiscard]] config::AkaoVersion version() const noexcept override {
    return config::AkaoVersion::SquareSmdWds;
  }
  [[nodiscard]] InputKind kind() const noexcept override { return InputKind::PsfImage; }

  [[nodiscard]] bool canRead(const InputBytes& bytes) const noexcept override {
    return bytes.kind == InputKind::PsfImage &&
           codec::smd::looksLikeXgImage(bytes.image, bytes.loadVma) &&
           gameOf_(bytes.image, bytes.loadVma) == id_;
  }

  [[nodiscard]] base::Result<ImportedSong> read(const InputBytes& bytes,
                                                const ImportOptions& options) const override {
    codec::smd::XgImportOptions importOptions;
    importOptions.mergeEmptyTracks = options.mergeEmptyTracks;
    importOptions.maxModelTracks = codec::akao::kV3MaxTracks;
    auto imported = codec::smd::importXg(bytes.image, bytes.loadVma, importOptions);
    ImportedSong song;
    if (!imported.ok()) return {.value = std::move(song), .error = imported.error};
    song.sequence = std::move(imported.value.sequence);
    song.bank = std::move(imported.value.bank);
    song.bankLabel = imported.value.bankLabel;
    song.sourceDriverId = std::string(id());
    song.report = song.sequence.diagnostics;
    return {.value = std::move(song), .error = {}};
  }

 private:
  std::string_view id_;
  GameFn gameOf_;
};

const SmdInputDriver kXg("xgpsx", &codec::smd::smdGameId);
const SmdInputDriver kFft("fftpsx", &codec::smd::smdGameId);

// ---- NINTENDO DS / NITRO (2SF + SDAT/SSEQ/SBNK) ---------------------------------------------------
//
// The fourth non-AKAO source family (2026-10-21, docs/121). Four ids for ONE decoder, the Sony/TOSE
// precedent: the id names the GAME because that is what the Song List, the output-target rule and the
// user's imports talk about, and the game is decided STRUCTURALLY (the archive's own SYMB sequence names,
// `codec::nds::ndsGameId`), never by a file name. `nds` is the general row for a standard Nitro archive
// whose game the build cannot identify: the format is fully supported, only the game name is unknown.
//
// THE SONG SELECTION comes from the container, not from the image: a `.mini2sf`'s 2-byte overlay is
// carried through `InputBytes::overlay`/`overlayVma` (psf_file.h). An image with no overlay is a bare
// library and the import refuses it by name.
class NdsInputDriver final : public InputDriver {
 public:
  NdsInputDriver(std::string_view id, bool generic) : id_(id), generic_(generic) {}

  [[nodiscard]] std::string_view id() const noexcept override { return id_; }
  [[nodiscard]] config::AkaoVersion version() const noexcept override {
    return config::AkaoVersion::NdsSdat;
  }
  [[nodiscard]] InputKind kind() const noexcept override { return InputKind::PsfImage; }

  [[nodiscard]] bool canRead(const InputBytes& bytes) const noexcept override {
    if (bytes.kind != InputKind::PsfImage || bytes.image.size() < 0x40) return false;
    if (!codec::nds::looksLikeNdsImage(bytes.image)) return false;
    if (generic_) return codec::nds::ndsGenericGameId(bytes.image) == "nds";
    return codec::nds::ndsGameId(bytes.image) == id_;
  }

  [[nodiscard]] base::Result<ImportedSong> read(const InputBytes& bytes,
                                                const ImportOptions& options) const override {
    codec::nds::NdsImportOptions importOptions;
    importOptions.mergeEmptyTracks = options.mergeEmptyTracks;
    importOptions.maxSeconds = options.maxSeconds;
    codec::nds::NdsSongSelection selection;
    selection.overlayVma = bytes.overlayVma;
    selection.overlay = bytes.overlay;
    auto imported = codec::nds::importNds(bytes.image, bytes.loadVma, selection, importOptions);
    ImportedSong song;
    if (!imported.ok()) return {.value = std::move(song), .error = imported.error};
    song.sequence = std::move(imported.value.sequence);
    song.bank = std::move(imported.value.bank);
    song.bankLabel = imported.value.bankLabel;
    song.sourceDriverId = std::string(id());
    song.report = imported.value.stats.diagnostics;
    return {.value = std::move(song), .error = {}};
  }

 private:
  std::string_view id_;
  bool generic_ = false;
};

const NdsInputDriver kCtDs("ctds", false);
const NdsInputDriver kFf3Ds("ff3ds", false);
const NdsInputDriver kFf4Ds("ff4ds", false);
const NdsInputDriver kNds("nds", true);

// NINTENDO 64 — EAD AUDIOSEQ / MUSIC MACRO LANGUAGE (2026-11-08, docs/165-170). The first N64 input driver
// reads the LOADER-BUILT SET IMAGE ("N64S", docs/167 section 167.2.8): an extracted set (or, once the N5
// locators are wired, a located ROM) is packed into ONE span by the loader, so the driver contract's "the
// whole input is these bytes" holds and `InputBytes` needs no companion-span fields. Detection is the
// envelope magic plus its own version word; the decode, bank transcode and canonical mapping live in
// codec/n64 (N1/N2) and this class only adapts them into ImportedSong. The ABI (SM64 vs OoT/MM) and the
// sequence index are the set's own metadata — the driver never guesses them.
//
// A RAW ROM (`InputKind::RomImage`) is deliberately NOT claimed yet: the SM64 locator exists and the OoT
// locator is a separate increment (docs/168 N5), so claiming a ROM here would promise a set this build
// cannot always build. The loader/UI route packs a located ROM into the same set image, which is why one
// driver covers both paths once N5 lands.
class N64InputDriver final : public InputDriver {
 public:
  [[nodiscard]] std::string_view id() const noexcept override { return "n64"; }
  [[nodiscard]] config::AkaoVersion version() const noexcept override {
    return config::AkaoVersion::N64Mml;
  }
  [[nodiscard]] InputKind kind() const noexcept override { return InputKind::SetImage; }

  [[nodiscard]] bool canRead(const InputBytes& bytes) const noexcept override {
    // Cheap and structural: the set envelope's magic + its fixed header, never a parse (docs/84 section 2).
    if (bytes.kind != InputKind::SetImage) return false;
    static constexpr std::uint8_t kMagic[4] = {'N', '6', '4', 'S'};
    if (bytes.image.size() < 20) return false;
    for (int i = 0; i < 4; ++i) {
      if (bytes.image[static_cast<std::size_t>(i)] != kMagic[i]) return false;
    }
    return true;
  }

  // THE BROWSABLE CATALOGUE (docs/185 §185.7 G-1). A set image is a multi-song container: its Sequence
  // blobs are the music rows, and the set's own SFX enumeration is the sound-effect half. This is the
  // first driver to publish the optional capability, which is what makes the contract exercised rather
  // than theoretical — the same rule the plugin contract itself follows (built-ins register through the
  // public API). The row handles are exactly what read() already accepts: `sourceSlot` is the
  // `sequenceIndex` for a music row (`n64_import.h`) and the enumerated SFX row index for an effect row.
  [[nodiscard]] bool hasCatalogue() const noexcept override { return true; }

  [[nodiscard]] base::Result<collection::SongCatalog> list(
      const InputBytes& bytes) const override {
    collection::SongCatalog catalogue;
    catalogue.driverId = std::string(id());
    if (bytes.kind != InputKind::SetImage) {
      return {.value = std::move(catalogue),
              .error = {.code = base::Code::UnsupportedValue,
                        .detail = "the n64 catalogue needs a set image (InputKind::SetImage)"}};
    }
    auto set = codec::n64::parseSetImage(bytes.image);
    if (!set.ok()) return {.value = std::move(catalogue), .error = set.error};
    catalogue.sourceName = set.value.sourceName.empty() ? "N64 set" : set.value.sourceName;
    // MUSIC ROWS: one per Sequence blob, in table order. A PARSED image carries no blob names
    // (`n64_set.h`: names are not serialised), so the title is the honest structural label — the last
    // rung of the name ladder — never a file name and never an invented game title.
    int sequenceIndex = 0;
    for (const codec::n64::N64SetBlob& blob : set.value.blobs) {
      if (blob.kind != codec::n64::N64BlobKind::Sequence) continue;
      collection::CatalogSong row;
      row.kind = collection::SongKind::Music;
      row.title = "Sequence " + std::to_string(sequenceIndex);
      row.sourceIndex = sequenceIndex++;
      row.address = blob.offset;   // the blob's offset in the set image is a real address to report
      row.length = blob.size;
      catalogue.music.push_back(std::move(row));
    }
    // SOUND-EFFECT ROWS: the set's own enumeration, honestly. The EngineIo summary row is not a sound
    // effect and does not decode to a document, so it is excluded here; the report line still says what
    // the enumeration covers. A refusal is a report line, never fabricated rows (S-01).
    codec::n64::N64SfxOptions sfxOptions;
    sfxOptions.includeEngineIoRow = false;
    auto sfx = codec::n64::enumerateN64SoundEffects(set.value, sfxOptions);
    if (!sfx.ok()) {
      catalogue.report.push_back("sound effects: " + sfx.error.detail);
    } else {
      collection::SongCatalog sfxRows =
          codec::n64::catalogueFromN64SoundEffects(sfx.value, catalogue.sourceName);
      catalogue.soundEffects = std::move(sfxRows.soundEffects);
      if (!sfx.value.reportLine.empty()) catalogue.report.push_back(sfx.value.reportLine);
      for (const std::string& line : sfx.value.diagnostics) catalogue.report.push_back(line);
    }
    return {.value = std::move(catalogue), .error = {}};
  }

  [[nodiscard]] base::Result<ImportedSong> read(const InputBytes& bytes,
                                                const ImportOptions& options) const override {
    // A SOUND-EFFECT ROW FROM THE CATALOGUE: the caller names the list the index came from
    // (`ImportOptions::sourceSlotKind`). The decode is the codec's measured one-document path, converted
    // to the same `ImportedSong` a song is — the shell's direct SFX route does exactly this conversion.
    if (options.sourceSlotKind == collection::SongKind::SoundEffect) {
      ImportedSong song;
      auto set = codec::n64::parseSetImage(bytes.image);
      if (!set.ok()) return {.value = std::move(song), .error = set.error};
      codec::n64::N64SfxOptions sfxOptions;
      sfxOptions.includeEngineIoRow = false;
      auto catalogue = codec::n64::enumerateN64SoundEffects(set.value, sfxOptions);
      if (!catalogue.ok()) return {.value = std::move(song), .error = catalogue.error};
      if (options.sourceSlot < 0 ||
          options.sourceSlot >= static_cast<int>(catalogue.value.rows.size())) {
        return {.value = std::move(song),
                .error = {.code = base::Code::UnsupportedValue,
                          .detail = "n64 sound effect slot " + std::to_string(options.sourceSlot) +
                                    " is outside the set's " +
                                    std::to_string(catalogue.value.rows.size()) +
                                    " enumerated row(s)"}};
      }
      auto decoded = codec::n64::decodeN64SoundEffect(
          set.value, catalogue.value.rows[static_cast<std::size_t>(options.sourceSlot)]);
      if (!decoded.ok()) return {.value = std::move(song), .error = decoded.error};
      song.sequence = std::move(decoded.value.sequence);
      song.bank = std::move(decoded.value.bank);
      song.bankLabel = std::move(decoded.value.bankLabel);
      song.velocities = std::move(decoded.value.velocities);
      song.sourceDriverId = std::string(id());
      song.report = std::move(decoded.value.stats.diagnostics);
      song.versionText = std::move(decoded.value.versionText);
      song.songName = std::move(decoded.value.gameName);
      return {.value = std::move(song), .error = {}};
    }
    codec::n64::N64ImportOptions importOptions;
    importOptions.mergeEmptyTracks = options.mergeEmptyTracks;
    importOptions.bank.conkerSampleCache = options.n64ConkerCache;
    // WHICH SONG OF THE SET (2026-11-09): a set image carries the game's whole sequence list, so the
    // caller names the member it asked for; the importer refuses an out-of-range index by name. Zero is
    // the default and every other input kind ignores the field (driver.h's comment).
    importOptions.sequenceIndex = options.sourceSlot;
    // maxSeconds is a PSF-tag clamp; an extracted set carries its own loop/end data and a ROM its own
    // tables, so there is nothing to clamp here yet (the playback profile decides listen length).
    auto imported = codec::n64::importN64Set(bytes.image, importOptions);
    ImportedSong song;
    if (!imported.ok()) return {.value = std::move(song), .error = imported.error};
    // THE NATIVE RENDERER MATERIAL travels with the adopted song (docs/189 189.18): shared because the shell hands it to
    // Playback while this value is moved on through the adoption funnel.
    auto nativeBank = std::make_shared<codec::n64::N64NativeBank>(std::move(imported.value.nativeBank));
    song.sequence = std::move(imported.value.sequence);
    song.bank = std::move(imported.value.bank);
    song.n64NativeBank = std::move(nativeBank);
    song.n64NotePoolSize = imported.value.notePoolSize;
    song.n64Priorities = std::move(imported.value.priorityTimeline);
    song.n64ModelTrackChannel = std::move(imported.value.modelTrackChannel);
    song.n64VelocitySquared = imported.value.velocitySquared;
    song.conkerFx = imported.value.conkerFx;
    song.compactLoops = imported.value.compactLoops;
    song.bankLabel = std::move(imported.value.bankLabel);
    song.velocities = std::move(imported.value.velocities);
    song.sourceDriverId = std::string(id());
    song.report = std::move(imported.value.stats.diagnostics);
    song.versionText = std::move(imported.value.versionText);
    song.songName = std::move(imported.value.gameName);
    return {.value = std::move(song), .error = {}};
  }
};

const N64InputDriver kN64;

// FACTOR 5 MUSYX — STAR WARS: ROGUE SQUADRON (N64). A raw cartridge image, recognised from its own
// MusyX sound assets (pool_SND/proj_SND/sdir_SND/samp_SND), not from the ROM title. Both lists are
// browsable: the sequence table's _SNG names and the proj_SND SFX table. `read()` builds the hub
// score, decoded native PCM (N64NativeBank) and the canonical display/export model.
class N64MusyxInputDriver final : public InputDriver {
 public:
  [[nodiscard]] std::string_view id() const noexcept override {
    return codec::n64::kMusyxSourceDriverId;
  }
  [[nodiscard]] config::AkaoVersion version() const noexcept override {
    return config::AkaoVersion::N64Mml;
  }
  [[nodiscard]] InputKind kind() const noexcept override { return InputKind::RomImage; }

  [[nodiscard]] bool canRead(const InputBytes& bytes) const noexcept override {
    return bytes.kind == InputKind::RomImage && codec::n64::looksLikeMusyxRom(bytes.image);
  }

  [[nodiscard]] bool hasCatalogue() const noexcept override { return true; }

  [[nodiscard]] base::Result<collection::SongCatalog> list(
      const InputBytes& bytes) const override {
    if (bytes.kind != InputKind::RomImage) {
      collection::SongCatalog cat;
      return {.value = std::move(cat),
              .error = {.code = base::Code::UnsupportedValue,
                        .detail = "n64musyx: the catalogue needs a raw N64 ROM image"}};
    }
    return codec::n64::musyxRomCatalogue(bytes.image);
  }

  [[nodiscard]] base::Result<ImportedSong> read(const InputBytes& bytes,
                                                const ImportOptions& options) const override {
    if (bytes.kind != InputKind::RomImage) {
      ImportedSong song;
      return {.value = std::move(song),
              .error = {.code = base::Code::UnsupportedValue,
                        .detail = "n64musyx: this driver reads a raw N64 cartridge image"}};
    }
    return codec::n64::importMusyxRom(bytes.image, options);
  }
};

const N64MusyxInputDriver kMusyx;

// ---- GAMECUBE / WII JSYSTEM "JAUDIO" (2026-11-14, docs/194/195) --------------------------------
//
// THE WHOLE INPUT IS A LOADER-BUILT SET IMAGE, the N64 SetImage precedent (docs/167 §167.2.8): a `GCJ1`
// envelope carrying the sequence documents, the `.baa` audio archive and every `.aw` wave archive the banks
// name. The loader (`codec::gc::buildSetFromDirectory`) owns the file side; this driver never touches a path
// (the InputDriver contract).
//
// HUB-FIRST, NOT AKAO-SHAPED. `read()` calls `codec::gc::importGcSong`, which decodes the BMS bytecode and
// projects the song into `hub::HubScore` with the samples KEPT IN THEIR SOURCE ENCODING (`gc_adpcm4`,
// docs/189 D189-4); the canonical AKAO event model is deliberately empty and the report says so. The adoption
// funnel (`attachHubProjection`) adopts `hubScore` because `hubProjectionProvided` is set, rather than trying
// to project a sequence this family does not have.
//
// PLAYBACK (docs/189 D189-6): the declared target engine is the GameCube DSP (`config::kGcDspPlayback`,
// `rendererBuilt = false`), so `runningPlaybackFor` reports the PS1 SPU fallback by name until the DSP
// renderer exists; the output-side bake is `codec::gc::bakeGsBankToPsxAdpcm` (gc_bake_to_psx.h). The DSP
// renderer is deferred per the user's instruction, not forgotten.
class GcInputDriver final : public InputDriver {
 public:
  [[nodiscard]] std::string_view id() const noexcept override { return "gc"; }
  [[nodiscard]] config::AkaoVersion version() const noexcept override {
    return config::AkaoVersion::JAudio;
  }
  [[nodiscard]] InputKind kind() const noexcept override { return InputKind::SetImage; }

  [[nodiscard]] bool canRead(const InputBytes& bytes) const noexcept override {
    // Cheap and structural: the envelope's magic, never a parse (docs/84 section 2). The same driver carries
    // the GameCube GCJ1 set and the Wii JAudio2 WJ2S set (docs/197): both are multi-document JAudio families.
    if (bytes.kind != InputKind::SetImage) return false;
    static constexpr std::uint8_t kGcMagic[4] = {'G', 'C', 'J', '1'};
    if (bytes.image.size() < 12) return false;
    if (std::memcmp(bytes.image.data(), kGcMagic, 4) == 0) return true;
    return codec::wii::looksLikeWiiSet(bytes.image);
  }

  [[nodiscard]] bool hasCatalogue() const noexcept override { return true; }

  [[nodiscard]] base::Result<collection::SongCatalog> list(const InputBytes& bytes) const override {
    collection::SongCatalog catalogue;
    catalogue.driverId = std::string(id());
    if (bytes.kind != InputKind::SetImage) {
      return {.value = std::move(catalogue),
              .error = {.code = base::Code::UnsupportedValue,
                        .detail = "the gc catalogue needs a set image (InputKind::SetImage)"}};
    }
    if (codec::wii::looksLikeWiiSet(bytes.image)) {
      auto set = codec::wii::parseWiiSet(bytes.image);
      if (!set.ok()) return {.value = std::move(catalogue), .error = set.error};
      auto sequences = codec::wii::listBrsarSequences(set.value);
      if (!sequences.ok()) return {.value = std::move(catalogue), .error = sequences.error};
      catalogue.sourceName = "Wii JAudio2 BRSAR (decrypted WAD)";
      for (std::size_t i = 0; i < sequences.value.size(); ++i) {
        collection::CatalogSong row;
        row.kind = collection::SongKind::Music;
        row.title = sequences.value[i].name;
        row.sourceIndex = static_cast<int>(i);
        row.length = sequences.value[i].size;
        catalogue.music.push_back(std::move(row));
      }
      catalogue.report.push_back(std::to_string(sequences.value.size()) +
                                 " RSEQ sequence(s) listed from the Wii BRSAR (docs/197)");
      return {.value = std::move(catalogue), .error = {}};
    }
    auto set = codec::gc::parseSetImage(bytes.image);
    if (!set.ok()) return {.value = std::move(catalogue), .error = set.error};
    catalogue.sourceName = "GameCube JAudio set";
    // MUSIC ROWS: one per sequence document. The document carries its OWN name (the sequence archive's
    // member name), so the row is named after the source rather than an index.
    for (std::size_t i = 0; i < set.value.sequences.size(); ++i) {
      collection::CatalogSong row;
      row.kind = collection::SongKind::Music;
      row.title = set.value.sequences[i].name;
      row.sourceIndex = static_cast<int>(i);
      row.length = set.value.sequences[i].bytes.size();
      catalogue.music.push_back(std::move(row));
    }
    for (const std::string& line : set.value.loaderNotes) catalogue.report.push_back(line);
    if (set.value.audioArchive.empty()) {
      catalogue.report.push_back(
          "no JAudio v2 .baa audio archive in the set: the songs list but cannot import until the bank format "
          "(the Wind Waker demo's JAI v1 init container) is supported");
    }
    return {.value = std::move(catalogue), .error = {}};
  }

  [[nodiscard]] base::Result<ImportedSong> read(const InputBytes& bytes,
                                                const ImportOptions& options) const override {
    ImportedSong song;
    if (bytes.kind != InputKind::SetImage) {
      return {.value = std::move(song),
              .error = {.code = base::Code::UnsupportedValue,
                        .detail = "a GameCube JAudio import needs a set image (InputKind::SetImage)"}};
    }
    if (codec::wii::looksLikeWiiSet(bytes.image)) {
      auto wiiSet = codec::wii::parseWiiSet(bytes.image);
      if (!wiiSet.ok()) return {.value = std::move(song), .error = wiiSet.error};
      // THE CHANNEL GROUP (2026-12-06, the user's "Open Group"): Mega Man 9/10 store one song as four RSEQ
      // documents named `_S1/_S2/_TR/_NO`, so the group open imports all of them and consolidates them onto
      // new tracks of ONE document in channel order. The single-document open is unchanged.
      auto imported = options.groupSequences
                          ? codec::wii::importBrsarGroup(wiiSet.value, options.sourceSlot)
                          : codec::wii::importBrsarSong(wiiSet.value, options.sourceSlot);
      if (!imported.ok()) return {.value = std::move(song), .error = imported.error};
      song.sourceDriverId = std::string(id());
      song.songName = imported.value.title;
      song.versionText = imported.value.versionText;
      song.sequence = std::move(imported.value.sequence);
      song.bank = std::move(imported.value.bank);
      song.report = std::move(imported.value.report);
      song.bankLabel = imported.value.bankLabel;
      song.hubScore = std::move(imported.value.score);
      song.hubReport = song.report;
      song.hubProjectionProvided = true;
      song.hubProjectionAttempted = true;
      song.gcNativeMaterial = std::move(imported.value.nativeMaterial);
      song.velocities = std::move(imported.value.velocities);
      // The Instruments/Samples tabs name the Wii bank's own programs and samples, never the FF7 catalogue.
      song.instrumentModel = sourceInstrumentModelFromHub(song.hubScore, "Wii");
      return {.value = std::move(song), .error = {}};
    }
    auto set = codec::gc::parseSetImage(bytes.image);
    if (!set.ok()) return {.value = std::move(song), .error = set.error};
    if (options.sourceSlot < 0 ||
        static_cast<std::size_t>(options.sourceSlot) >= set.value.sequences.size()) {
      return {.value = std::move(song),
              .error = {.code = base::Code::UnsupportedValue,
                        .detail = "gc sequence slot " + std::to_string(options.sourceSlot) +
                                  " is outside the set's " + std::to_string(set.value.sequences.size()) +
                                  " document(s)"}};
    }
    // JAI v1 (WIND WAKER): a set with no JAS2 `.baa` carries `JaiInit.aaf` instead. Build the bank + the
    // selected sequence into the hub score and native material the sequencer loads and the GC engine sounds.
    if (!set.value.jaiInit.empty()) {
      const auto aaf = codec::gc::parseJaiAaf(set.value.jaiInit);
      if (!aaf.ok()) return {.value = std::move(song), .error = aaf.error};
      const auto sequence = codec::gc::parseJaiSequence(
          set.value.sequences[static_cast<std::size_t>(options.sourceSlot)].bytes);
      if (!sequence.ok()) return {.value = std::move(song), .error = sequence.error};
      const auto provider = [&set](const std::string& awFile)
          -> codec::gc::Result<std::span<const std::uint8_t>> {
        for (const codec::gc::GcWaveArchiveBlob& wave : set.value.waveArchives) {
          if (wave.name == awFile) return {.value = std::span<const std::uint8_t>(wave.bytes.data(), wave.bytes.size())};
        }
        return {.error = {.code = base::Code::Io, .detail = "missing .aw " + awFile}};
      };
      auto jai = codec::gc::buildJaiSong(aaf.value, sequence.value, provider);
      if (!jai.ok()) return {.value = std::move(song), .error = jai.error};
      song.sourceDriverId = std::string(id());
      song.songName = set.value.sequences[static_cast<std::size_t>(options.sourceSlot)].name;
      song.versionText = "JSYSTEM JAudio v1 (JAI)";
      song.sequence = std::move(jai.value.displaySequence);  // the display model, not a decodable source
      song.bankLabel = "JAI v1 bank (" + std::to_string(aaf.value.banks.size()) + " banks, " +
                       std::to_string(aaf.value.waves.size()) + " waves)";
      song.hubScore = std::move(jai.value.score);
      song.hubReport = jai.value.report;
      song.hubProjectionProvided = true;
      song.hubProjectionAttempted = true;
      song.report = jai.value.report;
      song.gcNativeMaterial = std::make_shared<play::GcNativeMaterial>(std::move(jai.value.material));
      if (song.gcNativeMaterial != nullptr && !song.gcNativeMaterial->samples.empty()) {
        if (auto baked = codec::gc::bakeHubMaterialToAkaoBank(song.hubScore, *song.gcNativeMaterial);
            baked.ok()) {
          song.bank = std::move(baked.value.bank);
        }
      }
      song.instrumentModel = sourceInstrumentModelFromHub(song.hubScore, "GC");
      return {.value = std::move(song)};
    }
    auto imported = codec::gc::importGcSong(set.value, static_cast<std::size_t>(options.sourceSlot));
    if (!imported.ok()) return {.value = std::move(song), .error = imported.error};
    song.sourceDriverId = std::string(id());
    song.songName = imported.value.documentName;
    song.versionText = "JSYSTEM JAudio (BMS v2)";
    song.sequence = std::move(imported.value.sequence);  // the display model, not a decodable source
    song.report = imported.value.report;
    song.report.push_back(
        "the display model is built from the hub notes; the hub score is authoritative for playback "
        "(docs/189 D189-1/D189-2)");
    // THE GAMECUBE ENGINE'S MATERIAL (docs/189 D189-4): the import's samples are GC ADPCM4 frames; the engine
    // sounds them in their source format, so decode them once here rather than baking to PSX ADPCM. A decode
    // failure is a named report line; with no decoded sample the engine path stays off and the fallback runs.
    auto native = std::make_shared<play::GcNativeMaterial>();
    for (const codec::gc::GcHubSampleMaterial& sample : imported.value.material.samples) {
      auto pcm = codec::gc::decodeAdpcm4(sample.frames);
      if (!pcm.ok()) {
        native->report.push_back("GC native sample " + sample.name + " was not decoded: " + pcm.error.detail);
        // A PLACEHOLDER, NOT A SKIP (2026-11-15). The Samples tab pairs the hub's sample list with the native
        // material BY INDEX; skipping an undecodable sample shifted every later index, so the tab previewed (and
        // the audition played) another sound than the selected row - the user's "the samples playing in the
        // sample tab and instrument tabs are incorrect compared to what's selected". Empty PCM is silent, never
        // the wrong sample.
        play::GcNativeSample placeholder;
        placeholder.id = sample.id;
        placeholder.sampleRate = sample.sampleRate;
        placeholder.rootKey = sample.rootKey;
        native->samples.push_back(std::move(placeholder));
        continue;
      }
      play::GcNativeSample decoded;
      decoded.id = sample.id;
      decoded.pcm = std::move(pcm.value);
      decoded.looped = sample.loops && decoded.pcm.size() > 1;
      decoded.loopStart = std::min<std::size_t>(sample.loopStart, decoded.pcm.size() > 1 ? decoded.pcm.size() - 2 : 0);
      decoded.loopEnd = sample.loopEnd > decoded.loopStart ? std::min<std::size_t>(sample.loopEnd, decoded.pcm.size())
                                                           : decoded.pcm.size();
      decoded.sampleRate = sample.sampleRate;
      decoded.rootKey = sample.rootKey;
      native->samples.push_back(std::move(decoded));
    }
    if (!native->samples.empty()) {
      const std::size_t nativeSamples = native->samples.size();
      song.gcNativeMaterial = std::move(native);
      song.report.push_back("GC native material: " + std::to_string(nativeSamples) +
                            " ADPCM4 sample(s) decoded for the GC DSP engine (no PSX bake on that path)");
    } else {
      song.report.push_back("GC native material: no sample decoded; the GC DSP engine cannot run and the PS1 "
                            "SPU fallback is the running engine");
      for (const std::string& line : native->report) song.report.push_back(line);
    }

    // THE OUTPUT-SIDE FALLBACK BAKE (docs/189 D189-6): the declared GC DSP renderer does not exist yet, so the
    // PS1 SPU fallback plays this song. The document can need rows from SEVERAL banks (its 0xE2 bank-selects
    // are per track), so the bake is over the document's own instrument slots - (bank, program) in first-use
    // order - and the display model's 0xA1 operands (slots) are rewritten to the baked articulation programs.
    if (!imported.value.instrumentSlots.empty()) {
      auto archive = codec::gc::parseAudioArchive(set.value.audioArchive);
      const auto loader = [&set](std::string_view name) -> std::span<const std::uint8_t> {
        const std::string wanted(name);
        for (const codec::gc::GcWaveArchiveBlob& wave : set.value.waveArchives) {
          if (wave.name == wanted) return {wave.bytes.data(), wave.bytes.size()};
        }
        for (const codec::gc::GcWaveArchiveBlob& wave : set.value.waveArchives) {
          if (wave.name.size() > wanted.size() &&
              wave.name.compare(wave.name.size() - wanted.size(), wanted.size(), wanted) == 0) {
            return {wave.bytes.data(), wave.bytes.size()};
          }
        }
        return {};
      };
      if (!archive.ok()) {
        song.report.push_back("PS1 fallback bake refused: audio archive did not parse: " + archive.error.detail);
      } else {
        std::vector<codec::gc::GcInstrumentRequest> requests;
        requests.reserve(imported.value.instrumentSlots.size());
        for (const codec::gc::GcInstrumentSlot& slot : imported.value.instrumentSlots) {
          requests.push_back({.bankId = slot.bankId, .program = slot.program});
        }
        auto baked = codec::gc::bakeGcSelectedInstruments(archive.value, requests, loader);
        if (baked.ok()) {
          song.bank = std::move(baked.value.bank);
          for (const std::string& line : baked.value.report) song.report.push_back(line);
          // THE DOCUMENT KEEPS ITS SLOT NUMBERS (2026-11-16). The rewrite that turned each 0xA1 operand
          // into a baked articulation index contaminated the central format — the MIDI/SF2 writers and
          // the track rows read the document, and they must not describe a PSX bake's internal numbering
          // (the user: "the midi export should be its own format that is based on what the central format
          // is doing"). The PS1 fallback player resolves slot operands itself:
          // `articulationForProgram(slot)` reads this same programMap, which is what the mapping is FOR.
        } else {
          song.report.push_back("PS1 fallback bake refused: " + baked.error.detail);
        }
      }
    }
    song.bankLabel = song.gcNativeMaterial != nullptr
                         ? "GC DSP engine (" +
                               std::to_string(song.gcNativeMaterial->samples.size()) + " native sample(s))"
                         : "GC DSP declared; PS1 SPU fallback bake (" +
                               std::to_string(song.bank.articulations.size()) + " articulation(s))";
    song.hubScore = std::move(imported.value.score);
    song.hubReport = imported.value.report;
    song.hubProjectionProvided = true;
    song.instrumentModel = gcSlotInstrumentModelFromHub(song.hubScore, imported.value.instrumentSlots);
    return {.value = std::move(song), .error = {}};
  }
};

const GcInputDriver kGc;

// FINAL FANTASY X — SQUARE PS2 / SPU2 (docs/122/123). For a PSF2 file there IS no flattened
// program image (parse() refuses a program section), so `InputBytes::image` for this family is
// the RAW minipsf2 container bytes and `loadVma` is 0 — stated here because every other PSF
// family hands `canRead` a PS-X EXE / 2SF overlay image instead. The structural claim is the
// version byte plus the `_lib=ffx.psf2lib` tag the corpus carries 92/92 (docs/123 §123.1): a
// cheap byte scan, no container parse, per the InputDriver contract.
class FfxInputDriver final : public InputDriver {
 public:
  [[nodiscard]] std::string_view id() const noexcept override { return "ffx"; }
  [[nodiscard]] config::AkaoVersion version() const noexcept override {
    return config::AkaoVersion::SquarePs2;
  }
  [[nodiscard]] InputKind kind() const noexcept override { return InputKind::PsfImage; }

  [[nodiscard]] bool canRead(const InputBytes& bytes) const noexcept override {
    if (bytes.kind != InputKind::PsfImage) return false;
    return codec::ps2::looksLikePsf2Ffx(bytes.image);
  }

  [[nodiscard]] base::Result<ImportedSong> read(const InputBytes& bytes,
                                                 const ImportOptions& options) const override {
    using codec::ps2::importSquarePs2;
    ImportedSong song;
    if (bytes.kind != InputKind::PsfImage) {
      return {.value = std::move(song),
              .error = {base::Code::UnsupportedValue, "the ffx driver reads a PSF2 container"}};
    }
    auto parsed = psf::parse(bytes.image);
    if (!parsed.ok()) return {.value = std::move(song), .error = parsed.error};
    if (!parsed.value.isPsf2) {
      return {.value = std::move(song),
              .error = {base::Code::UnsupportedValue, "not a PSF2 container"}};
    }
    const auto& files = parsed.value.psf2Files;
    std::span<const std::uint8_t> bgm;
    std::span<const std::uint8_t> wd;
    for (const auto& [name, payload] : files) {
      if (bgm.empty() && name.starts_with("music/") && name.ends_with(".bgm")) bgm = payload;
      if (wd.empty() && name.starts_with("wave/") && name.ends_with(".wd")) wd = payload;
    }
    if (bgm.empty() || wd.empty()) {
      return {.value = std::move(song),
              .error = {base::Code::UnsupportedValue,
                        "the PSF2 container has no music/*.bgm + wave/*.wd pair"}};
    }
    codec::psx::PsxImportOptions importOptions;
    importOptions.mergeEmptyTracks = options.mergeEmptyTracks;
    importOptions.maxSeconds = options.maxSeconds;
    // The registry path has no target-driver context (same note as the PSX drivers above); keep
    // every part — the model ceiling is 64 and FFX reaches 37 (docs/123 §123.6).
    importOptions.maxModelTracks = codec::akao::kMaxModelTracks;
    auto imported = importSquarePs2(bgm, wd, importOptions);
    if (!imported.ok()) return {.value = std::move(song), .error = imported.error};
    song.sequence = std::move(imported.value.sequence);
    song.bank = std::move(imported.value.bank);
    song.bankLabel = imported.value.bankLabel;
    song.sourceDriverId = std::string(id());
    song.report = imported.value.stats.diagnostics;
    return {.value = std::move(song), .error = {}};
  }
};

const FfxInputDriver kFfx;

}  // namespace

std::span<const InputDriver* const> builtinInputDrivers() noexcept {
  // Order is detection order: structural PSF predicates before the FF7 decoder's general one, so the
  // FF7 predicate is never able to claim an FF8/FF9 image (it would be a wrong import, not a slow one).
  // The two non-AKAO families were measured not to overlap the AKAO predicates (docs/100 §1.3,
  // docs/102 §3.3), and they are asked after FF8/FF9 because those are the more specific AKAO shapes.
  // The NDS rows run before ff7 for the same reason: a 2SF library image is an ARM7/SDAT image, not a
  // PS-X EXE, but the FF7 predicate is general and must not be reached first. ffx is a raw-PSF2
  // container claim (version byte + ffx.psf2lib tag) that neither a flattened image nor a PSF1 can
  // satisfy, so its position is only about not paying for it on other families — before ff7 with the
  // other structural predicates.
  static const InputDriver* const kInputs[] = {&kFf8,   &kFf9,   &kPe,     &kFf5Psx, &kFf1Psx,
                                               &kFf6Psx, &kCtPsx, &kXg,     &kFft,    &kCtDs,
                                               &kFf3Ds, &kFf4Ds, &kNds,    &kN64,    &kMusyx, &kGc,
                                               &kFfx,   builtinItInputDriver(),
                                               builtinGenesisInputDriver(), &kFf7};
  return kInputs;
}

}  // namespace akseq::driver
